#!/usr/bin/env bash
# Copy Downspout's generated plugin catalog (docs/catalog.ttl) to profiles/downspout.ttl.
#
# Transmission reads a Downspout checkout's catalog when there is one
# (src/registry/DownspoutCatalog.js); this snapshot is what it reads otherwise,
# and what the packaged release ships. Run it after Downspout regenerates its
# catalog, then commit profiles/downspout.ttl.
#
# Usage: scripts/sync-downspout-catalog.sh [DOWNSPOUT_ROOT]   (default ~/github/downspout)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DOWNSPOUT_ROOT="${1:-$HOME/github/downspout}"
SOURCE="$DOWNSPOUT_ROOT/docs/catalog.ttl"

if [[ ! -f "$SOURCE" ]]; then
  echo "no catalog at $SOURCE (run scripts/generate-catalog.sh in the Downspout repository)" >&2
  exit 1
fi
cp "$SOURCE" "$ROOT_DIR/profiles/downspout.ttl"
count="$(node --input-type=module -e "
import { PluginCatalogue } from '$ROOT_DIR/src/registry/PluginCatalogue.js'
console.log(await new PluginCatalogue().loadProfileFile('$ROOT_DIR/profiles/downspout.ttl'))")"
echo "profiles/downspout.ttl: $count Downspout plugin profiles from $SOURCE"
