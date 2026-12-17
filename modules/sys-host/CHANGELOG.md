# Changelog

Versioning: major.minor is kept in step with gfx-host, the patch number is independent; ABI and CONTRACTS numbers belong to each library.

## Unreleased
- (windows-android plan P3) The setup engine builds on every OS: setup_core / _fs / _journal / _pkg / _run are off their
  whole-file `#if !defined(_WIN32)` (the Windows stubs are gone) and reach the OS through shared/plat (new nxplat_fs
  calls: realpath, sync, sync_dir, free_bytes, lstat, NXPLAT_O_NOINHERIT; journal and ini renames replace on Windows
  too). The EXEC child runs through nxplat_spawn; its progress comes over a pipe named per run (`{progress}` argv key,
  nxplat_pipe_named) instead of an inherited fd 3. `make xos-win` compiles them (ratchet ifdef 100 -> 95).
- (ingame-governors, owner 12-12; CONTRACTS 4.4) `syshost_plat_governors_start`: the game sets the CPU and GPU governors
  itself when it may write them (root on ROCKNIX / Batocera; never sudo): cpufreq policies to performance, each GPU devfreq
  node to its SoC's governor (device-fact table: RK3588 Mali and QCM6490 Adreno simple_ondemand; performance / userspace
  kept), the old values restored on every exit path by a forked restorer on a pipe (also after SIGKILL). core/port calls it
  at game start (per-game launcher, app game list, ES alike). Setting `NXGLUE_GOVERNOR` auto (on for Linux aarch64, off on
  x86-64) | on | off; profile `[hos] governor` is a port default. The launcher's governor code and its `cpu_governor` key are
  removed (no bridge). New call only, no SYSHOST_ABI step. Tests t_plat t_plat_governors_*.
