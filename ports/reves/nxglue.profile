# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = REVES

[nvn]
# NVN 8.2's headers: LA 1.0.0 is SDK 8.2.0 (the game checks minor >= 312)
API_MINOR = 312
# command records live in host arenas, the game's command memory is only counted (PORT-BASELINE 8)
CMD_ARENA = 1
# dma-heap census heavy-pool threshold (library default 32): 4 reads 18 of 73 pools in place; render thread 7.73 ms
# vs 8.85 ms, uploads about half (rock5 libmali, owner 11-18)
POOL_DMAHEAP_HEAVY_MB = 4
# game render sizes (render-scale model): the Resolution row names the scene lines; the pick sets the top of the
# game's docked level list (runtime/reves_game.c: lines = 1080 - 36 * level); frame buffer and UI stay 1920x1080.
# Above 1080 needs the game's render-target limit raised: not offered. Applied at start (the list is copied once).
GAME_SIZES = 960x540,1280x720,1600x900,1920x1080*
UI_LINES = 1080
GAME_SIZE_APPLY = restart
# the 1920x1080 image the HUD draws into (and its depth: the HUD is depth-tested), at the window's size
UI_TARGETS = 1920x1080+depth
# the Aspect row offers crop and zoom (scene / UI split verified at 4:3, 3:2, 16:10, 21:9 in gameplay); a 3D game
ASPECT_CROP = 1
ASPECT_CROP_MAX = 1

[hos]
# the game movies: the decoder end-of-stream result the game expects, and the intro the player may skip
# (was the old port movie_lib.c NXRT_MOVIE_PROFILE "EOS_RESULT=1;SKIP=movie/opening.webm")
MOVIE_EOS_RESULT = 1
MOVIE_SKIP = movie/opening.webm

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = reves
game = REVES
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port reves
port = reves
title = Sleeper Hit
comment = Recompiled port (bring your own game files)
gamedir = reves
