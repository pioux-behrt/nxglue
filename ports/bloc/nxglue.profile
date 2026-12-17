# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = BLOC

[nvn]
# NVN 55: Mario vs. Donkey Kong 1.0.0 (SDK 15.3) checks major == 55, minor >= 15
API_MAJOR = 55
API_MINOR = 15
# the game scales its own render targets one axis at a time (1584x1080, 1584x896)
SCALE_DRS_TARGETS = 1
# PORT-BASELINE 8: the game sizes its model display lists with nvnCommandBufferGetCommandMemoryUsed and its resource
# heaps are RSTB-sized: command records live in host arenas, the game's command memory is only counted (without it a
# heap overruns at the World 1-1 load)
CMD_ARENA = 1

[hos]
# the game movies: decoded frames copied out, this game's older Extractor (slot 2 = SetDataSource(path)), and the
# intro the player may skip with A / B / Plus (the old port's SKIP=movie/opening.webm named no file of this game:
# its intro is Movie/Cutscene01.mp4)
MOVIE_OUTPUT = copy
MOVIE_EX_SLOT2 = path
MOVIE_SKIP = Movie/Cutscene01.mp4

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = bloc
game = BLOC
use = sys-host-movie imgui
# extra_bases: module@base of an optional slot the profile does not lift (<MODULE>_BASE)
extra_bases = subsdk0@0x7003000000

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port bloc
port = bloc
title = Wound Up
comment = Mario vs. Donkey Kong, recompiled (bring your own game files)
gamedir = bloc
ini = bloc.ini
