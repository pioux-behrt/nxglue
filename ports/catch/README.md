# catch (Pokemon Let's Go port, Catch Phrase)

A port in the library monorepo (`ports/catch/`, owner 12-08) on the nxglue port skeleton. Env prefix `CATCH`, title id
`0x0100187003A36000`. Build: `make app PORTS=catch` from the monorepo root (a port builds only against the SDK bundle of its own tree);
`make -C ports/catch gen` runs glgen over `guestlifter.profile` (your own exefs under extracted/exefs); `make ports-check`
runs the port rules.

## What a port may contain

Game-unique code only: values, hooks into lifted code, the game's own tables. Anything generic is a library proposal: a
change goes on `prop/<lib>/<topic>` (or `prop/port-catch/<topic>` for port-only work) off monorepo main, plus a queue note in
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

## PORT-BASELINE status (12-14, baseline38-catch; research/baseline38-catch-20261214.md)

- Item 19 fps_target: still `.gfx.timing_class = GFXHOST_TIMING_UNKNOWN` (native only, the Frame rate row locked). The
  game asks a 30 fps present interval (2). 12-14 x86 A/B (fps_target 60 vs 30 on a dev build): on the title's language
  select the frame-k shots differ as much as frames 500 apart (not a frame-locked menu); the gameplay walk test
  (same stick hold in the bedroom, both arms) is owed: then TIME or FIXED + `FR_LIBRARY_PACES`.
- Item 11 game DRS: N/A. 12-14 x86 run with real GPU time (GFXHOST_FAST_GPU_TIME=1, Intel UHD 630) and ~12 min of
  walking: the scene size never changes after the intro (only 1920x1080 / 2048x2048 other-target swaps in the intro
  cutscene); the retail main has no resolution-scaling strings but the post effect's SetRenderSceneViewportScale. GPU
  time stayed under the game's 33 ms frame there; a board run over budget is the recheck. No `.drs_lever_flags`.
- Item 18 warps and cheats (play-tables, 12-15): the level select (22 destinations, `runtime/warps.tsv`, backend
  `runtime/catch_warp.c`) asks the game's own map change (core main+0x28fb70, the one the script command and the new-game start
  use) for `<area>:<zone>` at the arrival point of the game's own destination list, at the player's next free spell in the
  field; arrival = the game's current zone equals the target (PlayerGetZoneID path), then the control hold. Verified on x86
  (kit 87044c175, build-id gated, buildbox batches v3 + v4): all 22 rows reach their zone (`[warp] scene changed ... ok`) and
  21 report `arrived <zone> controllable`; `tunnel` (r010d0101, the dark cave) arrives but opens with the game's "It's pitch
  black in here" text box, so the control hold never completes until the player presses A (a scripted batch run needs an A
  press; the menu path is unaffected). `bedroom` = the bench point (test/bench-warp.env: an input route to the field first;
  a fresh save has no field). Cheats: Max money (values.tsv `max_money`, anchor.status+0x58 u32 = 9999999, the game's own cap;
  read back 9999999 with the row on, 3000 = the starting money with it off). Items cheat: not done (ItemAdd_ main+0x195410 is
  the lead).
