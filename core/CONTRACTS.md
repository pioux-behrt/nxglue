# nxglue core contracts
# nxglue core contracts (r4 PROPOSED 2026-12-06: section 8.5 the movie transcode phase in the setup binder (sys-host 4.14.2, weak, typed cache folder), no NXGLUE_CORE_ABI step; r3 PROPOSED 2026-11-29: section 8.5 the AAA theme's loading loop in the setup binder, chosen by gfx-host's theme setting (HOST_ABI >= 32, SYSHOST_MOVIE_VERSION 3, weak; core/themes/themes.tsv), no NXGLUE_CORE_ABI step; r2 PROPOSED 2026-11-22: section 8.6 text entry, the binder nxglue_text.h, no NXGLUE_CORE_ABI step; r1, 2026-11-18: stage 1, the window, the event loop and the quit sequence, plus the binders; NXGLUE_CORE_ABI 1; not frozen until v0.3.0)

The window, the event loop and the quit sequence (`libnxglue.a`), plus the binders in `core/binders/` (section 8), their tests and the symbol audit (section 7). The framework's own rules (layers, versions) are in the top-level `CONTRACTS.md`; each module keeps its own.

This document is for someone who writes tests from it, `include/nxglue.h` and the binder headers alone. Where this document and other
prose differ, this document is the contract and the prose is a bug. In cross-repo text it is "nxglue CONTRACTS".
It describes the present; its history is in git and CHANGELOG. The test that holds each rule is named in brackets.

## 0. Common rules

- C11, MIT. One static library, `libnxglue.a`. It needs SDL3 (headers to build, the port links SDL3), libc and
  libpthread, nothing else [symbol-audit].
- Every public struct starts with `uint32_t size`. A reader checks optional fields with `NXGLUE_HAS(s, T, field)`.
  A struct from an older, shorter header is accepted: the fields it lacks read as 0 / NULL [t_short_hooks].
- The library version is `NXGLUE_ABI` (top-level CONTRACTS 3): it steps when a struct or call changes meaning; a field
  added at the end of a size-gated struct or a new call does not step it. `make abi-check` holds the layouts (`tests/abi/layout_lp64.txt`).
- One instance per process: a process has one main thread and one window. State is process-global.
- nxglue installs no signal handler and no `atexit` handler, and reads no environment variable [seam-check]. Signals
  and the quit flag are the platform layer's (sys-host); settings and their environment names are the port's.

## 1. Dependencies (the graph has no cycle)

```
port ──> nxglue ──> SDL3
  │         ▲ hooks (function pointers the port sets; binders fill them)
  ├──> gfx-host    (graphics; menu; draws every screen)
  ├──> sys-host    (platform layer: signals, quit flag, terminate; services)
  └──> input-host  (devices; its SDL back end takes the loop's events)
```

- The library core (`src/`, `include/`: `nxglue.h`, `nxglue_testing.h`) includes SDL3 and the C library only. It
  never includes a header of gfx-host, sys-host, input-host or net-host, nor a binder, and none of the modules
  includes nxglue's [seam-check, tools/layers.tsv]. `libnxglue.a` references no module symbol: `nm -u` over the archive
  names none, and the whole archive links with `-Wl,--no-undefined` against SDL3, libc and libpthread alone
  [symbol-audit]. The core is link-independent: a port that uses no module still links it.
