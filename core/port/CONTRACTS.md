# core/port CONTRACTS

The port entry: the library's `main()` for a port: a declarative `NxgluePort` + an instantiation include, this
archive, and the defaults D1-D13 named below. This file describes the present; its history is in git and CHANGELOG.

## 0. Layers and archives
- `core/port/include/nxglue_port.h`: the struct and the archive's API (this contract). C11 and C++17 clean.
- `core/port/include/nxglue_port_a64.h` (layer `port-binders`): header-only, compiled once in the port's `runtime/port.c`
  after its `NxgluePort`; it defines what has to be in the port's link (guest-lifter's runtime is compiled there): the
  core/rt guest-lifter binder (`NXRT_GUESTLIFTER_DEFINE`; weak definitions, one per unit, the link keeps one), the rtld
  callbacks, the import lookups, the reset-hook section bounds and the port unit `nxglue_unit_<code>` (section 2.4). `main()`
  and the guest window's reservation constructor (priority 101) are not in it: they are the archive's
  `src/app_main.c`, once per app.
  `nxglue_port_a32.h` (the same layer and use): the same entry for AArch32 guests (guest-lifter arch = a32, built with
  its `GUESTLIFTER_RT_CFLAGS`; profile `guest_bits` 32, `NXRT_LAYOUT_A32`): core/rt's A32 binder
  (`NXRT_GUESTLIFTER32_DEFINE`, `nxrt_guestlifter32_cpu_ops`), rtld callbacks over 4-byte init arrays, imports through
  guest-lifter's HLE32 table (`hle32_lookup_impl` / `hle32_register`), `dispatch32_init` at `NXRT_BOOT_KERNEL_READY`,
  `guest_abi` = `SYSHOST_GUEST_ILP32` for both bridges. The width-independent pieces (paths, knob hook, reservation
  constructor, reset bounds, the common half of `NxgluePortLink`) are `nxglue_port_inst.h`, included by both.
- `core/port/include/nxglue_port_nvn.h` (layer `port-binders`): the default gfx-host host table and NVN entry
  points (they need the guest CPU), section 2.1, for both widths; `nxglue_port_a64_nvn.h` / `nxglue_port_a32_nvn.h`
  give each width's call, nested guest call and window-region flags (A32: AAPCS32 slots widened by gfx-host's
  `gfxhost_a32_sigs.h` class per entry point, `GFXHOST_INIT_GUEST_ILP32`, nested call in r0-r3, the guest window not
  write-tracked; bring-up knob `<P>_NVN_STACK_LOG`, read by guest-lifter `tools/a32/nvn_sizes.py`).
- `libnxglue_port.a` (layer `port`): `src/args.c`, `derive.c`, `state.c`, `port.c`, and the defaults `defaults.c`,
  `defaults_nvnset.c`. It includes and is linked with core, core/rt + its bridge, sys-host, gfx-host, its own `config/` (the settings aggregator, `cfg_*`),
  audio-host, input-host (+ its SDL back end and profiles), the core binders (gfxhost, syshost, inputhost, text, menu,
  setup) and SDL3; the port links them anyway (SDK unit `port` adds sys-host, input-host, input-sdl).
  core/rt's own rule (CONTRACTS core/rt 0: `libnxglue_rt.a` links only libc + pthread) holds: the entry is a
  sibling one level up, as the binders and the bridge are.
- `NxrtGame` is embedded by value (`NxgluePort.rt`).

## 1. Versioning
`size` and `abi` first (as core/rt 1). `nxglue_port_run` refuses (message, rc 2) an `abi` other than
`NXGLUE_ABI` (here or in `.rt`), a struct shorter than the first `NxgluePort` layout, and an
instantiation header of another SDK (`NxgluePortLink` size / abi). New fields only append; a shorter struct reads
its tail as 0 / NULL. `make abi-check` holds the layout (`tests/abi/layout_lp64.txt`).

## 2. Required values
`names.env_prefix`, `app_name`, `exe_label`, `data_dir_name`, `log_name`; `size` at least through `hooks` (NXGLUE_ABI 2's first layout; a later field reads as 0 / NULL in a shorter struct).
The library runs the settings layer, the window, the loop, the menu, gfx-host's instance, the
audio output and the IPC itself (2.1); the port sets none of them (NXGLUE_ABI 2 deleted the port-side overrides,
proposal multi/20261209-rebuild-unused-delete). Refused: an instantiation header with no `gfxhost_default`; one or two
of the link's three paths entries. `NxgluePortLink` ends with `gfxhost_default`, `port_services` and `nvn_defaults`
(both sides are one SDK).

### 2.1 Library defaults
| part | the library's (`nxglue_port_default_*`, private to the archive: `src/port_int.h`) |
|---|---|
| settings layer | `nxglue_port_default_settings`: `core/port/config` (`cfg_*`) with `CfgPort` from the names: prefix `env_prefix`, ini `<data root>/<env_prefix lowercased>.ini`, `<P>_SETTINGS` names another, pages Display / Audio / Controls / System / Debug; lists gfx-host's static lists, input-host's (switch layout) and the setup's rows; `load` nothing (read at `init`), `save` `cfg_save_now`, `list` `cfg_list_settings`, `env` `cfg_env`; the port's values rows (6.6); no mod rows (sys-host's mods state); after the ini is read it opts the port in to the library mods list (`nxrt_bridge_mods_init`: prefix `env_prefix`, mods-state.ini in the ini's folder; core/rt CONTRACTS 12.1), so every port on the default settings has the Mods page (shape entry-defaults d) |
| loop | `nxglue_init` with the entry's quit steps (7), then `nxglue_syshost_bind`, `nxglue_gfxhost_bind`, `nxglue_inputhost_bind`, `nxglue_menu_bind` (menu open / close -> `cfg_ui_event`; close saves); `reboot_requested` the entry's |
| window | input-host instance (switch layout, 8 players, `<P>_` prefix, `INPUTHOST_CFG_UI_GATE`) and its list bound; the movie binder's player input registered (core/rt `nxrt_bridge_movie_input_set`: player 1's buttons in guest HID bit order, Plus = `inputhost_inject` 10 frames, sys-host's `[audio] movie_audio`; core/rt CONTRACTS 12.2; shape entry-defaults e); the menu pages from the aggregated lists (`gfxhost_settings_lists` bound, `gfxhost_menu_set_pages`, `_add_settings`, then the Mods page `nxrt_bridge_mods_page()` (the default settings opted in; core/rt CONTRACTS 12.1), `nxglue_menu_set`); the window: `<P>_WINDOW=WxH` (1280 x 720), `<P>_HIDDEN`, scripted runs (`NXGLUE_DEBUG_SCRIPT=no_user_input` on, or unset with `NXGLUE_DEBUG_SCRIPT=input` / `NXGLUE_DEBUG_SCRIPT=host_input`) do not take the focus, fullscreen from `video.fullscreen` unless a size or hidden; `gfxhost_frame_rate_declare` (timing unknown, `GFXHOST_FR_LIBRARY_PACES`); `gfxhost_window_open` with `nxglue_gfxhost_window` and a no-op overlay (gfx-host calls it every present) |
| window loop | the default window step, `gfxhost_window_ready`, `nxglue_run` |
| gfx-host instance | `NxgluePortLink.gfxhost_default` (`nxglue_port_a64_nvn.h`), called once after the platform layer: `gfxhost_create` over the default host table (sys-host clocks / thread hints / commit / write tracking, core/rt blocked time and heap size, the nested guest call, `setting` = `nxglue_port_nvn_setting`: `<P>_<X>` through the entry's knob lookup, `GFXHOST_<X>` from the environment (never a port value, gfx-host CONTRACTS §1.14) and the ini's port knobs, library default `GFXHOST_FAST_GPU_TIME=256`, then the port's own `NXGLUE_PORT_NVN_DEFAULTS` (`#define` before `nxglue_port_a64.h`: "GFXHOST_<X>=<value>" strings, e.g. `GFXHOST_POOL_TEXTURES=1` for a game with Tier C programs; `NxgluePortLink.nvn_defaults`; origin port, a port entry replaces the library's of the same key, a malformed one is skipped with a log line); `romfs_dir` the entry's; `frame_end` the mod runtime (`nxglue_port_mods_frame`: `nxmod_init` once with gfx-host toasts and HUD layer 7 and the bridge's list, then `nxmod_frame`; a port with its own host table calls it from its frame_end) and the test reboot frame), regions heap (`HEAP_BASE`, `HEAP_MAX`, grows, GPU importable, 4 KiB write tracking) + the guest window; every gfx-host entry point bound to one of 1024 trampolines (the 7 blocking ones hand the core gate on); imports `nvnBootstrapLoader`, `nvnDeviceGetProcAddress` and every `nvn*` name resolve to them before the port's HLE; `gfxhost_reset` at the in-place reboot |
| link `paths_init`, `data_root`, `resource` | weak references to the port's `rt_paths_*` / `rt_resource` (Windows: none); absent: `syshost_paths_init` with the names (dev marker `extracted`, the library's game file list), exit `SYSHOST_EXIT_DATA_ROOT` with a message box when the root cannot be used; `syshost_paths_data_root`, `syshost_paths_resource` |

