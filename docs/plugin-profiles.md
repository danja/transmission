---
layout: default
title: Plugin System
nav_order: 6
---

# RDF plugin catalogue

Transmission keeps two complementary kinds of plugin knowledge:

- discovered VST3 evidence: class identity, bundle path, vendor/category, audio
  and MIDI topology, and parameter metadata;
- curated profiles: musical roles, meaningful signal types, requirements,
  pairings, genres, descriptions, and cautions.

Both are available as RDF Turtle. Discovery remains authoritative for technical
facts. Curated profiles remain authoritative for behavioural signal semantics.
This distinction matters for plugins such as DrumGen, whose two audio output
channels are intentionally silent compatibility outputs while its meaningful
output is MIDI.

Downspout's profiles come from the catalog Downspout generates from its built
plugins and their `profile.ttl` files (`docs/catalog.ttl` there, described in
its `docs/catalog.md`). Transmission reads, in order of preference:

1. `$DOWNSPOUT_CATALOG`, the variable reaper-mcp and Valis also read. It may name
   `catalog.json` or `catalog.ttl`; the `.ttl` beside it is used.
2. `~/github/downspout/docs/catalog.ttl`, a Downspout checkout.
3. [`profiles/downspout.ttl`](../profiles/downspout.ttl), a snapshot of that
   file for machines without a checkout and for the packaged release. Refresh
   it with `scripts/sync-downspout-catalog.sh` after Downspout regenerates its
   catalog. Do not edit it by hand: change the plugin's profile in Downspout.

`--plugin-profile FILE` (repeatable) replaces this choice. Besides the curated
terms below, the catalog gives each plugin its class ID, port counts and every
parameter (`trn:paramId` is the VST3 parameter id, with `lv2:minimum`,
`lv2:maximum`, `trn:default`, value names as `lv2:scalePoint`, and
`trn:setViaState` for parameters the plugin keeps in its saved state).
Transmission's own scan stays authoritative for what it reads from the
installed bundle.

## Profile shape

Profiles use the existing `http://purl.org/stuff/transmissions/` vocabulary:

```turtle
@prefix trn: <http://purl.org/stuff/transmissions/> .
@prefix dsp: <http://purl.org/stuff/transmissions/plugins/downspout/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .

dsp:drumgen a trn:PluginProfile ;
    rdfs:label "DrumGen" ;
    rdfs:comment "Transport- and meter-aware drum generator." ;
    trn:bundleName "drumgen.vst3" ;
    trn:vendor "danja" ;
    trn:role trn:MidiGenerator ;
    trn:produces trn:Midi, trn:DrumMidi ;
    trn:requires trn:HostTransport ;
    trn:recommendedBefore dsp:drumkit ;
    trn:caution "Its audio output is intentionally silent." .
```

Every profile needs an `rdfs:label` plus either `trn:bundleName` or
`trn:vstClassId`. Class ID is the strongest identity; the Downspout catalog
gives one for every plugin, in the form the VST3 SDK prints on Linux. Bundle name permits
source-controlled profiles to match builds before their platform-specific
class ID has been scanned.

Supported curated properties are:

| Property | Meaning |
| --- | --- |
| `trn:role` | Musical or processing role such as `trn:Instrument` |
| `trn:produces` | Meaningful output such as `trn:Audio` or `trn:DrumMidi` |
| `trn:accepts` | Meaningful input accepted by the plugin |
| `trn:requires` | Host or hardware requirement |
| `trn:recommendedBefore` | Recommended downstream plugin profile |
| `trn:recommendedAfter` | Recommended upstream plugin profile |
| `trn:companion` | Related plugin without imposing ordering |
| `trn:genre` | Supported or characteristic musical vocabulary |
| `trn:caution` | Operational or musical warning |
| `trn:homepage` | Human-facing documentation |

Semantic role and signal objects may use project-specific IRIs. Transmission
compacts objects in its own namespace to readable values in MCP responses.

## Discovery

The MCP server searches `~/.vst3` by default. Each bundle is inspected in a
separate bounded subprocess so a failed plugin does not take down the MCP
server. Worker count follows the machine's available parallelism and is capped
at eight.

The inspector records:

- processor class ID, name, vendor, category, bundle, and module path;
- audio channel and MIDI/event bus counts;
- inferred technical roles and signal types;
- parameter ID, title, short title, units, normalized default, step count, and
  VST3 parameter flags.

Use `--plugin-root DIR` to replace the default search root,
`--vst3-inspector FILE` to select an inspector build, or `--no-plugin-scan` to
start from curated profiles only.

## MCP access

Resources:

- `transmission://plugins` — merged JSON catalogue;
- `transmission://plugins/profiles` — curated RDF Turtle;
- `transmission://plugins/discovered` — discovered RDF Turtle evidence.

Tools:

- `plugins_list`
- `plugins_search` (by text, roles, signals, vendor, and `parts`: the arrangement parts a
  profile says the plugin fills with `trn:fillsPart`)
- `plugin_describe`
- `plugin_validate_chain`
- `plugin_parameters_set`, `plugin_parameters_get`: parameters by symbol in real units,
  from a generated profile's parameter descriptions
- `plugin_state_set`, `plugin_state_get`: a DPF plugin's saved state keys
- `plugin_adjust`: more or less of a musical aspect (Density, Energy, Brightness,
  Complexity, Register, Space, Movement), through the parameters a profile marks
  with `trn:raises` or `trn:lowers`
- `plugins_scan`

Search is deliberately demand-driven. The model can find candidates using
roles and signal semantics, then request a full description only for relevant
plugins. Chain validation checks adjacent meaningful signal types and reports
curated pairings and cautions.

