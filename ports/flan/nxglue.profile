# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = FLAN

[nvn]
# Luigi's Mansion 3 1.4.0 carries NVN 7.3.2; the template value (NVN 8.2) the old port ran with
API_MINOR = 312
# Tier C pool lookups: the M0 census has 562 computed-handle fs stages, 0 left with it on
POOL_TEXTURES = 1
CMD_ARENA = 1
# game size (CONTRACTS 1.29): the game's render sizes through its own dynamic-resolution scale (runtime/hooks.tsv,
# tools/game_patches.tsv); the display buffer stays 1920x1080 docked; the game builds its step views once
GAME_SIZES = 960x540,1280x720,1600x900,1920x1080*
UI_LINES = 1080
GAME_SIZE_APPLY = restart
UI_TARGETS = 1920x1080

[hos]

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = flan
game = FLAN
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port flan
port = flan
title = Petrified Jelly
comment = Recompiled port (bring your own game files)
gamedir = flan