Also: `nxglue_port_env_named(name)` (core/rt compat `ENV()`: `#define NXRT_COMPAT_ENV_NAMED nxglue_port_env_named` in
the port's `rt_port.h`), a weak `ct_env` (guest-lifter's knob hook) over `nxglue_port_env` in the instantiation header (a port's own wins), and
`nxglue_port_gfxhost()` / `nxglue_port_inputhost()` give the running instances. The header also adds one HLE entry
(`<nxglue_port_anchor>`, never imported) so a port with no `HLE_FUNC` of its own links (the section bounds exist).
The Horizon services and SDK functions are library services (2.2). Transitional link members (each goes when its last
user moves) and what replaces each:

| member | goes with |
|---|---|
| `NxgluePortLink.paths_init`, `data_root`, `resource` (the port's `runtime/paths.c`) | the default `syshost_paths_init` from `.names` (2.1) |
| `NxgluePortLink.guest_heap_prepare` (gfx-host `backend_guest_heap_prepare`) | a gfx-host entry |
| compat names `rt_request_reboot`, `rt_reboot_requested`, `reboot_test_frame`, `rt_quit_signalled`, `rt_rumble_stop_hook`, `g_romfs_dir` | the `nxglue_port_*` names |

### 2.2 Library services and SDK functions

- After the sys-host bridge starts, the entry calls `syshost_services_setup` with the port's title id, its first build's
  version, the game data (core/rt `nxrt_bridge_gamedata_open` on the game folder, with the mods), `nxglue_quit` and
  input-host's vibration router (`src/services.c`). `NxgluePortLink.port_services` (appended, size-gated) is the number
  of `NXRT_SERVICE` entries in the port's link, counted by the instantiation header; 0 and `NXGLUE_DEBUG_TEST=services` auto turn
  the library services on (`nxglue_port_lib_services`). A port with its own service files keeps them, unchanged.
- While they are on, an import the port defines no `HLE_FUNC` for binds to the library's SDK functions
  (`include/nxglue_port_a64_sdk.h`): nn::vi + nv:: (the vsync event: `syshost_vsync_event`, attached with the guest's
  `AttachReadableHandleToSystemEvent`), nn::pl (`syshost_pl_font`; with the 4-argument GetSharedFont: the six types in
  type order, true; core/rt `binders/nxglue_rt_plfont.h`, shape sdk-rows-3 j), glslc for a port that does not load
  the glslc module (the eight import names, only while no loaded module defines them: set-up calls succeed,
  glslcInitialize 1, Compile* the library FATAL naming the caller; core/rt `binders/nxglue_rt_glslc.h`, shape
  sdk-rows-3 i), nn::time::StandardUserSystemClock::GetCurrentTime, the offline applets (nn::account ShowUserSelector / ShowUserCreator through `syshost_account_applet`: the local user; nn::err ShowError: logged; nn::web ShowOfflineHtmlPage: closed, exit reason 1) and nn::nifm as a console without a network (Initialize 0, requests decided at once, never available),
  nn::swkbd (ShowKeyboard: the library on-screen keyboard; the InlineKeyboard rows: no-ops; core/rt `binders/nxglue_rt_swkbd.h`
  in table mode), and input-host's Npad rows (state, style set and its update event, hold type, ShowControllerSupport, vibration) with
  their style-event hooks. A port's own `HLE_FUNC` of the same name always wins. The shared part (vsync timer, fonts,
  input-host events and hooks, reset, the port-services count) is `nxglue_port_sdk.h`. AArch32 guests
  (`nxglue_port_a32_sdk.h`): the same names, the offline applets, nn::nifm (plus the ILP32 manglings) and nn::swkbd
  included (the initial text of ShowKeyboard is not read on A32: its work-buffer field is not probed yet) (nv::'s allocator names with `j` for size_t, plus ShowControllerSupport's
  one-argument overload) on Cpu32; the input-host rows are bound by their sig with no hand thunk: each row's AAPCS32
  words (r0-r3, then the stack; 64-bit in an even pair) widen to its parameters (`nxglue_port_aapcs32.h`), one of 32
  trampolines per row; a sig with f / d / L, or a shape the table has no typed call for, is a FATAL line at the import.
  A port's own `HLE32_FUNC` of the same name always wins.
- The SDK diagnostics for every A64 port (shape sdk-rows e): the entry includes core/rt `binders/nxglue_rt_diag.h` in
  table mode (`NXRT_DIAG_ROWS_TABLE`): sys-host `syshost_diag.h` nn::diag reports, sead halts and the heap wrappers, the
  settings prefix (`<PREFIX>_LOG_HEAPS`, ...) = the running port's `names.env_prefix`; the heaps rows are bound by name
  at the import (whether or not the library services are on), the `hle_<name>` bodies the generator calls are weak. The
  port table's `.stdalloc_cap_mb` goes to sys-host heaps as the typed `SyshostDiagHost.stdalloc_cap_mb` (shape
  sdk-rows-3 k; 0 = none, as before). A
  port's own copy of the binder (its HLE rows, its `hle_<name>`) still wins; a port needs no runtime/diag.c. The names
  whose bodies the generator replaces: the SDK bundle's `share/nxglue/hle/diag_symbols.txt` (from SYSHOST_DIAG_NAMES);
  until the lifter reads that list itself, the port's hle list keeps those names. AArch32 guests: not bound.
- Tests: `make -C core/port test` (abi-check: the appended field; binders-check: the header compiles); sys-host
  `t_services`.



