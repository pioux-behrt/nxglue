# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = APPETIT

[hos]
# SDK 11.4.0 movie library (subsdk0 movie 11.4.0, as Cut and Thrust): Extractor slot 2 is SetDataSource(path).
MOVIE_EX_SLOT2 = path
# The game hands the movie decoder its own 1920x1080x3/2 buffer and reads nv12-uv-offset from the output format: the
# frame is copied there packed tight (appetit M1 r15-r19).
MOVIE_OUTPUT = copy

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = appetit
game = APPETIT
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port appetit
port = appetit
title = Big Appetite
comment = Recompiled port (bring your own game files)
gamedir = appetit