- (install-pipelines, owner 12-11; CONTRACTS r35 PROPOSED, 4.3) Setup engine: `SYSHOST_SETUP_PH_SKIPPABLE` (the building page's
  "Skip (finish while playing)" row; script action `skip`; a skipped phase counts as done) and `SyshostSetupIo.detail`
  (appended, read by size: a CALL phase's own rows in the details view). First user: the core binder's "Preparing graphics"
  step. No SYSHOST_ABI step. Test t_setup t_skip_phase.
- (S2L F1e one settings format, 12-11) `docs/SETTINGS-FORMAT.md` is the one format of all four module tables (gfx-host, sys-host, input-host, audio-host): 17 columns only (the 14-column reading is gone), audience `state` (ini state rows), port 2 (a port value only), range `;step=` / `;unit=` and a string range (its length). The standard Audio and System menu rows are generated from `src/settings/settings.tsv` (`tools/gen_menu.sh` -> `src/front/menu_rows.inc`, the setdesc legacy / setup keys -> `src/setdesc/menu_flags.inc`; `make settings-doc`, stale = settings-check failure); the hand-written table is deleted. Row help = the `player_help` column: Player name now shows its translated player text; Audio output's help says "a saved device that is gone uses the display rule" (240 characters; translations kept). `game_language` loses the stale `legacy` apply word (the flat key was `language`, a core migration row: no behaviour change).
- (S2L F1 one env prefix, 12-11) Every player setting of this library is read from the environment as `NXGLUE_<X>` alone (no module name, no port `<P>_<X>` / `<P>_VK_<X>` spelling; ini keys unchanged); the launcher settings too (`NXGLUE_DATA_ROOT`, `_DATA_XDG`, `_PCORE`, `_PCORE_GUEST`, `_AFFINITY`, `_GAMEDATA`, `_FFMPEG_DIR`, `_FFMPEG_SYSTEM_DIRS`; `<P>_LOG_APPEND` is gone). Settings lists mark such items with `SETDESC_F_ENV_NXGLUE`. Direct cut-over: the old names are not read. Guard: tools/check-env-names.sh (make check).
- (movie-out-size, 12-10, PROPOSED, CONTRACTS 4.14 profile values) `[hos] MOVIE_OUT_SIZE = none | real`: with real, Decoder slot 14
  answers the real output buffer size + alignment 4096 (default none = 0, 0 as before). Cut and Thrust sizes its movie AudioOut
  buffers from it; with 0 its movie audio thread spun holding the movie lock. No ABI change. Test t_movie t_out_size_none / _real.
- (installer-details, owner 12-10) Setup details view shows the builder's code facts: the details page and the verbose
  building page add `Target:` (triple + CPU flags as compiled), `Module:` (the module compiling now, parts done of known),
  `Module code:` (its code in the game, compiled so far) and `Compiled code so far:`, from the tool's new `isa` / `code`
  protocol lines; the terse view is unchanged. Protocol `key=value` words are matched whole now (`out` vs `mod_out`).
  No ABI or layout change in the public header (engine-internal fields only). Test t_setup t_terse_verbose.
- (rebuild-unused-delete, 12-09, NXGLUE_ABI 2) Deleted calls with no caller: `syshost_warp_route`, `syshost_warp_arrived`, `syshost_warp_controllable_arrived` (the front end prints the arrival lines itself), `syshost_vsync_count`; `syshost_warp_frame` is now static in warp.c.
- (unlift-jpeg, PROPOSED, CONTRACTS 4.9 rows, no ABI step) nn::image JPEG decode row: `nn::image::JpegDecoder::Decode` of the work-buffer SDKs (family `image.jpegdec`, L2 layout variant jd1) on a vendored IJG libjpeg 8c (`third_party/libjpeg`, IJG licence, symbols `sh_*`), bit-exact with the SDK's own decoder (statuses and the out-of-memory point included); test `t_sdk_image`; sdkbind mode F generator.
- (app-portable-root, ports-in-monorepo U2 gap, 12-09, PROPOSED, CONTRACTS 4.16) `SYSHOST_PATHS_F_PORTABLE_SUBDIR` (additive flag bit in
  `SyshostPathsConfig.flags`; no layout or ABI change, syshost_paths.h has no SYSHOST_ABI part): the Linux portable root is
  `<exe folder>/<data_dir_name>`, not the exe folder. core/port sets it for an app package's unit. Test t_paths t_portable.
- (game-identity, ports-in-monorepo I1, owner 12-08, PROPOSED, CONTRACTS 6.3 r37) SYSHOST_ABI 13: the game's official
  title, publisher, version and icon from the control data in the player's own dump, read at run time
  (`SyshostGameIdentity`, `syshost_game_identity_dir`, `syshost_system_game_identity`, `syshost_game_identity_export`
  -> `<stem>.png` + `<stem>.title` for the OS menu; result `SYSHOST_E_IO`). Vendored stb_image.h v2.34 (JPEG only,
  internal linkage in src/img/img_codec.c). The same read gives the instance the game's locales. Test t_identity
  (synthetic control file and a JPEG it draws). Nothing derived from a dump is shipped.
- (lib-rename S3, owner 12-07) The rename bridge is deleted: only syshost_* / SYSHOST_* names exist (no forwarder headers, no env-name copy, no SDK aliases). No ABI number changed.
- One library version (lib-rename S2L F2, review proposal 3, owner lib-api-versions 12-06): SyshostConfig.abi,
  SyshostHost.abi and SyshostPlatConfig.abi carry NXGLUE_ABI (include/nxglue_abi.h); SYSHOST_ABI(_OLDEST), SYSHOST_PLAT_ABI_FIRST,
  the per-header SYSHOST_*_VERSION macros and syshost_abi() are deleted (no bridge, owner 12-07).
  SyshostWarpPort: its version-2 fields go by size (version NXGLUE_ABI, or 2 from a port spelled before F2). Layouts unchanged.
- (warp-arrival-helper + cheat-unlock-rows, 12-06, PROPOSED, CONTRACTS 4.18 r34; owner 12-06 "unlocks a warp needs are
  cheat-menu rows") Warp front end version 2 (`syshost_warp.h`, SYSHOST_WARP_VERSION 2, size-gated, version 1 ports
  unchanged): `syshost_warp_controllable` / `_arrival_name` (the port's control probe held 120 frames -> `[warp] arrived
  <name> controllable frame=N`, timeout -> failed line; the 14 ports' hand-written hold moves here); `SyshostWarpPort.unlocks[]`
  declared once -> Gameplay > Cheats action rows (`syshost_warp_unlock_settings(unlocks, n)`, queue run on the game thread, backend
  installed in a normal run through `install_unlocks`) and warp table `needs=` prerequisites; `<P>_UNLOCK_LIST` prints the
  declared rows. SYSHOST_ABI unchanged. Test t_warp (7 new cases).
- (lib-rename S1, owner 11-30) Renamed: hos-host is now sys-host (modules/sys-host, include/syshost*.h, syshost_* / Syshost* /
  SYSHOST_*, libsyshost*.a, env SYSHOST_*, SDK part sys-host). No ABI number changed. Old names work until lib-rename S3: include/hoshost*.h
  forwarders + include/hoshost_old_names.h, HOSHOST_* env copied to SYSHOST_* before main (new name wins), SDK aliases
  libhoshost*.a, include/hos-host, nxglue-hoshost.pc, part hos-host. -DNXGLUE_NO_COMPAT finds old names; S3 deletes them after the ports switch (owner 12-06).
- (movie-transcode, 12-06, PROPOSED, CONTRACTS 4.14.2 r34; owner rule 11-22) Per-box movie transcode: at setup, movies
  whose codec has no hardware decode on this box where the other codec has one (H.264 -> VP9 on stock Fedora Mesa /
  Intel drivers; VP9 -> H.264 with a SoC hardware encoder) are transcoded into the port's cache folder
  (`syshost_movie_transcode_plan` / `_run`, `include/syshost_movie_transcode.h`); the movie HLE opens the copy when
  `MOVIE_TRANSCODE_DIR` names that folder (off by default). Frames, timestamps and audio kept (checked per file),
  originals untouched, the encoder is the system's or the SoC's (none shipped). SYSHOST_MOVIE_VERSION and SYSHOST_ABI
  unchanged. Tests t_transcode_lookup, t_movie_tc. The setup binder (core/binders/nxglue_setup.h) runs it as a
  phase and passes its cache with the new `syshost_movie_transcode_use(dir)` (typed, owner 12-06 no-setenv rule);
  `MOVIE_TRANSCODE=off` also turns the run-time lookup off.
- (h2-lite, 12-05, PROPOSED, CONTRACTS 4.17 r32) Library services: the gaps the 14 ports' own service copies still filled.
  Family `mii` (mii:u, mii:e: no Miis, command counts logged; only when a services list names it, `on` / auto unchanged),
  fsp-srv OpenDataStorageByDataId through `syshost_sysdata.h` (setting `SYSHOST_SYSDATA_DIR`, default `sysdata`; neither a
  dump nor a listed stand-in = the old (2, 1001)), settings `SYSHOST_USER_NAME` (acc nickname, default Player) and
  `SYSHOST_DISPLAY_W` (am GetDefaultDisplayResolution width, default 1920). SYSHOST_SERVICES_VERSION 3 (additive),
  SYSHOST_ABI unchanged. Tests t_h2lite_mii, t_h2lite_values, t_h2lite_sysdata.
- (drop-romfs-bin, 12-05, PROPOSED; owner 12-05 "drop support for romfs.bin") No romfs.bin anywhere: the game reads the
  player's romfs/ folder in place. Only for installs from an older version whose folder was deleted:
  `syshost_romfs_open` reads `<folder>.bin` read only when the folder is missing (one stderr line asks for the folder
  back) and `syshost_dump_check` accepts it (an NX image header); removed in v0.4. core/rt movie binder: the
  `NXRT_MOVIE_ROMFS_IMAGE` path (no user) is gone. No ABI change.
- (core-log, 12-03, PROPOSED, CONTRACTS 4.4 r31; owner 12-03 one log policy) The log: stdout / stderr are kept, a tee copies both to `<data root>/logs/<code>.log` (no terminal) or `NXGLUE_LOG_FILE`; `NXGLUE_LOG_APPEND`; previous file kept as `.1`; `[log] v1` first line. Deprecated until v0.4.0: `<P>_LOG_APPEND`, the Linux `<data root>/<log_name>` file (now a link). Policy in `shared/logpolicy` (vendored `src/plat/nxglue_logpolicy.h`), tests core/port `t_port_log`. SYSHOST_ABI unchanged.
- (nsp-import, 12-03, PROPOSED, CONTRACTS 4.3 r30, framework CONTRACTS r8; owner item nsp-import-1203 A/I) Setup with an
  NSP/XCI: the setup browser and scan list game files a plug-in reads (scan also in ~/Emulation/roms/switch and
  RetroDECK), pair update files (same folder, updates/, ../updates/), pick the variant the port runs and write
  `<data dir>/gamefile/gamedata.src`; review row "Game data" read in place (default with AES instructions) or copy as
  folders. `nxglue_gamedata.h` ABI 1.1 (additive): `variants`, `need_option` / `need_label`, host option `data_root=`;
  plug-ins also found in `$APPIMAGE`/plugins and the data root's plugins/. SYSHOST_SETUP_VERSION 3, SYSHOST_ABI
  unchanged. Test t_setup_gamefile.
- (row 77 services-select, 12-01, PROPOSED, CONTRACTS 4.17 r27) Services lists: `SYSHOST_SERVICES=acc,nfp` turns on only the named families
  (acc am fs hid set time pctl aoc caps nim btm, plus nfp = the amiibo reader; `on` = all but nfp, as before), and the port value
  `syshost_services_select` (SYSHOST_SERVICES_VERSION 2, additive; the setting wins). Lets a port that still answers lm / apm / set / ...
  itself take only acc and nfp from the library without serving names twice. Test t_list_select.
- (M2b, 12-01, PROPOSED) `syshost_mods_features` (include/syshost_mods.h): the runtime switches the scan reads for nxmod,
  settings SYSHOST_MOD_MEM_WATCH (profile [hos] mod_mem_watch: watches and HUD values) and SYSHOST_MOD_HOOKS ([hos] mod_hooks,
  M4), both off by default (0 with tier off). Additive (one call); ships in the SYSHOST_ABI 11 step like M2a.
- (template-services, 11-30, PROPOSED, CONTRACTS 4.17 r26) The library services: acc:u0, appletOE, apm, lm, fsp-srv, hid, hid:sys, set,
  set:sys, time:u/a/s, pctl*, aoc:u, caps:*, nim:eca (src/front/svc_*.c) and the vsync event (`syshost_vsync_event`), own header
  `include/syshost_services.h` (SYSHOST_SERVICES_VERSION 1, outside SYSHOST_ABI). Setting `SYSHOST_SERVICES` auto (on only for a port
  without service copies) / on / off, `SYSHOST_SAVE_DIR`. Off by default for every port that has its own services. Test t_services.
- (M2a, 11-30, PROPOSED) Mods page: `syshost_mods_settings` (include/syshost_mods.h) gives the scan as one settings_desc.h list
  (tier row, folder row, one switch per mod; NO_PERSIST, RESTART, pending until the next start; unusable mods locked).
  Additive (one call); no SYSHOST_ABI step of its own: it ships in SYSHOST_ABI 11, the step of the 3DS RomFS layout below (mods-page-abi B). Test t_mods t_page.
- 3DS RomFS (hostsplit-1130 A, CONTRACTS 4.15.2 r25 PROPOSED, SYSHOST_ABI 11, additive; the two open structs keep
  their size, `layout` takes their reserved field): `SyshostRomfsOpen.layout` =
  `SYSHOST_ROMFS_LAYOUT_CTR` serves the 3DS level-3 image (0x28 header, tables first, UTF-16LE names) of the same tree,
  layers and sources (`syshost_romfs.h` version 5); image sources detect 3DS images (bare level 3 or behind IVFC) and
  `SyshostGamedataOpen.layout` passes the layout (`syshost_gamedata.h` version 2). Layout NX unchanged byte for byte.
  Test t_romfs3ds (synthetic images). Checked locally on a retail level 3: the CTR view of its own tree is
  byte-identical to it.
- Movie: the host-side loop player `syshost_movie_loop_*` (include/syshost_movie_loop.h, SYSHOST_MOVIE_VERSION 3, CONTRACTS 4.14.1 r24): a looping VP9 / H.264 background for host screens on the bundled FFmpeg, decode buffers made at open (aaa-loop-abi-1129).

- SDK diagnostics (CONTRACTS r35 4.19, own `SYSHOST_DIAG_VERSION 1`, no SYSHOST_ABI step; port move H3, owner 11-22): `include/syshost_diag.h` + src/diag: the nn::diag assertion / abort reports (printf text with register and stack arguments, Result, caller chain), sead halts (heap chain, ExpHeap checks) and output, and the heap wrappers that run the SDK's own body (heap log `LOG_HEAPS`, one line per failing caller, unit heaps x `UNIT_HEAP_SCALE` (default 4), null-address StandardAllocator cap `STDALLOC_CAP_MB` (default off)). Bound by core/rt's header-only `binders/nxglue_rt_diag.h`; the 14 ports drop their runtime/hle/diag.c + heaps.c copies.
- NUP decoded-file cache (CONTRACTS 4.15.1 PROPOSED step, `SYSHOST_NUP_VERSION 2`, additive, SYSHOST_ABI unchanged; owner item nup-zstd-random-fu1 11-26): small zstd files read again are decoded whole once into a bounded LRU (default 128 MiB, files up to 16 MiB; `syshost_nup_source_open`, `[hos] gamedata_cache_mb`), allocated at open; counters in `syshost_nup_source_stats`; romfscheck `--cache-mb N|off`, `--cache-file-mb`, `--rand-span MB` and a per-pass `nup` counter line.
- (H8, 11-22, PROPOSED) `syshost_paths.h` (data root, dev mode, shipped resources, the game-file delete guards: the ports'
  runtime/paths.c) and `syshost_setup_explain` + `SYSHOST_EXIT_NO_GAMEDATA` 3 / `_NO_GAMECODE` 4 / `_DATA_ROOT` 5
  (SYSHOST_SETUP_VERSION 2). Additive, outside SYSHOST_ABI. Tests t_paths, t_setup t_explain.
- NUP packages (CONTRACTS 4.15.1, own `SYSHOST_NUP_VERSION 1`, SYSHOST_ABI unchanged): `include/syshost_nup.h` reads NUP version 1 files in place (TOC SHA-256 checked, records bounds-checked, other versions refused): the romfs of the newest update over the base as a base source, exefs copied out with `syshost_nup_extract`, `syshost_nup_info`; zstd files decode on read through a stream pool, with our optional seek index (`syshost_nup_index_write`, `<data root>/.gamedata-index/`). `gamedata.src` gains `source = nup` and `index =`; a NUP path as override is sniffed. Vendored libzstd 1.5.7 decompress side (BSD-3-Clause). romfscheck `--nup`, `--info`, `--write-index`, `--interval`, `--extract`, `--rand-reads`.
- Game-data plug-ins M3 (CONTRACTS r22 PROPOSED 4.15, framework CONTRACTS r5 section 5; new `include/nxglue_gamedata.h`, own NXGLUE_GAMEDATA_ABI 1.0; SYSHOST_ABI unchanged): `source = plugin:<name>` in `gamedata.src` loads `nxglue-gamedata-<name>` (from `plugin =`, else `<exe dir>/plugins/`, else beside the executable; never a system path), checks its table and serves its program image through the block cache; `update =`, `plugin =` and `[options]` (as `key=value`) in `gamedata.src`; the index store (`<data root>/.gamedata-index/<name>.idx`, keyed, hashed, written then renamed) for plug-ins that save a scan; the block cache allocates its buffers at open (nothing on a read). `examples/gamedata_plugin` (test fixture: plain image + an indexed example stream, `xmp_pack`), `t_gamedata_plugin`, `romfscheck --override` + open time + 4 KiB random reads.
- Game-data sources M1 (CONTRACTS r21 PROPOSED 4.15, SYSHOST_ABI 10, additive, OLDEST stays 1): `include/syshost_romfs.h` version 4 takes a base source in place of the folder (`SyshostRomfsOpen.source`; no source = the version 3 image byte for byte); `include/syshost_gamedata.h` adds a plain RomFS image file reader, the image source (header and table check that refuses bad images at open, sharded CLOCK block cache with whole-block bypass, 16 MB default) and `syshost_gamedata_open` / `_open_root` (override, `gamedata.src`, `romfs/`, with the folder fallback rule). `syshost_romfs_file_replaced`; stats `src_*`, `cache_*`. romfscheck gains `--image`, `--root`, `--hash`, `--write`.
- Quit handler (POSIX, no ABI step): a repeat SIGINT / SIGTERM / SIGHUP within 500 ms of the first is the same request; only a later one ends the process. timeout(1) forwards its SIGTERM to the pid and to its group, and the old handler then ended the game (rc 143) without the quit sequence when a busy thread took the first signal before the second was sent (port-entry quit smoke, 2 of 6 runs).
- prepo (CONTRACTS 4.13, no ABI step): prepo:u, prepo:a and prepo:a2 accept every play report and drop it; the queries answer as an idle console (the ports kept their own accept-all stubs).
- Quit handler: SIGHUP (a closed terminal) sets the quit flag like SIGINT / SIGTERM, and on Windows Ctrl+C, Ctrl+Break and console close do too (`SetConsoleCtrlHandler`; a second event ends the process; `syshost_plat_quit_requested` returned 0 on Windows before). No ABI step (dup-fix B1 gap 1 + 2; the ports dropped their own handlers).
- Setup art and music final (row 7, no version step): the background is v17d's 32-frame loop (167 ms a frame, 5.33 s; was its 16-frame cut at 333 ms), the music is `sync_groove3a` (was r12_all), same paths and format. `mksetupbg.py` packs 1..32 frames.
- Folder copy for setup pages (syshost_dump.h version 2, not part of SYSHOST_ABI; dup-fix B2 11-20): `syshost_dump_copy_tree(src, dst, progress, ctx)` copies a folder tree per file as a copy-on-write clone (APFS), a hard link (same volume) or a byte copy, hidden names skipped, with progress. It replaces the ports' own romfs_copy_tree / romfs_dir_bytes copies (dup_check family romfs, row a5).
- Data mods (modding API M1, CONTRACTS r15 4.12, SYSHOST_ABI 9, additive, OLDEST stays 1): `include/syshost_mods.h` scans the mods folder (the plain, console, Ryujinx and loose layouts), reads `mod.toml` format 1 (a strict TOML subset; statuses for every bad or unusable mod, never fatal), keeps the load order (top wins), switches, grants and options in `mods-state.ini`, and gives the enabled mods' RomFS layers. `syshost_romfs.h` version 3 takes them (`SyshostRomfsOpen.layers`, size-gated): replace, add, case-insensitive match under the base spelling, aliases, a conflict report; no layer = the version 2 image byte for byte. Settings `SYSHOST_MODS` (default data) and `SYSHOST_MODS_DIR`. `romfscheck --mods`. A port adopts it by passing `syshost_mods_layers()` into its `syshost_romfs_open`; nothing changes for a port that does not.
- Port profile (framework CONTRACTS r2 section 5; no ABI step): every `SYSHOST_<X>` lookup falls back to the port's `nxglue.profile` `[hos] <X>` after the environment; the menu rows take a `[hos]` value as the port default (ORIGIN_PORT: ini, menu and environment win); `[port] prefix` is the env alias when `SyshostConfig.settings_prefix` is NULL (a code prefix wins, a different profile one is warned about).
- System data stand-in list out of the library (a default change for all ports): `SYSHOST_SYSDATA_STANDIN_IDS` (new, port value, empty by default) lists the archive ids that may get the empty stand-in; the built-in MiiModel row is gone. No port in the fleet opens it through sys-host today; a port that wants it sets `[hos] sysdata_standin_ids = 0100000000000802`.
- Setup art and music (setup flow S4, CONTRACTS 4.3, no version step): `syshost_setup_art` / `syshost_setup_music` / `syshost_setup_assets_free` give the setup screen's own background loop (v17d) and music loop (r12_all), CC BY 4.0 (nxglue contributors, `assets/setup/LICENSE-assets`); stb_vorbis v1.25 vendored with internal linkage. The picker footer drops "Y drives" (Y is the binder's music toggle).
- IR camera seam (`syshost_irs.h`, CONTRACTS 4.10, docs/IRS.md): the `irs` service (off by default, profile value `irs` / `SYSHOST_IRS`), a per-npad provider with a "no IR camera" default, the mode notification and a state ring for a port's guest-function hook. Own version, no ABI step.
- nn::os sync rows (SDK-HLE S4a, SYSHOST_ABI 8, additive, OLDEST stays 1): 63 L2 rows on the kernel through SyshostSync (cur_tls, syshost_set_sync(NULL) valid); opt-in per port (sdk_bind lists os); core/rt bridge gains nxrt_bridge_sync (NXRT_BRIDGE_ABI 3, additive, 1 and 2 still accepted).
- Button prompts (CONTRACTS 4.11, SYSHOST_ABI 7, additive, OLDEST stays 1): the button font (shared font type 5) is now sys-host's own glyph bank (`assets/buttons/syshost_buttons.ttf`, our drawings + DejaVu Sans Bold letters), so a port without a console dump shows button pictures instead of the Standard font's fallback. `syshost_pl_buttons` takes the player's device facts (family, bindings) and picks Nintendo, Xbox-style, PlayStation-style, positional or keycap drawings at the bound position; new System row `button_prompts` (Auto default; "Console font" listed only when the dump has the Ext font). Default change for every port: with a dump, the dump's Ext font is used only when the player picks "Console font".
- Fault note (CONTRACTS 4.4, SYSHOST_ABI 7 too: same step as the button prompts, no new ABI number, additive): `syshost_plat_set_fault_note(note)` registers one async-signal-safe function that the crash handler calls with the fault address before it reports; core/rt registers `nxrt_fiber_fault_note` so a fiber host-stack overflow prints a "[fiber] host stack overflow" line before the FATAL.


- zlib SDK rows (CONTRACTS 4.9 r14, L0): nn::util one-shot `DecompressZlib` / `DecompressGzip` / `DecompressDeflate` / `GetGzipDecompressedSize` (family `zlib.inflate`) and the `nnutilZlib_` crc32 / adler32 checksums (family `zlib.check`) on a vendored zlib 1.3.1 (inflate side, `Z_PREFIX`); compression and zlib's own stream API stay lifted. C-named rows (lint prototype in `tests/sdk/cprotos.tsv`). No ABI step.
- Audio-host library output (AH3, SYSHOST_ABI 6 together with AH2 below: one step): `SyshostConfig.audio_out` (audio-host's library output; wins over the deprecated `.audio_sink`). `libsyshost.a` no longer carries audio-host's objects: sys-host's own are `libsyshost_objs.a`, and on ELF targets `libsyshost.a` is a linker script naming it and audio-host's two archives (unmigrated ports link unchanged; it goes at the cut). The pkg target ships the three archives.

- SDK table (`syshost_sdk.h`, `nx_sdk_row.h`, CONTRACTS 4.9): rows for SDK API functions implemented in the library (pilot: two nn::util rows), the c++filt row lint, `SyshostSync` declared. SYSHOST_ABI 5 (additive, OLDEST stays 1).
- Audio moved to audio-host (AH2, `modules/audio-host`): audren:u, audout:u and hwopus are forwarded with byte-identical output. SYSHOST_ABI 6 (one step with AH3 below it, additive, OLDEST stays 1): `SyshostConfig.audio` (AH2) and `SyshostConfig.audio_out` (AH3); `SyshostAudioSink`, `.audio_sink`, `.audren_work_buffer` and `syshost_audio_set` are deprecated and still work. `libsyshost.a` carries audio-host's objects during the staging window.
- csrng (CONTRACTS 4.8): `GenerateRandomBytes` fills the output buffer from the host CSPRNG (the port stubs left it untouched).
- Account applets (`syshost_account.h`, CONTRACTS 4.7): the local user, `ShowUserSelector` / `ShowUserCreator` answers. Own version, no ABI step.
- amiibo / NFC reader (`syshost_nfp.h`, CONTRACTS 4.6, docs/NFP.md): `nfp:user` + `nfc:user`, keyless tag files, default off. Own version, no ABI step.
- hwopus (CONTRACTS 4.5): the hardware Opus decoder service over vendored libopus 1.6.1 (BSD-3-Clause, third_party/opus). No ABI step.
- Platform layer (`syshost_plat.h`, CONTRACTS 4.4): the OS layer of the ports' runtimes (window reserve, write tracking, crash handler, thread naming, clock, log). SYSHOST_ABI 4 (additive, OLDEST stays 1).
- Tests: `t_hitch_commit_small_save` takes the best of 3 repeats.

## 0.2.3 (ABI 3)

0.2.2 was prepared, tagged and pushed (2026-11-17) but never released (no GitHub release object): this release carries it (section below) since the published 0.2.1. SYSHOST_ABI stays 3 (every addition since 0.2.2 is additive with its own header version).

- Setup engine (`syshost_setup.h`): the headless first-launch flow (find the dump, check it, set up the game folder) with the app-update policy; the browser lists Steam roots (resolved symlinks, Flatpak, `libraryfolders.vdf`) and Select toggles hidden folders (`show_hidden`, `hidden_changed`).
- Shared fonts: typed shared fonts need Latin and `?`, and come from the console dump by name (`pl`).

- System data archives (`syshost_sysdata.h`, setting `SYSHOST_SYSDATA_STANDIN`, default on): a port serves OpenDataStorageByDataId from the player's dumped `<id>.romfs`; when it is missing and the id is on the stand-in list (MiiModel 0100000000000802 only), a generated 256-byte empty RomFS (root folder, no files) is served and logged as `sysarchive <id>: stand-in (empty)`. Nothing shipped, no file written; a dump always wins. Additive, own version (1), ABI unchanged.
- Warp points, debug unlocks and the route arrival line (`syshost_warp.h`, docs/WARP.md, `tools/route_check.py`): the shared front end of the ports' dev warps, moved into the library; `<PREFIX>_ROUTE` names a test route, `[route] arrived <name> scene=<s> frame=<f>` is the harness arrival signal. Dev-only, off unless its env is set. Additive, own version, ABI unchanged.
- Virtual RomFS (`syshost_romfs.h`): the game's RomFS image served from the extracted romfs/ folder (header and tables in
  memory, file bytes by pread, an LRU of host fds), byte-identical to the ports' old romfs_build image. Folder only: no romfs.bin is read
  or written. Additive, own version (2), ABI unchanged. Tool `build/romfscheck` (layout, read-all, bench).
- Rolling save backups (`syshost_savebak.h`, setting `SYSHOST_SAVE_BACKUPS`, docs/SAVE-BACKUPS.md): newest N dated copies of a save folder, atomic, capped, worker for big folders. Additive, own version, ABI unchanged.

## 0.2.2 (ABI 3; folded into 0.2.3; tag pushed 2026-11-17, no GitHub release)

- Menu rows and system settings (CONTRACTS r4, `SYSHOST_ABI` 3, additive): the standard Audio and System rows
  (`SyshostMenuRow`, `syshost_menu_*`), Volume (the ini keeps its 0..2 fraction), Audio output, Reverb, Language and
  Region (`SyshostSystem`, `syshost_system*`, `syshost_game_locales_*`, `syshost_audio_device_pick`).
- Dump check (`syshost_dump.h`): the expected title and build id of a user's dump.
- `settings_desc.h` re-vendored from gfx-host r45 (`SETDESC_F_REBUILD`, `SETDESC_F_KNOWN_V1` 0x7f): menu apply marks.
- Not frozen before v0.3.0; ports pin a commit.

## 0.2.1 (first release, pre-release quality, ABI 2)

- Public header, create/destroy path, host table, ABI layout check, seam check, test harness, fakes, recording and replay tools (M0).
- `pl` shared-font module with an OS font source, embedded M PLUS 1p (OFL) as last resort, per-type Chinese and Korean, `fontprobe --card` test cards (M1).
- `audren:u` and `audout:u` at IPC level: object table, port sink, timers, underrun count per 10 s window (M2). `SYSHOST_ABI` 2: `SyshostConfig.audio_sink`, `.audren_work_buffer`, `syshost_audio_set`.
- Shared 14-column settings format and generator (`docs/SETTINGS.md`, `docs/SETTINGS-FORMAT.md`), dynamic choices.
- Not frozen before v0.3.0; ports pin a commit.
