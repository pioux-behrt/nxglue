# bateau (Dreamboat)

A port on the nxglue libraries. Env prefix `BATEAU`.

## Level select (runtime/warps.tsv, play-tables 12-15)

Gameplay > Level select lists the first and the last stage of each of the 7 levels (14 hand-written rows: our labels,
the game's own step-table name `<Level>/Stage<N>/Step01` as the point, main build `fa24ea3c3a512c07` only). A pick
leaves the title through the game's own title, world-map and level requests (runtime/bateau_warp.c: no input, no save
file). Bench routes name the same ids (`BATEAU_WARP=level1_1`). Each row was proven headless on x86 (12-15: `[warp]
armed`, `scene changed`, `arrived <stage> controllable` near frame 4200, gameplay shot at arrival + 600). The Level 2+
black scene seen on 12-01 is gone on this main. Gate: unit-tested (sys-host t_warp) for other builds.

## Cheats: none yet

PORT-BASELINE item 18 asks for our own cheat rows (unlimited lives / health / items, progress unlocks). The retail main
of fa24ea3c3a512c07 is stripped of game symbols, so rows come from memory diffs (research/cheats-memdiff-20261214.md):
level1_1 plus a scripted run to the right into the first enemies gives the damage event. No cheat row is shipped until
one is proven in play. Follow-up: baseline38 cheats group 2 (bateau).
## Warp build gate

The warp offsets are of main build `fa24ea3c3a512c07` only. The library arms the warp front end only when the loaded main is one of
the port's `.rt.builds` (core/port/src/defaults.c: "the loaded main is not one of the port's builds: warps off").
