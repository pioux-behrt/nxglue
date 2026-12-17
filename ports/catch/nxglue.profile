# nxglue.profile: this port's values for the libraries (shared/profile/README.md; framework CONTRACTS 5). Precedence:
# environment > player (menu, ini) > this file > library default. Installed next to the executable by make.
[port]
prefix = CATCH

[input]
# Button catching (owner 12-02 one-flaw fixes, Brief E; input-host proposal 20261202-virtual-motion). The game aims
# and throws a ball with the controller's motion. "Motion on buttons" (motion_buttons, the player's menu row) is OFF
# by default: the game keeps its own motion controls. On: the right stick tilts the controller (aim) and A flicks it
# forward (throw), for pads without a gyro. A pad's own gyro still works either way.
motion_gestures = flick_forward,tilt
motion_flick_forward = a
motion_tilt = right

[unit]
# the port unit's build values (mk/nxglue-port.mk; owner 12-13: a port has no Makefile, the unit is built only inside the app)
# name: the game code library <name>_game.so and its entry <name>_game_tables; game: the build table's GAME_* tag(s);
# use: the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
name = catch
game = MAIN
use = sys-host-movie imgui

[launcher]
# The port's launcher table (nxglue launcher template, owner 12-07: tools/launcher/gen-launcher.sh -h). Every launcher, the
# package's AppRun and .desktop file are generated from the library template with these values; the port keeps none.
# the app unit code (ports-in-monorepo U2): launchers run nxglue --port catch
port = catch
title = Catch Phrase
comment = Recompiled port (bring your own game files)
gamedir = catch
