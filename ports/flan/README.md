# flan (Luigi's Mansion 3)

A port on the nxglue libraries. Env prefix `FLAN`, title id `0x0100DCA0064A6000`, data folder name `flan`.

## What the port holds

Game-unique code only; everything generic is in the libraries (a gap is a library proposal, never port code).

- `runtime/port.c`: the port's values (names, title id, build ids, module bases) as an `NxgluePort` on the library entry;
- `runtime/hooks.tsv`: the game's render sizes through its own dynamic-resolution scale (a scale_at_patch row);
- `runtime/flan_warp.c` + `runtime/warps.tsv`: the warp backend and its level select table (hand-written offsets of the one supported main build, checked against the
  module build id; another build runs without warps);
- `guestlifter.profile`, `tools/game_patches.tsv`: the lifter's inputs (data);
- `runtime/hle_symbols.txt`, `nxglue.profile`, the Makefile and `test/`.

Ports are rebuilt only from the monorepo's SDK bundle: `make app PORTS=flan` (see the top-level README).

## Cheats and warps (PORT-BASELINE 18)

- Level select (play-tables 12-15): `runtime/warps.tsv`, Gameplay > Level select, 10 rows (the floors of cases 1-8 and
  two fights). A pick goes through the backend (`runtime/flan_warp.c`): the game's own level lookup and its "shut down
  gameplay" restart, from the title or in play. The same ids work as `FLAN_WARP=<id>` / `FLAN_ROUTE=<id>`. Each row
  verified headless on x86 (arrival line; later rows picked in play by a chained run; shots looked at). Gate: build id
  `79e5950ffa85acf6` (table and backend), unit-tested in sys-host t_warp; another main build shows the rows locked.
  The backend reads the first 110 entries of the game's level list (cases 1-8); later floors need that bound widened
  (follow-up in proposals/flan/20261215-play-tables.md).
- Own cheats: **none yet.** This game's main has no symbols, so its health and item state would have to be found by
  save diffs or live memory diffs (research/cheats-memdiff-20261214.md); armed as trigger bl38-cheats-after-mv-g2. No
  cheat rows are shipped rather than unverified ones.

Nothing from the game is ever committed.
