# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = OMBRES

[nvn]
# NVN 55.15 (SDK >= 11 rule, as bloc / Wonder)
API_MAJOR = 55
API_MINOR = 15
# Tier C pool lookups on (PORT-BASELINE; M0 census: Tier C 0)
POOL_TEXTURES = 1
# records in host memory, the game's command memory only counted: EoW's out-of-command-memory handler is null
CMD_ARENA = 1
# nn::mem::NumberLineAllocator::Allocate(0) segfaults: any size > 0 serves
ZCULL_STORAGE_SIZE = 0x6000
# Game render sizes (render-scale model): Display > Resolution names the scene lines; the pick caps the game's scene
# size table (runtime/ombres_game.c); frame buffer and UI stay 1920x1080. 1600x900 = docked.
GAME_SIZES = 960x540,1280x720,1600x900*
UI_LINES = 1080
GAME_SIZE_APPLY = restart
# the 1920x1080 image the HUD draws into (and its depth: the HUD is depth-tested), at the window's size
UI_TARGETS = 1920x1080+depth
# the Aspect row: crop and zoom (scene / UI split verified at 4:3, 3:2, 16:10, 21:9 in gameplay); a 3D game
ASPECT_CROP = 1
ASPECT_CROP_MAX = 1
# fill on both sides: the game camera takes gfxhost_camera_aspect() (Hor+ wider, narrower on 4:3; runtime/ombres_game.c)
ASPECT_FILL = both

[hos]
# the opening movie the player may skip with A / B / Plus (a path part of the movie the game opens; the old port's
# "movie/opening.webm" matched no file of the game)
MOVIE_SKIP = movie/rd004_Opening.webm

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = ombres
game = OMBRES
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port ombres
port = ombres
title = Shadow Play
comment = The Legend of Zelda: Echoes of Wisdom, recompiled (bring your own game files)
gamedir = ombres
game_log = logs/Ombres.log
