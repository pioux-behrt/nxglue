# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = SCARED

[nvn]
# SDK NVN API 53: the game wants major 53 and minor >= 313, else no device
API_MINOR = 313
# the game scales its own render targets one axis at a time (1584x1080, 1584x896)
SCALE_DRS_TARGETS = 1
# command records in host memory (PORT-BASELINE item 8)
CMD_ARENA = 1

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = scared
game = SCARED
use = imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
port = jetons
title = Scared Stiff
comment = Recompiled port (bring your own game files)
gamedir = jetons
ini = scared.ini
game_log = logs/scared.log
