# grelot (Fur Ball)

Super Mario 3D World + Bowser's Fury 1.2.0 (main build 891687f016a18f17) as a unit of the nxglue app:
`nxglue --port grelot`. Port data in `runtime/` (profile values, hook rows, the level table, the values table); C only
in `runtime/*.c` where rows cannot express it. The 1.2.0 main has no symbol table: every offset is hand-written for that
build and checked against its build id. Nothing from the game is ever committed.

## Level select (runtime/warps.tsv)

Gameplay > Level select (3D World): the first course of worlds 1, 2, 4, 5, 6, 7 and the star world, and the world 1
castle. The game goes there through the world map's own course enter, or at its next stage start
(runtime/furball_warp.c). A warp is a cheat: play on a save you can spare. The same ids name the bench routes
(`FURBALL_WARP=<id>`).

Every row was checked headless (armed, scene changed, arrived controllable, and a shot 600 frames later). Left out
because they did not pass that check: the final castle (the game aborts after the redirect), world 8 first course (the run ended before it arrived), and the first course of
world 3, the flower and crown worlds and the world 7 castle (not yet checked; the runs did not get a box).

## Cheats (runtime/values.tsv, page Cheats)

- Unlimited lives: the lives are topped up to 99 at every change (a hook row on the game's lives change, which the
  game reaches only through indirect calls; found by memory diffs and a watchpoint on our own runs).

Not shipped yet (no verified site): a timer freeze (the course timer is in the same play data, +0x218, but its writer
was not pinned down), coins.
