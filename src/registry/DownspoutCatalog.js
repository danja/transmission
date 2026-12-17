import { existsSync } from 'node:fs'
import { homedir } from 'node:os'
import { join } from 'node:path'

/**
 * The file Downspout's plugin profiles are read from.
 *
 * Downspout generates docs/catalog.ttl from its built plugins and their
 * profile.ttl files. A checkout's copy is current, so it is preferred;
 * profiles/downspout.ttl here is a snapshot of it (scripts/sync-downspout-catalog.sh)
 * for machines without a checkout and for the packaged release.
 *
 * DOWNSPOUT_CATALOG is shared with reaper-mcp and Valis, which read the JSON
 * catalog: it may name catalog.json or catalog.ttl, and the .ttl beside it is used.
 */
export function downspoutProfilePath({
  repositoryRoot,
  env = process.env,
  home = homedir(),
  exists = existsSync
}) {
  const candidates = []
  if (env.DOWNSPOUT_CATALOG) candidates.push(env.DOWNSPOUT_CATALOG.replace(/\.json$/, '.ttl'))
  candidates.push(join(home, 'github/downspout/docs/catalog.ttl'))
  for (const candidate of candidates) {
    if (exists(candidate)) return candidate
  }
  return join(repositoryRoot, 'profiles/downspout.ttl')
}
