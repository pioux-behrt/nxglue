# bloc (Wound Up)

A port on the nxglue libraries. Env prefix `BLOC`.

## Level select

`runtime/warps.tsv` (Gameplay tab, section "Level select"): 17 places, the first level and the boss level of each of the 8
worlds and the last world's stage. The game's own scene change request from the title menu (300 frames after it starts)
loads the pick; the level starts after its intro, about 4900 frames from boot on x86 (the backend's settle time). Each row
was checked in a headless x86 run (armed, scene changed, arrived controllable, a screenshot 600 frames later in the right
level; 12-15).

## Cheats: none yet

The retail main of `37ce685a99f0bc0f` is stripped of game symbols, so no cheat row can be found from the executable. The
way in is live memory diffs on scripted runs of our own (warp to a level, snapshot around a lost life, confirm with a
second run), then a hook or write row proved in play. No cheat row is written until it is verified in play: no guessed
offsets.

## Warp build gate

The warp offsets are of main build `37ce685a99f0bc0f` only. The library arms the warp front end only when the loaded main is one of
the port's `.rt.builds` (core/port/src/defaults.c: "the loaded main is not one of the port's builds: warps off").
