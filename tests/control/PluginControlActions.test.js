import { fileURLToPath } from 'node:url'
import { beforeAll, describe, expect, it } from 'vitest'
import { TransmissionControlService } from '../../src/control/TransmissionControlService.js'
import {
  adjustPluginAspect,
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

describe('musical aspects', () => {
  const aspectGraph = {
    id: 'http://purl.org/stuff/transmissions/plugin-aspects-test',
    nodes: [
      { id: 'melgen', type: 'VST3Plugin', ports: { audioOutputs: 2, midiInputs: 1, midiOutputs: 1 },
        settings: { pluginPath: '/home/x/.vst3/melgen.vst3' } },
      { id: 'ladder', type: 'VST3Plugin', ports: { audioInputs: 2, audioOutputs: 2 },
        settings: { pluginPath: '/home/x/.vst3/ladder.vst3' } },
      { id: 'sam', type: 'VST3Plugin', ports: { audioOutputs: 2, midiInputs: 1 }, settings: { pluginPath: '/home/x/.vst3/sam.vst3' } }
    ],
    connections: []
  }

  function aspectService() {
    const control = new TransmissionControlService({ pluginCatalogue: catalogue })
    control.newProject(aspectGraph)
    return control
  }

  it('reads the aspects a profile marks on each parameter', () => {
    const melgen = catalogue.get('melgen.vst3')
    expect(findControl(melgen, 'density').raises).toEqual(['Density'])
    expect(findControl(melgen, 'rest').lowers).toEqual(['Density'])
    expect(findControl(melgen, 'seed').raises).toBeUndefined()
  })

  it('moves every parameter of an aspect the way that gives less of it', async () => {
    const control = aspectService()
    const melgen = catalogue.get('melgen.vst3')
    const density = findControl(melgen, 'density')
    const rest = findControl(melgen, 'rest')
    const done = await adjustPluginAspect(control, { expectedRevision: 0, nodeId: 'melgen', aspect: 'density', direction: 'less' })
    expect(done.aspect).toBe('Density')
    const bySymbol = Object.fromEntries(done.set.map(entry => [entry.symbol, entry]))
    expect(Object.keys(bySymbol).sort()).toEqual(['density', 'rest'])
    expect(bySymbol.density.value).toBeCloseTo(density.default - 0.15, 9)
    expect(bySymbol.rest.value).toBeCloseTo(rest.default + 0.15, 9)

    // A second step starts from the values the first one saved.
    const again = await adjustPluginAspect(control, { expectedRevision: done.revision, nodeId: 'melgen', aspect: 'Density', direction: 'less' })
    const density2 = again.set.find(entry => entry.symbol === 'density')
    expect(density2.from).toBeCloseTo(density.default - 0.15, 9)
    expect(density2.value).toBeCloseTo(density.default - 0.3, 9)
    const read = await getPluginParameters(control, { nodeId: 'melgen', parameters: ['density'] })
    expect(read.parameters[0].value).toBeCloseTo(density.default - 0.3, 9)
  })

  it('moves an integer at least one step and stops at the end of the range', async () => {
    const control = aspectService()
    const register = findControl(catalogue.get('melgen.vst3'), 'register')
    let revision = 0
    let value = register.default
    for (let step = 0; value < register.maximum; step++) {
      const done = await adjustPluginAspect(control, { expectedRevision: revision, nodeId: 'melgen', aspect: 'Register', direction: 'more', amount: 0.05 })
      expect(done.set[0].value).toBe(value + 1)
      value = done.set[0].value
      revision = done.revision
      expect(step).toBeLessThan(10)
    }
    const top = await adjustPluginAspect(control, { expectedRevision: revision, nodeId: 'melgen', aspect: 'Register', direction: 'more' })
    expect(top.set).toEqual([])
    expect(top.skipped).toEqual([{ symbol: 'register', reason: 'already at its maximum' }])
    expect(top.revision).toBe(revision)
  })

  it('steps a logarithmic parameter over its logarithm', async () => {
    const control = aspectService()
    const cutoff = findControl(catalogue.get('ladder.vst3'), 'cutoff')
    expect(cutoff.logarithmic).toBe(true)
    const done = await adjustPluginAspect(control, { expectedRevision: 0, nodeId: 'ladder', aspect: 'Brightness', direction: 'less', amount: 0.1 })
    const entry = done.set.find(change => change.symbol === 'cutoff')
    expect(entry.value / cutoff.default).toBeCloseTo(Math.pow(cutoff.maximum / cutoff.minimum, -0.1), 9)
  })

  it('says which aspects a plugin marks when it marks none for the one asked', async () => {
    const control = aspectService()
    await expect(adjustPluginAspect(control, { expectedRevision: 0, nodeId: 'sam', aspect: 'Density', direction: 'less' }))
      .rejects.toThrow('marks no parameter for Density; it marks Register')
    await expect(adjustPluginAspect(control, { expectedRevision: 0, nodeId: 'sam', aspect: 'Loudness', direction: 'less' }))
      .rejects.toThrow('not one of')
    // SAM's pitch byte lowers the register as it goes up.
    const higher = await adjustPluginAspect(control, { expectedRevision: 0, nodeId: 'sam', aspect: 'Register', direction: 'more' })
    expect(higher.set[0].symbol).toBe('pitch')
    expect(higher.set[0].value).toBeLessThan(higher.set[0].from)
  })
})
