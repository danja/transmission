# Mistakes

Kept short: recurring patterns only. One-offs and fixed-and-forgotten entries removed 2026-09-30.

## A plug-in was silently getting no event loop (Linux)

A JUCE VST3 asserted 671 times in 20 s under load. The instinct was a plugin-side
bug, and the first fix was attempted there — it did remove a real use-after-free
and a silent wrong-answer bug, but barely moved the assertion count (671 → 419).

**Rule:** when a framework asserts that something is "never being serviced", find
out who is *supposed* to service it before patching the producer. JUCE on Linux
says so in its own header: the host must supply `Linux::IRunLoop`, and
`juce_audio_plugin_client_VST3.cpp` loads it in `setHostContext`. Transmission was
calling `setPluginContext` (a different, SDK-internal pointer) and never
`setHostContext` at all, so nothing reached the plug-in.

Two lessons: a mitigation that only partly works means the cause is still
unfound; and a partially effective patch is still worth keeping when it fixed real
bugs it happened to uncover — just not reported as the fix.

## NAPI: typeof-check any receiver that can be undefined/null

`loadProject` on a graph without top-level `metadata` threw a bare V8 `TypeError`
instead of loading cleanly: `napi_get_named_property` on an absent property leaves a
pending exception that slips past every `!= napi_ok` status check to the call boundary.
Fixed with a `napi_typeof` + object guard in `native/src/napi_bridge.cpp`.

**Rule:** any NAPI read chain touching a possibly-undefined value (`argv[i]` past
`argc`, optional objects, array elements) typeof-checks before the next property
access. Status checks alone do not catch it.

## Format version bumps are reader + writer + every baked-in binary

Two instances of the same break: the v7→v8 bump changed the interchange writer but not
the reader (a scripted replacement whose pattern never matched — unchecked), and the
v8→v9 bump rebuilt the tests but not the prebuilt `*_probe`/`*_inspect`/UI binaries,
which bake the codec in at build time. Both surfaced as "invalid native UI project
interchange at line 1".

**Rule:** a version bump edits reader and writer in the same change, asserts scripted
patterns matched, rebuilds all native targets linking the codec
(`grep -rl UiProjectCodec native/src/*_main.cpp`), and ends with one end-to-end probe
plus `npx vitest run tests/rdf/NativeUiProject.test.js`.

## A field whose meaning depends on kind/encoding: grep every reader

Two instances: `napi_bridge.cpp` read `settings.pluginPath` by short key while
`TransmissionRdf.js` stores full-URI keys with array values (every VST3 node silently
became a PassThrough), and the double-click handler dispatched a `:JigdawPlugin` node
on `!pluginPath.empty()` and opened the VST3 editor on an IRI.

**Rule:** when a field is reused for a new kind or a new key format lands in the JS
layer, grep every reader (`grep -n "pluginPath" native/src/*.cpp`) and make each one
state which kinds/keys it is for. Check the C++ N-API consumers with every RDF
property change.

## Runtime helper executables need a build dependency

The GTK "Add Plugin…" dialog inspects each VST3 bundle by running
`transmission_vst3_inspect` as a child process, but `build.sh` builds only the
`transmission_graph_ui` target and CMake declared no dependency. On a fresh
`build-ui-jack-vst3` the helper was absent, every inspection failed, and because
the dialog only added rows after a successful inspection the list stayed empty
even though the directory scan had found the `~/.vst3` bundles.

**Rule:** when one target shells out to a sibling executable at runtime, make
that executable a build dependency of the caller (`add_dependencies`), and never
let an enrichment failure hide the primary data — here, files found on disk.

## edit tool: keep line boundaries intact

Repeated fused-line edits from `newString` dropping the source's trailing newline when
`oldString` ended at a line boundary. Harmless when the compiler catches it; twice it
didn't.

**Rule:** no functional purpose, no edit. When `oldString` ends at a line boundary,
`newString` must too — check the last character before calling, re-read the region
after.

## VST3 reference counting and teardown order

`PlugProvider::getController()` adds a reference for its caller; assigning it to an
`IPtr` added a second, so every controller leaked. With JUCE plug-ins that kept a host
run loop registered after it stopped, and unloading hung in `MessageManagerLock`.

**Rule:** an SDK getter that returns a raw interface pointer adds a reference: wrap it
in `Steinberg::owned()`. Stop host threads a plug-in may wait on only after it has
terminated, and before its module unloads. Find hangs with a stack (`gdb --args`, since
`ptrace_scope` blocks attaching), not by reordering on a guess.

## Saved state set after the plug-in was activated

A project's plug-in state was restored after `initialize()` had already called
`setActive(true)`. DPF applies the parameters in the state, but a plug-in that reads its
controls in `activate()` (Downspout's DrumGen, Bassgen, Melgen and Ground build their
pattern there) had already built it from its defaults, so a seed, genre or density in
the saved state changed nothing. State keys (SAM's `text`) still worked, which hid it.

**Rule:** set saved state before the first activation, as hosts do when they open a
project (`Vst3Processor::initialize(..., &state)`). To test a saved setting, compare
renders with two different values, not one render against expectations.
