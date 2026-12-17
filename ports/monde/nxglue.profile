# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = MONDE

[nvn]
# BotW 1.9.0 (nnSdk 20.5.22, A64) checks the NVN API version at graphics init: major == 55 and minor >= 15 (main
# 0x7000e93b5c..); with 53 it skips its display context and faults at the first frame (monde M1 r1, signal 11 at 0x20).
# The library rule derives 55 from the game SDK once core/rt passes it (proposals/core-rt/20261201-game-sdk-nvn.md);
# drop this line when it does.
API_MAJOR = 55
# Its worker threads record command buffers into 0x200 bytes added with no memory pool and no memory callback, far past
# that size (monde M1 r4: 32 MB of overflow chunks, then a heap fault). Records in host arenas, the game memory only counted.
CMD_ARENA = 1
# Its deferred lighting binds textures with nvnCommandBufferBindTexturesDeferred (array form) and fills the handle array
# after the call: read at recording, every handle was 0 and the scene went near black (monde M2 d6 / b1). Read at replay.
DEFERRED_BIND = 1

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = monde
game = MAIN
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port monde
port = monde
title = Wanderlust
comment = Recompiled port (bring your own game files)
gamedir = monde
