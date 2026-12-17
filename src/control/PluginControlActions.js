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
