# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = BATEAU

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = bateau
game = BATEAU
use = sys-host-movie imgui
# extra_bases: module@base of an optional slot the profile does not lift (<MODULE>_BASE)
extra_bases = subsdk0@0x7003000000

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port bateau
port = bateau
title = Dreamboat
comment = Recompiled port (bring your own game files)
gamedir = bateau
ini = bateau.ini

[nvn]
# the old port's NVN version (it reached gameplay with these; the game's SDK is 13.3.5)
API_MAJOR = 55
API_MINOR = 15
# the game scales its own render targets one axis at a time (1584x1080, 1584x896)
SCALE_DRS_TARGETS = 1
# PORT-BASELINE 8: command records live in host arenas, the game's command memory is only counted
CMD_ARENA = 1
# the 810 MB CPU_CACHED shader-code pool holds the title-phase vertex/index data: on the dma-heap it is read in place
POOL_DMAHEAP_SHADER = 1
# the game's own HUD sits top-left: the library's debug HUD goes top-right
HUD_CORNER = top-right

[hos]
# the game movies: decoded frames copied out, this game's older Extractor (slot 2 = SetDataSource(path)), the older
# constructors' slot 14 (GetBufferedRange / GetOutputBufferSize), and the intro the player may skip with A / B / Plus.
# (The old port's SKIP=movie/opening.webm matched no movie: the game opens mov/EventMovie/Opening.webm, VERIFIED t2 log.)
MOVIE_OUTPUT = copy
MOVIE_EX_SLOT2 = path
MOVIE_SLOT14 = buffered
MOVIE_SKIP = mov/EventMovie/Opening.webm
