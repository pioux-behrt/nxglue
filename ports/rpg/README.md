# Itsa RPG (code `rpg`)

A port of Super Mario RPG 1.0.1 (title `0x0100BC0018138000`, main build `97f9664cfb272154`, Unity IL2CPP) on the
nxglue libraries, in the library monorepo as `ports/rpg/` (estoc shape, owner 12-07/12-08). Env prefix `RPG`.
You need your own dump (base + the 1.0.1 update); nothing from the game is in this repository.

## Lineage and credits

- The nxglue port template and libraries (gfx-host, sys-host, input-host, audio-host, core, guest-lifter / glgen).
- Ryujinx (MIT): service and format behaviour the libraries follow.

## What a port may contain

Game-unique code only; everything else is a library need, a library gap: a proposal (`prop/<lib>/<topic>`), never port code. A port holds:

- `runtime/port.c`: the port's VALUES (names, title id, build ids, module bases, guest layout) as an `NxgluePort`,
  bound to the library entry (core/port, `NXGLUE_PORT_ABI 1`);
- no boilerplate files: `Makefile` is the port skeleton include (mk/nxglue-port.mk), which builds the lifter runtime, the movie HLE glue,
  the game code library entry, `rt_port.h` (module bases, GAME_* tags) and the library plat_* names from the SDK bundle;
- `guestlifter.profile` and `tools/game_patches.tsv`: the lifter's inputs (data, never Python);
- the game's own tables and behaviour (settings rows, hooks into lifted code, cheats and warps, the HLE symbol list);
- `nxglue.profile` (library values and the `[launcher]` table), the Makefile, docs.

## Build

    make -C ../.. sdk TRIPLE=x86_64-linux DEPS=<prefix> OUT=build/sdk SDK_LOCAL=1   # this tree's bundle (build/sdk/<triple>)
    make gen                                                     # glgen over guestlifter.profile (needs your own exefs)
    make                                                         # links the bundle only (NXGLUE_SDK=<dir> = local build)
    make ports-check                                             # (monorepo root) files, boundary, deny, budget

Nothing from the game is ever committed (`make check` deny patterns).
Build from the monorepo root with `make app PORTS=rpg`.

## Baseline notes (12-10, PORT-BASELINE 11, 18, 19)

- Frame rate: `.gfx` declares `GFXHOST_TIMING_UNKNOWN` + `LIBRARY_PACES` (native only, fps row locked) until the game's
  step is classified by a frame-count differential.
- Game dynamic resolution (item 11): not confirmed. The il2cpp metadata names Unity's own DynamicResolution classes
  (engine code); no game-side use was found, and the GPU-timer lever is for games that scale on GPU timing counters, so no
  lever is set. Recheck with a run (render-target size over time).
- Warp (item 18): none yet. Unity scene loads need a hook site found in the il2cpp-lifted code; a port M-item, not a guessed hook.
- Own cheats (item 18): N/A for now. Coins / HP / FP live in managed (il2cpp) heap objects reached through game
  singletons, not at a fixed main address; rows need a hook table found with a run. Open item.
