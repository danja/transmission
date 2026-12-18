// src/types/public.d.ts

export interface GraphNode {
  id: string
  type: string
  label?: string
  ports?: {
    audioInputs?: number
    audioOutputs?: number
    midiInputs?: number
    midiOutputs?: number
  }
  settings?: Record<string, unknown>
  parameters?: Array<{ id: number, normalizedValue: number }>
  jigdawAssetOverrides?: Array<{ key: string, path: string }>
  state?: { component?: string, controller?: string }
  metadata?: Record<string, unknown>
}

export interface GraphConnection {
  from: string
  to: string
  kind: 'audio' | 'midi'
  fromPort?: number
  toPort?: number
}

export interface GraphDefinition {
  id: string
  label?: string
  nodes: GraphNode[]
  connections: GraphConnection[]
  metadata?: Record<string, unknown>
}

export interface MidiNote {
  startBeat: number
  durationBeats: number
  pitch: number
  velocity: number
  channel: number
}

export interface MidiClip {
  id: string
  targetNodeId: string
  startBeat: number
  lengthBeats: number
  notes: MidiNote[]
}

export interface GainLane {
  targetNodeId: string
  points: Array<{ beat: number, valueDb: number, shape: 'step' | 'linear' }>
}

export interface ArrangementDefinition {
  lengthBeats: number
  midiClips: MidiClip[]
  gainLanes: GainLane[]
}

export interface CompiledGraph extends GraphDefinition {
  version: 1
  executionOrder: string[]
}

export interface NativeBridgeApi {
  createEngine(options?: Record<string, unknown>): unknown
  scanPlugins(paths: string[]): unknown
  loadProject(graph: CompiledGraph): unknown
  configureTransport(state: Record<string, unknown>): unknown
  startAudio(): unknown
  stopAudio(): unknown
  setParameter(nodeId: string, parameterId: string, value: number, sampleOffset?: number): unknown
  sendMidi(nodeId: string, event: Record<string, unknown>): unknown
  getDiagnostics(): unknown
  captureMidi(graph: CompiledGraph, options?: Record<string, unknown>): unknown
  renderAudio(graph: CompiledGraph, options?: Record<string, unknown>): unknown
  dispose(): void
}

export type EngineSessionState = 'idle' | 'loaded' | 'running' | 'disposed'

export interface EngineSessionOptions {
  device?: 'jack'
  channels?: number
  blockSize?: number
  sampleRate?: number
  autoConnect?: boolean
}

export interface MidiMapping {
  targetNodeId: string
  parameterId: number
  /** MIDI channel, -1 for any channel, otherwise 0–15 */
  channel: number
  /** MIDI CC number, 0–127 */
  controller: number
  consume: boolean
}

export type GraphOperation =
  | { type: 'addNode', node: GraphNode }
  | { type: 'updateNode', nodeId: string, changes: Partial<Omit<GraphNode, 'id'>> }
  | { type: 'removeNode', nodeId: string }
  | { type: 'addConnection', connection: GraphConnection }
  | { type: 'removeConnection', connection: GraphConnection }
  | { type: 'setProjectMetadata', metadata: Record<string, unknown> }
  | { type: 'addMidiMapping', mapping: MidiMapping }
  | { type: 'removeMidiMapping', mapping: MidiMapping }

export interface TransmissionStatus {
  projectOpen: boolean
  projectId: string | null
  filePath: string | null
  revision: number
  dirty: boolean
  engineAvailable: boolean
  engineState: EngineSessionState | 'unavailable'
  transport: Record<string, unknown>
}

