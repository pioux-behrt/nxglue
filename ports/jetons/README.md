# Scared Stiff (jetons)

A native PC port of Luigi's Mansion 2 HD 1.0.0 (an AArch32 game) on the nxglue libraries. You need your own copy of
the game: its exefs and romfs (title 010048701995E000, version 1.0.0).

    make gen      # the game code, from your own exefs (glgen a32 over guestlifter.profile)
    make          # build/<arch>/scared + scared_game.so

This tree holds only what is unique to the game: `runtime/port.c` (the port's values: title, build ids, modules, the
game-data floor, gfx-host values, frame timing) and the mission warp dev tool (`runtime/route.c`, `runtime/jetons_warp.c`,
`SCARED_WARP=<M>-<n>`). Everything else (the entry, settings and menu, setup, services, input, audio, the window) is
the libraries'.

## Cheats and warps (PORT-BASELINE 18)

- Warps: the dev warp tool checks the module build id (`.builds` on its backend, = `runtime/port.c` port_builds); on
  another main the warps and cheats stay off.
- Own cheats: **N/A for now (12-10 bounded look).** The game main is stripped (the lifted objects and the exefs carry no symbols), so no coin, life or health address can be read from the executable; finding one needs a live save/memory diff on a played game, which an unattended session cannot do. No cheat row is written
  rather than one invented; the core/rt cheats table (`runtime/values.tsv`, `write:module.main+<off>:...` rows keyed by
  build id) takes the first row as soon as an address is found from a play-session memory diff of our own dump.