- A module is reached through a hook the port sets. The binders (`binders/nxglue_gfxhost.h`, `nxglue_syshost.h`,
  `nxglue_inputhost.h`, `nxglue_menu.h`) fill those hooks. They are header-only (every function `static inline`, no
  source file beside them), compiled in the port's own file, and each names only its own module's headers; the menu
  binder joins two (input-host through `nxglue_inputhost.h`, and gfx-host's `gfxhost_menu.h`) [seam-check]. They
  compile against the modules' own headers as C11 (host, aarch64, mingw-w64) and C++17 [cross-check], and their
  behaviour is tested with the module calls stubbed [t_binders]. A binder is not part of `libnxglue.a` and has no ABI
  of its own: it is compiled against the module headers of the same library version.
- Port include path: `-I<nxglue>/core/include -I<nxglue>/core/binders` plus each bound module's include dir.
- Stage 6 (kernel, IPC, loader; `Cpu`-coupled) will be a second library of this repo, `libnxglue_rt.a`, with its
  own header and version. It may depend on guest-lifter and on `libnxglue.a`; `libnxglue.a` never depends on it.

## 2. Lifecycle

| call | pre | result | thread |
|---|---|---|---|
| `nxglue_init(cfg)` | first call; `cfg->size` covers at least `hooks.size`; `cfg->abi == NXGLUE_ABI`; `cfg->reserved == 0`, `hooks.reserved == 0`, `hooks.size >= 8` | `OK`; `E_ARG` otherwise; `E_STATE` on a second call. Copies everything (the name too). 0 in `wait_ms`, `drain_ms`, `quit_watchdog_ms` means 16, 16, 2000 [t_init_checks] | any |
| `nxglue_window_open(win)` | after init | `OK` and the window exists; `E_STATE` before init; `E_SDL` with `nxglue_error()` set; `E_ARG` for a short `win`. A second call is `OK` and changes nothing. `win` NULL: 1280 x 720, no flags. Starts SDL video and, unless `NXGLUE_WIN_NO_GAMEPAD`, the gamepad subsystem; sets `SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1`. `FULLSCREEN` is ignored with `HIDDEN` [t_window] | main |
| `nxglue_run()` | window open | runs the loop (4); returns a nonzero `reboot_requested` value; -1 without init / window [t_init_checks] | main |
| `nxglue_quit(why)` | after init (before: no effect [t_quit_before_init]) | section 5 | any |

The port calls `nxglue_init` first thing in `main` (after its platform init), so every later quit request has a
path. The window comes later, when the settings that size it are loaded.

## 3. Threads

- Main thread: `nxglue_window_open`, `nxglue_run`, `nxglue_idle_pump`, `nxglue_focused`. Every hook except `frame`,
  `log` and the quit hooks runs here, inside `nxglue_run`.
- `frame` runs on the thread that calls `nxglue_presented` (the presenting thread) [t_frame_hook].
- The quit hooks and `terminate` run on the thread that called `nxglue_quit` first, or (`terminate` only) on the
  watchdog thread. `log` runs on any thread.
- Any thread: `nxglue_quit`, `nxglue_quitting`, `nxglue_request_fullscreen`, `nxglue_presented`, `nxglue_stats`,
  `nxglue_pixel_size`, `nxglue_refresh_hz` (the last two: once the window is open).
- The game's threads and the renderer's are not nxglue's in stage 1: nxglue never starts, stops or waits for them.

## 4. The loop

One round of `nxglue_run`, in this order:
1. `reboot_requested`: nonzero returns it.
2. `tick(focused)`.
3. One wait of at most `wait_ms` for an event.
4. The drain (4.1), each event through 4.2.
5. `menu_quit`: true logs `quit from the menu` and runs `nxglue_quit("menu")` [t_quit_menu].
6. `quit_requested`: true runs `nxglue_quit("signal")`.
7. A pending `nxglue_request_fullscreen` is applied (not on a `HIDDEN` window), then `window_requests(window)`.

### 4.1 The bounded drain
- After the wait returned an event, queued events are handled for at most `drain_ms`, measured from the end of the
  wait; then the round goes on to step 5 even if events are still queued. A round therefore lasts at most
  `wait_ms + drain_ms` plus one event's handling plus the hooks of steps 5 to 7 [t_drain_bound_flood,
  t_drain_bound_config, t_flood_rounds_turn].
- `quit_requested` is asked after every event: true ends the drain at that event [t_quit_flag_in_flood: not one
  event more]. With an empty queue the flag is seen within `wait_ms` [t_quit_flag_idle].
- A queue that empties inside the bound ends the drain normally (`drains_cut` does not count it)
  [t_drain_empties_queue].
- Why: a controller that streams reports keeps the queue non-empty; a drain that runs "while there are events"
  never reaches steps 5 to 7 (2026-11-16 exit-hang study) [t_flood_sigint_quits].

### 4.2 One event
`tick(focused)`, then: `SDL_EVENT_QUIT` runs `nxglue_quit("window closed")` and nothing else [t_quit_window_closed:
the filter is not asked]. Otherwise `event_filter` (true: dropped), `menu_event` (true: taken), `window_event` (window
and display events only), `input_event`, `hotplug` (gamepad added / removed only, after `input_event`)
[t_hook_order, t_filter_drops, t_menu_takes].

### 4.3 Hooks must not block
`quit_requested`, `menu_quit`, `reboot_requested` and `tick` are called up to once per event. A hook that blocks
breaks the bound of 4.1; nxglue does not police it.

