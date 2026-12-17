# chapeau (Hat Trick)

Super Mario Odyssey 1.0.0 (main build 3ca12dfaaf9c82da) as a unit of the nxglue app: `nxglue --port chapeau`.
Port data in `runtime/` (profile values, hook rows, the level table, the values table); C only in `runtime/*.c`
where rows cannot express it. Nothing from the game is ever committed.

## Level select (runtime/warps.tsv)

Gameplay > Level select: one row per kingdom (the Odyssey flies to that kingdom's home stage through the game's own
world warp; runtime/hattrick_warp.c). The game goes there from a running stage. A warp is a cheat: play on a save you
can spare. The same ids name the bench routes (`HATTRICK_WARP=<id>`). Only on main build 3ca12dfaaf9c82da.

Every row was checked headless (armed, scene changed, arrived, and a shot 600 frames later). Left out: the sky castle
kingdom (the Odyssey never takes off for it), the cap kingdom and the city kingdom (not yet checked; a third world
warp in a row once crashed the game, so use one warp per start for now).

## Cheats (runtime/values.tsv, page Cheats)

- Unlimited health: hits take no health (`skip_if` on PlayerHitPointData::damage); a fall or a crush still costs a life.
- Coins never go down: buying and losing coins costs nothing (`skip_if` on GameDataFunction::subCoin).
- Coin pickups: Normal / Double / Times five / Times ten (`scale_arg` on GameDataFunction::addCoin's count; the game
  stops the count at 9999).
- Unlock all kingdoms (the warp backend's unlock row).

The three function rows are kept bodies (`runtime/hle_keep.txt`): the game reaches these functions by direct calls,
which a dispatch hook never sees. All rows are gated on main build 3ca12dfaaf9c82da and off by default; benches leave
them off.
