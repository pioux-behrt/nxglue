# ombres (Shadow Play)

A port on the nxglue libraries. Env prefix `OMBRES`.

## Level select (runtime/warps.tsv, play-tables 12-15)

Gameplay > Level select lists 13 places (hand-written rows: our labels, the backend point `<level>/<entry>`, main build
`9f221e1afa65ba54` only): home village, the hero's house, castle gate, castle hall, chapel, fog forest, lake, ranch,
mountain town, desert palace, dungeons 1, 3 and 5. A pick rewrites the destination of the game's own opening level-jump
command (runtime/ombres_warp.c: no input, no save file). Bench routes name the same ids (`OMBRES_WARP=village`). Each row
was proven headless on x86 (12-15: `[warp] armed`, `scene changed`, `arrived <level> controllable`, gameplay shot at
arrival + 600). Not in the table: entries that open a story dialog on arrival on a fresh save (the control signal
correctly stays off there): plains, beach, river, jungle, sea village, dungeons 2, 4 and 6, castle dungeon. Gate:
unit-tested (sys-host t_warp) for other builds.

## Cheats: none yet

PORT-BASELINE item 18 asks for our own cheat rows (health, items, unlocks). The retail main of 9f221e1afa65ba54 is
stripped of game symbols, so rows come from memory diffs (research/cheats-memdiff-20261214.md), which need a scripted
route with a damage or pickup event; no such route exists yet on a fresh save (the warp points above arrive in calm
places). `runtime/values.tsv` holds only the game's own display rows (frame mode, depth of field). No cheat row ships
until one is proven in play. Follow-up: a cheats-memdiff pass for ombres (it is in no baseline38 cheats group).

## Warp build gate

The warp offsets are of main build `9f221e1afa65ba54` only. The library arms the warp front end only when the loaded
main is one of the port's `.rt.builds`.
