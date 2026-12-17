# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = FURBALL

[nvn]
# SDK 10.4 (NVN API 53): the game wants major 53 and minor >= 313, else no device
API_MINOR = 313
# the game scales its own targets one axis at a time (1584x1080, 1584x896)
SCALE_DRS_TARGETS = 1
# generic AO look (acts only while the "ao" pass row is on; default off); radius 1: at 2-3 a halo around the player
AO = fov=45,near=1,radius=1
# the Aspect row offers crop and zoom (scene / UI split verified at 4:3, 3:2, 16:10, 21:9 in gameplay); a 3D game
ASPECT_CROP = 1
ASPECT_CROP_MAX = 1

[hos]
# the intro movie the player may skip
MOVIE_SKIP = movie/opening.webm

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = furball
game = FURBALL
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port grelot
port = grelot
title = Fur Ball
comment = Recompiled port (bring your own game files)
gamedir = grelot
