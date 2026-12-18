import { readFile } from 'node:fs/promises'
import rdf from 'rdf-ext'
import Serializer from '@rdfjs/serializer-turtle'
import { parseTurtle } from './TransmissionRdf.js'
import { vocabulary as ns } from './Vocabulary.js'

const TRN = 'http://purl.org/stuff/transmissions/'
const LV2 = 'http://lv2plug.in/ns/lv2core#'
const PPROPS = 'http://lv2plug.in/ns/ext/port-props#'
const RDF_VALUE = 'http://www.w3.org/1999/02/22-rdf-syntax-ns#value'

const terms = Object.freeze({
  ...ns.trn
})

export async function loadPluginProfileFile(filePath) {
  return parsePluginProfiles(await readFile(filePath, 'utf8'), filePath)
}

export async function parsePluginProfiles(text, source = null) {
  const dataset = await parseTurtle(text)
  const profiles = []
  for (const quad of dataset.match(null, rdf.namedNode(ns.rdf.type), rdf.namedNode(terms.pluginProfile))) {
    profiles.push(profileFromDataset(dataset, quad.subject, source))
  }
  return profiles
}

function profileFromDataset(dataset, subject, source) {
  const profile = {
    id: subject.value,
    name: firstValue(dataset, subject, ns.rdfs.label),
    description: firstValue(dataset, subject, ns.rdfs.comment),
    bundleName: firstValue(dataset, subject, terms.bundleName),
    vstClassId: firstValue(dataset, subject, terms.vstClassId),
    vendor: firstValue(dataset, subject, terms.vendor),
    homepage: firstValue(dataset, subject, terms.homepage),
    roles: values(dataset, subject, terms.role).map(compactTerm),
    produces: values(dataset, subject, terms.produces).map(compactTerm),
    accepts: values(dataset, subject, terms.accepts).map(compactTerm),
    requirements: values(dataset, subject, terms.requires).map(compactTerm),
    recommendedBefore: values(dataset, subject, terms.recommendedBefore).map(term => term.value),
    recommendedAfter: values(dataset, subject, terms.recommendedAfter).map(term => term.value),
    companions: values(dataset, subject, terms.companion).map(term => term.value),
    genres: values(dataset, subject, terms.genre).map(term => term.value),
    fills: values(dataset, subject, terms.fillsPart).map(compactTerm),
    cautions: values(dataset, subject, terms.caution).map(term => term.value),
    controls: controls(dataset, subject),
    stateKeys: stateKeys(dataset, subject),
    profileSource: source
  }
  if (!profile.name) throw new Error(`Plugin profile is missing rdfs:label: ${profile.id}`)
  if (!profile.bundleName && !profile.vstClassId) {
    throw new Error(`Plugin profile requires trn:bundleName or trn:vstClassId: ${profile.id}`)
  }
  return profile
}

// A generated profile (Downspout's catalog) describes every parameter: its symbol, its VST3
// parameter id (trn:paramId) and range. A hand-written profile's parameter notes have no
// trn:paramId and are left out: there is nothing to address them by.
function controls(dataset, subject) {
  const list = []
  for (const node of values(dataset, subject, `${TRN}parameter`)) {
    const paramId = numberValue(dataset, node, `${TRN}paramId`)
    const symbol = firstValue(dataset, node, `${TRN}symbol`)
    if (paramId === null || !symbol) continue
    const properties = new Set(values(dataset, node, `${LV2}portProperty`).map(term => term.value))
    const control = {
      symbol,
      name: firstValue(dataset, node, ns.rdfs.label) || symbol,
      paramId,
      minimum: numberValue(dataset, node, `${LV2}minimum`),
      maximum: numberValue(dataset, node, `${LV2}maximum`),
      default: numberValue(dataset, node, `${TRN}default`),
      unit: firstValue(dataset, node, `${TRN}unit`),
      readonly: booleanValue(dataset, node, `${TRN}readonly`),
      setViaState: booleanValue(dataset, node, `${TRN}setViaState`),
      integer: properties.has(`${LV2}integer`),
      toggle: properties.has(`${LV2}toggled`),
      logarithmic: properties.has(`${PPROPS}logarithmic`),
      values: values(dataset, node, `${LV2}scalePoint`)
        .map(point => ({ value: numberValue(dataset, point, RDF_VALUE), label: firstValue(dataset, point, ns.rdfs.label) }))
        .filter(point => point.value !== null)
        .sort((left, right) => left.value - right.value)
    }
    const note = firstValue(dataset, node, ns.rdfs.comment)
    if (note) control.note = note
    // Musical aspects (trn:Density, trn:Brightness ...) that turning this parameter up raises or lowers.
    for (const key of ['raises', 'lowers']) {
      const aspects = values(dataset, node, `${TRN}${key}`)
        .map(term => term.value.startsWith(TRN) ? term.value.slice(TRN.length) : term.value)
        .sort()
      if (aspects.length) control[key] = aspects
    }
    list.push(control)
  }
  return list.sort((left, right) => left.paramId - right.paramId)
}

