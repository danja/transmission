#!/usr/bin/env node
// Render a Transmission project offline to a stereo WAV file, whatever its length.
//
// arrangement_render_audio over MCP stops at 256 beats, because the render blocks the
// server's event loop. A command run once has no such concern, so this renders the
// whole length in one call. Used by Valis to render song parts played by a plugin
// (valis-song transmission).
//
// Usage: node scripts/render-project.js <project.ttl|.json> <out.wav>
//          [--beats N] [--sample-rate N] [--block-size N] [--native-addon FILE]
//          [--midi-out FILE --midi-node ID]
//
// --midi-out also writes the MIDI a node plays (a generator's notes) to a Standard MIDI File, from a
// second run of the project: the same notes only if the plugin is deterministic.
import { createRequire } from 'node:module'
import { existsSync } from 'node:fs'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
import { NativeBridge } from '../src/bridge/NativeBridge.js'
import { EngineSession } from '../src/session/EngineSession.js'
import { ProjectSession } from '../src/session/ProjectSession.js'
import { writeSmfFromEvents } from '../src/midi/SmfWriter.js'

const repositoryRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..')

function parse(argv) {
  const options = { positional: [], sampleRate: 48000, blockSize: 1024, beats: null, nativeAddon: null, midiOut: null, midiNode: null }
  for (let i = 0; i < argv.length; i++) {
    const argument = argv[i]
    const value = argv[i + 1]
    if (argument === '--beats') { options.beats = Number(value); i++ }
    else if (argument === '--sample-rate') { options.sampleRate = Number(value); i++ }
    else if (argument === '--block-size') { options.blockSize = Number(value); i++ }
    else if (argument === '--native-addon') { options.nativeAddon = value; i++ }
    else if (argument === '--midi-out') { options.midiOut = value; i++ }
    else if (argument === '--midi-node') { options.midiNode = value; i++ }
    else options.positional.push(argument)
  }
  return options
}

const options = parse(process.argv.slice(2))
const [projectPath, outputPath] = options.positional
if (!projectPath || !outputPath || !outputPath.toLowerCase().endsWith('.wav') || !options.midiOut !== !options.midiNode) {
  process.stderr.write('Usage: node scripts/render-project.js <project.ttl|.json> <out.wav> ' +
    '[--beats N] [--sample-rate N] [--block-size N] [--native-addon FILE] [--midi-out FILE --midi-node ID]\n')
  process.exit(2)
}
const addonPath = options.nativeAddon ?? [
  join(repositoryRoot, 'native/build-napi/transmission_native.node'),
  join(repositoryRoot, 'native/build-napi-jack-vst3/transmission_native.node'),
  join(repositoryRoot, 'bin/transmission_native.node')
].find(candidate => existsSync(candidate))
if (!addonPath || !existsSync(addonPath)) {
  process.stderr.write('No native addon found. Build one that hosts VST3 plugins:\n' +
    '  cmake -S native -B native/build-napi -DCMAKE_BUILD_TYPE=Release -DTRANSMISSION_WITH_NAPI=ON -DTRANSMISSION_WITH_VST3=ON\n' +
    '  cmake --build native/build-napi --target transmission_native\n' +
    'or pass --native-addon FILE\n')
  process.exit(1)
}

const loaded = await ProjectSession.load(resolve(projectPath))
const definition = { ...loaded.graph.toJSON(), transport: loaded.transport.toJSON(), arrangement: loaded.arrangement.toJSON() }
const totalBeats = options.beats ?? definition.arrangement.lengthBeats
if (!Number.isFinite(totalBeats) || totalBeats <= 0) {
  process.stderr.write('The project has no arrangement length: pass --beats N\n')
  process.exit(2)
}
const engine = new EngineSession({
  bridge: new NativeBridge(createRequire(import.meta.url)(resolve(addonPath))),
  engineOptions: { sampleRate: options.sampleRate, blockSize: options.blockSize }
})
try {
  engine.open(definition, resolve(projectPath))
  const result = engine.renderAudio({
    outputPath: resolve(outputPath), totalBeats, sampleRate: options.sampleRate, blockSize: options.blockSize
  })
  let midi = {}
  if (options.midiOut) {
    const events = engine.captureMidi(totalBeats).filter(event => event.nodeId === options.midiNode)
    const written = await writeSmfFromEvents(resolve(options.midiOut), events, {}, definition.transport)
    midi = { midiOut: written.filePath, midiEvents: written.events }
  }
  process.stdout.write(`${JSON.stringify({ outputPath: resolve(outputPath), totalBeats, ...result, ...midi })}\n`)
} finally {
  engine.dispose()
}