### 4.4 The idle pump
`nxglue_idle_pump()` (main thread, outside `nxglue_run`): takes queued events for at most `drain_ms` without giving
them to the input, menu or window hooks; `SDL_EVENT_QUIT` runs `nxglue_quit("window closed")`; `quit_requested` true
runs `nxglue_quit("signal")` [t_idle_pump, t_flood_sigint_quits_idle_pump].

## 5. Quit

`nxglue_quit(why)`: the first call logs `quit (<why>): saving settings, closing the host library, ending the
process`, starts the watchdog, then runs `quit_save`, `sync()` (not on Windows), `quit_stop_outputs`, `quit_backend`,
logs `quit: done in <n> ms`, flushes stdio and calls `terminate` (NULL: `_exit(0)`). It does not return
[t_quit_once: order S, O, B]. A later call from any thread returns at once and runs nothing.
- The watchdog: `quit_watchdog_ms` of real time after the first call, if the process still runs, it logs `quit: a
  step did not finish in <n> ms, ending the process` and calls `terminate` from its own thread [t_quit_watchdog].
- No `atexit` handler and no static destructor runs after a quit with the default `terminate`
  [t_quit_default_terminate]. A port's `terminate` must keep that (graphics drivers crash in their destructors).
- A second signal ending the process at once is the signal handler's business (sys-host), not nxglue's.
- The log lines above are stable text: gate scripts read them.

## 6. Window helpers

- `nxglue_pixel_size`: SDL's pixel size; for a fullscreen window within 2 pixels of the display's largest
  density-1 fullscreen mode, exactly that mode's size, and the call returns true. Not fullscreen: SDL's answer,
  false [t_window]. Hardware check of the snap: UNVERIFIED in this repo (it is the code of gfx-host
  `prop/main/fullscreen-size` a8d0298). The snap is nxglue's once ports use nxglue; gfx-host's own copy
  goes in a module series then, and a port on nxglue gets the snapped size through `nxglue_gfxhost_window`'s
  `pixel_size`.
- `nxglue_refresh_hz`: the window's display's rate; 60.0 when SDL does not know.
- `nxglue_vk_instance_extensions`, `nxglue_vk_create_surface`, `nxglue_save_png` (RGBA8, [t_save_png]): SDL's,
  in the shapes a Vulkan presenter's window table asks for. 64-bit targets only (the surface handle is passed in a
  `uint64_t`).
- `nxglue_request_fullscreen(on)`: any thread; applied at step 7 of the next round.

## 7. Tests (G0, `make test`)

| target | what | needs |
|---|---|---|
| `test-unit` | `t_loop` (10), `t_quit` (9): fake event source and clock, no window | nothing |
| `test-sdl` | `t_sdl` (5): SDL's dummy video driver; a thread floods the queue, SIGINT must end the process in < 250 ms | SDL3 |
| `test-binders` | `binders/tests/t_binders` (9): the gfx-host, input-host, menu and button-prompt binders with the module calls stubbed: hook chaining, the quit order, the window table, consumed events, the focus rule, the frame feed, the menu's quit and mask, the button facts | gfx-host + input-host + sys-host headers (skipped, and says so, without them) |
| `abi-check` | struct layouts against the golden | - |
| `seam-check` | section 1's include rule; binders header-only and `static inline`; no signal / `atexit` handler, no environment | - |
| `cross-check` | compile-only: the core for aarch64 Linux and Windows (zig cc -target x86_64-windows-gnu, `NXGLUE_WINCC` of shared/toolchain.mk); every binder against the modules' headers (`GFXHOST_INC`, `INPUTHOST_INC`, `SYSHOST_INC`; default `../modules/<m>/include`) as C11 host / aarch64 / x86_64-windows-gnu and C++17, alone and all together. A binder whose module header is missing is skipped by name (today: sys-host, whose `syshost_plat.h` comes with the platform-layer series). macOS is not checked | toolchains |
| `symbol-audit` | `nm -u libnxglue.a` names no module symbol; the whole archive links against SDL3 + libc + libpthread only | - |

`nxglue_testing.h` (the fake source, no-window mode, reset) is for tests only and is outside the library ABI.

## 8. The binders