export interface TransmissionControlApi {
  status(): TransmissionStatus
  describeProject(): TransmissionStatus & { graph: GraphDefinition, arrangement: ArrangementDefinition, executionOrder: string[] }
  projectTurtle(): string
  newProject(definition: GraphDefinition & { arrangement?: ArrangementDefinition }): unknown
  openProject(filePath: string): Promise<unknown>
  saveProject(filePath?: string | null): Promise<unknown>
  applyGraphChanges(input: { expectedRevision: number, operations: GraphOperation[], dryRun?: boolean }): unknown
  configureTransport(input: Record<string, unknown> & { expectedRevision: number }): unknown
  startTransport(): TransmissionStatus
  stopTransport(): TransmissionStatus
  setParameter(input: { expectedRevision: number, nodeId: string, parameterId: number, value: number, sampleOffset?: number }): unknown
  setParameters(input: { expectedRevision: number, nodeId: string, parameters: Array<{ id: number, normalizedValue: number }>, sampleOffset?: number }): unknown
  describeJigdawPlugin(iri: string, options?: { id?: string }): Promise<unknown>
  listJigdawCollection(url: string): Promise<JigdawCollection>
  captureProjectMidi(input: { filePath: string, durationBeats?: number }): Promise<unknown>
  renderMidi(filePath: string): Promise<unknown>
  renderAudio(input: { filePath: string, totalBeats?: number, tempo?: number, sampleRate?: number, blockSize?: number }): Promise<unknown>
  getArrangement(): { revision: number, arrangement: ArrangementDefinition }
  updateArrangement(input: { expectedRevision: number, lengthBeats?: number, midiClips?: MidiClip[], gainLanes?: GainLane[] }): unknown
  addArrangementClip(input: { expectedRevision: number, clip: MidiClip }): unknown
  removeArrangementClip(input: { expectedRevision: number, clipId: string }): unknown
  freezeGenerator(input: { expectedRevision: number, sourceNodeId: string, targetNodeId: string, clipId?: string, startBeat?: number, lengthBeats?: number, durationBeats?: number }): unknown
  peaks(): { peakL: number, peakR: number }
  diagnostics(): unknown
  plugins(options?: { installedOnly?: boolean }): unknown
  searchPlugins(query?: Record<string, unknown>): unknown
  describePlugin(identifier: string): unknown
  validatePluginChain(identifiers: string[]): unknown
  scanPlugins(): Promise<unknown>
  pluginProfilesTurtle(): string
  discoveredPluginsTurtle(): string
  dispose(): void
}

export interface PluginParameterDescriptor {
  id: number
  title: string
  shortTitle?: string
  units?: string
  defaultNormalized: number
  stepCount: number
  flags: number
}

export interface PluginCatalogueEntry {
  id: string
  profileId: string | null
  classId: string
  name: string
  vendor: string
  bundleName: string
  modulePath: string | null
  installed: boolean
  audioInputs: number | null
  audioOutputs: number | null
  midiInputs: number | null
  midiOutputs: number | null
  roles: string[]
  produces: string[]
  accepts: string[]
  requirements: string[]
  genres: string[]
  cautions: string[]
  parameters?: PluginParameterDescriptor[]
  /** Parameters a generated profile (Downspout's catalog) describes; empty for a hand-written one. */
  controls?: PluginControl[]
  stateKeys?: PluginStateKey[]
}

export interface PluginControl {
  symbol: string
  name: string
  /** The VST3 parameter id. */
  paramId: number
  minimum: number | null
  maximum: number | null
  default: number | null
  unit: string
  readonly: boolean
  /** Shown to the host but kept in the plugin's saved state; host writes are ignored. */
  setViaState: boolean
  integer: boolean
  toggle: boolean
  logarithmic: boolean
  values: { value: number, label: string }[]
  note?: string
  /** Musical aspects that turning the parameter up raises or lowers (trn:raises, trn:lowers). */
  raises?: MusicalAspect[]
  lowers?: MusicalAspect[]
}

export type MusicalAspect = 'Density' | 'Energy' | 'Brightness' | 'Complexity' | 'Register' | 'Space' | 'Movement'

export declare const MUSICAL_ASPECTS: MusicalAspect[]

/**
 * Move every parameter marked with the aspect one step (amount of its range, over the
 * logarithm of a logarithmic one) towards more or less of it.
 */
export declare function adjustPluginAspect(control: unknown, input: {
  expectedRevision: number
  nodeId: string
  aspect: MusicalAspect
  direction: 'more' | 'less'
  amount?: number
  sampleOffset?: number
}): Promise<{ revision: number, nodeId: string, plugin: string, aspect: MusicalAspect, direction: 'more' | 'less',
  appliedToRuntime?: boolean, set: { symbol: string, from: number, value: number, normalized: number }[],
  skipped: { symbol: string, reason: string }[] }>

