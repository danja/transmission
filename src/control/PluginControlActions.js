// Set and read a hosted plugin's parameters by symbol in its own units, and its saved
// state by key, using what its profile says about it (Downspout's generated catalog
// describes every parameter and state key).
//
// Built only on control calls that work both in-process and over the live HTTP API
// (describeProject, describePlugin, setParameters, applyGraphChanges), so the MCP
// server needs no new endpoints for them.
import {
  PluginControlError,
  bundleNameOfNode,
  checkWritable,
  findControl,
  fromNormalized,
  readDpfState,
  setDpfStateKeys,
  toNormalized
} from '../registry/PluginControls.js'

async function nodeAndPlugin(control, nodeId) {
  const project = await control.describeProject()
  const node = project.graph.nodes.find(candidate => candidate.id === nodeId)
  if (!node) throw new PluginControlError(`Node does not exist: ${nodeId}`)
  const bundle = bundleNameOfNode(node)
  const plugin = await control.describePlugin(bundle)
  return { project, node, plugin }
}

export async function setPluginParameters(control, { expectedRevision, nodeId, values, sampleOffset = 0 }) {
  const entries = Object.entries(values ?? {})
  if (!entries.length) throw new PluginControlError('Give at least one parameter to set')
  const { plugin } = await nodeAndPlugin(control, nodeId)
  const set = entries.map(([key, value]) => {
    const target = findControl(plugin, key)
    checkWritable(plugin, target)
    const { value: real, normalized } = toNormalized(target, value)
    return { symbol: target.symbol, paramId: target.paramId, value: real, normalized }
  })
  const applied = await control.setParameters({
    expectedRevision,
    nodeId,
    parameters: set.map(entry => ({ id: entry.paramId, normalizedValue: entry.normalized })),
    sampleOffset
  })
  return { revision: applied.revision, nodeId, plugin: plugin.name, appliedToRuntime: applied.appliedToRuntime, set }
}

/** The project's saved values (or the plugin's defaults where none is saved), in real units. */
export async function getPluginParameters(control, { nodeId, parameters = [], includeOutputs = false }) {
  const { node, plugin, project } = await nodeAndPlugin(control, nodeId)
  const chosen = parameters.length
    ? parameters.map(key => findControl(plugin, key))
    : (plugin.controls ?? []).filter(candidate => includeOutputs || !candidate.readonly)
  const saved = new Map((node.parameters ?? []).map(parameter => [parameter.id, parameter.normalizedValue]))
  return {
    revision: project.revision,
    nodeId,
    plugin: plugin.name,
    parameters: chosen.map(entry => {
      const normalized = saved.get(entry.paramId)
      const reading = normalized === undefined
        ? { value: entry.default, source: 'default' }
        : { ...fromNormalized(entry, normalized), source: 'project' }
      return {
        symbol: entry.symbol,
        name: entry.name,
        ...reading,
        ...(entry.unit ? { unit: entry.unit } : {}),
        ...(entry.setViaState ? { setViaState: true } : {}),
        ...(entry.readonly ? { readonly: true } : {})
      }
    })
  }
}

/**
 * Change state keys in a node's saved component state and reload the node with it.
 * Audio must be stopped, as for any graph change.
 */
export async function setPluginState(control, { expectedRevision, nodeId, values }) {
  if (!Object.keys(values ?? {}).length) throw new PluginControlError('Give at least one state key to set')
  const { node, plugin } = await nodeAndPlugin(control, nodeId)
  const component = setDpfStateKeys(plugin, node.state?.component ?? '', values)
  const applied = await control.applyGraphChanges({
    expectedRevision,
    operations: [{ type: 'updateNode', nodeId, changes: { state: { ...(node.state ?? {}), component } } }]
  })
  return { revision: applied.revision, nodeId, plugin: plugin.name, set: Object.keys(values) }
}

/** The state keys the profile lists, with the node's saved value or else the default. */
export async function getPluginState(control, { nodeId }) {
  const { node, plugin, project } = await nodeAndPlugin(control, nodeId)
  const saved = readDpfState(node.state?.component ?? '').state
  return {
    revision: project.revision,
    nodeId,
    plugin: plugin.name,
    state: (plugin.stateKeys ?? []).map(entry => saved.has(entry.key)
      ? { key: entry.key, value: saved.get(entry.key), source: 'project' }
      : { key: entry.key, value: entry.default, source: 'default' })
  }
}