Common to all four: each `nxglue_<m>_bind(&cfg.hooks, ...)` runs before `nxglue_init` (nxglue copies the hooks
there) and after the port set its own hooks. A hook the port set before is kept and runs after the binder's part
(menu_quit and quit_requested: either one true is a quit [t_syshost_quit_chain]); `terminate` is single-owner: a port's own
hook replaces the binder's and the binder's never runs after it (two hooks that each end the process cannot chain); a second bind changes nothing [t_quit_chain]. Instances that exist only later
are handed in with `nxglue_<m>_set` from any thread; until then the binder does nothing but pass through. A binder's
state is file-static: one file of the port includes it.

### 8.1 gfx-host (`nxglue_gfxhost.h`)
- `nxglue_gfxhost_window(overlay)`: the `GfxhostWindow` for `gfxhost_window_open`, from nxglue's window
  helpers (section 6); the overlay is the port's [t_window_table].
- `nxglue_gfxhost_bind(h)`: `quit_backend` = `gfxhost_quit(NULL)` (process-wide: render thread stopped, GPU idle,
  pipeline cache saved; gfx-host CONTRACTS 1.24), then the port's [t_quit_chain: S, R O, Q P].

### 8.2 input-host (`nxglue_inputhost.h`; `nxglue_inputhost_set(ih)`)
- `input_event`: every event to `inputhost_sdl_event`; the SDL back end is attached at the first tick or event after
  the instance is set, on the loop's thread (not only on an event: the setup screens' own poll takes SDL's start-up
  GAMEPAD_ADDED and a pad nobody opened sends none, so the pads waited for an unplug, 12-10) (a failed attach logs once and leaves the keyboard). An event the library
  consumed (a binding capture) goes no further; the others go to the port's `input_event` [t_input_consumed,
  t_input_no_instance].
- `tick(focused)`: input focus GAME while focused, NONE once it was focused and lost it (the library stops the motors
  and withholds game input); a window that never had the focus stays GAME (headless runs) [t_focus_rule].
- `frame`: `inputhost_frame` on the presenting thread; `quit_stop_outputs`: `inputhost_rumble_stop_all`, then the
  port's [t_quit_chain].

