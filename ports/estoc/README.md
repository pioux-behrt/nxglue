# estoc (Skyward Sword HD port, Cut and Thrust)

A port in the library monorepo (`ports/estoc/`, owner 12-08) on the nxglue port skeleton. Env prefix `ESTOC`, title id
`0x01002DA013484000`. Build: `make app PORTS=estoc` from the monorepo root (a port builds only against the SDK bundle of its own tree);
`make -C ports/estoc gen` runs glgen over `guestlifter.profile` (your own exefs under extracted/exefs); `make ports-check`
runs the port rules.

## What a port may contain

Game-unique code only: values, hooks into lifted code, the game's own tables. Anything generic is a library proposal: a
change goes on `prop/<lib>/<topic>` (or `prop/port-estoc/<topic>` for port-only work) off monorepo main, plus a queue note in
`proposals/<lib>/`. A port holds:

- `runtime/port.c`: the port's VALUES (names, title id, build ids, module bases, `.gfx` declarations) as an `NxgluePort`
  on the library entry (core/port, `NXGLUE_ABI 1`), plus typed hooks for game-unique behaviour;
- `Makefile`: the include of the port skeleton (`mk/nxglue-port.mk`);
- `guestlifter.profile`, `nxglue.profile`, `tools/game_patches.tsv`: the lifter's and the runtime's inputs (data, never Python);
- the game's own behaviour (settings rows, hooks, cheats and warps, the HLE symbol list) and docs.

A port does NOT contain HOS services, fs/romfs readers, movie HLE, input glue, settings/config clones, platform layer,
paths / data root lookup, `main.c`, setup / window / ui glue, audio glue, a vendored lifter or any Python in a build
(`ports-check` fails on them). A missing library piece is a proposal, never a copy.

Nothing from the game is ever committed.

## PORT-BASELINE status (12-10, proposals/multi/20261210-baseline-reaudit.md, baseline-fix-1)

- Item 19 fps_target: declared `.gfx.timing_class = GFXHOST_TIMING_UNKNOWN` (native only, Frame rate row locked). The
  game runs 60.0 fps vsync-event paced (estoc-m1-20261201.md, `[fps] class unknown`); the Wii-era engine is probably
  fixed-step, UNVERIFIED. Owed: the frame-count differential, then the class + `FR_LIBRARY_PACES`.
- Item 11 game DRS: UNKNOWN. M1 saw 1920x1080 targets scaled 0.667 to 1280x720; whether the game itself scales under
  load has no census (estoc-m0 row 2: "DRS census M2"). No `.drs_lever_flags` set until it is shown.
- Item 18 warps and own cheats: none yet. The bench warp is armed separately (plan-arm bench-warp-appetit-estoc).
  Nothing was invented.
