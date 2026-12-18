// The arrangement parts a profile says a plugin can fill (trn:fillsPart), and searching by them.
import { fileURLToPath } from 'node:url'
import { beforeAll, describe, expect, it } from 'vitest'
import { PluginCatalogue } from '../../src/registry/PluginCatalogue.js'

const snapshot = fileURLToPath(new URL('../../profiles/downspout.ttl', import.meta.url))

let catalogue
beforeAll(async () => {
  catalogue = new PluginCatalogue()
  await catalogue.loadProfileFile(snapshot)
})

describe('arrangement parts', () => {
  it('reads the parts each plugin fills', () => {
    expect(catalogue.get('drumgen.vst3').fills).toEqual(['DrumPart'])
    expect(catalogue.get('sam.vst3').fills).toEqual(['VocalPart'])
    expect(catalogue.get('guardian.vst3').fills).toEqual([])
  })

  it('finds plugins by part, with or without the Part suffix, together with other filters', () => {
    const names = query => catalogue.search(query).map(plugin => plugin.bundleName).sort()
    const drums = names({ parts: ['Drum'] })
    expect(drums).toContain('drumgen.vst3')
    expect(drums).toContain('drumkit.vst3')
    expect(drums).not.toContain('bassgen.vst3')
    expect(names({ parts: ['drumpart'] })).toEqual(drums)
    // A drum generator, not a drum instrument.
    expect(names({ parts: ['Drum'], roles: ['MidiGenerator'] })).toContain('drumgen.vst3')
    expect(names({ parts: ['Drum'], roles: ['MidiGenerator'] })).not.toContain('drumkit.vst3')
    expect(names({ parts: ['Bass', 'Lead'] })).toEqual(names({ parts: ['Lead', 'Bass'] }))
    expect(names({ parts: ['Bass', 'Lead'] })).toContain('strata.vst3')
  })
})
