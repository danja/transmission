import { fileURLToPath } from 'node:url'
import { beforeAll, describe, expect, it } from 'vitest'
import { TransmissionControlService } from '../../src/control/TransmissionControlService.js'
import {
  getPluginParameters,
  getPluginState,
  setPluginParameters,
  setPluginState
} from '../../src/control/PluginControlActions.js'
import { PluginCatalogue } from '../../src/registry/PluginCatalogue.js'
import { readDpfState, toNormalized, findControl } from '../../src/registry/PluginControls.js'

const snapshot = fileURLToPath(new URL('../../profiles/downspout.ttl', import.meta.url))

const graph = {
  id: 'http://purl.org/stuff/transmissions/plugin-controls-test',
  nodes: [
    { id: 'sam', type: 'VST3Plugin', ports: { audioOutputs: 2, midiInputs: 1 }, settings: { pluginPath: '/home/x/.vst3/sam.vst3' } },
    { id: 'skream', type: 'VST3Plugin', ports: { audioInputs: 2, audioOutputs: 2, midiInputs: 1 },
      settings: { pluginPath: '/home/x/.vst3/skream.vst3/' } },
    { id: 'output', type: 'Output', ports: { audioInputs: 2 } }
  ],
  connections: [
    { from: 'sam', to: 'skream', kind: 'audio', fromPort: 0, toPort: 0 },
    { from: 'skream', to: 'output', kind: 'audio', fromPort: 0, toPort: 0 }
  ]
}

let catalogue
beforeAll(async () => {
  catalogue = new PluginCatalogue()
  await catalogue.loadProfileFile(snapshot)
})

function service() {
  const control = new TransmissionControlService({ pluginCatalogue: catalogue })
  control.newProject(graph)
  return control
}

describe('plugin controls by name', () => {
  it('sets parameters in their own units and saves the VST3 id and normalised value', async () => {
    const control = service()
    const done = await setPluginParameters(control, {
      expectedRevision: 0, nodeId: 'sam', values: { mode: 'Transport', speed: 90, step: '1/4' }
    })
    expect(done.set.map(entry => [entry.symbol, entry.value])).toEqual([['mode', 1], ['speed', 90], ['step', 2]])
    const saved = control.describeProject().graph.nodes.find(node => node.id === 'sam').parameters
    const sam = catalogue.get('sam.vst3')
    const speed = findControl(sam, 'speed')
    expect(saved).toContainEqual({ id: findControl(sam, 'mode').paramId, normalizedValue: 1 })
    expect(saved).toContainEqual({ id: speed.paramId, normalizedValue: (90 - speed.minimum) / (speed.maximum - speed.minimum) })

    const read = await getPluginParameters(control, { nodeId: 'sam', parameters: ['mode', 'speed', 'pitch'] })
    expect(read.parameters.map(entry => [entry.symbol, entry.value, entry.source])).toEqual([
      ['mode', 1, 'project'], ['speed', 90, 'project'], ['pitch', findControl(sam, 'pitch').default, 'default']
    ])
    expect(read.parameters[0].label).toBe('Transport')
  })

  it('refuses what a host cannot set, and changes nothing', async () => {
    const control = service()
    await expect(setPluginParameters(control, { expectedRevision: 0, nodeId: 'skream', values: { growl: 80 } }))
      .rejects.toThrow('plugin_state_set')
    await expect(setPluginParameters(control, { expectedRevision: 0, nodeId: 'sam', values: { speed: 900 } }))
      .rejects.toThrow('outside')
    await expect(setPluginParameters(control, { expectedRevision: 0, nodeId: 'sam', values: { mode: 'Loud' } }))
      .rejects.toThrow('Keys, Transport')
    await expect(setPluginParameters(control, { expectedRevision: 0, nodeId: 'sam', values: { nonsense: 1 } }))
      .rejects.toThrow('no parameter')
    await expect(setPluginParameters(control, { expectedRevision: 0, nodeId: 'output', values: { x: 1 } }))
      .rejects.toThrow('pluginPath')
    expect(control.status().revision).toBe(0)
  })

  it('treats a switch value of true or false as its maximum or minimum', () => {
    const control = { symbol: 's', minimum: 0, maximum: 1, toggle: true, integer: false, values: [] }
    expect(toNormalized(control, true)).toEqual({ value: 1, normalized: 1 })
    expect(toNormalized(control, 'off')).toEqual({ value: 0, normalized: 0 })
  })

  it('writes state keys into the saved component state as DPF text', async () => {
    const control = service()
    const before = await getPluginState(control, { nodeId: 'sam' })
    expect(before.state).toEqual([{ key: 'text', value: expect.any(String), source: 'default' }])

    await setPluginState(control, { expectedRevision: 0, nodeId: 'sam', values: { text: 'Ring a ring o roses' } })
    const node = control.describeProject().graph.nodes.find(candidate => candidate.id === 'sam')
    const bytes = Buffer.from(node.state.component, 'base64')
    expect(bytes.toString('latin1')).toBe('__dpf_state_begin__\0text\0Ring a ring o roses\0__dpf_state_end__\0\xfe\0')
    expect((await getPluginState(control, { nodeId: 'sam' })).state[0]).toMatchObject({ value: 'Ring a ring o roses', source: 'project' })

    // A later change keeps what the saved state already held, parameters included.
    await setPluginState(control, { expectedRevision: 1, nodeId: 'skream', values: { growl: 80 } })
    const skream = control.describeProject().graph.nodes.find(candidate => candidate.id === 'skream')
    expect(readDpfState(skream.state.component).state.get('growl')).toBe('80')
    await expect(setPluginState(control, { expectedRevision: 2, nodeId: 'sam', values: { words: 'x' } }))
      .rejects.toThrow('no state key "words"')
  })

  it('keeps the other keys and the parameter block of a state the plugin saved', async () => {
    const control = service()
    const saved = Buffer.from('__dpf_state_begin__\0b\0two\0text\0old\0__dpf_state_end__\0' +
      '__dpf_parameters_begin__\0mode\x001\0__dpf_parameters_end__\0\xfe\0', 'latin1').toString('base64')
    control.applyGraphChanges({ expectedRevision: 0, operations: [{ type: 'updateNode', nodeId: 'sam', changes: { state: { component: saved } } }] })
    await setPluginState(control, { expectedRevision: 1, nodeId: 'sam', values: { text: 'new' } })
    const node = control.describeProject().graph.nodes.find(candidate => candidate.id === 'sam')
    const state = readDpfState(node.state.component)
    expect([...state.state]).toEqual([['b', 'two'], ['text', 'new']])
    expect([...state.parameters]).toEqual([['mode', '1']])
  })
})
