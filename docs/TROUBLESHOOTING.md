# Troubleshooting

This page lists the problems players run into most often. Each entry gives what you see, why it happens and what to do.
Messages are quoted as nxglue prints them. A part in `<angle brackets>` is filled in at run time (a folder, a version,
a device name).

If your problem is not here, see [Reporting a problem](#reporting-a-problem) at the end.

- [First: find the message](#first-find-the-message)
- [nxglue does not start](#nxglue-does-not-start)
- [Adding a game](#adding-a-game)
- [Setting up a game (the first start)](#setting-up-a-game-the-first-start)
- [Graphics](#graphics)
- [Sound](#sound)
- [Controllers and the in-game menu](#controllers-and-the-in-game-menu)
- [Game videos](#game-videos)
- [Mods](#mods)
- [Reporting a problem](#reporting-a-problem)

## First: find the message

nxglue always says why it stopped. Where you see it depends on how you started it:

- **On screen.** Problems with the game files and the first setup appear on nxglue's own setup screens. A fatal error
  also opens a message box with the last `FATAL:` line.
- **In a terminal.** Start `nxglue` from a terminal and the same text is printed there.
- **In the log file.** When nxglue is started from a menu or launcher (not a terminal), it writes a log file in the
  `logs/` folder of the game's data folder. The previous run's log is kept next to it with `.1` added to its name.
  Near the top of the log, a line `[paths] data: <folder> (<why>)` names the data folder. Set `NXGLUE_LOG_FILE=1` to get
  the log file from a terminal start as well, or `NXGLUE_LOG_FILE=<path>` to write it somewhere else.

Where the data folders are:

- The game list keeps its list of added games in `~/.config/nxglue/games.tsv` (or `$XDG_CONFIG_HOME/nxglue`; the
  `--library <dir>` option changes it). Games started from the list keep their saves, settings, caches and logs in
  `~/.config/nxglue/list/games/<port name>/`.
- A per-game launcher, or `nxglue --port <port name>` on its own, uses a folder next to the app (in the tarball's
  folder, or next to the AppImage file). If that can't be written, nxglue uses a folder in `~/.local/share/` instead.
- `--data-root <dir>` sets the folder for one run. `NXGLUE_DATA_ROOT=<dir>` does the same from the environment.

**Exit codes.** When nxglue runs without a screen (a script, or a launcher that keeps only the log), the exit code says
what went wrong:

| Code | Meaning |
|---|---|
| 0 | You quit a game that ran. |
| 1 | A fatal error: the `FATAL:` line says which. |
| 2 | Wrong app or wrong port: the game is a version this app does not play, the port name is unknown, or a part of the app is from another nxglue version. |
| 3 | The game files are missing or wrong (no folder, no `exefs/`, another game or version). |
| 4 | The game files are fine, but the game's code for this app version has not been built yet. |
| 5 | The data folder can't be made or written. |

**Checking a launcher.** Every launcher made by nxglue has a self-check that starts no game: run
`<launcher> --check`. It checks the app, its settings file, that the data and log folders can be written, that Vulkan
sees the intended GPU and that a window can be opened on this display. Its last line is one of:

- `launcher-check OK`: all is right.
- `launcher-check FAIL <reason>`: the reason names what is wrong; the lines above it give the detail.
- `launcher-check NODISPLAY <reason>`: the launcher is right, but there is no display to open a window on right now (no
  desktop session, or the screen is off or not connected). Start it again from the device's own menu with the screen
  on.

## nxglue does not start

**`FATAL: <app> needs a CPU with AVX2 (Intel Haswell / 2013 or newer, AMD Excavator / Zen or newer).`**

- Why: the games' code is built for x86_64 CPUs with AVX2, FMA and BMI2. Older CPUs (and pre-2021 Pentium, Celeron and
  Atom chips) lack them.
- Fix: none on this computer. nxglue needs a CPU with AVX2; see "Supported hardware" in the README.

**On arm64, the app stops at once with `Illegal instruction`.**

- Why: nxglue needs an ARMv8.2 or newer CPU (for example Cortex-A55 or A76). It does not check this itself.
- Fix: none on this device.

**`<app> can't write to its data folder:` followed by a folder name (also in a message box).** Exit code 5.

- Why: the data folder can't be made or written, for example because the app was unpacked into a system folder, onto
  a read-only card, or into a folder owned by another user.
- Fix: move the app into a folder you can write to, or give it one with `--data-root <dir>`.

**`nxglue: no folder for the game list (--library <dir>)`**

- Why: the game list's folder (`~/.config/nxglue` by default) can't be made, for example when `HOME` is not set.
- Fix: give it a folder you can write to with `--library <dir>`.

**`<app>: this app has no port of that code: <name>.`** followed by `Ports in this app:` and a list.

- Why: the name after `--port` is not one of this app's ports. Port names can change between versions; a launcher made
  by an older version may use an old name.
- Fix: use a name from the list. Start `nxglue` with no arguments and use Add to the system menu (or
  `nxglue --write-launchers board|desktop`) to make the launchers again.

**`<app>: this app holds more than one port: name one with --port <code>.`**

- Why: the app was started with options or a folder but without `--port`, and it could not tell which game to start.
- Fix: start `nxglue` with no arguments and use the game list, or name the port with `--port`.

**`<app>: the game folder holds another port's game: <name>.`** followed by
**`The game in <folder> is <game>'s: start it with that port's launcher (--port <name>).`**

- Why: the launcher and the game folder belong to different games.
- Fix: use the port name the message gives, or point the launcher at the right folder.

**`<app>: port unit <name> was built for another nxglue library version`**

- Why: parts of two different nxglue versions are mixed in one folder, for example after unpacking a new version over
  an old one.
- Fix: unpack the new version into an empty folder. Your saves and settings are in the data folder, not in the app's
  own files; see [First: find the message](#first-find-the-message) for where.

## Adding a game

Start `nxglue` with no arguments, choose Add game and pick your game: either the folder that holds the game's `exefs/`
and `romfs/` folders (nxglue also looks up to three folder levels below the one you pick), or a game file. nxglue
identifies the game by its own title ID and build, so the folder and file names do not matter. From a terminal,
`nxglue --add-game <path>` does the same and prints the same text; when it fails it ends with
`nxglue: add-game <path>: not added (<reason>)`.

**"No game files here"** / "Choose the folder that holds exefs/ (main, main.npdm) and romfs/, or a game file."
(reason: `no game files`)

- Why: there is no `exefs/` folder in the folder you picked or up to three levels below it.
- Fix: pick the folder of the extracted game itself, the one that holds `exefs/` and `romfs/`.

**"Nothing is there now"** (reason: `no game files`)

- Why: the path does not exist, for example a card or drive that is no longer mounted.
- Fix: insert or mount the drive and try again.

**"This app does not play that game"** / "Found title `<title ID>`: no port in this app plays it." (reason:
`unsupported game`)

- Why: nxglue only plays the games in the README's list, each with its own port.
- Fix: compare the title ID with the list in the README. ports/GAMES.md lists planned games.

**"Only the update?"** / "This looks like an update or add-on (title `<title ID>`), not the base game. Choose the base
game's files." (reason: `update only`)

- Why: the folder holds an update or downloadable content, not the game.
- Fix: pick the base game's folder. If your tools extract the base game and its update together into one folder, pick
  that folder.

**"Another version of `<game>`"** / "Found main build `<build ID>`." / "`<game>` plays version `<version>`. Put that
version's update with the game (or dump it again with it), then add it again." (reason: `wrong version`)

- Why: each port plays one version of its game (the "Supported version" column of the README's list). Your dump is
  another one, usually the version on the cartridge without its update, or a newer update.
- Fix: update the game on your console to the version listed, dump it again with that update applied, and add it
  again.

**"These game files are damaged"** / "exefs/main.npdm is missing or can't be read. Extract the whole game again." or
"exefs/main is missing or is not a game program. Extract the whole game again." (reason: `damaged or incomplete dump`)

**"Some game files are missing"** / "Missing: `<files>`. Extract the whole game again." (reason:
`damaged or incomplete dump`)

- Why: the extraction stopped part way, or only some of the files were copied.
- Fix: extract or copy the whole game again from your own dump.

**"This folder can't be read"**, or **"Cannot open that folder"** / "Check its permissions (or the app's folder access)
and try again."

- Fix: make the folder readable by your user (on a handheld, check that the card is mounted).

**"This is a packaged copy"** / "Extract it first with your own tools and keys, then choose the folder," / "or install
the game-file plug-in next to this app (plugins folder) to play it as it is." (reason: `game file not readable`)

- Why: you picked an NSP or XCI game file, and no game-file plug-in was found. The plug-in ships with the app; nxglue
  looks for it in a `plugins/` folder next to the app (or next to the AppImage file), next to the app itself, and in
  the data folder's `plugins/`.
- Fix: keep the app's `plugins/` folder next to it, or extract the game into folders with your own tools and add the
  folder instead (an extracted game needs no keys).

**"Your console's keys are needed"** / "This game file needs `<file>`." / "Put it beside the game file or in your
emulator's keys folder, then try again."

- Why: NSP and XCI files are encrypted. Reading them needs the keys from your own console.
- Fix: put your own keys file where the message says. nxglue never ships, downloads or asks for keys, and nobody in
  this project can give them to you.

**"This game file can't be used"** followed by the plug-in's own reason.

- Fix: do what the reason says, or extract the game into folders and add the folder instead.

## Setting up a game (the first start)

The first time a game starts, nxglue builds the game's code for your machine from your dump. The setup screen shows
"Ready to set up `<game>`" with an estimate of the time and disk space, then the progress. This takes a while once
(longer on a handheld), and again after an nxglue update that changes the game code. Your saves are kept.

**"Not enough free space"** / "`<n>` GB free on the drive of `<folder>`, the build needs `<n>` GB"

- Fix: free space on that drive, or move the data folder to a bigger drive (`--data-root <dir>`).

**"Cannot build the game on this device"** / "`<n>` MB free memory, the build needs `<n>` MB" / "Install the builder
folder (builder/ or ports/.nxbuilder/) and try again."

- Why: the build needs more free memory than the device has right now.
- Fix: close other programs (on a handheld, also any background services you added) and try again. A device with less
  memory in total than the build needs can't build that game.

**"Cannot build the game on this device"** / "the build tool is not installed." / "Install the builder folder
(builder/ or ports/.nxbuilder/) and try again."

- Why: the build tool that ships with the app is missing, usually because only the app file was copied, not its
  whole folder.
- Fix: unpack the whole download again, keeping its folders together (on a handheld, the `ports/.nxbuilder/` folder
  next to the launchers).

**"Setup failed"** with a one-line reason and "Try again, or open the details (X/Tab) for the log."

- Fix: choose Try again; finished work is kept. If it fails the same way again, open the details (X, or Tab on a
  keyboard): they show the step, the reason and the path of the build log. Include that log when you report it.

**"Setup was interrupted"** / "It got to `<n>` %. Continue where it stopped?"

- Why: the device was switched off, or the app was closed, during the build. Finished work is kept.
- Fix: continue. It also continues by itself after a few seconds.

**"`<game>` needs its game code rebuilt"** / "This app version needs new game code. Your game files and saves are
kept."

- Why: you updated nxglue and the new version changes the game's code. This is expected after an update.
- Fix: let it build.

**"Game files not found"** / "They were at `<folder>`" / "Insert the drive or card that holds them, or choose where
they are now."

- Why: the game was added from a card, a USB drive or a network folder that is no longer there.
- Fix: insert or mount it, or choose the new place.

**"Setup is running in another window"**

- Why: the same game is already being set up by another nxglue window.
- Fix: wait for that one to finish, or close it.

## Graphics

nxglue draws with Vulkan. It needs a Vulkan graphics driver with certain features; Vulkan 1.2 is enough when the driver
has them. At start it checks every GPU and names what is missing. These checks end with a `FATAL:` line.

**`FATAL: no Vulkan driver found: vkCreateInstance returned <error>; the Vulkan loader found no installed GPU driver that works`**

**`FATAL: no Vulkan device: the Vulkan loader lists no GPU (no Vulkan-capable GPU driver is installed, or the installed one does not support this GPU)`**

- Why: no Vulkan driver for your GPU is installed, or the one installed does not support it.
- Fix: install your distribution's Vulkan driver: Mesa's (RADV for AMD, ANV for Intel, Turnip for Adreno, PanVK for
  Mali) or your GPU maker's. `vulkaninfo --summary` (from the `vulkan-tools` package) should list your GPU before
  nxglue can use it.

**`FATAL: no usable Vulkan device: gpu <n> <GPU> (driver <driver>, version <version>): missing <features>`**

- Why: the driver works, but lacks features nxglue needs. The message names them. Older drivers are the usual cause.
- Fix: update the graphics driver (on a PC, a newer Mesa; Mesa 25.3 or newer is recommended).
- On RK3588 handhelds and boards with ROCKNIX: the Mali driver in ROCKNIX's RK3588 release of December 2026 is too old
  and fails with `missing VK_KHR_dynamic_rendering, VK_KHR_synchronization2, VK_EXT_extended_dynamic_state,
  VK_EXT_extended_dynamic_state2`. A newer Mali driver (ROCKNIX's development branch moves to one), or the open MaliSX2
  Vulkan driver, has these features. MaliSX2 has been tested with nxglue on a newer Mali kernel driver than ROCKNIX's current
  release ships; on the release's own kernel it has not been checked yet. [ROCKNIX-MALI.md](ROCKNIX-MALI.md) says
  which ROCKNIX builds work, how to install MaliSX2 and how to check which driver nxglue uses.

**`FATAL: no Vulkan device has a graphics + compute (+ present) queue`**

- Why: the GPU can't draw to this display through Vulkan, for example under some remote desktops or virtual machines.
- Fix: run nxglue on the device's own display.

**`FATAL: window: <reason>`**, or a launcher check ending in `launcher-check NODISPLAY`

- Why: no window could be opened: no desktop session, the screen is off, or (over SSH) the display is not set.
- Fix: start the game from the device itself with its screen on.

**The game runs on the wrong GPU (a laptop or PC with two).**

- nxglue picks a discrete GPU before an integrated one. To choose, open the in-game menu (L3+R3) and change `gpu` on
  the Display page (it applies at the next start), or set `NXGLUE_GPU` for one run: a number, part of the GPU's name
  (`radeon`, `intel`, `2060`), `discrete` or `integrated`. The log's `[vk] gpu <n>:` lines list the GPUs nxglue sees.

**RK3588 devices: the game runs, but slowly, on PanVK.**

- PanVK (Mesa's open driver for Mali, used on Batocera and other OSes with the mainline Linux kernel) works with nxglue
  but is too slow for full speed on RK3588. RK3588 devices play best on an OS with Arm's Mali kernel driver (ROCKNIX on
  the Rockchip vendor kernel) and a Mali Vulkan driver that passes the check above.

**The game is slow or stutters.**

- The first minutes in a new area can stutter while shaders are prepared for your GPU; they are kept in the data
  folder's `cache/` for later runs. Do not delete it.
- On a handheld or integrated GPU, keep `resolution` at `auto` (the game's console size) and `fps_target` at `auto`;
  `auto` already lowers the frame rate one step when the GPU can't keep up.
- Settings that raise the cost (a higher `resolution`, `quality_preset`, ambient occlusion) are on the in-game menu's
  Display and Graphics pages.

## Sound

**Sound comes out of the wrong device (for example the controller's headphone jack, or the board's speaker instead of
the TV).**

- By default nxglue plays sound on the display that shows the game (its HDMI or DisplayPort audio), and on the
  system's default output when that display has no audio. A controller that adds its own sound card (for example a
  DualShock 4 over USB) can become the system default on some handheld OSes; nxglue still follows the display.
- To choose a device, open the in-game menu (L3+R3), Audio page, `audio_device`. `system` follows the system's default
  output. A chosen device that is later unplugged falls back to the display rule.

**No sound at all.**

- Look in the log for a line ending in `real-time pacing, silent`, for example
  `[audio] output: back end <name> found no driver (<list>): real-time pacing, silent`. It means no sound system
  (PipeWire, PulseAudio, ALSA) could be opened. The game still runs at the right speed, without sound.
- Fix: check that your system's sound works in another program, that `volume` in the in-game menu is not 0, and that
  `audio_device` names a device that exists (or set it back to empty).

## Controllers and the in-game menu

**How do I open the in-game menu?** Press L3 and R3 together (both sticks), hold Start, or press the Guide/Home
button. On a keyboard, F1. Select/Back + Start does not open it: on ROCKNIX and Batocera that chord quits the game.

**My controller does nothing.**

- nxglue does not tie the game to one controller: any connected controller drives player 1, and the keyboard always
  works too. A controller connected while the game runs is picked up at once.
- If no controller works, check that the system sees it in another program (a handheld's built-in controls show up
  as a controller). nxglue's own controller settings are on the in-game menu's Controls page.

**Two players.** By default (`players` = `single`) every controller drives player 1. Set `players` to `multi` (in the
game's settings file, the `.ini` in its data folder; it applies at the next start) for one controller per player.

**The button pictures in the game do not match my controller.** Change `button_prompts` in the in-game menu (System
page; it applies at the next start). `auto` follows the controller in use.

**The sticks drift or feel dead.** `stick_deadzone` (Controls page) sets how much of a stick's travel counts as rest.

## Game videos

**The game's videos are skipped, or show nothing.**

- nxglue plays the games' videos with FFmpeg. The app brings its own copy, and also uses your system's FFmpeg when it
  can decode the videos in hardware.
- Look in the log for lines starting `[movie] ffmpeg:`. `[movie] cannot open <file>: no FFmpeg` means no usable FFmpeg
  was found: unpack the whole download again, keeping its folders together (the bundled FFmpeg is in them), or install
  FFmpeg from your distribution.

## Mods

**The game crashes after adding a mod.** When mods are on, the error message adds: "Mods are on. If this started
with a new mod, move it out of the mods folder: mods made for a later version of the game can crash this one."

- Fix: move the newest mod out of the data folder's `mods/` folder and start again. docs/MODDING.md says what mods can
  do.

## Reporting a problem

Open an issue on this repository with:

- the nxglue version (`nxglue --version`),
- your device, OS, GPU and graphics driver (the log's `[vk] gpu <n>:` line has the GPU and driver),
- which game and version, and what you did,
- the log file from the `logs/` folder (see [First: find the message](#first-find-the-message)), and for a launcher,
  the output of `<launcher> --check`.

Never attach keys, dumps, game files, saves or screenshots of copyrighted game material, and do not ask for them. The log holds no game data. It does hold folder names from your computer; edit them out if you
want.
