---
layout: default
title: MCP Reference
nav_order: 4
---

# MCP Reference

Transmission exposes its control plane via the [Model Context Protocol](https://modelcontextprotocol.io) and a REST HTTP API. Both share the same underlying state.

**MCP server entry point:** `scripts/transmission-mcp.js`  
**Live server (MCP + HTTP):** `scripts/transmission-live.js`  
**Default HTTP port:** 7878  
**MCP config:** `.mcp.json`

Start the live server:

```sh
node scripts/transmission-live.js
# or
npm run live:start
```

---

## General notes

- Pass the current `revision` to every mutation tool. Get it from `transmission_status` or any project read.
- Use `dryRun: true` on `graph_apply_changes` before committing complex edits.
- Structural changes (adding/removing nodes and connections) require stopped audio.
- Parameter changes apply live when the engine is running.

---

## Resources

Read-only MCP resources accessible via `transmission://` URIs.

| URI | Format | Description |
|-----|--------|-------------|
| `transmission://project` | JSON | Current graph, revision, transport, and status |
| `transmission://project/turtle` | Turtle | Canonical Turtle representation of the project |
| `transmission://diagnostics` | JSON | Engine state, transport, processing metrics |
| `transmission://plugins` | JSON | Discovered VST3 facts merged with curated profiles |
| `transmission://plugins/profiles` | Turtle | Curated behavioural profiles (roles, routing hints) |
| `transmission://plugins/discovered` | Turtle | Raw VST3 discovery evidence |

---

## Tools

### Status and inspection

| Tool | Description |
|------|-------------|
| `transmission_status` | Project revision, dirty state, transport position, engine availability |
| `project_get` | Complete current graph and its revision |
| `transmission_diagnostics` | Engine diagnostics: timing, block counts, underruns, peak levels |
| `peaks_get` | Current left/right output peak levels |
| `node_list` | Compact node inventory: id, type, label, port counts |
| `arrangement_get` | Current arrangement: length, MIDI clips, gain automation lanes |

### Project management

| Tool | Description |
|------|-------------|
| `project_new` | Replace the current project with a validated graph |
| `project_open` | Load a Turtle or JSON project from disk |
| `project_save` | Atomically save the current project |
| `project_capture_midi` | Run the engine, capture MIDI output, write a multi-track SMF (requires native addon) |

### Graph operations

All graph mutations require stopped audio and the current `expectedRevision`.

| Tool | Description |
|------|-------------|
| `graph_apply_changes` | Validate and atomically apply a batch of node and connection operations. Supports `dryRun`. |
| `node_add` | Add a plugin node with optional initial connections |
| `node_remove` | Remove a node and all its connections |
| `connection_add` | Add a single audio or MIDI connection |
| `connection_remove` | Remove a connection |
| `midi_mapping_add` | Route one MIDI CC on a channel to a plugin parameter |
| `midi_mapping_remove` | Remove a MIDI CC to parameter mapping |

### Transport

| Tool | Description |
|------|-------------|
| `transport_configure` | Set tempo, loop range, or position (requires stopped audio) |
| `transport_play` | Start audio processing |
| `transport_stop` | Stop audio processing |

### Parameters and arrangement

| Tool | Description |
|------|-------------|
| `parameter_set` | Set a normalised VST3 parameter value; applies live, with an optional sample offset inside the upcoming block |
| `parameters_set_batch` | Set multiple parameters on one node atomically |
| `arrangement_update` | Replace arrangement length, MIDI clips, and gain lanes |
| `clip_add` | Add a MIDI clip with note events |
| `clip_remove` | Remove a MIDI clip by id |
| `clip_freeze` | Capture a generator to a MIDI clip (needs native engine) |
| `arrangement_render_midi` | Write the current arrangement to a Standard MIDI File |
| `arrangement_render_audio` | Offline-bounce the project to a stereo WAV file (needs native engine) |

### Plugin discovery

| Tool | Description |
|------|-------------|
| `plugins_list` | List installed plugins with optional text filter |
| `plugins_search` | Search by name, role, signal types, vendor, or `parts`, the arrangement parts a plugin fills (`Drum`, `Bass`, `Keys`, `Guitar`, `Stabs`, `Pad`, `Arp`, `Melody`, `Lead`, `Fx`, `Vocal`) |
| `plugin_describe` | Full merged description, CC mappings, recommendations, and cautions for one plugin |
| `plugin_validate_chain` | Check two adjacent plugins for compatible signal flow |
| `plugins_scan` | Rescan VST3 bundles under `~/.vst3` and refresh metadata |

### Plugin parameters and state by name

These use the parameter ids, ranges, value names and state keys in a plugin's profile.
Downspout's generated catalog has them for every Downspout plugin; a plugin whose profile
does not describe its parameters is refused. The node's plugin is found from its
`settings.pluginPath`.

| Tool | Arguments | Description |
|------|-----------|-------------|
| `plugin_parameters_set` | `expectedRevision`, `nodeId`, `values` (symbol or name to value), `sampleOffset` | Set parameters in the plugin's own units: a number, a value name such as `"Transport"`, or `true`/`false`. Refuses outputs and parameters the plugin keeps in its saved state |
| `plugin_parameters_get` | `nodeId`, `parameters` (default all), `includeOutputs` | The project's saved value in real units, or the default where none is saved (`source` says which) |
| `plugin_adjust` | `expectedRevision`, `nodeId`, `aspect` (`Density`, `Energy`, `Brightness`, `Complexity`, `Register`, `Space` or `Movement`), `direction` (`more` or `less`), `amount` (default 0.15), `sampleOffset` | Move every parameter the profile marks as raising or lowering the aspect by `amount` of its range (over the logarithm of a logarithmic one; an integer moves at least one step). Returns each change, and what it skipped (at the end of its range, or kept in saved state) |
| `plugin_state_set` | `expectedRevision`, `nodeId`, `values` (state key to text) | Write state keys, such as SAM's `text`, into the node's saved component state (DPF's text format) and reload the node. Audio must be stopped |
| `plugin_state_get` | `nodeId` | The state keys the profile lists, with the saved value or the default |

```text
plugin_parameters_set(expectedRevision=3, nodeId="sam", values={"mode": "Transport", "speed": 90})
plugin_state_set(expectedRevision=4, nodeId="sam", values={"text": "Ring a ring o roses"})
plugin_adjust(expectedRevision=5, nodeId="melgen", aspect="Density", direction="less")
```

`plugin_adjust(..., aspect="Density", direction="less")` on Melgen turns Density down and Rest up. The aspects
come from `trn:raises` and `trn:lowers` on the profile's parameters (`vocabs/profile.ttl`); Downspout marks them on
its generators and on some instruments and effects (its `docs/catalog.md`).

### JigDAW plugins

| Tool | Description |
|------|-------------|
| `jigdaw_describe` | Dereference a JigDAW plugin IRI and return its profile plus the graph node to add for it |
| `jigdaw_collection` | Open a JigDAW collection URL and list the plugin IRIs it names |

A JigDAW plugin has no catalogue to be listed in, so `jigdaw_describe` is available whether or
not a plugin catalogue is configured, and it is the step to take before wiring a
`JigdawPlugin` node: the port counts it returns are read from the profile, and the host reads
the same profile and overwrites whatever a project declared. `jigdaw_collection` is the
step before that: it opens a collection such as
`https://strandz.it/jigdaw/collections/jigdaw.ttl` and returns the member IRIs to
describe. See [JigDAW plugins](jigdaw).

---

## HTTP API

When `transmission-live.js` is running, the same operations are available over HTTP.

### GET endpoints

| Endpoint | Response |
|----------|----------|
| `GET /status` | Revision, dirty flag, transport, engine state |
| `GET /project` | Complete graph (JSON) |
| `GET /plugins` | All discovered plugins with merged profiles |
| `GET /peaks` | `{ peakL, peakR }` — use for silence detection |
| `GET /diagnostics` | Engine state, timing, underrun count |
| `GET /jack-ports` | Available JACK playback/capture ports via `jack_lsp` |

### POST endpoints

| Endpoint | Body | Description |
|----------|------|-------------|
| `POST /graph/apply` | `{ changes, expectedRevision, dryRun? }` | Atomic graph mutation |
| `POST /transport` | `{ action: "play"\|"stop"\|"configure", ... }` | Transport control |
| `POST /parameters` | `{ nodeId, parameters: [{id, normalizedValue}] }` | Set VST3 parameters |
| `POST /projects/open` | `{ path }` | Load a project file |
| `POST /projects/save` | `{ path? }` | Save the current project |
| `POST /projects/new` | `{ graph }` | Replace project with a new graph |
| `POST /plugins/scan` | — | Rescan `~/.vst3` |

### Example: check output levels

```sh
curl http://127.0.0.1:7878/peaks
# {"peakL": 0.42, "peakR": 0.41}
# Both near zero → silence at output; run "peaks" in the console to diagnose.
```

### Example: atomic graph change

```sh
curl -X POST http://127.0.0.1:7878/graph/apply \
  -H 'Content-Type: application/json' \
  -d '{
    "expectedRevision": 12,
    "changes": [
      { "op": "addNode", "id": "reverb", "pluginPath": "/home/danny/.vst3/lightverb.vst3" },
      { "op": "addConnection", "from": "synth", "to": "reverb", "kind": "audio", "fromPort": 0, "toPort": 0 }
    ]
  }'
```