export const MUSICAL_ASPECTS = ['Density', 'Energy', 'Brightness', 'Complexity', 'Register', 'Space', 'Movement']

/**
 * Move every parameter the profile marks as raising or lowering a musical aspect
 * (trn:raises / trn:lowers) one step towards "more" or "less" of it. A step is `amount`
 * of the parameter's range, taken over the logarithm of a logarithmic one; an integer
 * moves at least one step. Parameters the plugin keeps in its saved state are reported,
 * not changed.
 */
export async function adjustPluginAspect(control, { expectedRevision, nodeId, aspect, direction, amount = 0.15, sampleOffset = 0 }) {
  const wanted = MUSICAL_ASPECTS.find(name => name.toLowerCase() === String(aspect).trim().toLowerCase())
  if (!wanted) throw new PluginControlError(`${JSON.stringify(aspect)} is not one of ${MUSICAL_ASPECTS.join(', ')}`)
  if (direction !== 'more' && direction !== 'less') throw new PluginControlError('direction is "more" or "less"')
  if (!(amount > 0 && amount <= 1)) throw new PluginControlError('amount is a fraction of the range, above 0 and at most 1')
  const { node, plugin, project } = await nodeAndPlugin(control, nodeId)
  const marked = (plugin.controls ?? []).filter(entry =>
    !entry.readonly && (entry.raises?.includes(wanted) || entry.lowers?.includes(wanted)))
  if (!marked.length) {
    const offered = new Set((plugin.controls ?? []).flatMap(entry => [...(entry.raises ?? []), ...(entry.lowers ?? [])]))
    throw new PluginControlError(`${plugin.name} marks no parameter for ${wanted}` +
      (offered.size ? `; it marks ${[...offered].sort().join(', ')}` : '; its profile marks no musical aspects'))
  }
  const saved = new Map((node.parameters ?? []).map(parameter => [parameter.id, parameter.normalizedValue]))
  const changes = []
  const skipped = []
  for (const entry of marked) {
    const from = saved.has(entry.paramId) ? fromNormalized(entry, saved.get(entry.paramId)).value : entry.default
    if (entry.setViaState) {
      skipped.push({ symbol: entry.symbol, reason: 'kept in saved state; set it with plugin_state_set' })
      continue
    }
    if (from === null || entry.minimum === null || entry.maximum === null || !(entry.maximum > entry.minimum)) {
      skipped.push({ symbol: entry.symbol, reason: 'no usable range or value in the profile' })
      continue
    }
    const sign = (entry.raises?.includes(wanted) ? 1 : -1) * (direction === 'more' ? 1 : -1)
    const to = stepValue(entry, from, sign * amount)
    if (to === from) {
      skipped.push({ symbol: entry.symbol, reason: sign > 0 ? 'already at its maximum' : 'already at its minimum' })
      continue
    }
    changes.push({ symbol: entry.symbol, paramId: entry.paramId, from, ...toNormalized(entry, to) })
  }
  if (!changes.length) {
    return { revision: project.revision, nodeId, plugin: plugin.name, aspect: wanted, direction, set: [], skipped }
  }
  const applied = await control.setParameters({
    expectedRevision,
    nodeId,
    parameters: changes.map(entry => ({ id: entry.paramId, normalizedValue: entry.normalized })),
    sampleOffset
  })
  return {
    revision: applied.revision,
    nodeId,
    plugin: plugin.name,
    aspect: wanted,
    direction,
    appliedToRuntime: applied.appliedToRuntime,
    set: changes.map(({ symbol, from, value, normalized }) => ({ symbol, from, value, normalized })),
    skipped
  }
}

function stepValue(entry, from, delta) {
  const { minimum, maximum } = entry
  let to
  if (entry.logarithmic && minimum > 0) {
    const position = Math.log(from / minimum) / Math.log(maximum / minimum)
    to = minimum * Math.pow(maximum / minimum, Math.min(1, Math.max(0, position + delta)))
  } else {
    to = from + delta * (maximum - minimum)
  }
  to = Math.min(maximum, Math.max(minimum, to))
  if (entry.integer || entry.toggle) {
    const rounded = Math.round(to)
    to = rounded !== from ? rounded : Math.min(maximum, Math.max(minimum, from + Math.sign(delta)))
  }
  return to
}