### 2.3 The port skeleton
The SDK bundle ships the files every port copied. A port keeps `runtime/port.c`, its game-unique units, `nxglue.profile`
(with `[unit]` and `[launcher]`), `guestlifter.profile`, its patch table and HLE list. It has no Makefile (owner 12-13: no
standalone port build; a port is built only as a unit of the app, section 2.4). The unit's build values are typed rows:
```ini
[unit]
name = example          # <name>_game.so, entry <name>_game_tables
game = EXAMPLE          # enum { GAME_OTHER, GAME_EXAMPLE } (a list counts on)
use = sys-host-movie imgui            # the optional parts (mk/nxglue.mk NXGLUE_USE words; port is always in)
extra_bases = subsdk0@0x7003000000    # optional slots the profile does not lift (<MODULE>_BASE)
```
- `mk/nxglue-port.mk` (source tools/sdk/nxglue-port.mk) is the unit build, run in the port's folder:
  `make -C ports/<code> -f <bundle>/mk/nxglue-port.mk <target>`: `unit` (default), `app-link` (tools/ports/app.sh only:
  the one `nxglue`), `gen`, `gamelib` (the game code library from `$(GEN)`), `test` (check-names + dup-deny),
  `unit-stage` (one unit of the app package, `PKG_UNIT`; mk/nxglue.mk `nxglue-unit-stage`; `NXGLUE_PKG_GAMELIB_SRC` =
  the entry + the port's HLE list, `NXGLUE_PKG_LIFTER` = the profile's arch), `sdk-guard` (the unit's objects), `clean`.
  Make values: `NXGLUE_PORT_SRCS` (default runtime/*.c), `NXGLUE_PORT_MAIN` (gets `-DGAMELIB_ID`), `NXGLUE_PORT_BASES`
  (default the profile's modules), `NXGLUE_PORT_CFLAGS`, `NXGLUE_PORT_LDLIBS`; a command-line `NXGLUE_PORT_NAME` /
  `_GAME` / `_USE` / `_EXTRA_BASES` wins over the `[unit]` row (tests).
- Units from the bundle's `src/port/` (core/port/skeleton, layer port-skeleton), compiled with the port's flags:
  `guestlifter_rt.c` (the lifter runtime's one implementing file; sdk-guard and `lifter-rt-impl` count it as the port's),
  `movie.c` (with `sys-host-movie` only), `gamelib_entry.c` (`-DGAMELIB_ENTRY=<name>_game_tables`, a64 and a32). A port
  file of the same name (runtime/guestlifter_rt.c, runtime/movie.c, tools/gamelib_entry.c) replaces the bundle's.
- Kept bodies (guest-lifter CONTRACTS r18): `guestlifter.profile` `hle_keep = runtime/hle_keep.txt` names the functions of
  the HLE list whose body is kept (direct-call game functions a hook row by `.symbol` fills, core/rt `nxglue_rt_hooks.h`).
  The skeleton writes `$(B)/port/nxglue_port_keep.h` (one `NXRT_HOOK_KEEP(<symbol>)` per name; a name not in the HLE list
  stops the build) and compiles the bundle's entry with `-DNXGLUE_PORT_KEEP=1`, which includes it; the list is hashed into
  GAMELIB_ID and staged with the package's kit. A port writes no `tools/gamelib_entry.c` and no `--hle-keep` word for it.
- Generated `$(B)/port/rt_port.h` (core/rt compat `rt.h` includes it): `NXRT_COMPAT_ENV_NAMED nxglue_port_env_named`,
  `<MODULE>_BASE` per base, the `GAME_*` tags, `NXGLUE_PORT_GAMELIB_NAME` / `NXGLUE_PORT_GAMELIB_ENTRY` (the strings
  for `.rt.gamelib_name` / `.rt.gamelib_entry`); A32 adds `guest32.h`. A port `runtime/rt_port.h` replaces it.
- Gone from ports: `runtime/platform.h` (core/rt compat `nxglue_platform_names.h`: `plat_*` -> `syshost_plat_*`, the
  lifter's crash callbacks), `runtime/ct_env.h` (guest-lifter `hooks.h` declares `ct_env`; section 2.1's weak definition),
  the old `rt_port.h` reboot names (`nxglue_port_request_reboot`; no port called the `rt_` spellings).
- Tests: `make -C core/port skeleton-check` (the units, a64 + a32); `make test-sdk` (the demo port tools/sdk/port-demo:
  port.c + profiles only, no Makefile: unit build, app link, sdk-guard, generated header, unit replacement, unit-stage).

### 2.4 Port units: one app, many ports
A port is a **unit** of an app. The width header turns the port's `NxgluePort` into `const NxglueUnit nxglue_unit_<code>`
(`nxglue_port.h`: size, abi, code, port, run, module_aliases, nvn_defaults, values_tsv) and lists it in the link's unit
section (`NXGLUE_UNIT_SECTION`: ELF `nxglue_units`). The port archive's `src/app_main.c` holds the one `main()` and the
guest window reservation (constructor 101: one range from the lowest unit `guest_lo` to the highest `guest_hi`, so units
that share a start but end apart all fit; one reservation per distinct layout overlapped and failed); the C start-up's reference to `main` pulls it
into every app link, and a program with its own `main` (the tests) never pulls it in.
- **Selection** (`nxglue_app_main` -> `nxglue_app_select`): `--port <code>` / `--port=<code>` (taken out of argv; matches
  `.code`, else `.port->names.exe_label`); without it, one unit = that one (a port executable as before), several = the
  unit whose `.rt.title_id` is the game folder's `exefs/main.npdm` program id (the positional folder or `--build-dir`).
  A code whose unit's title id differs from the folder's, when another unit has the folder's: refused, rc 2, with a
  message naming that unit's port and `--port`; nothing fits: the list of the app's units, rc 2. U2: the selected unit
  must also play the folder's main build (`exefs/main` NSO header + 0x40, first 8 bytes, against `.rt.builds`;
  `nxglue_app_main_build_id`, `nxglue_app_build_known`): another build is refused, rc 2, with a message naming the
  versions the port plays (a unit without a build table: the boot decides, as before).
- **Unit code:** the skeleton's `NXGLUE_PORT_CODE`, default the `ports/<code>` folder name for a port in the monorepo's
  ports folder (beside `ports/ship.tsv`), else `NXGLUE_PORT_NAME` (U2: the folder name, which may differ from the code name; the
  exe label still matches too).
- **Sections per unit:** the skeleton compiles the port's own files with `-DNXGLUE_UNIT=<code>` (`-` -> `_`); compat
  `hle.h` then puts HLE_FUNC rows in `hle_impls_<code>` and RT_ON_RESET hooks in `resets_<code>` (A32 HLE32 rows:
  `hle32_impls_<code>`). The unit's run registers only its own rows (guest-lifter `hle_impl_rows` /
  `hle32_impl_rows`, looked up before the link-wide section) and its own reset hooks (NxgluePortLink.resets). A build
  without `NXGLUE_UNIT` (a port's own Makefile) keeps the link-wide sections: one unit only.
- **Table fields instead of per-port compile facts:** `module_aliases` (the skeleton's `-DNXGLUE_UNIT_MODULE_ALIASES`
  from guestlifter.profile's module_alias; the run hands it to guest-lifter `gl_module_alias_set`; the compile-time
  `-DGUESTLIFTER_ALIASES` is gone), `nvn_defaults` (`NXGLUE_PORT_NVN_DEFAULTS`; NxgluePortLink.nvn_defaults reads the
  unit's), `values_tsv` (the skeleton names runtime/values.tsv's array `nxglue_values_tsv_<code>`; the unit fills
  `.values.table` when the port leaves it NULL, so a skeleton port sets no `.values.table` of its own).
- **Data folders:** each unit keeps its `.names.data_dir_name` (saves, settings, logs). In an app package the unit's own
  files sit in `<exe folder>/../share/nxglue/ports/<code>/` (`nxglue_app_unit_dir`): main hands that folder to the entry
  (`nxglue_port_unit_dir`, before the unit runs; while it is set the default paths init passes `SYSHOST_PATHS_F_PORTABLE_SUBDIR`, so an unpacked app's unit keeps its data in `<exe folder>/<data_dir_name>`, one folder per port, not all in the exe folder), which makes its `nxglue.profile` the run's profile file (section 3
  step 0; `nxglue_port_profile_file`) and reads the setup page's `gamebuild.profile` (+ `gamebuild-src/`) there
  (`NXGLUE_DEBUG_TEST=gamebuild.profile`, the player's, still wins). No such folder (a port executable, a gate build): the files
  beside the executable, as before.
- **Build:** `make unit` (skeleton) builds the unit alone and writes `$(B)/unit.txt` (objects, NXGLUE_USE words, guest
  kind, lifter runtime flags key); `NXGLUE_APP_OBJS` / `NXGLUE_APP_USE` add other units to a skeleton link. `make app
  [PORTS=] [ARCH=] DEPS= [NXGLUE_SDK=]` at the top (tools/ports/app.sh) links the `ship` ports of ports/ship.tsv (or
  PORTS): every unit, A64 and A32, into `build/app/<arch>/bin/nxglue` (owner 12-13: one executable; guest-lifter r21:
  one guest-kind-neutral lifter runtime, and the core/rt A32 binder's context starts with its Cpu view, so both binders'
  `kernel_current_cpu` are the same function), each unit's profile into `build/app/<arch>/share/nxglue/ports/<code>/`.
  All units share one lifter runtime: one runtime flags key, else refused. The guest windows: every unit's layout
  window, the overlapping ones merged (`nxglue_app__guest_windows`: the A64 units' one range, an A32 unit's low 4 GB
  another), each reserved before anything else maps there. `make app-stage
  APP_STAGE=<AppDir> [PKG_DEPS= PKG_ZIG= PKG_BUILDER=]` also stages the package: each unit's `make unit-stage
  PKG_UNIT=<code>` (nxglue-stage.sh `--unit`: shared files once in usr/bin + usr/lib, the unit's own in
  usr/share/nxglue/ports/<code>/, its `nxglue-<code>.desktop`) and the app's AppRun (the launcher template with no
  port: `AppRun --port <code> ...`). Launchers of an app's port: the profile's `[launcher] port = <code>`
  (tools/launcher/gen-launcher.sh: every run of `nxglue` gets `--port <code>`). There is no package, launcher or
  executable of a port alone (owner 12-13).
- Tests: `t_port_units` (two fake units in one binary: the unit section, selection by code / exe label / title id, the
  refusal, `--port` out of argv, each unit's rows in its own sections via `core/rt/binders/tests/unit_rows.c` built twice;
  U2: the build id refusal, the unit folder and its profile file); tools/launcher/selftest.sh (the `port` key, `--binary`,
  an app unit's stage, the app AppRun with `--port`);
  `binders-check` compiles both width headers with and without `NXGLUE_UNIT`; `mix-check` links the neutral lifter
  runtime with an A64 and an A32 unit's instantiation into one object (a duplicate strong symbol fails) and pins the weak
  names both binders define (`tests/mix_weak.txt`); the A32 unit may call none of the A64 layer's entry points
  (`tests/mix_a64only.txt`: hle_alloc, hle_register, guest_call, ...): shared SDK code allocates guest memory through
  the unit's link (`nxrt_hle_alloc`), never `hle_alloc` (in an app with A32 units only, the A64 heap is not mapped).


### 2.5 The app's game list (U3, OWNER 12-09 "two ways to start the app")
- **Two starts:** `nxglue --port <code> [...]` goes straight into one game (the frontend entries, unchanged). `nxglue` with
  no `--port`, no game folder and no other entry option (window flags, `--data-root <dir>`, `--list-settings` and the
  list's own options allowed) opens the **game list**: the player's added games (official title from their own dump's control data, section 11 of the design;
  else the port's `app_name`), "Add game", "Add to the system menu", "Quit". Supersedes the 11-12 "no start screen" rule
  for this mode only. The list is drawn in the first unit's window (main runs that unit with `--data-root
  <library>/list`, so no game's data folder is touched; one rule (owner walk 12-10): `--data-root <dir>` in list mode is
  the list's OWN root (that unit's settings, log and caches, as the game list launcher's `<gamedir>/data`) and replaces
  `<library>/list`; it never moves the library, so `games.tsv` stays in `--library` / the default folder the command
  line (`--add-game`, `--games`) uses. `--list-settings` there prints that unit's settings with that root and ends (the
  launcher `--check` of the game list launcher runs its play command line + `--list-settings` and needs the `[games] the
  game list` line); `nxglue_port__list_library()` is set and the entry runs
  `games_ui.c` where it would run the setup) with the library's screen view (gfx-host `gfxhost_screen_*`, the setup
  art; theme AAA: the loading loop, as the setup pages) and the setup binder's input. A chosen game runs in its own
  process: the entry re-executes the app's executable (it holds every unit, A64 and A32) with `--port
  <code> --data-root <list root>/games/<code> --dump <path>` (`nxglue_app__unit_argv`; the game just added or the added
  game's registered dump: that unit's setup page reviews it when it is not ready, runs the app's shipped builder and
  caches the game code in that data root). No display: a plain message, rc 2.
- **A listed game's data root** (owner walk 12-10: Hat Trick from the list wrote its ini, caches and game code into the
  app's `usr/bin/hattrick-recomp`): `<list root>/games/<code>`, the list root being the list's `--data-root <dir>`
  (the board's game list launcher: `<gamedir>/data`) or else `<library>/list`; never the unit's portable default
  (the install folder). Every path the list keeps or passes on (`--library`, `--data-root`, the dump) is absolute
  before the list's unit makes its root the working directory; the dump is `realpath`ed (symlinks resolved) when it
  is added and again at the run (12-10: the run lost it to a relative `extracted/romfs`; ROCKNIX `/storage/roms` is a
  symlink to `/storage/games-external/roms`).
- **Identification** (`nxglue_app_identify`, games.c): from the dump's own ids, never its name. A folder: the folder or
  the first one up to 3 levels below it (names sorted) holding `exefs/`; `exefs/main.npdm`'s ACI0 program id picks the
  unit by `.rt.title_id`, `exefs/main`'s build id must be one of its `.rt.builds` (else `E_VERSION`, the message names
  the versions it plays), then sys-host's setup check (`syshost_setup_explain`) judges the parts and the romfs with the
  unit's facts. A game file (NSP / XCI / ...): `syshost_setup_explain` per unit (the installed game-file plug-ins read
  it; a per-unit probe folder `<library>/probe/<code>` takes the plug-in's gamedata.src). Results `NXGLUE_APP_GAME_*`:
  OK, NOT_FOUND, UNSUPPORTED, VERSION, DAMAGED (main.npdm / main unreadable, a part or the romfs missing), PACKAGED
  (no plug-in reads it, keys missing), UPDATE_ONLY (an update's or add-on's own id). Each carries the player's words
  (title line + body, the setup problem page's wording where sys-host gives it). sys-host is reached by weak reference
  (the G0 tests link none: no game file reader, no official title).
- **Registry:** `<library>/games.tsv` (`--library <dir>`, else `$XDG_CONFIG_HOME/nxglue`, else `~/.config/nxglue`), one row
  per port code (code, title id, build, version, dump path (absolute, realpath at Add), title, icon path), replaced by temporary file + rename. It
  is the player's own file on their machine; logs keep the port code and title id, never the official title.
- **Frontend entries** (`--write-launchers board|desktop [--launcher-dir d] [--port c]`, the list's "Add to the system
  menu"): one entry per added game from the library launcher template the app ships (`share/nxglue/launcher/`, staged by
  tools/ports/app.sh from the bundle): `gen-launcher.sh --profile <unit folder>/nxglue.profile --target board|desktop
  --binary nxglue[-a32] --gamedir <app root> --data <the unit's data root as the binary names it> --arg ""`. Board: the
  Ports folder (`/userdata/roms/ports` Batocera, `/storage/roms/ports` ROCKNIX), file `<title>.sh`. Desktop: the
  launcher in `<library>/launchers/` + `~/.local/share/applications/nxglue-<code>.desktop` (Name = title, Icon = the
  identity PNG the game wrote, when there); Steam's "Add a Non-Steam Game" lists those entries. Inside an AppImage the
  entry runs `$APPIMAGE --port <code>` (its AppRun is the template's appimage kind).
- **Command line (no window):** `--games` (added games, then `# port <code> <title id> <versions>` per unit), `--add-game
  <path> [--no-build]` (rc 0 added; rc 3 = `SYSHOST_EXIT_NO_GAMEDATA` for every refusal, with the plain message; without
  `--no-build` it re-executes the unit with `--dump`), `--help`, `--version` (`nxglue <version>`, rc 0; with `--port` later on the line: the entry's own). Tests / screenshots: `--shots <dir> [--shot-add <path>]`
  saves the list (and the result page for that path, then the browser at its folder) and ends.
- Interface: new calls and one new struct (`NxglueAppGame`) in nxglue_port.h for the app's own use; no unit struct
  changed, NXGLUE_ABI unchanged.
- Tests: `t_port_units` U3 cases `t_identify` (not found, corrupt npdm / main, the unit's game, wrong version naming the
  versions, unsupported title, an update's id, a dump two levels down, a game file without sys-host), `t_registry`,
  `t_cli` (`--add-game` refusal rc 3 and add rc 0 with `--no-build`, `--games`, `nxglue` alone = list mode, `nxglue --data-root d` = list mode with root d and the library unchanged,
  window flags + `--list-settings` passed to the list's unit, `--data-root d <game folder>` = that game's port), `t_list_run` (12-10: Add game through a symlinked relative path, the list with a relative `--data-root`, the run's argv from another cwd: `--dump` the real absolute folder whose `romfs/` opens, `--data-root` `<list root>/games/<code>` absolute and not under the executable's folder; no `--data-root`: `<library>/list/games/<code>`).

## 3. The flow (`nxglue_port_run`)
0. The port profile file (`nxglue_port_profile_file` before the entry, an app of many port units
   names the selected unit's `nxglue.profile`): handed to every library reader before any library call
   (`syshost_profile_use`, `gfxhost_util_profile_use`, `inputhost_profile_use`, and `syshost_movie_profile_use` when the
   movie archive is linked; NXGLUE_PROFILE still wins). Not given: each library's default (the file beside the
   executable). A library that read its profile earlier (a port constructor made its instance) keeps that file: one
   `[port] profile ... not taken` line on stderr.
1. `--list-settings` keeps a copy of stdout (POSIX) before the platform layer can send it to the log.
2. sys-host's platform layer: the names, `SYSHOST_PLAT_F_QUIT_HANDLER` (D2), on x86-64 `SYSHOST_PLAT_F_REQUIRE_X86V3`
   (D3), guest-lifter's fault / fatal / name callbacks, the fatal box's mods paragraph (D8), an SDL message box (not Windows).
3. The loop (2.1; it binds `nxglue_port_bind_quit`, section 7). stderr line-buffered (Windows: none).
4. The arguments (D6): `--play` (ignored), `--list-settings`, `--set <k=v>` (the settings layer reads argv),
   `--prepare-shaders <x>` (answers "not in this build", rc 1), `--dump <dir>`, `--data-root <dir>` (sets
   `NXGLUE_DATA_ROOT`; parsed before step 2, so the platform layer's log goes to `<data root>/logs`, 12-10; both made
   absolute: `realpath` when the path exists, else the start folder + the path), `--build-romfs` (answers "not in this build", rc 1), one positional game folder (`realpath` when
   it exists, else as given); default game folder `extracted`. Unknown options are ignored.
   Launcher flags (row 30, every port): `--help` / `-h` (usage on stdout, rc 0, before anything starts), `--fullscreen`
   / `--windowed` (the last one wins; passed to `settings.init` as a trailing `--set video.fullscreen=1|0`, this run
   only), `--build-dir <dir>` (the game folder, same as the positional one), `--build-only` (after step 7: rc 0 when
   the game files are ready, the setup having run if needed; other OSes rc 1 when not ready).
5. The data root (`paths_init`), then `settings.init(argc, argv)`; `--list-settings` prints (`settings.list`, else
   `cfg_list_settings`) and returns 0.
6. core/rt: `nxrt_init` with `.rt`, the binder's CPU ops, the host table (section 6) and the reset hooks; then the
   audio-host bridge (audio-host's library output, the work buffer, D9) and the sys-host bridge.
7. The game files (D4): ready = `exefs/main` is a profile build, `romfs/<setup.romfs_marker>` exists, the game code
   library is present. Linux: not ready, or `--dump <dir>` given (that folder, never the data root's default) -> the
   setup engine (`nxglue_setup_boot`, section 5; a ready dump boots with no screen); the setup's folder becomes the
   boot root and the library services' RomFS folder (`nxglue_port__services_game_root`; 12-10: the services kept the
   default `extracted` and the game aborted at its first RomFS open). The player's quit ends through `nxglue_quit`
   (rc 0). Other OSes: a log line, rc 0.
8. `g_romfs_dir` = `<root>/romfs`.
   Then the game's identity (sys-host CONTRACTS 6.3): `<root>/control` read with
   `syshost_game_identity_dir(language 0)`; found: `syshost_system_game_identity`, the window title becomes the official
   title (the default window opens with it; an open setup window is retitled) and `syshost_game_identity_export` writes
   `<data root>/identity/<names.log_name>.png` + `.title`. No control data: the port's `app_name` stays, nothing logged.
9. `for (;;) { nxrt_boot; the window loop (2.1); nxrt_teardown(nxglue_idle_pump); reboot request cleared; counters line }`.

## 4. rtld callbacks (D7)
`nxglue_port_rtld_plan`: which modules' init runs at x2 (after nnosInitialize), x3 (after nninitStartup, right before
nnMain) and whether x4 (after nnMain) logs. SPLIT: x2 `sdk`; x3 the other modules in profile order, then `main`.
LATE: x2 nothing (a marker); x3 `sdk`, the others, `main`. AUTO (the default): 4 args SPLIT; 5 args 64-bit LATE;
5 args 32-bit SPLIT. x4 is written only with 5 args. A module that is guest-lifter's `module_alias` is loaded and
relocated but its init never runs (one log line).

## 5. Setup facts (D5)
From the profile, never a second copy: the title id (16 upper-case hex digits), the build ids and versions
(`NXRT_BUILD_DEV` rows only with the `DEV_VERSIONS` knob), the exefs parts (every module but `main` that is neither
`NXRT_MODSPEC_OPTIONAL` nor `NXRT_MODSPEC_ONLY_IF_LIFTED`), the game name `names.app_name`, the library
`.rt.gamelib_name` / `gamelib_id`. From `.setup`: the romfs marker, the build seconds, the hints (0: 1024 MB per job,
2048 MB RAM floor, 2 GB disk). Knobs: `NXGLUE_DEBUG_TEST=gamebuild.builder`, `NXGLUE_DEBUG_TEST=gamebuild.profile`, `SETUP_SHOTS`, `NXGLUE_AUDIO_API=null` (no music); the
setup's own rows come from `nxglue_port_setup_settings()` (the port's aggregator adds them).

## 6. Host table and knobs
`env` (D10): `settings.env(suffix)`, else gfx-host's `cfg_env`; empty -> the environment `<P>_<suffix>`; `GAME_LIB`
empty -> the library the setup made. `quit` = `nxglue_quit`; `quitting` = `nxglue_quitting() || quit signalled`.
`thread_name`: `host_thread_prefix` + name. `on_boot`: BEFORE_LOAD `window_init` + `guest_heap_prepare`; LOADED
`settings.load`; KERNEL_READY `dispatch_init`; then `hooks.on_boot(stage)`. `mod_off` loads the settings first;
`mod_set_off` saves. D8: `mods_note` NULL -> "Mods are on. If this started with a new mod, move it out of the mods
folder: mods made for a later version of the game can crash this one." (only while mods are applied). D9: the knob
`<P>_AUDREN_WORK_BYTES` (a number > 0) overrides `audren_work_buffer` (0 = audio-host's default).

### 6.1 Typed values instead of a port's setenv
A port never sets a library variable in the environment; the environment stays the player's and the launcher's and
wins over these. `NxgluePort` fields:
| field | instead of | the library |
|---|---|---|
| `services` | a constructor's `setenv("NXGLUE_DEBUG_TEST:services")` | `NxrtHosBridgeConfig.services` (`NXGLUE_DEBUG_TEST=services` wins) |
| `input` (`NxgluePortInput`) | `setenv("NXGLUE_DEBUG_SCRIPT:no_user_input")` when `<P>_PLACE` / `<P>_DOORJUMP_TEST` was set | `nxglue_port_no_user_input`: the knob `NXGLUE_DEBUG_SCRIPT=no_user_input` (env, ini) wins; else off on a warp run (a knob of `input.warp_knobs`, NULL: `PLACE`, `DOORJUMP_TEST`). The default window then does not take the focus, and the default input instance gets input-host `no_user_input=1` at origin port |
`<P>_REEXEC` is the entry's own re-exec counter (8, D12): no port sets it.

### 6.2 (removed: ports-as-data M2a, owner 12-13 plan)
The port's own settings rows are values-table rows (6.6, `#section game`, `hook` rows read with `nxrt_cheat_get`). The
field's 24 bytes stay as `reserved1` so that no later field moves (NXGLUE_ABI unchanged).

### 6.3 Frame pacing, the game DRS lever and the post-pass rules (`gfx`)
Appended, size-gated `NxgluePortGfx gfx` (with `warp` and `on_game_tick`: one append; a port built before reads 0 /
NULL). It replaces the port's own `hooks.on_boot` calls to `gfxhost_frame_rate_declare`,
`gfxhost_game_drs_lever` and `gfxhost_pass_set_rules`.
- Frame rate: when `timing_class` (`GFXHOST_TIMING_*`), `frame_rate_flags` (`GFXHOST_FR_*`) or `fps_max` is non-0, the
  entry calls `gfxhost_frame_rate_declare` at `NXRT_BOOT_KERNEL_READY` of the first boot (before the first present,
  before the port's `on_boot`). All 0: nothing is declared (the default window's UNKNOWN + LIBRARY_PACES stays).
- DRS lever: when `drs_lever_flags` (`GFXHOST_GAME_DRS_LEVER_*`) or `drs_apply` is set, the entry registers the lever
  at the same point: name `<env_prefix lowercased>_lever`, `apply` = `drs_apply`, `ctx` = `drs_ctx`. A refusal is
  logged (`[drs] the port's lever ... was not registered`); a port that registers its own lever too keeps the first.
- `pass_rules`: the port's hand-written rule table (`gfxhost_passes.h` rules format). With the default window init the
  library sets it on gfx-host (`gfxhost_pass_set_rules`) before the menu, restores the player's saved choices (`[video]
  post_effects`, the `gfxhost_pass_effects()` string; `NXGLUE_DEBUG_TUNE=pass_effects` in the environment wins) and adds the
  Effects page (`gfxhost_pass_rows`: the Effects master, then one row per class or unclassified rule); a row
  change marks the settings dirty, so the ini is written at the menu's close. NULL: no rules from the entry, no
  Effects page.
- Refused by `nxglue_port_check` (rc 2): `timing_class` above MIXED, unknown `GFXHOST_FR_*` or
  `GFXHOST_GAME_DRS_LEVER_*` bits, lever flags or `drs_ctx` with neither GPU_TIMER nor `drs_apply`.
A port that leaves `gfx` 0 and still makes the three calls itself keeps working.

### 6.4 Warps, arrival and the unlock (Cheats) rows (`warp`)
Appended, size-gated `NxgluePortWarp warp`: the port's sys-host warp backend (`syshost_warp.h`). It replaces each port's
SyshostWarpPort boot block, its own builds[] copy, its frame counter extern and its
`gfxhost_menu_add_settings(syshost_warp_unlock_settings(...))` call.
- At `NXRT_BOOT_KERNEL_READY` of every boot, after the port's `on_boot`, when `backend` is set and the loaded main is
  one of `.rt.builds` (`nxrt_build()` != NULL; else one `[warp] ... warps off` line), the entry fills SyshostWarpPort
  (version `NXGLUE_ABI`, prefix = `names.env_prefix`, data_root = the entry's data root, frame =
  `gfxhost_present_count`, log = the port log, main's build id from `nxrt_module("main")`, `unlocks` / `nunlocks` /
  `arrive_hold` / `arrive_timeout` from the field; 0 = the sys-host defaults) and calls `syshost_warp_init(&port,
  backend)`. `backend->builds` stays optional (a backend written for fewer builds).
- `unlocks` (static storage; at most `SYSHOST_WARP_MAX_UNLOCKS`): the library settings layer adds
  `syshost_warp_unlock_settings(unlocks, nunlocks)` to the aggregator (`--list-settings`) and the default window's menu
  (Gameplay > Cheats rows).
- With a backend set, the input rule's default warp knobs (6.1, `input.warp_knobs` NULL) are `PLACE`,
  `DOORJUMP_TEST`, `WARP`, `ROUTE`; `input.warp_knobs` still overrides.
- `files` (optional; warp-family data, not a port RomFS layer): after
  `syshost_warp_init` armed something, the entry removes `<data root>/.warp-run` (every boot: what a crashed run
  left), asks `files(syshost_warp_due(), out, NXGLUE_PORT_WARP_FILES_MAX)` for the point due at boot (a point armed for
  a later frame gets none), writes the returned files to its `romfs/` (paths relative, no `.` / `..` parts, under 512 bytes;
  others refused with a `[warp] files:` line) and, for this boot only, the library services' RomFS open puts that
  folder as the top layer above the mods (`nxrt_bridge_gamedata_open_top`, layer `warp`). Never written to the
  player's mods folder, not on the Mods page, not tallied; a boot with no warp armed opens without it. The folder goes
  again at quit (the quit's save step). The callback may call `syshost_warp_requested` (the file is the request). A
  port with its own fs service (no library services) gets no files.
- Refused by `nxglue_port_check` (rc 2): more than `SYSHOST_WARP_MAX_UNLOCKS` unlocks, `unlocks` without `nunlocks` or
  the reverse, `reserved` not 0, unlocks / arrive values / files without a backend.
All 0: no warps (a port that still calls `syshost_warp_init` itself keeps working).

**Level select (12-15, play-tables).** `NxgluePort.warp_levels` (appended after `catchup`, size-gated; the unit's
`runtime/warps.tsv`, embedded by the SDK make rule `NXGLUE_WARPS_TSV` as `nxglue_warps_tsv_<code>`, fills it through
`NxglueUnit.warps_tsv` when NULL). Read only with a warp backend: at settings init and in menu_init the entry hands
it to `syshost_warp_level_settings` (the Gameplay > Level select rows, like the unlock rows), and at kernel ready as
`SyshostWarpPort.levels`. Format and behaviour: sys-host docs/WARP.md "Level select", CONTRACTS 4.18.1.

### 6.5 The game-thread tick (`on_game_tick`)
Appended, size-gated `void (*on_game_tick)(void *cpu, uint64_t frame)`. It replaces a port's own `hid_guest.c`
`NXRT_HID_ON_STATE`, a frame-buffer sizing hook used as a tick, or a trace-hook name match. The instantiation headers
(A64 and A32, the shared `nxglue_port_sdk.h`) fill input-host's `InputhostGuestHost.on_state` slot of the library
nn::hid rows when the field is set; on every pad-state poll it calls the archive's gate `nxglue_port__game_tick(cpu)`,
which calls the field on the polling guest thread (`cpu` = its Cpu: guest calls and guest memory are allowed) when
`gfxhost_present_count()` is non-0 and differs from the last tick's frame (compare-exchange: at most one call per
presented frame across threads, never before the first present). `frame` = that count. A hook on a game function
stays only where the port needs that function's own arguments or state. NULL: the slot stays empty, as before. A port
with its own nn::hid functions (HLE_FUNC) gets no tick. Not a hot path: one compare per pad poll. The same gate also
runs the hook rows' live game size (core/rt CONTRACTS 16.1 `nxrt_game_size_tick`, after the values rows) when a
`field_writer ... live` row applies (the slot itself is filled only for a port with the field or values).
Tested: `t_port_table` (checks, lever name, tick rule, input knobs, file paths, the field offsets), `abi-check`;
core/rt `t_bridge_romfs/t_gamedata_top_layer` (the top layer over the mods).

### 6.6 The game values table (`values`)
Appended, size-gated `NxgluePortValues values` after `on_game_tick`: `table` (the port's
hand-written table text in the core/rt cheats format, top-level CONTRACTS 5 "Cheats table", NUL-ended, at most 64 KiB;
NULL: none), `ctx` and the optional `anchor` / `value` / `apply` / `in_play` callbacks of core/rt's `NxrtCheatPort`
(CONTRACTS core/rt 13). It replaces each port's opts file that stored a settings value in a volatile and poked guest memory at
the next frame. The entry, with no port call:
- **Settings init** (the library settings layer, before `cfg_resolve`): `nxrt_cheats_parse` with no build ID (the main
  is not loaded yet: the address rows show locked, their description panel text is `nxrt_cheats_note()`), the list goes
  to the aggregator like a library list (ini section `[cheats]` or the table's `#section`; `--list-settings`; each row on
  the menu page it names), and after `cfg_resolve` the saved values go into the table (`cfg_bind_library`; ini values of
  locked rows are kept, not in effect). No environment variable sets a row (items have no env name).
- **Kernel ready** (first in the boot step, before the port's `on_boot`): the same text is parsed again with the loaded
  main's build ID (`NxrtModule.build_id`, 8 bytes) and base (`module.main`); core/rt keeps the rows, the list pointer and
  the stored values and only evaluates the build-ID gate again. A note line is logged while it stays shut.
- **The game tick** (6.5's gate): `nxrt_cheats_tick()` before the port's `on_game_tick` (write rows while on, an off value
  once after a row is switched off). The instantiation headers fill the on_state slot when `on_game_tick` or
  `values.table` is set.
- **Reads:** the port reads a `hook` row at its hook or patch site with `nxrt_cheat_handle(id)` once and
  `nxrt_cheat_get(handle)` (relaxed load, any thread). `call` rows and actions go to `apply`.
- **Embedding:** the SDK make rule (`mk/nxglue.mk`, `NXGLUE_VALUES_TSV ?= runtime/values.tsv`) turns the file into the C
  array `nxglue_values_tsv` in `$(NXGLUE_VALUES_OBJ)` (a larger file than 64 KiB fails the build); the port links the
  object and sets `.values = {.table = nxglue_values_tsv}` after `extern const char nxglue_values_tsv[];`.
- **Checks** (`nxglue_port_check`, rc 2): a table with the port's own settings layer (`settings` set), an empty table, a
  table over 64 KiB, ctx or callbacks without a table. A table the parse refuses is off with its one log line (line and
  column) and `[values] the port's table was refused`.
- Conventions: a Text speed row is id `text_speed`, enum `normal fast instant`, page `gameplay`,
  apply `hook`. A port's own settings rows are values rows in `#section game` (6.2 removed).
Not a hot path (one load per tick with no write row on). Tested: `t_port_values` (checks; a toggle write row with an
off value and a hook row as settings rows in `[game]`, the ini value kept while locked, the gate opened at kernel ready,
writes under in_play, the off value once, menu changes; a wrong build ID: locked, the note on the row; no table / a
refused table), `abi-check`; core/rt `t_cheats` (the format additions); `tools/sdk/values_embed_selftest.sh`.

### 6.7 The dialogue text driver (`text_driver`, `text_layout`)
Appended, size-gated `uint32_t text_driver` + `const struct NxrtTextLayout *text_layout` after `values` (NXGLUE_ABI
unchanged). An engine-lineage driver: opt-in library code for the games of one engine lineage, in core/rt binders, chosen
by this enum (rule: at least two ports of the lineage need it; no game address in the library: sites are found at run
time in the player's own main, layouts are data with a default; MIT sources only; a single retail class name as a scan
key is allowed, owner 11-12). `NXGLUE_TEXT_NONE` 0; `NXGLUE_TEXT_LETTER_ANIM` 1: the letter-animation text crawl of the
UI middleware shared by one engine lineage (four ports at the time of writing), core/rt `binders/nxglue_rt_textcrawl.h`
(public: `NxrtTextLayout` + `NXRT_TEXT_LAYOUT_DEFAULT` {shown 88, total 92, active 94, state 96, slot 4} and the mode
enum `NXRT_TEXT_NORMAL/FAST/INSTANT`; the rest is private). `text_layout` NULL: the driver's default.
- **Mode:** the values table's `text_speed` row (6.6 convention: enum `normal fast instant`, page `gameplay`, apply
  `hook`), read with `nxrt_cheat_get` on every crawl update (live). No environment variable sets it.
- **Kernel ready** (after the values gate, before the port's `on_boot`): no `text_speed` row: not installed, one line
  `[text] text_driver N: the values table has no text_speed row`. Else the entry calls `NxgluePortLink.text_install`
  (library-internal, set by `nxglue_port_a64.h`; NULL on A32) with the row's handle. The driver scans "main": the
  class-name string -> its name getter (`adrp; add; ret`, decoded with `nxrt_guest_adrp_ref`) -> every vtable holding the
  getter -> the layout's Update slot; a base Update must load the state byte and the total halfword (body check); an
  Update that calls a base directly in its first 16 instructions is a wrapper and is hooked too; other direct calls into
  a base are counted and logged. Installed with `nxrt_hook_sites` (one hook body, ctx = base / wrapper; group
  `text-speed`), once per process. normal = untouched; fast = the update's time step (s0) x3; instant = state 2 (the
  game's own flush) while a page still crawls. Not found, body mismatch, the hook table refused, or no driver in the
  link (A32): one line, nothing is hooked, and the row is locked with a note (`nxrt_cheat_lock`, core/rt 13).
- **Debug:** `<P>_TEXT_LOG` (player / developer knob): 1 = one line per page crawl (`[text] page done ...: N letters in
  K update calls (mode M)`, K = frames from the first letter to the last), 2 = also each controller once.
- **Checks** (`nxglue_port_check`, rc 2): an unknown driver, `text_layout` without a driver, a driver without the values
  table.
Hot path: one relaxed load (`nxrt_cheat_get`) and a compare per crawl update of a visible text box (a few per frame);
no cost with no text box. Tested: `t_port_values` (`t_text_check`, `t_text_boot`: install with the handle and the
layout, not found = locked with the note and the ini value kept, no driver in the link = locked, no row = not
installed), core/rt `binders-textcrawl` (`t_textcrawl`: the resolver on a synthetic module: getter, decoy getter,
vtables in .rodata and .data, body check, wrapper, other update, unhooked direct call; the three modes on base and
wrapper; the page log; a port layout; not found: no string, no getter, no main), core/rt `t_cheats` (`t_lock`).

### 6.8 The kernel personality (`kernel`)
Appended, size-gated `const NxrtPersonality *kernel` after `text_layout` (NXGLUE_ABI unchanged; core/rt CONTRACTS 15,
NXGLUE_RT_ABI 8). NULL: the NX kernel, as before. Set: the entry hands it to `nxrt_personality_set` right after
`nxrt_init`, before any guest thread; a refusal is fatal ("the kernel personality was refused"). It is the personality
library's table (sys-host fills it from its profile value, e.g. `[sys-host] personality`), never per-port code; its gate
values (`gate_cores`, `gate_give_up_ms`) are typed fields, never an environment variable.
- **Checks** (`nxglue_port_check`, rc 2): size / abi, more than 256 SVCs or a count with no table, more than 8 gates
  (`t_port_derive/t_check_kernel`).


### 6.9 The hook rows (`hook_table`, `catchup`)
Appended, size-gated `const char *hook_table` + `NxgluePortCatchup catchup` after `kernel` (NXGLUE_ABI unchanged;
ports-as-data M2a, owner 12-13 plan `research/ports-as-data-20261213.md` S1). `hook_table` is the port's hand-written
`runtime/hooks.tsv` (core/rt CONTRACTS 16); the skeleton embeds it (`NxglueUnit.hooks_tsv`, array
`nxglue_hooks_tsv_<code>`) and the unit fills the field when the port left it NULL. The entry parses it at settings
init (core/rt `nxrt_hookrows_parse`; a refused table: one line, no rows) and installs it at NXRT_BOOT_KERNEL_READY after
the values gate and the text driver, before `hooks.on_boot`, through `NxgluePortLink.hooks_install` (appended; the
link-side binder `nxrt_hook_rows_install`). `catchup` holds the catch-up driver's game callbacks for the table's
`catchup_tick` row (`active`, `before_extra`, `game_clock`, `max_steps`; all 0: the driver's own). A `write_while` row on
`drs_off` with no `gfx.drs_apply` / `drs_lever_flags` makes the entry register the game DRS lever itself (the rows read
the setting per call). The game size kinds (core/rt CONTRACTS 16.1; ports-as-data M2b): the entry binds gfx-host's
`gfxhost_game_size_pick` / `_gen` into core/rt (`nxrt_game_size_bind`) right before the install, which then rewrites
the `level_table` rows each boot. Tested: core/rt `t_hookrows`, `abi-check` (layout), `binders-check`.

### 6.10 The window's shape for a game camera (`nxglue_wide.h`; ports-as-data S3)
Library functions (src/wide.c), exported from the app (default visibility): the game code library's patch rows call
them by name, port files and the core/rt `ortho_widen` hook row (core/rt CONTRACTS 16) use them directly. The shape is
gfx-host's `gfxhost_camera_aspect` (the window's shape while the Aspect row resolves to fill on a side the port offers,
profile `[nvn] WIDE` / `ASPECT_FILL`; else 16:9). Lock-free, any thread.
- `nxglue_wide_aspect()`: that shape; 16:9 when it is outside 0.35..9.
- `nxglue_wide_factor()`: the Hor+ factor, shape / 16:9, at least 1 (a 16:9 or narrower window: 1) and below 8.
- `nxglue_wide_camera()`: called where the game builds its camera projection (the game thread): returns the shape and
  remembers shape / 16:9 with the presented frame (`gfxhost_present_count`).
- `nxglue_wide_spot(xy)`: a screen-space layout position {x, y} rescaled to the shape the camera took within 2
  presented frames (wider: x times it; narrower: y divided by it); unchanged otherwise or before any camera call.
Tested: `t_port_wide`.

## 7. Quit (D1, D11)
The only quit is nxglue's sequence. `nxglue_port_bind_quit(hooks)` sets `quit_save` = the counters line
(`[nxrt] stats at quit: ...`) then `settings.save()`, and `quit_stop_outputs` = `rt_rumble_stop_hook(false)` when set;
nxglue then runs the backend step (gfx-host) and terminates (sys-host), with its 2 s watchdog. The counters line is
also written after every teardown (`after teardown`). Tested: `t_port_quit` (order S, O, B, end).

## 8. Reboot and the guest window (D12, D13)
`nxglue_port_request_reboot(NXGLUE_PORT_REBOOT_GAME)` (any thread) makes the port's `run` return; the entry tears the
game down and boots again in the same process. `<P>_REBOOT_AT=<frame>[,...]`: a test reboot at each listed presented
frame (`nxglue_port_reboot_test_frame`, the presenter calls it). The guest window (`.rt.layout` guest_lo..guest_hi)
is reserved by a constructor before anything else maps there; on a collision the process re-executes, at most 20
times (`<P>_REEXEC`), then a FATAL line and exit 1.

## 9. Tests (G0: `make -C core/port test`)
`t_port_args` (section 3.4), `t_port_derive` (1, 2, 4, 5, D8, D9), `t_port_quit` (7, D10, D11, D13), `t_port_values`
(6.2; links `core/port/config/config.c`), `t_port_table` (6.3-6.5), `t_port_values` (6.6; links config.c), `t_port_units` (2.4), `t_port_wide` (6.10), `abi-check` (layout + header C11/C++17), `binders-check` (`nxglue_port_a64.h` and,
with arch = a32, `nxglue_port_a32.h` against guest-lifter's headers, compile-only), `t_port_aapcs32` (the A32 SDK-row
widening: words, sign extension, even pairs, stack spill, refusals).