export interface PluginStateKey {
  key: string
  default: string
  description: string
}

export declare function setPluginParameters(control: unknown, input: {
  expectedRevision: number
  nodeId: string
  values: Record<string, number | boolean | string>
  sampleOffset?: number
}): Promise<{ revision: number, nodeId: string, plugin: string, appliedToRuntime: boolean,
  set: { symbol: string, paramId: number, value: number, normalized: number }[] }>

export declare function getPluginParameters(control: unknown, input: {
  nodeId: string
  parameters?: string[]
  includeOutputs?: boolean
}): Promise<{ revision: number, nodeId: string, plugin: string,
  parameters: { symbol: string, name: string, value: number | null, label?: string, source: 'project' | 'default' }[] }>

export declare function setPluginState(control: unknown, input: {
  expectedRevision: number
  nodeId: string
  values: Record<string, string | number | boolean>
}): Promise<{ revision: number, nodeId: string, plugin: string, set: string[] }>

export declare function getPluginState(control: unknown, input: { nodeId: string }): Promise<{
  revision: number, nodeId: string, plugin: string,
  state: { key: string, value: string, source: 'project' | 'default' }[] }>

/**
 * Where Downspout's plugin profiles are read from: $DOWNSPOUT_CATALOG (catalog.json
 * or catalog.ttl; the .ttl is used), else ~/github/downspout/docs/catalog.ttl, else
 * the snapshot in profiles/downspout.ttl.
 */
export declare function downspoutProfilePath(options: {
  repositoryRoot: string
  env?: Record<string, string | undefined>
  home?: string
  exists?: (path: string) => boolean
}): string

export interface JigdawScalePoint {
  label: string
  value: number
}

/** One declared JigDAW parameter. `id` is its jig:paramIndex. */
export interface JigdawParameterDescriptor {
  id: number
  symbol: string
  name: string
  unit: string
  minimum: number
  maximum: number
  defaultValue: number
  toggled: boolean
  enumeration: boolean
  scalePoints: JigdawScalePoint[]
}

export interface JigdawModuleResource {
  location: string
  integrity: string
  mediaType: string
}

export interface JigdawProfile {
  /** The plugin's own IRI, which is also where its profile was published. */
  iri: string
  /** Where this copy was actually read from, which may be a mirror or a file. */
  retrievedFrom: string
  label: string
  comment: string
  vendor: string
  /** jig:Abi1 or jig:Abi2; anything else is refused. */
  abi: string
  roles: string[]
  accepts: string[]
  produces: string[]
  requires: string[]
  /** Channel counts, which is what a transmission graph routes. */
  ports: {
    audioInputs: number
    audioOutputs: number
    midiInputs: number
    midiOutputs: number
  }
  requiresTransport: boolean
  module: JigdawModuleResource | null
  parameters: JigdawParameterDescriptor[]
}

export declare class JigdawProfileError extends Error {
  readonly iri: string
}

/** One member of a JigDAW plugin collection: an IRI plus the collection's copy of its name. */
export interface JigdawCollectionMember {
  iri: string
  label: string
}

/** A jig:PluginCollection document, opened in full or not at all. */
export interface JigdawCollection {
  /** The collection's own IRI, resolved against the URL it was fetched from. */
  iri: string
  /** Where this copy was actually read from, after redirects. */
  retrievedFrom: string
  label: string
  comment: string
  /** Members sorted by label, the profile at each IRI being authoritative. */
  members: JigdawCollectionMember[]
}

export declare class JigdawCollectionError extends Error {
  readonly iri: string
}

export declare function readJigdawCollection(
  url: string,
  options?: { fetch?: (url: string) => Promise<{ text: string; base: string }> }
): Promise<JigdawCollection>

export declare function readJigdawProfile(
  iri: string,
  options?: { fetch?: (iri: string) => Promise<{ text: string; base: string }> }
): Promise<JigdawProfile>

export declare function jigdawGraphNode(
  profile: JigdawProfile,
  options: { id: string; label?: string; x?: number; y?: number }
): GraphNode

export declare function normalizeParameter(
  parameter: JigdawParameterDescriptor, value: number): number
export declare function denormalizeParameter(
  parameter: JigdawParameterDescriptor, normalized: number): number
