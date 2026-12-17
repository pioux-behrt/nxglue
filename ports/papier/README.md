# Paper Trail (papier)

A native PC port of Paper Mario: The Thousand-Year Door 1.0.1 on the nxglue libraries (lineage and credits: THIRD_PARTY.md). You need your own copy of the game. This tree holds only what is unique to the game: runtime/port.c, runtime/papier_warp.c, runtime/hooks.tsv and the profiles; everything else is the libraries.

## Cheats and warps (PORT-BASELINE 18)

- Warps: the dev warp tool checks the module build id (`.builds` on its backend, = `runtime/port.c` port_builds); on
  another main the warps and cheats stay off.
- Own cheats: **N/A for now (12-10 bounded look).** The game main is stripped (the lifted objects and the exefs carry no symbols), so no coin, life or health address can be read from the executable; finding one needs a live save/memory diff on a played game, which an unattended session cannot do. No cheat row is written
  rather than one invented; the core/rt cheats table (`runtime/values.tsv`, `write:module.main+<off>:...` rows keyed by
  build id) takes the first row as soon as an address is found from a play-session memory diff of our own dump.
