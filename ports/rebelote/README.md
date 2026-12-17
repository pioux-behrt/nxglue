# Here We Go Again (rebelote)

A native PC port of New Super Mario Bros. U Deluxe 1.0.2 (an AArch32 game) on the nxglue libraries. You need your own
copy of the game: its exefs and romfs with the 1.0.2 update (title 0100EA80032EA000), and the system data archive the
game mounts (MiiModel, `sysdata/0100000000000802.romfs`, from your own console).

    make gen      # the game code, from your own exefs (glgen a32 over guestlifter.profile)
    make          # build/<arch>/Rebelote + rebelote_game.so

This tree holds only what is unique to the game: `runtime/port.c` (the port's values: title, build id, modules, the
game-data floor, frame timing), `nxglue.profile` (gfx-host values) and the course warp backend
(`runtime/rebelote_warp.c`, `runtime/route.c`) with its level table `runtime/warps.tsv`. Everything else (the entry, settings
and menu, setup, services, input, audio, the window) is the libraries'.

## Cheats and warps (PORT-BASELINE 18)

- Level select (play-tables 12-15): `runtime/warps.tsv`, Gameplay > Level select, 9 rows (each world's first course,
  ids `w1_1` .. `w9_1`). A pick goes through the backend's own steps (`runtime/rebelote_warp.c`: the title's, file
  select's and world map's own start steps; the world map's own start-course request), from the title or in play (a
  pick made inside a course goes back through the world map's request). The same ids work as `REBELOTE_WARP=<id>` /
  `REBELOTE_ROUTE=<id>`. Each row verified headless on x86 (arrival line + shot); gate: build id `aee6dccc06d9c05b`
  (table and backend), unit-tested in sys-host t_warp. Another main build: the rows show locked.
- Own cheats: **none yet.** The game main is stripped, so no lives, coin or timer address can be read from the
  executable; the scripted memory-diff recipe (research/cheats-memdiff-20261214.md, A32 window) is the next step,
  armed as trigger bl38-cheats-after-mv-g1. No row is written rather than an unverified one.
