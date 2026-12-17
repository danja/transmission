import { describe, expect, it } from 'vitest'
import { downspoutProfilePath } from '../../src/registry/DownspoutCatalog.js'

const repositoryRoot = '/opt/transmission'
const home = '/home/someone'
const checkout = '/home/someone/github/downspout/docs/catalog.ttl'
const snapshot = '/opt/transmission/profiles/downspout.ttl'
const existing = paths => path => paths.includes(path)

describe('downspoutProfilePath', () => {
  it('prefers a Downspout checkout over the snapshot', () => {
    expect(downspoutProfilePath({ repositoryRoot, home, env: {}, exists: existing([checkout]) })).toBe(checkout)
  })

  it('falls back to the snapshot when there is no checkout', () => {
    expect(downspoutProfilePath({ repositoryRoot, home, env: {}, exists: existing([]) })).toBe(snapshot)
  })

  it('takes DOWNSPOUT_CATALOG first, using the .ttl beside a .json', () => {
    const env = { DOWNSPOUT_CATALOG: '/data/downspout/catalog.json' }
    expect(downspoutProfilePath({ repositoryRoot, home, env, exists: existing(['/data/downspout/catalog.ttl', checkout]) }))
      .toBe('/data/downspout/catalog.ttl')
  })

  it('passes over a DOWNSPOUT_CATALOG that is not there', () => {
    const env = { DOWNSPOUT_CATALOG: '/missing/catalog.ttl' }
    expect(downspoutProfilePath({ repositoryRoot, home, env, exists: existing([checkout]) })).toBe(checkout)
  })
})