function stateKeys(dataset, subject) {
  return values(dataset, subject, `${TRN}state`)
    .map(node => ({
      key: firstValue(dataset, node, `${TRN}stateKey`),
      default: firstValue(dataset, node, `${TRN}default`),
      description: firstValue(dataset, node, ns.rdfs.comment)
    }))
    .filter(entry => entry.key)
    .sort((left, right) => left.key.localeCompare(right.key))
}

function numberValue(dataset, subject, predicate) {
  const value = firstValue(dataset, subject, predicate)
  if (value === '') return null
  const number = Number(value)
  return Number.isFinite(number) ? number : null
}

function booleanValue(dataset, subject, predicate) {
  return firstValue(dataset, subject, predicate) === 'true'
}

export function serializeDiscoveredPlugins(plugins) {
  const dataset = rdf.dataset()
  for (const plugin of plugins) addDiscoveredPlugin(dataset, plugin)
  return new Serializer({
    prefixes: new Map([
      ['trn', rdf.namedNode(TRN)],
      ['rdfs', rdf.namedNode('http://www.w3.org/2000/01/rdf-schema#')],
      ['xsd', rdf.namedNode('http://www.w3.org/2001/XMLSchema#')]
    ])
  }).transform(dataset)
}

function addDiscoveredPlugin(dataset, plugin) {
  const subject = rdf.namedNode(`urn:vst3:${plugin.classId}`)
  addNamed(dataset, subject, ns.rdf.type, terms.discoveredPlugin)
  addLiteral(dataset, subject, ns.rdfs.label, plugin.name)
  addLiteral(dataset, subject, terms.vstClassId, plugin.classId)
  addLiteral(dataset, subject, terms.bundleName, plugin.bundleName)
  addLiteral(dataset, subject, terms.vendor, plugin.vendor)
  addLiteral(dataset, subject, terms.category, plugin.category)
  addLiteral(dataset, subject, terms.modulePath, plugin.modulePath)
  addLiteral(dataset, subject, terms.discoverySource, plugin.discoverySource)
  addNumber(dataset, subject, terms.audioInputs, plugin.audioInputs)
  addNumber(dataset, subject, terms.audioOutputs, plugin.audioOutputs)
  addNumber(dataset, subject, terms.midiInputs, plugin.midiInputs)
  addNumber(dataset, subject, terms.midiOutputs, plugin.midiOutputs)
  for (const role of plugin.roles ?? []) addNamed(dataset, subject, terms.role, semanticTerm(role))
  for (const signal of plugin.produces ?? []) addNamed(dataset, subject, terms.produces, semanticTerm(signal))
  for (const signal of plugin.accepts ?? []) addNamed(dataset, subject, terms.accepts, semanticTerm(signal))
  for (const parameter of plugin.parameters ?? []) {
    const parameterNode = rdf.namedNode(`urn:vst3:${plugin.classId}:parameter:${parameter.id}`)
    addNamed(dataset, subject, terms.parameter, parameterNode.value)
    addNumber(dataset, parameterNode, terms.parameterId, parameter.id)
    addLiteral(dataset, parameterNode, terms.parameterTitle, parameter.title)
    addLiteral(dataset, parameterNode, terms.shortTitle, parameter.shortTitle)
    addLiteral(dataset, parameterNode, terms.units, parameter.units)
    addNumber(dataset, parameterNode, terms.defaultNormalized, parameter.defaultNormalized)
    addNumber(dataset, parameterNode, terms.stepCount, parameter.stepCount)
    addNumber(dataset, parameterNode, terms.parameterFlags, parameter.flags)
  }
}

function addNamed(dataset, subject, predicate, object) {
  if (object) dataset.add(rdf.quad(subject, rdf.namedNode(predicate), rdf.namedNode(object)))
}

function addLiteral(dataset, subject, predicate, value) {
  if (value !== undefined && value !== null && value !== '') {
    dataset.add(rdf.quad(subject, rdf.namedNode(predicate), rdf.literal(String(value))))
  }
}

function addNumber(dataset, subject, predicate, value) {
  if (Number.isFinite(value)) {
    const datatype = Number.isInteger(value)
      ? 'http://www.w3.org/2001/XMLSchema#integer'
      : 'http://www.w3.org/2001/XMLSchema#double'
    dataset.add(rdf.quad(subject, rdf.namedNode(predicate), rdf.literal(String(value), rdf.namedNode(datatype))))
  }
}

function semanticTerm(value) {
  return value.includes(':') ? value : `${TRN}${value}`
}

function values(dataset, subject, predicate) {
  return [...dataset.match(subject, rdf.namedNode(predicate))].map(quad => quad.object)
}

function firstValue(dataset, subject, predicate) {
  return values(dataset, subject, predicate)[0]?.value ?? ''
}

function compactTerm(term) {
  return term.termType === 'NamedNode' && term.value.startsWith(TRN)
    ? term.value.slice(TRN.length)
    : term.value
}
