# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = FLOWER

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = flower
game = WONDER
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port merveilles
port = merveilles
title = Flower Power
comment = Recompiled port (bring your own game files)
gamedir = merveilles

[nvn]
# NVN 55 (SDK 16.2): Super Mario Bros. Wonder checks major == 55, minor >= 15
API_MAJOR = 55
API_MINOR = 15
# the game disables the command-memory callback and juggles its control memory, sized for the hardware's encodings:
# records live in host arenas, the game's memory is only counted (PORT-BASELINE 8)
CMD_ARENA = 1
# Tier C bindless lookups through the pool set (PORT-BASELINE 10)
POOL_TEXTURES = 1
# the port widens the game's orthographic cameras to the window (Hor+, the ortho_widen row in runtime/hooks.tsv): the Aspect row offers fill
WIDE = 1

[hos]
# the intro movie the player may skip
MOVIE_SKIP = movie/opening.webm
