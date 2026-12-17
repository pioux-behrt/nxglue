# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = ENCHAINE

[nvn]
# the NVN minor the game was brought up with (old port default, kept as tested)
API_MINOR = 312
# Astral Chain's shader files are GPU code 1.15: it refuses code above the GLSLC max minor its NVN answers (devinfo
# 0x30; the measured table says 14). Old port a4e4078 / d63100b.
DEVINFO = 0x30:15
# shader global-memory copies: the game's compute stores to a 17 MB and a 6 MB range next to its 10 MB light lists;
# at the 96 MB default they got no slot (stores lost, readers saw zero). 512 MB (old port dfe3ea0).
GMEM_MIRROR_MB = 512
# render targets at the in-between sizes of the game's own dynamic resolution (old port default, kept as tested)
SCALE_DRS_TARGETS = 1
# the game draws 900 lines docked (no GFXHOST_GAME_SIZES table): the scalable-target bookkeeping counts at that size
# (shape scale-bytes, REQ enchaine-console-lines; old port proposals/enchaine/20261129-console-lines.md)
CONSOLE_LINES = 900

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = enchaine
game = ENCHAINE
use = imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app's unit code (ports-in-monorepo U2): launchers run nxglue --port enchaine
port = enchaine
title = Chain Reaction
comment = Recompiled port (bring your own game files)
gamedir = enchaine
