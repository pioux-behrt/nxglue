# merveilles (Super Mario Bros. Wonder)

A port on the nxglue libraries. Game 1.2.1 (title id `0x010015100B514000`).

## What the port holds

Game-unique code only; everything generic is in the libraries (a gap is a library proposal, never port code):
`runtime/port.c` (the port's values on the library entry), `runtime/hooks.tsv` (hook rows: the game's own
dynamic-resolution pin and the Hor+ widening of its orthographic projections), `runtime/flower_warp.c` (the warp backend; hand-written offsets of the one supported main
build, checked against the module build id), the lifter inputs (`guestlifter.profile`, `tools/game_patches.tsv`),
`runtime/hle_symbols.txt`, `nxglue.profile` and `test/`. Build: `make app PORTS=merveilles`.

## Cheats

N/A for now: this game's main has no symbols, so lives, coins and the power-up state would have to be found by save
diffs or live memory diffs on a running game, which the port has none of yet. No cheat rows are shipped rather than
unverified ones (follow-up: `proposals/multi/20261210-baseline-reaudit.md`).

Nothing from the game is ever committed.
