// A plug-in's saved state is set before its first activation, as hosts do when
// they open a project. DrumGen reads its controls when it activates and builds
// its pattern from them; when the state came after activation, a seed saved in
// the state never reached the pattern, so every seed played the same beat.
import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { homedir, tmpdir } from 'node:os'
import { join, dirname } from 'node:path'
import { createRequire } from 'node:module'
import { fileURLToPath } from 'node:url'
import { describe, expect, it } from 'vitest'
import { NativeBridge } from '../../src/bridge/NativeBridge.js'
import { EngineSession } from '../../src/session/EngineSession.js'
import { ProjectSession } from '../../src/session/ProjectSession.js'

const require = createRequire(import.meta.url)
const repositoryRoot = join(dirname(fileURLToPath(import.meta.url)), '..', '..')
const addonPath = process.env.TRANSMISSION_NATIVE_ADDON || join(repositoryRoot, 'native/build-napi-vst3/transmission_native.node')
const drumgen = join(homedir(), '.vst3/drumgen.vst3')
const available = existsSync(addonPath) && existsSync(drumgen)

// DPF's saved state with only a parameters section.
function dpfParameters(values) {
  let text = '__dpf_parameters_begin__\0'
  for (const [key, value] of Object.entries(values)) text += `${key}\0${value}\0`
  text += '__dpf_parameters_end__\0'
  return Buffer.concat([Buffer.from(text, 'utf8'), Buffer.from([0xfe, 0])]).toString('base64')
}

async function notesWithSeed(directory, seed) {
  const project = {
    id: `http://purl.org/stuff/transmissions/saved-state-${seed}`,
    nodes: [
      { id: 'beat', type: 'VST3Plugin', ports: { audioInputs: 0, audioOutputs: 2, midiInputs: 1, midiOutputs: 1 },
        settings: { pluginPath: drumgen }, state: { component: dpfParameters({ seed }) } },
      { id: 'output', type: 'AudioOutput', ports: { audioInputs: 2 } }
    ],
    connections: [
      { from: 'beat', to: 'output', kind: 'audio', fromPort: 0, toPort: 0 },
      { from: 'beat', to: 'output', kind: 'audio', fromPort: 1, toPort: 1 }
    ],
    transport: { sampleRate: 48000, tempoMap: [{ beat: 0, bpm: 120 }], positionBeats: 0, loop: null },
    arrangement: { lengthBeats: 16, midiClips: [], gainLanes: [] }
  }
  const path = join(directory, `seed-${seed}.json`)
  writeFileSync(path, JSON.stringify(project))
  const loaded = await ProjectSession.load(path)
  const definition = { ...loaded.graph.toJSON(), transport: loaded.transport.toJSON(), arrangement: loaded.arrangement.toJSON() }
  const engine = new EngineSession({ bridge: new NativeBridge(require(addonPath)), engineOptions: {} })
  try {
    engine.open(definition, path)
    return engine.captureMidi(16)
      .filter(event => event.nodeId === 'beat' && (event.status & 0xf0) === 0x90 && event.data2 > 0)
      .map(event => `${event.beatPosition.toFixed(3)}:${event.data1}`)
  } finally {
    engine.dispose()
  }
}

describe.skipIf(!available)('saved plug-in state through the native addon', () => {
  it('reaches a plug-in that reads its controls when it activates', async () => {
    const directory = mkdtempSync(join(tmpdir(), 'transmission-saved-state-'))
    try {
      const first = await notesWithSeed(directory, 5)
      const again = await notesWithSeed(directory, 5)
      const other = await notesWithSeed(directory, 9)
      expect(first.length).toBeGreaterThan(8)
      expect(again).toEqual(first)
      expect(other).not.toEqual(first)
    } finally {
      rmSync(directory, { recursive: true, force: true })
    }
  }, 120000)
})
