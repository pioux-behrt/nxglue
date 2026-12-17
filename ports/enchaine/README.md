# enchaine (Chain Reaction)

A port on the nxglue libraries. Env prefix `ENCHAINE`, data folder name `enchaine`.

## Old saves (moving from the earlier port)

The earlier Chain Reaction port ran under Captain Toad's names, so its data folder was called `ctoad-recomp`. This
port uses its own folder, `enchaine`, and does not look in the old one. To keep old saves, move the `save/` folder
from the old data folder into the new one (game closed):

| Where | Old folder | New folder |
|---|---|---|
| Linux, XDG install | `~/.local/share/ctoad-recomp/save` (or `$XDG_DATA_HOME/ctoad-recomp/save`) | `~/.local/share/enchaine/save` |
| Linux portable (tarball, AppImage) | `save/` next to the old program (AppImage: `<AppImage folder>/ctoad-recomp/save`) | `save/` next to this program (AppImage: `<AppImage folder>/enchaine/save`) |
| macOS | `~/Library/Application Support/<old bundle id>/save` | `~/Library/Application Support/io.github.enchaine/save` |
| Windows | `save\` next to the old .exe | `save\` next to this .exe |

If `NXGLUE_DATA_ROOT` is set, the data root is that folder instead. Example (Linux XDG):
`mv ~/.local/share/ctoad-recomp/save ~/.local/share/enchaine/save`.

## Level select (runtime/warps.tsv, play-tables 12-15)

Gameplay > Level select lists 8 map sections (hand-written rows: our labels, the backend's phase point, main build
`4b159f0f7a360669` only): police headquarters, city highway, city intersection, rainy rooftops, shopping mall, sewers,
tower hall, run-down district. A pick starts a run in that section through the game's own boot-phase field (no input,
no save file). Bench routes name the same ids (`ENCHAINE_WARP=hq`). Each row was proven headless on x86 (12-15:
`[warp] armed`, `scene changed`, `arrived <scene> controllable` within 3600 frames, gameplay shot at arrival + 600).
Not in the table: phase p700 (arrives, but the scene is black: its default start area is not the one the game uses;
needs a sub-phase start like p500's `backyard_04`). Gate: unit-tested (sys-host t_warp) for other builds.

## Cheats: none yet

PORT-BASELINE item 18 asks for our own cheat rows. The retail main of 4b159f0f7a360669 is stripped of game symbols, so
rows come from memory diffs (research/cheats-memdiff-20261214.md). 12-15 lead (not a row): the HUD health reads 600/600
at hq; a two-snapshot scan finds 862 aligned u32 words equal to 600, too many to poke blind. It needs a route with a
damage event (an enemy section) to narrow by a decrease, then a writer hook row. No cheat row is shipped until one is
proven in play. Follow-up: baseline38 cheats group 3 (enchaine).
## Warp build gate

The warp offsets are of main build `4b159f0f7a360669` only. The library arms the warp front end only when the loaded main is one of
the port's `.rt.builds` (core/port/src/defaults.c: "the loaded main is not one of the port's builds: warps off").
