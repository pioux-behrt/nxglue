# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = ESTOC

[hos]
# SSHD 1.0.0 (SDK 11.4 movie library): Extractor slot 2 is SetDataSource(path) (main 0x7000ec79f8 calls vtable +0x10 with
# the romfs path of a .webm; estoc M1 r4 "[movie] unimplemented virtual (lr=7000ec7a00)")
MOVIE_EX_SLOT2 = path
# The movie audio thread (main 0x7000ec7df0) sizes its AudioOut buffers from audio Decoder slot 14 (GetOutputBufferSize:
# size, alignment for memalign); with 0, 0 its resample loop (0x7000fa614c) made no progress and spun holding the movie
# mutex, so the intro never ended (estoc M1 r7; research/estoc-movie-audio-20261210.md).
MOVIE_OUT_SIZE = real

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = estoc
game = MAIN
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port estoc
port = estoc
title = Cut and Thrust
comment = Recompiled port (bring your own game files)
gamedir = estoc
