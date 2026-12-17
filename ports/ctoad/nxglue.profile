# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = SHROOM

[nvn]
# NVN 8.2's headers: Captain Toad 1.4.0 checks minor >= 312 (sead::GraphicsNvn)
API_MINOR = 312
# the game scales its own targets one axis at a time (1584x1080, 1584x896)
SCALE_DRS_TARGETS = 1
# command records in host arenas (PORT-BASELINE item 8)
CMD_ARENA = 1
# generic AO look (acts only while the "ao" pass row is on; default off): the game declares no camera, so near=1; radius 3
AO = fov=45,near=1,radius=3
# the frame chain at 1920x1080 (the composite and the HUD draw into it); the scene (1536x864) reaches it in one upscale
# at the game's composite (pass rule scene_up, runtime/port.c)
UI_TARGETS = 1920x1080
# the game size ladder is the console size alone: the forced stage sizes (runtime/hooks.tsv field_writer rows) go through the
# game size pick, so the Heavy scene size row applies
GAME_SIZES = 1920x1080*
# the Aspect row offers crop and zoom (scene / UI split verified at 4:3, 3:2, 16:10, 21:9 in gameplay); a 3D game
ASPECT_CROP = 1
ASPECT_CROP_MAX = 1

# fps_target auto keeps 60 with the catch-up clock (the clock keeps game speed below it): without it auto steps to 30
# and stays (12-02 B60; gate pm1-r1 12-14: rock5 41 -> 30 fps, tiny 45.7 -> 30 fps)
FPS_NATIVE_FLOOR = 1

[hos]
# the intro movie the player may skip
MOVIE_SKIP = movie/opening.webm

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = shroom
game = CTOAD
use = sys-host-movie imgui

[launcher]
# The port launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app's unit code (ports-in-monorepo U2): launchers run nxglue --port ctoad
port = ctoad
title = Valiant Fungus
comment = Recompiled port (bring your own game files)
gamedir = ctoad
