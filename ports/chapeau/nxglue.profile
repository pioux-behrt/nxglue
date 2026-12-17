# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = HATTRICK

[nvn]
# the tracer's stop: this game holds ~2 GB more than its first frames
MEM_GROWTH_STOP_MB = 4096
# the game scales its own targets one axis at a time
SCALE_DRS_TARGETS = 1
# command records in host memory: the game records display lists into fixed buffers sized for the driver and calls
# lists in memory it hands out again (PORT-BASELINE item 8)
CMD_ARENA = 1
# dma-heap pools off: every pool in place cost the render thread +0.9 ms (rock5 libmali 11-18)
POOL_DMAHEAP = 0
# Tier C pool lookups (owner 11-16: on only for games with Tier C programs): 11 fragment programs on the gate route,
# 165 in the shader census (main build 3ca12dfaaf9c82da)
POOL_TEXTURES = 1
# Game render sizes (render-scale model): the Resolution row names the scene lines; the pick scales the scene size
# drawView passes on (runtime/hooks.tsv scale_at_patch row), the UI stays full. 1600x900 = docked (the console size); the frame
# buffer is made at 1600x900: nothing larger. One scene fraction per run.
GAME_SIZES = 960x540,1280x720,1600x900*
GAME_SIZE_APPLY = restart
UI_LINES = 1080
# the frame chain (the 1600x900 image the HUD draws into) at the window's size: the scene reaches it in one upscale at
# the game's AA pass (pass rule game_aa, runtime/port.c; scene / UI split S3)
# Qualified (@0x3d/0x25: the AA output and the presented copy; -rt: the chain has no render-target flag, the 1600x900
# scene targets have it) so the split stays on at the Console size too: unqualified, it was off there and the frame went
# scene 1080 -> 1600x900 -> window (two resamples, UI at 900 lines; waste audit W7)
UI_TARGETS = 1600x900@0x3d/0x25-rt
# Hor+ wide screen: in a window wider than 16:9 (Aspect row on fill) the game camera and the layouts widen
# (runtime/hattrick_wide.c reads gfxhost_camera_aspect; the wide-screen rows of tools/game_patches.tsv); never narrower
ASPECT_FILL = wide

[hos]
# the intro movie the player may skip
MOVIE_SKIP = movie/opening.webm

[input]
# Motion moves on buttons (owner 12-02 one-flaw fixes, flawfix Brief F; input-host virtual motion). The game reads the
# controllers' motion for three cap moves: a shake (spin throw, and the underwater spin), a flick up (up throw) and a
# flick down (down throw). "Motion on buttons" (motion_buttons, the player's menu row) is OFF by default. On: the
# controls below make those gestures, for pads without a gyro. Not the right stick press (Look Around) nor D-pad Down
# (Snapshot Mode).
motion_gestures = shake,flick_up,flick_down
motion_shake = lstick
motion_flick_up = up
motion_flick_down = left

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = hattrick
game = ODYSSEY
use = rt rt-bridge guest-lifter gfx-host sys-host sys-host-movie input-host audio-sdl input-sdl imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port chapeau
port = chapeau
title = Hat Trick
comment = Recompiled port (bring your own game files)
gamedir = chapeau