### 8.3 the menu (`nxglue_menu.h`: input-host + gfx-host; `nxglue_menu_set(inst)`)
- Needs `nxglue_inputhost_bind` first and an input-host instance made with `INPUTHOST_CFG_UI_GATE`.
- The feed: `inputhost_ui_state` -> `gfxhost_menu_pad` (buttons masked to the menu pad's bits 0-14, 16, 17; sticks)
  -> `inputhost_ui_result(game, MASK_GAME | OPEN)`, under one lock. It runs once when the back end is attached, after
  each pad event, after a key event that changed the menu's buttons, and for each presented frame before
  `inputhost_frame` (and again after it when that reports `INPUTHOST_FRAME_UI_CHANGED`) [t_frame_feeds, t_menu_mask].
  Without an gfx-host instance the pad passes through unmasked.
- `GFXHOST_MENU_EV_QUIT` makes `menu_quit` true: the loop runs `nxglue_quit("menu")` at step 5 [t_menu_quit].
- The port's `NxglueMenuHooks` (optional): `events(ctx, GFXHOST_MENU_EV_*)` after a feed that had any, and
  `captured(ctx)`: true withholds the game's input while the port's own UI has the controls [t_menu_mask].
  `nxglue_menu_open()` / `nxglue_menu_masked()` read the last feed's answer; `nxglue_menu_feed(ctx)` feeds now.
- Text entry (gfx-host CONTRACTS 1.36, section 8.6): each feed first hands input-host's typed text to an open
  on-screen keyboard (`nxglue_text_pump`), also on a key or text event that changed no button; the tick sets focus
  TEXT while one is up [t_text_route].

### 8.4 button prompts (`nxglue_buttons.h`: input-host + sys-host)
- `nxglue_buttons_facts(ih, layout, out)` fills sys-host's `SyshostButtonFacts` for player 1 from `inputhost_player_info`
  and `inputhost_bind_get` (pad and keyboard tables): device PAD when a pad drives player 1 or a pad family is set
  (input-host `pad_type`), else KEYBOARD; the family mapped one to one (a built-in pad without a family = BUILTIN; no
  letter-layout device fact yet); each layout button control's console control (by its button bit) gets its bound
  position (`INPUTHOST_PADH_*` -> `SYSHOST_BTN_POS_*`; none = -1) and key; a console control the layout lacks keeps
  the console's own position [t_buttons_facts].
- `nxglue_buttons_push(hos, ih, layout)` hands them to `syshost_pl_buttons`; without `ih` or `layout` it calls nothing
  (sys-host keeps its default picture). The port calls it once both instances exist (before the game asks for its
  fonts) and on `INPUTHOST_EV_FAMILY_CHANGED`, `_CAPTURE_DONE`, `_DEVICE_ADDED` / `_REMOVED`. No state, no hook.

### 8.5 the first-launch setup (`nxglue_setup.h`: sys-host's setup engine + gfx-host's screen view)
- `nxglue_setup_settings(flags)`: a static settings list, owner "port", section `[setup]`: `setup_jobs` (Build speed:
  Auto / Quiet / Fastest, restart + setup apply words) and `setup_music` (on by default, setup apply word). The port adds
  it to its aggregator before the ini is read; `NXGLUE_SETUP_LIST_NO_JOBS` leaves out Build speed for a port that binds
  sys-host's own row [t_setup_list].
- `nxglue_setup_run(run)`: opens the engine, has the port open its window (`open_window`, `window`), shows sys-host's
  art behind gfx-host's screen view and plays sys-host's music loop (SDL audio on a worker; `music` = the port's row
  value and no "no audio" knob), and turns SDL keys, mouse, clipboard / drops and every pad into the view's input. Y on
  a pad, Space or F3 toggles the music (`music_changed` saves it). Each engine view is copied into the screen view
  (page id = page << 8 | problem). The done page stays 1.5 s. `shots`: a folder for one screenshot per new page
  (tests). Returns `SYSHOST_SETUP_T_BOOT` or `_T_QUIT`, < 0 when the engine did not open [t_setup_copy, t_setup_run].
- Settings after setup: the options page writes through the aggregator's lists, so the values are live there. A port
  that took a settings snapshot before setup (gfx-host's `GFXHOST_*` lookups happen in a constructor) saves its ini
  and takes the snapshot again before the game boots (the port's own reload call). No core state, no ABI.
- `nxglue_setup_boot(game, run, dump_arg, out)` (dup-fix B2 3d, 11-21): the port's side in one call. The port gives
  its facts (`NxglueSetupGame`: title, build ids, romfs marker / floor, data folder, library name, GAMELIB_ID, hints,
  its own CALL phases before the code) and its hooks (`run`: its port / cfg are ignored). The binder adds the game code
  phase (EXEC `{builder}/bin/gamebuild --profile <profile> ... --progress {progress} --builder {builder}`: `{progress}` = a pipe the engine makes in the work folder per run (shared/plat nxplat_pipe_named; windows-android plan P3), PH_CODE |
  PH_RESUMABLE; profile default `<exe folder>/gamebuild.profile`), the builder folders (the port's `builder`, then
  `<exe>/builder`, `<exe>/../.nxbuilder`, `<exe>/../../.nxbuilder`: setup S5b's shared ports/.nxbuilder/) and the target
  triple, runs `syshost_setup_check`, the screens when not READY and the check again. Returns 1 (boot from
  `out->dump_dir`, load `out->lib`; `out->screens` says whether to save the ini and re-read settings), 0 (quit / not
  ready), `SYSHOST_SETUP_E_INVALID`. `nxglue_setup_dump()` is the dump in use for the port's own phases. No port carries
  its own build code (the in-process gamebuild.c copies go). POSIX only, as the engine [t_setup_boot].
- The movie transcode phase (r4 PROPOSED 12-06, movie-transcode; sys-host CONTRACTS 4.14.2): when the port links
  libsyshost_movie.a (weak calls, as the loading loop), the binder adds a CALL phase `movies` "Preparing movies for this
  PC" after the game code, with its cache `<data_dir>/movie-transcode`, and hands that folder to the movie HLE as a typed
  value (`syshost_movie_transcode_use`; never the environment, owner 12-06). `needed()` runs
  `syshost_movie_transcode_plan` once per dump, only while the dump is known (the setup screens), and only for a dump
  with a `romfs/` folder: a plain boot never probes FFmpeg. `run()` maps progress / cancel / log to the engine's io;
  cancelled -> `SYSHOST_SETUP_E_CANCELLED`, a failure -> `SYSHOST_SETUP_E_FAILED`. The port's `hints.seconds` gets one
  more entry (120 s) for it. No NXGLUE_CORE_ABI step [t_setup_boot, t_setup_movies].

- `nxglue_gamedata_require(q, out)` (H8, 11-22: a port that cannot find its game data does not exit 0):
  the port's one call before the boot. 0 = boot from `out`; else it returns the process exit code: sys-host's
  `SYSHOST_EXIT_NO_GAMEDATA` 3 (the files are missing or wrong) or `SYSHOST_EXIT_NO_GAMECODE` 4 (the files are fine, the
  game code is not). `q->code_ready` (ports whose game code comes with the app) is asked after
  `syshost_setup_explain` says the folder is fine; without it the engine's own check (journal, `<lib>.id`) decides. Not
  ready: the setup screens (`nxglue_setup_boot`) when the port gave `run->inst` and a display opens (SDL video init),
  else, and with `NXGLUE_SETUP_HEADLESS=1` or `NXGLUE_GAMEDATA_F_NO_SCREENS`, the problem page's text on stderr
  (`[setup] <game> cannot start: <title>`, `[setup] | <body>` lines, the folders, the `NXGLUE_DATA_ROOT` / `--dump` hint,
  `[setup] no setup screen (<reason>): exit <code>`). A player who quits the screens before the game can start gets the
  same text and code [t_binder_setup t_gamedata_require].
- `nxglue_paths_require(c, show)` (H8): `syshost_paths_init` (sys-host 4.16) for the port, first thing after
  `syshost_plat_init`. 0 = the data root is set; else the exit code: `SYSHOST_EXIT_DATA_ROOT` 5 (the root cannot be made,
  written or entered; its text on stderr and through `show`, the port's show_fatal hook, NULL: stderr only), 1 a bad
  config. No port wraps `syshost_paths_init` itself [t_binder_setup t_paths_require].

- **Theme.** The theme is the user's theme setting alone: gfx-host's `[video]
  menu_theme` (`gfxhost_screen_theme`: the value the in-game menu draws with), read after the port's
  open_window hook (where the port's aggregator binds the library lists). No port list is read and a port supplies no
  theme file. Pixel (the default): the art only, no loop call. AAA: the library theme pack's loop
  `themes/aaa/loading-loop.webm` (found by `syshost_paths_resource`: beside the executable or in Contents/Resources;
  else the exe folder's path, which then fails to open), `syshost_movie_loop_open(path, 1920, 1080)`, then
  each tick the newest frame to `gfxhost_screen_bg_stream` (a new seq only). The loop calls are WEAK (ELF): a port
  that does not link `libsyshost_movie.a` links unchanged. No player, no file, no FFmpeg, no decoder, an open or a later
  decode failure: exactly one `[setup] theme AAA: ...: the pixel art` line naming the cause, and the art (the
  GfxhostScreenBg art is set in every case).
  The setup music is unchanged in both themes (its own SDL3 stream and `setup_music`, independent of the 22.4 s loop).
  The asset row is `core/themes/themes.tsv` (licence_pending=1; the file is not in git; credits core/themes/CREDITS.md).
  Test: t_binder_setup t_setup_theme.

### 8.6 text entry (`nxglue_text.h`: input-host + gfx-host, input-host rule 6b)
- `nxglue_text_pump(ih, inst)` (any thread): while `gfxhost_text_poll` says OPEN, every `inputhost_text_next` goes to
  `gfxhost_text_feed` (SDL text, the IME's, and Return / Escape / Backspace / Delete as control characters); with no
  keyboard up the queue is left alone. The menu binder runs it first in each feed [t_text_route].
- `nxglue_text_focus(inst, focused, &state)` (main thread, each round): TEXT while a keyboard is up and the window has
  the focus (SDL text input started on `nxglue_window()`, stopped when it closes), else GAME / NONE. With the input
  binder and the menu binder bound, the input binder's tick does this itself (`text_up`) [t_text_route].
- `nxglue_text_entry_plain(title, initial, min, max, flags, out, cap)`: the SDK rows' blocking call
  (`core/rt/binders/nxglue_rt_swkbd.h`): `gfxhost_text_run` with a pump that feeds the menu (pad and text) each turn,
  the answer (OK) or the initial text (cancelled) in `out`. Defined in one file: `NXGLUE_MENU_TEXT_DEFINE` before
  including `nxglue_menu.h`, or `NXGLUE_TEXT_ENTRY_DEFINE(inst, pump)` in a port that feeds the menu with its own glue.

## 9. Outside core

- The pre-boot flow is the setup binder (section 8.5) over sys-host's setup engine and gfx-host's screen view.
- Boot, teardown and reboot of the game are the runtime core, `core/rt` (`libnxglue_rt.a`, core/rt/CONTRACTS.md), and the
  port entry, `core/port` (core/port/CONTRACTS.md).
