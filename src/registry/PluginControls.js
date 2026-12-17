// Parameters and saved state of plugins whose profile describes them (Downspout's
// generated catalog), addressed by symbol in the plugin's own units.
//
// A catalog control carries the VST3 parameter id (trn:paramId), its range and value
// names. VST3 normalised values are linear over the range for these plugins (DPF), so
// conversion is (value - minimum) / (maximum - minimum).
//
// DPF plugins save their state as text: NUL-separated keys and values between
// __dpf_state_begin__ and __dpf_state_end__, then the same for parameters, then 0xFE and
// a NUL. A key the text leaves out keeps the plugin's own value when it is restored.

const STATE_BEGIN = '__dpf_state_begin__'
const STATE_END = '__dpf_state_end__'
const PARAMETERS_BEGIN = '__dpf_parameters_begin__'
const PARAMETERS_END = '__dpf_parameters_end__'

export class PluginControlError extends Error {}

/** The plugin entry a graph node hosts, found by its bundle's file name. */
export function bundleNameOfNode(node) {
  const path = node?.settings?.pluginPath
  if (typeof path !== 'string' || !path) throw new PluginControlError(`Node ${node?.id} names no pluginPath`)
  return path.replace(/\/+$/, '').split('/').pop()
}

export function findControl(plugin, key) {
  const wanted = String(key).trim().toLowerCase()
  const control = (plugin.controls ?? []).find(candidate =>
    candidate.symbol.toLowerCase() === wanted || candidate.name.toLowerCase() === wanted)
  if (!control) {
    if (!plugin.controls?.length) throw new PluginControlError(`${plugin.name} has no parameter descriptions in its profile`)
    throw new PluginControlError(`${plugin.name} has no parameter ${JSON.stringify(key)}`)
  }
  return control
}

export function checkWritable(plugin, control) {
  if (control.readonly) throw new PluginControlError(`${plugin.name} ${control.symbol} is a read-only output`)
  if (control.setViaState) {
    throw new PluginControlError(
      `${plugin.name} ${control.symbol} is kept in the plugin's saved state and ignores host writes: set it with plugin_state_set`)
  }
}

/** A value in the control's own units, a value name, or true/false, as a normalised value. */
export function toNormalized(control, value) {
  let real = null
  if (typeof value === 'boolean') real = value ? control.maximum : control.minimum
  else if (typeof value === 'number') real = value
  else if (typeof value === 'string') {
    const text = value.trim()
    const named = control.values.find(point => point.label.toLowerCase() === text.toLowerCase())
    if (named) real = named.value
    else if (/^(true|on)$/i.test(text)) real = control.maximum
    else if (/^(false|off)$/i.test(text)) real = control.minimum
    else if (text !== '' && Number.isFinite(Number(text))) real = Number(text)
  }
  if (real === null || !Number.isFinite(real)) {
    const names = control.values.map(point => point.label)
    throw new PluginControlError(`${control.symbol}: ${JSON.stringify(value)} is not a number` +
      (names.length ? ` or one of ${names.join(', ')}` : ''))
  }
  const { minimum, maximum } = control
  if (minimum === null || maximum === null || !(maximum > minimum)) {
    throw new PluginControlError(`${control.symbol} has no usable range in its profile`)
  }
  if (real < minimum || real > maximum) {
    throw new PluginControlError(`${control.symbol}: ${real} is outside ${minimum} to ${maximum}`)
  }
  if (control.integer || control.toggle) real = Math.round(real)
  return { value: real, normalized: (real - minimum) / (maximum - minimum) }
}

export function fromNormalized(control, normalized) {
  let real = control.minimum + normalized * (control.maximum - control.minimum)
  if (control.integer || control.toggle) real = Math.round(real)
  const named = control.values.find(point => point.value === real)
  return named ? { value: real, label: named.label } : { value: real }
}

/** DPF's saved state, from base64, as its state keys and its parameters, each in order. */
export function readDpfState(base64) {
  const result = { state: new Map(), parameters: new Map() }
  if (!base64) return result
  // 0xFE ends the text; it never occurs in UTF-8, so the text is decoded as UTF-8.
  const bytes = Buffer.from(base64, 'base64')
  const end = bytes.indexOf(0xfe)
  const fields = bytes.subarray(0, end >= 0 ? end : bytes.length).toString('utf8').split('\0')
  let target = null
  for (let i = 0; i < fields.length; i++) {
    const field = fields[i]
    if (field === STATE_BEGIN) target = result.state
    else if (field === PARAMETERS_BEGIN) target = result.parameters
    else if (field === STATE_END || field === PARAMETERS_END) target = null
    else if (target && i + 1 < fields.length) target.set(field, fields[++i])
  }
  return result
}

export function writeDpfState({ state, parameters }) {
  let text = ''
  if (state.size) {
    text += `${STATE_BEGIN}\0`
    for (const [key, value] of state) text += `${key}\0${value}\0`
    text += `${STATE_END}\0`
  }
  if (parameters.size) {
    text += `${PARAMETERS_BEGIN}\0`
    for (const [key, value] of parameters) text += `${key}\0${value}\0`
    text += `${PARAMETERS_END}\0`
  }
  return Buffer.concat([Buffer.from(text, 'utf8'), Buffer.from([0xfe, 0])]).toString('base64')
}

/**
 * A node's saved component state with some state keys changed. Values are text, as the
 * plugin saves them. Keys must be ones the profile lists.
 */
export function setDpfStateKeys(plugin, base64, values) {
  const known = new Set((plugin.stateKeys ?? []).map(entry => entry.key))
  if (!known.size) throw new PluginControlError(`${plugin.name} lists no state keys in its profile`)
  const saved = readDpfState(base64)
  for (const [key, value] of Object.entries(values)) {
    if (!known.has(key)) {
      throw new PluginControlError(`${plugin.name} has no state key ${JSON.stringify(key)}; it has ${[...known].join(', ')}`)
    }
    const text = typeof value === 'string' ? value : JSON.stringify(value)
    if (text.includes('\0')) {
      throw new PluginControlError(`${key}: the value holds a NUL, which the plugin's saved state cannot carry`)
    }
    saved.state.set(key, text)
  }
  // DPF writes state keys in key order; keep that, so a saved project diffs cleanly.
  saved.state = new Map([...saved.state].sort(([left], [right]) => (left < right ? -1 : left > right ? 1 : 0)))
  return writeDpfState(saved)
}
