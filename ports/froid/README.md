# froid (Banana Split)

A port on the nxglue libraries. Env prefix `BANANA`. Main build `f48bd40d89b529c1` (game 1.0.2) only.

## What the port holds

Game-unique code only; everything generic is in the libraries (a gap is a library proposal, never port code):
`runtime/port.c` (the port's values on the library entry), `runtime/hooks.tsv` (hook rows on the game's own symbols),
`runtime/values.tsv` (the Cheats page rows), `runtime/warps.tsv` (the level select), `runtime/banana_warp.c` (the warp
backend), `runtime/banana_catchup.c`, `runtime/banana_streamfile.c`, the HLE lists and `test/`. Build:
`make app PORTS=froid`.

## Level select

`runtime/warps.tsv` (Gameplay tab, section "Level select"): 13 places: world 1's second level, each world's first level
from world 2 on, each world's boss, and the secret world's first level. A pick starts a NEW game on save slot 1 in that
level: play on a save you can spare. Each row was checked in a headless x86 run (armed, scene changed, arrived
controllable, a screenshot 600 frames later in the right level; 12-15). World 1's first level is not offered: a new game
there plays the game's long opening film first (still running 7200 frames in), so the row could not be proven.

## Cheats

`runtime/values.tsv` row `unlimited_items` (off by default; benches force it off): a skip_if hook on the game's own
inventory-removal function, so lives, items and coins stay at their count. The 12-15 check with scripted input on world 1
level 2 took no damage in either arm (the input never reached an enemy), so it adds no new evidence for this row.

## Performance

RK3588 on ROCKNIX (Arm Mali driver), 1280x720, gameplay on world 1 level 2, frame limiter off, 3 runs per board (12-16):
Rock 5B 69.5 fps (14.4 ms per frame; over-volted: GPU 1 GHz at 900 mV, A76 2.35-2.4 GHz at 1.1 V);
Indiedroid Nova 16 GB 63.5 fps (15.8 ms; GPU 1 GHz,
A76 2.3 GHz). Both hold the 60 fps target.

Nothing from the game is ever committed.
