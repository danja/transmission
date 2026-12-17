# Plugin profiles

`downspout.ttl` is a snapshot of Downspout's generated plugin catalog
(`docs/catalog.ttl` in the Downspout repository), copied by
`scripts/sync-downspout-catalog.sh`. Do not edit it here: change the plugin's
`profile.ttl` in Downspout, regenerate its catalog, then run the script.

Transmission reads a Downspout checkout's catalog in preference to this copy
when it can find one; see `docs/plugin-profiles.md`.
