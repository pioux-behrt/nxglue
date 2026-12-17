# revenir (Donkey Kong Country Returns HD port, Comeback)

A port in the library monorepo (`ports/revenir/`, owner 12-08) on the nxglue port skeleton. Env prefix `REVENIR`,
title id `0x01009D901BC56000`, target version 1.0.0 (v0, main build `8ac516e8a5d2564b`, SDK 18.3, AArch64, Unity 6
IL2CPP). You need your own dump (the base game); nothing from the game is in this repository.
Build: `make app PORTS=revenir` from the monorepo root (a port builds only against the SDK bundle of its own tree);
`make -C ports/revenir gen` runs glgen over `guestlifter.profile` (your own exefs under extracted/exefs); `make ports-check`
runs the port rules.

## What a port may contain

Game-unique code only: values, hooks into lifted code, the game's own tables. Anything generic is a library proposal: a
change goes on `prop/<lib>/<topic>` (or `prop/port-revenir/<topic>` for port-only work) off monorepo main, plus a queue
note in `proposals/<lib>/`. A port holds `runtime/port.c` (the port's VALUES as an `NxgluePort`), `guestlifter.profile`,
`nxglue.profile`, `tools/game_patches.tsv`, the game's own tables and docs. Nothing from the game is ever committed.

## Status (M0 import, 2026-12-15): held

- `ports/ship.tsv` row `held`: M0 import, not gated for ship.
- Guest layout: as rpg (the other Unity IL2CPP port), a 16 GB alias region for Unity's own address regions; no patch of
  the game.
- Not lifted: `subsdk0` (nn::movie, served by sys-host movie).
- The dump's compressed RomFS needs game-data plug-in 0.3.2 (stored entries with any physical size).
- Online play and DLC: out of scope.
