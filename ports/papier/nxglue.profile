# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = PAPIER

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = papier
game = PAPIER
use = sys-host-movie imgui
# extra_bases: module@base of an optional slot the profile does not lift (<MODULE>_BASE)
extra_bases = subsdk0@0x7003000000

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port papier
port = papier
title = Paper Trail
comment = Recompiled port (bring your own game files)
icon = docs/icon/icon_512.png
gamedir = papier
ini = papier.ini
game_log = logs/PAPIER.log

[nvn]
# NVN 55 (SDK 15.3): the game checks major == 55, minor >= 15
API_MAJOR = 55
API_MINOR = 15
# the game scales its own render targets one axis at a time
SCALE_DRS_TARGETS = 1
# Tier C pool lookups (L1b, 11-17): the paper characters and the field use bindless handles computed over a label
# (label-between); with the pool off those fragment shaders fail and the field draws black (old port dc65609, 12-01 repro)
POOL_TEXTURES = 1
# Game render sizes (render-scale model): the player's Display > Resolution names the scene lines; 1600x900 = docked.
# Never an exact 3840x2160: it switches the game to its 4K UI branch, which crops the image (quality pilot r4k).
GAME_SIZES = 832x468,1024x576,1152x648,1600x900*,1920x1080,2240x1260,2560x1440,3832x2156
# the UI layer and display buffers stay 1920x1080 docked
UI_LINES = 1080
# the game's scene-size fields are re-written when the pick changes (runtime/hooks.tsv field_writer row `live`)
GAME_SIZE_APPLY = live
# the 1920x1080 layer chain (the scene resample and the HUD draw into it) at the window's size: the scene reaches it in one
# upscale at the game's resample draw (pass rule scene_up, runtime/port.c; scene / UI split L3)
UI_TARGETS = 1920x1080
# scalable targets at 1080 lines: 381.6 MB max over the route to frame 7500 (measured, [scale] scalable targets)
SCENE_MB_1080 = 400

[hos]
# the game movies: decoded frames copied out; this game's older Extractor (slot 2 = SetDataSource(path), slot 3 =
# SetDataSource(bytes, size): the event movies the game reads whole, evt_tec_c03.webm); the intro the player may skip
# (was the old port movie_lib.c NXRT_MOVIE_PROFILE "OUTPUT=copy;EX_SLOT2=path;EX_SLOT3=mem;SKIP=movie/opening.webm")
MOVIE_OUTPUT = copy
MOVIE_EX_SLOT2 = path
MOVIE_EX_SLOT3 = mem
MOVIE_SKIP = movie/opening.webm
