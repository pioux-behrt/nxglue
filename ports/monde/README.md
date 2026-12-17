# Wanderlust (« Courir le monde », code `monde`)

A port of The Legend of Zelda: Breath of the Wild 1.9.0 (title `0x01007EF00011E000`, main build `cd57b23fa4bbad65`,
nnSdk 20.5.22) on the nxglue libraries, in the library monorepo as `ports/monde/` (estoc shape, owner 12-06/12-08). Env prefix `MONDE`. You need your own dump (base + the 1.9.0 update); nothing from
the game is in this repository.

## Lineage and credits

- **SavageWind Recomp** (Revivedx and the Savage Wind Recomp contributors; it contains LAS Recomp code, (c) Peiikai), MIT:
  the reference for this port. Its facts about 1.9.0 (sites, addresses, behaviour) are re-implemented here on our
  libraries with credit; no SavageWind code, generator (Python) or name table is used. Its notice: `LICENSES/SavageWind-MIT.txt`.
- The nxglue port template and libraries (gfx-host, sys-host, input-host, audio-host, core, guest-lifter / glgen).
- Ryujinx (MIT): service and format behaviour the libraries follow.

## What a port may contain

Game-unique code only; everything else is a library gap: a proposal (`prop/<lib>/<topic>` off monorepo main plus a queue
note in `proposals/<lib>/`), never port code. A port holds:

- `runtime/port.c`: the port's VALUES (names, title id, build ids, module bases) as an `NxgluePort`, bound to the
  library entry (core/port, `NXGLUE_ABI 1`), plus the few typed hooks a TODO names;
- no boilerplate files: `Makefile` is the port skeleton include (mk/nxglue-port.mk), which builds the lifter runtime, the movie HLE glue,
  the game code library entry, `rt_port.h` (module bases, GAME_* tags) and the library's plat_* names from the SDK bundle;
- `guestlifter.profile` and `tools/game_patches.tsv`: the lifter's inputs (data, never Python);
- the game's own tables and behaviour: settings rows (`*_config_def`), per-game HLE overrides, hooks into lifted code,
  cheats and warps, the game's HLE symbol list;
- `nxglue.profile` (library values and the `[launcher]` table), the Makefile, docs.

A port does NOT contain (gate PRE `ports-rules`, `make ports-check`): HOS IPC services, the fs service and romfs readers,
movie HLE, input glue, settings/config clones, platform layer, `paths.c`, `main.c`, `nxrt_game.c`, setup / window / ui glue,
SDK-HLE diag/heaps/vi, audio glue, `gamebuild.c`, a vendored lifter, any Python in a build. If one is missing from the
library, write the proposal; do not copy the file from another port.

## Not landed yet (TODOs in runtime/port.c and the Makefile)

| piece | library proposal | until it lands |
|---|---|---|
| settings layer, window loop and menu (H4 step 3, group E) | core-rt/20261122-port-entry.md | `settings` and `hooks.loop_init/window_init/run` are required in r1 |
| data root, paths, game folder lookup (H5), game-data sources and setup (H8) | sys-host/20261122-gamedata-source.md, nxglue/20261121-setup-boot.md | the entry asks for `rt_paths_init`/`rt_data_root`/`rt_resource`; no copied paths.c |

## Build

    make -C ../.. sdk TRIPLE=x86_64-linux DEPS=<prefix> OUT=build/sdk SDK_LOCAL=1   # this tree's bundle (build/sdk/<triple>)
    make                                                         # links the bundle only (NXGLUE_SDK=<dir> = local build)
    make ports-check                                             # (monorepo root) files, boundary, deny, budget
    make gen                                                     # glgen over guestlifter.profile (needs your own exefs)

Nothing from the game is ever committed (`.githooks/pre-commit`; `git config core.hooksPath .githooks`).
Build from the monorepo root with `make app PORTS=monde`.

## Baseline notes (12-10, PORT-BASELINE 11, 18, 19)

- Frame rate: `.gfx` declares `GFXHOST_TIMING_UNKNOWN` + `LIBRARY_PACES` (native only, fps row locked) until the game's
  step is classified by a frame-count differential.
- Game dynamic resolution (item 11): N/A. The retail main has no dynamic-resolution strings (only a `DRS` stone name and
  tables); BotW on Switch renders at a fixed size per mode. No lever is set.
- Own cheats (item 18): N/A for now. The player stats (hearts, rupees, stamina) live in the game's save-data flag heap,
  not at a fixed address of the main, so a `write:` row has no stable target and a verified row needs a run with memory
  diffs. Open item: a hook-based values table once a GameData accessor site is mapped.
