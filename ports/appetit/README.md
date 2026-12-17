# appetit (Kirby and the Forgotten Land port, Big Appetite)

A port in the library monorepo (`ports/appetit/`, owner 12-08) on the nxglue port skeleton. Env prefix `APPETIT`, title id
`0x01004D300C5AE000`. Build: `make app PORTS=appetit` from the monorepo root (a port builds only against the SDK bundle of its own tree);
`make -C ports/appetit gen` runs glgen over `guestlifter.profile` (your own exefs under extracted/exefs); `make ports-check`
runs the port rules.

## What a port may contain

Game-unique code only: values, hooks into lifted code, the game's own tables. Anything generic is a library proposal: a
change goes on `prop/<lib>/<topic>` (or `prop/port-appetit/<topic>` for port-only work) off monorepo main, plus a queue note in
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

- Item 19 fps_target: declared `.gfx.timing_class = GFXHOST_TIMING_UNKNOWN` (native only, Frame rate row locked). Not
  classified: the old port ran ~33 fps at 600 s on x86 (appetit-m2-handoff7), time-step vs fixed-step UNVERIFIED. Owed:
  the frame-count differential.
- Item 11 game DRS: done. `.gfx.drs_lever_flags = GFXHOST_GAME_DRS_LEVER_GPU_TIMER` (the game picks its render size from
  its GPU timing counters, M2 r19: 1728x972 / 1632x918).
- Item 18 warps and own cheats: none yet; the bench warp is armed separately (plan-arm bench-warp-appetit-estoc). Own
  cheats need the game's state found from a run. Nothing was invented.
