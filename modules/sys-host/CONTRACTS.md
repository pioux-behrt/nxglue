# sys-host contracts
# sys-host contracts (2026-12-15, r35 PROPOSED (play-tables, owner 12-15): 4.18.1 the level select: `SyshostWarpPort.levels` appended (size-gated), `syshost_warp_level_settings`, the port's hand-written `runtime/warps.tsv` as Gameplay > Level select rows and the env's point ids; SYSHOST_ABI unchanged; r34 PROPOSED (warp-arrival-helper + cheat-unlock-rows, owner 12-06): 4.18 the warp front end version 2 (`include/syshost_warp.h`, own SYSHOST_WARP_VERSION 2, outside SYSHOST_ABI): the arrival hold `syshost_warp_controllable` (the port's control probe held 120 frames -> `[warp] arrived <name> controllable frame=N`, timeout 3600 frames -> failed line), the port's unlocks declared once (`SyshostWarpPort.unlocks[]`) served as Gameplay > Cheats action rows (`syshost_warp_unlock_settings`, queued, run on the game thread through `syshost_warp_unlock_due` / `_run`) and as the warp table's `needs=` prerequisites; SyshostWarpPort fields appended (size-gated, version 1 ports keep working), SyshostWarpBackend.install_unlocks appended (read for version 2 ports); SYSHOST_ABI unchanged; r33 PROPOSED (user-name, owner 12-06): 6.1 menu row `user_name` (System page "Player name", row type `SYSHOST_SET_TEXT` 5 = settings_desc STRING + `SETDESC_F_TEXT_EDIT`: the menu types it with the on-screen keyboard, at most 10 characters; stored as UTF-8 of at most `SYSHOST_USER_NAME_MAX` 31 bytes, control characters and broken sequences dropped, "" = Player), 4.17 acc nickname = that row (default Player for every port; `NXGLUE_USER_NAME` env locks it, profile `[hos] user_name` is a port default), read at each call; SYSHOST_ABI unchanged (a new row type value and limit, no struct or call changed); r32 PROPOSED (h2-lite): 4.17 services family `mii` (only when a list names it), settings NXGLUE_USER_NAME / NXGLUE_DEBUG_FACT=display_w / NXGLUE_SYSDATA_DIR, fsp-srv OpenDataStorageByDataId through `syshost_sysdata.h`; SYSHOST_SERVICES_VERSION 3 (additive), SYSHOST_ABI unchanged; r31 PROPOSED (core-log): 4.4 the log policy (stdout / stderr kept, a tee to <data root>/logs/<code>.log, NXGLUE_LOG_FILE / NXGLUE_LOG_APPEND; `_LOG_APPEND` and the Linux `log_name` file deprecated until v0.4.0), SYSHOST_ABI unchanged; r30 PROPOSED (nsp-import): 4.3 setup with a game file (an NSP/XCI read in place through a plug-in, or copied as folders), SYSHOST_SETUP_VERSION 3; 4.15 the plug-in ABI 1.1 calls used (framework CONTRACTS r8); SYSHOST_ABI unchanged; r29 PROPOSED (gamedata M4): 4.15.3 no extracted folders: `syshost_gamedata_exefs` (a plug-in game file's code files to exefs/), `syshost_gamedata_has`, dump check + setup + core/port start-up check through them; `include/syshost_gamedata.h` version 3, SYSHOST_ABI 12 (additive, OLDEST stays 1); r28 PROPOSED (modding M2b): 4.12 `syshost_mods_features` + settings NXGLUE_DEBUG_TEST=mod_mem_watch, NXGLUE_DEBUG_TEST=mod_hooks (off by default), no SYSHOST_ABI step of its own; r27 PROPOSED (row 77, services-select): 4.17 services lists (`NXGLUE_DEBUG_TEST=services=acc,nfp`: only the named families; nfp in the list turns the amiibo reader on) and the port value `syshost_services_select`, SYSHOST_SERVICES_VERSION 2, additive, SYSHOST_ABI unchanged; r26 PROPOSED (template-services): 4.17 the library services (`include/syshost_services.h`, own SYSHOST_SERVICES_VERSION 1, outside SYSHOST_ABI; setting NXGLUE_DEBUG_TEST=services auto = on only for a port with no service copies, NXGLUE_SAVE_DIR; SYSHOST_ABI unchanged, no struct or call changed); r25 PROPOSED (hostsplit-1130 A, owner approved SYSHOST_ABI 11): 4.15.2 the 3DS RomFS layout (`include/syshost_romfs.h` version 5, `include/syshost_gamedata.h` version 2), SYSHOST_ABI 11 (additive, OLDEST stays 1; shared with syshost_mods_settings); r24 PROPOSED (aaa-loop, owner approved 11-29 item aaa-loop-abi-1129): 4.14.1 the host-side loop player `include/syshost_movie_loop.h`, SYSHOST_MOVIE_VERSION 3 (additive: new calls only; SYSHOST_ABI unchanged); r23 PROPOSED (H8; was r22, renumbered at the rebase behind the game-data plug-ins): 4.3 `syshost_setup_explain` + the SYSHOST_EXIT_* codes (SYSHOST_SETUP_VERSION 2), 4.16 data root `syshost_paths.h`; r22 PROPOSED: 4.15 game-data plug-ins M3 (`include/nxglue_gamedata.h`, own NXGLUE_GAMEDATA_ABI 1.0, not part of SYSHOST_ABI; the loader, the index store, `gamedata.src` keys `update`, `plugin`, `[options]`; the block cache allocates nothing on a read; SYSHOST_ABI unchanged, no sys-host struct or call changed); r21 PROPOSED: 4.15 game-data sources (`include/syshost_gamedata.h`, `include/syshost_romfs.h` version 4: a base source in place of the folder, the RomFS image source and its block cache, `gamedata.src`), SYSHOST_ABI 10 (additive, OLDEST stays 1); keyreplay PROPOSED: 4.14 a mid-stream hardware failure replays from the last key frame (MOVIE_HWDEC_FAIL_AT for tests; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r20 PROPOSED: 4.14 movie zero-copy (SyshostMovieHost.present_dmabuf + render_node appended, SyshostDmabufFrame, setting MOVIE_ZEROCOPY, stats zc_frames / zc_fallbacks; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r19 PROPOSED: 4.14 one movie backend per FFmpeg major (FFmpeg 9 / 8 / 7) and the FFmpeg choice across majors (profile value MOVIE_CODEC; MOVIE_FFMPEG gains off; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r18 PROPOSED: 4.14 movie FFmpeg at run time + hardware decode (profile values MOVIE_HWDEC*, MOVIE_FFMPEG*; stats appended, size-gated; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r17 PROPOSED: 4.14 the movie HLE (`include/syshost_movie.h`, own version 1, own archive libsyshost_movie.a; SYSHOST_ABI unchanged); r16 PROPOSED: 4.13 prepo (play reports accepted and dropped; SYSHOST_ABI unchanged); r15 PROPOSED : 4.12 Mods (`include/syshost_mods.h`: the mods folder scan, `mod.toml` format 1, statuses, load order top wins, tiers and grants, the state file, limits) and the RomFS mod layers (`include/syshost_romfs.h` version 3, size-gated; no layer = the version 2 image byte for byte); SYSHOST_ABI 9 (additive, OLDEST stays 1); settings rows `NXGLUE_DEBUG_TEST=mods_tier`, `NXGLUE_MODS_DIR` (6); r14 PROPOSED: 4.9 zlib rows (families zlib.inflate, zlib.check; vendored zlib 1.3.1 inflate side, Z_PREFIX) and C-named rows (prototype in tests/sdk/cprotos.tsv); SYSHOST_ABI unchanged (no public struct or call changed); r13 PROPOSED: 4.11 button prompts + 4.4 fault note (`syshost_plat_set_fault_note`, same ABI step), SYSHOST_ABI 7 (additive, OLDEST stays 1): `SyshostButtonFacts`, `syshost_pl_buttons`, `SYSHOST_BTN_*`, the type-5 default becomes sys-host's own glyph bank, menu row `button_prompts` (6.1); r12 PROPOSED: AH3, SYSHOST_ABI 6 (the same step as r11, one bump 5 -> 6; additive: OLDEST stays 1): SyshostConfig.audio_out (audio-host's library output for the instance sys-host makes; the port's sink becomes optional); libsyshost.a carries no audio-host object (linker script on ELF); r11 PROPOSED: AH2, 4.2 and 4.5 moved to audio-host (modules/audio-host CONTRACTS r1), sys-host forwards them; SYSHOST_ABI 6 (additive: OLDEST stays 1; carries r11 and r12): SyshostConfig.audio; SyshostAudioSink, .audio_sink, .audren_work_buffer and syshost_audio_set deprecated, still working; r10 PROPOSED: 4.9 the SDK table (include/syshost_sdk.h, include/nx_sdk_row.h), SYSHOST_ABI 5 (additive: OLDEST stays 1); r9 PROPOSED: 4.8 csrng (SyshostHost / SYSHOST_ABI unchanged); r8 PROPOSED: 4.7 account applets (own header syshost_account.h, SYSHOST_ABI unchanged); r7 PROPOSED: 4.6 nfp (amiibo reader, own header syshost_nfp.h, SYSHOST_ABI unchanged, default off); r6 PROPOSED: hwopus (4.5), no SYSHOST_ABI step (no public struct or call changed); r5 PROPOSED: the platform layer (4.4, include/syshost_plat.h), SYSHOST_ABI 4 (additive: OLDEST stays 1); r4 2026-11-15 (in force, main 85e6f0c): menu rows and the system language / region (6.1, 6.2), SYSHOST_ABI 3 (additive: OLDEST stays 1); r3 2026-11-14: M2 audren / audout (4.2), SYSHOST_ABI 2; not frozen)
# sys-host contracts (2026-12-11, r35 (install-pipelines, owner 12-11; owner-ok 12-11 ipipe-abi): 4.3 `SYSHOST_SETUP_PH_SKIPPABLE` (a CALL phase the player may skip: the building page's "Skip (finish while playing)" row, script action `skip`; a skipped phase counts as done) and `SyshostSetupIo.detail` appended (read by size: up to `SYSHOST_SETUP_IO_DETAIL_ROWS` 3 rows of a CALL phase's own facts in the details view); SYSHOST_SETUP_VERSION and SYSHOST_ABI unchanged; r34 PROPOSED (movie-transcode): 4.14.2 the per-box movie transcode (`include/syshost_movie_transcode.h`, new calls only; settings MOVIE_TRANSCODE, MOVIE_TRANSCODE_DIR (off by default), _EXT, _ENCODERS, _CRF); SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged; r33 PROPOSED (user-name, owner 12-06): 6.1 menu row `user_name` (System page "Player name", row type `SYSHOST_SET_TEXT` 5 = settings_desc STRING + `SETDESC_F_TEXT_EDIT`: the menu types it with the on-screen keyboard, at most 10 characters; stored as UTF-8 of at most `SYSHOST_USER_NAME_MAX` 31 bytes, control characters and broken sequences dropped, "" = Player), 4.17 acc nickname = that row (default Player for every port; `NXGLUE_USER_NAME` env locks it, profile `[hos] user_name` is a port default), read at each call; SYSHOST_ABI unchanged (a new row type value and limit, no struct or call changed); r32 PROPOSED (h2-lite): 4.17 services family `mii` (only when a list names it), settings NXGLUE_USER_NAME / NXGLUE_DEBUG_FACT=display_w / NXGLUE_SYSDATA_DIR, fsp-srv OpenDataStorageByDataId through `syshost_sysdata.h`; SYSHOST_SERVICES_VERSION 3 (additive), SYSHOST_ABI unchanged; r31 PROPOSED (core-log): 4.4 the log policy (stdout / stderr kept, a tee to <data root>/logs/<code>.log, NXGLUE_LOG_FILE / NXGLUE_LOG_APPEND; `_LOG_APPEND` and the Linux `log_name` file deprecated until v0.4.0), SYSHOST_ABI unchanged; r30 PROPOSED (nsp-import): 4.3 setup with a game file (an NSP/XCI read in place through a plug-in, or copied as folders), SYSHOST_SETUP_VERSION 3; 4.15 the plug-in ABI 1.1 calls used (framework CONTRACTS r8); SYSHOST_ABI unchanged; r29 PROPOSED (gamedata M4): 4.15.3 no extracted folders: `syshost_gamedata_exefs` (a plug-in game file's code files to exefs/), `syshost_gamedata_has`, dump check + setup + core/port start-up check through them; `include/syshost_gamedata.h` version 3, SYSHOST_ABI 12 (additive, OLDEST stays 1); r28 PROPOSED (modding M2b): 4.12 `syshost_mods_features` + settings NXGLUE_DEBUG_TEST=mod_mem_watch, NXGLUE_DEBUG_TEST=mod_hooks (off by default), no SYSHOST_ABI step of its own; r27 PROPOSED (row 77, services-select): 4.17 services lists (`NXGLUE_DEBUG_TEST=services=acc,nfp`: only the named families; nfp in the list turns the amiibo reader on) and the port value `syshost_services_select`, SYSHOST_SERVICES_VERSION 2, additive, SYSHOST_ABI unchanged; r26 PROPOSED (template-services): 4.17 the library services (`include/syshost_services.h`, own SYSHOST_SERVICES_VERSION 1, outside SYSHOST_ABI; setting NXGLUE_DEBUG_TEST=services auto = on only for a port with no service copies, NXGLUE_SAVE_DIR; SYSHOST_ABI unchanged, no struct or call changed); r25 PROPOSED (hostsplit-1130 A, owner approved SYSHOST_ABI 11): 4.15.2 the 3DS RomFS layout (`include/syshost_romfs.h` version 5, `include/syshost_gamedata.h` version 2), SYSHOST_ABI 11 (additive, OLDEST stays 1; shared with syshost_mods_settings); r24 PROPOSED (aaa-loop, owner approved 11-29 item aaa-loop-abi-1129): 4.14.1 the host-side loop player `include/syshost_movie_loop.h`, SYSHOST_MOVIE_VERSION 3 (additive: new calls only; SYSHOST_ABI unchanged); r23 PROPOSED (H8; was r22, renumbered at the rebase behind the game-data plug-ins): 4.3 `syshost_setup_explain` + the SYSHOST_EXIT_* codes (SYSHOST_SETUP_VERSION 2), 4.16 data root `syshost_paths.h`; r22 PROPOSED: 4.15 game-data plug-ins M3 (`include/nxglue_gamedata.h`, own NXGLUE_GAMEDATA_ABI 1.0, not part of SYSHOST_ABI; the loader, the index store, `gamedata.src` keys `update`, `plugin`, `[options]`; the block cache allocates nothing on a read; SYSHOST_ABI unchanged, no sys-host struct or call changed); r21 PROPOSED: 4.15 game-data sources (`include/syshost_gamedata.h`, `include/syshost_romfs.h` version 4: a base source in place of the folder, the RomFS image source and its block cache, `gamedata.src`), SYSHOST_ABI 10 (additive, OLDEST stays 1); keyreplay PROPOSED: 4.14 a mid-stream hardware failure replays from the last key frame (MOVIE_HWDEC_FAIL_AT for tests; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r20 PROPOSED: 4.14 movie zero-copy (SyshostMovieHost.present_dmabuf + render_node appended, SyshostDmabufFrame, setting MOVIE_ZEROCOPY, stats zc_frames / zc_fallbacks; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r19 PROPOSED: 4.14 one movie backend per FFmpeg major (FFmpeg 9 / 8 / 7) and the FFmpeg choice across majors (profile value MOVIE_CODEC; MOVIE_FFMPEG gains off; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r18 PROPOSED: 4.14 movie FFmpeg at run time + hardware decode (profile values MOVIE_HWDEC*, MOVIE_FFMPEG*; stats appended, size-gated; SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged); r17 PROPOSED: 4.14 the movie HLE (`include/syshost_movie.h`, own version 1, own archive libsyshost_movie.a; SYSHOST_ABI unchanged); r16 PROPOSED: 4.13 prepo (play reports accepted and dropped; SYSHOST_ABI unchanged); r15 PROPOSED : 4.12 Mods (`include/syshost_mods.h`: the mods folder scan, `mod.toml` format 1, statuses, load order top wins, tiers and grants, the state file, limits) and the RomFS mod layers (`include/syshost_romfs.h` version 3, size-gated; no layer = the version 2 image byte for byte); SYSHOST_ABI 9 (additive, OLDEST stays 1); settings rows `NXGLUE_DEBUG_TEST=mods_tier`, `NXGLUE_MODS_DIR` (6); r14 PROPOSED: 4.9 zlib rows (families zlib.inflate, zlib.check; vendored zlib 1.3.1 inflate side, Z_PREFIX) and C-named rows (prototype in tests/sdk/cprotos.tsv); SYSHOST_ABI unchanged (no public struct or call changed); r13 PROPOSED: 4.11 button prompts + 4.4 fault note (`syshost_plat_set_fault_note`, same ABI step), SYSHOST_ABI 7 (additive, OLDEST stays 1): `SyshostButtonFacts`, `syshost_pl_buttons`, `SYSHOST_BTN_*`, the type-5 default becomes sys-host's own glyph bank, menu row `button_prompts` (6.1); r12 PROPOSED: AH3, SYSHOST_ABI 6 (the same step as r11, one bump 5 -> 6; additive: OLDEST stays 1): SyshostConfig.audio_out (audio-host's library output for the instance sys-host makes; the port's sink becomes optional); libsyshost.a carries no audio-host object (linker script on ELF); r11 PROPOSED: AH2, 4.2 and 4.5 moved to audio-host (modules/audio-host CONTRACTS r1), sys-host forwards them; SYSHOST_ABI 6 (additive: OLDEST stays 1; carries r11 and r12): SyshostConfig.audio; SyshostAudioSink, .audio_sink, .audren_work_buffer and syshost_audio_set deprecated, still working; r10 PROPOSED: 4.9 the SDK table (include/syshost_sdk.h, include/nx_sdk_row.h), SYSHOST_ABI 5 (additive: OLDEST stays 1); r9 PROPOSED: 4.8 csrng (SyshostHost / SYSHOST_ABI unchanged); r8 PROPOSED: 4.7 account applets (own header syshost_account.h, SYSHOST_ABI unchanged); r7 PROPOSED: 4.6 nfp (amiibo reader, own header syshost_nfp.h, SYSHOST_ABI unchanged, default off); r6 PROPOSED: hwopus (4.5), no SYSHOST_ABI step (no public struct or call changed); r5 PROPOSED: the platform layer (4.4, include/syshost_plat.h), SYSHOST_ABI 4 (additive: OLDEST stays 1); r4 2026-11-15 (in force, main 85e6f0c): menu rows and the system language / region (6.1, 6.2), SYSHOST_ABI 3 (additive: OLDEST stays 1); r3 2026-11-14: M2 audren / audout (4.2), SYSHOST_ABI 2; not frozen)

This document is for someone who writes tests from it and `include/syshost.h` alone. Where this document and other
prose differ, this document is the contract and the prose is a bug. In cross-repo text it is "sys-host CONTRACTS".
It describes the present; its history is in git and CHANGELOG. A public struct or call that changes meaning steps the
one library version `NXGLUE_ABI` (top-level CONTRACTS 3); fields added at a size-gated struct's end and new calls do not.

## 0. Common rules

- C11, MIT, one static library `libsyshost.a`. No dependency of the core on SDL or any graphics library. Vendored
  third-party code is built into it (THIRD_PARTY.md).
- Config-then-create: an inert `SyshostConfig`, then `syshost_create`, which succeeds completely or leaves nothing.
  Every call takes the opaque `SyshostInstance *`. More than one instance per process is allowed (the unit tests).
- Every public struct starts with `uint32_t size`. A reader checks optional fields with `SYSHOST_HAS(s, T, field)`.
- Guest addresses are `uint64_t` everywhere. No public struct holds a pointer-width-dependent guest field.
- The library never reads the port's globals, never calls guest code, and holds no internal lock while it calls
  `event_signal`, `block_begin` or a UI callback.
- Behaviour that depends on the game is a profile value with a safe default, never a test of the game's identity.
- No game-derived data in the repo (section 7.3).

## 1. Versions, results, sizes

### 1.1 Versions

| Item | Rule | Test |
|---|---|---|
| `NXGLUE_ABI` | the one library version. `syshost_create` refuses `SyshostConfig.abi` or `SyshostHost.abi` other than `NXGLUE_ABI` with `SYSHOST_E_ABI`. New fields go only at a struct's end; new calls are free | `t_abi_range` |
| `syshost_version_string()` | `"sys-host <major>.<minor>.<patch> abi <N> (<git rev>)"`; logged once at create through `SyshostHost.log` | `t_version_string`, `t_create_destroy` |
| Layout | every field of every public struct is pinned in `tests/abi/layout_lp64.h` and `layout_ilp32.h`, generated from the headers `syshost.h` and `syshost_plat.h` (`make abi-layout`); `make abi-check` fails on a stale file, and a layout change needs `make abi-layout` in the same commit | `make abi-check` |

### 1.2 Struct sizes

- **Version-1 size** of a struct: its `sizeof` in the first release that has it (pinned in the layout files).
- A `size` smaller than the version-1 size: `SYSHOST_E_INVALID`. A larger `size` is accepted; the unknown tail is
  ignored (`t_larger_structs_accepted`).
- `SyshostReq.size` and `SyshostResp.size` are checked by `syshost_object_request` the same way.

### 1.3 Results

`SYSHOST_OK` 0; `SYSHOST_E_INVALID` -1 (NULL argument, small size, bad value); `SYSHOST_E_ABI` -2;
`SYSHOST_E_NO_MEMORY` -3; `SYSHOST_E_UNIMPLEMENTED` -4 (a call that is declared but not built; never for
a call listed in section 4 after v0.3.0); `SYSHOST_E_NOT_FOUND` -5 (unknown object id or menu key); `SYSHOST_E_LOCKED` -6 (a menu value the environment set; a profile file named after the read); `SYSHOST_E_LIMIT` -7 (an output array too small). `syshost_result_name` gives the macro name,
`"?"` for anything else (`t_result_names`).

## 2. Instance

### 2.1 `syshost_create(cfg, &inst)` / `syshost_destroy(inst)`

| Precondition | Result |
|---|---|
| `cfg` or `out` NULL; `cfg->size` below version 1 | `SYSHOST_E_INVALID`, `*out` = NULL when `out` is not NULL |
| `cfg->abi` or `cfg->host->abi` out of range | `SYSHOST_E_ABI` |
| `cfg->host` NULL, its size below version 1, or `fatal`, `guest_alloc`, `g2h` NULL | `SYSHOST_E_INVALID` |
| `guest_abi` not `SYSHOST_GUEST_LP64` / `SYSHOST_GUEST_ILP32`; any `flags` bit; `settings_prefix` of 32 bytes or more | `SYSHOST_E_INVALID` |
| otherwise | `SYSHOST_OK`; the host table is copied (the caller's may go away); one INFO log line with the version string and the guest ABI |

`syshost_destroy(NULL)` is ignored. Tests: `t_create_destroy`, `t_two_instances`, `t_invalid_args`.

### 2.2 Host table (`SyshostHost`)

Required: `fatal` (never returns), `guest_alloc`, `g2h`. Everything else may be NULL; a module that needs a NULL entry
answers "not available" (its section says which). `os_write` must be called before the OS writes guest pages (soft write
tracking of the graphics library). `event_*`, `shmem_create`, `tmem_resolve`, `block_begin` / `block_end` map onto the
port's kernel, which the port owns. `pad_poll` is reserved (no `struct SyshostPad` yet; nothing calls it).

### 2.3 `syshost_reset(inst)`

In-place reboot. The port calls it after guest threads stopped and before guest memory is wiped. It resets the audio
services (before guest memory goes: the renderers read it), pl, nfp, the library services and irs, and returns
`SYSHOST_OK`; NULL is `SYSHOST_E_INVALID`.

## 3. IPC level

### 3.1 Calls

| Call | Behaviour |
|---|---|
| `syshost_service_open(inst, name)` | an object id for a service a module of section 4 serves (the audio services, forwarded to audio-host; hwopus; nfp; irs; prepo; the library services of 4.17 while they are on); 0 for every other name; NULL arguments 0. The port keeps its own service for a 0 |
| `syshost_object_request(inst, obj, req, resp)` | `SYSHOST_E_INVALID` for NULL or small structs; `SYSHOST_E_NOT_FOUND` for an unknown object id; else the object's module answers |
| `syshost_object_release(inst, obj)` | releases the object; an unknown id is ignored |

`SyshostReq` / `SyshostResp` mirror the ports' `IpcReq` / `IpcResp`: command id, payload after the SFCI header,
copy / move handles, x / a / b / c buffers (guest addresses), new objects as sys-host object ids. Tests:
`t_unknown_service_is_zero`, `t_replay_against_syshost_is_unimplemented`.

### 3.2 Unknown services and commands

Default: a known service answers success to an unknown command and logs it once. `NXGLUE_DEBUG_TEST=strict=1` (section 6) makes
it fatal, for tests and bring-up.

## 4. Modules

### 4.1 pl (shared font)

`syshost_pl_font(inst, type, &guest_addr, &size)`, type 0 Standard, 1 Chinese simplified, 2 Chinese simplified extension,
3 Chinese traditional, 4 Korean, 5 NintendoExt. Code: `src/front/pl.c` (type numbers, console dump names, `.bfttf`, `.ttc`
face cut, outline rules) over the back end's font source (`src/back/font*.c`: finds files, reads bytes).
- Never calls `SyshostHost.fatal`. With nothing else it answers the embedded fallback (M PLUS 1p Regular, SIL OFL 1.1,
  `third_party/fonts/`, licence text shipped by `make package` as `licenses/MPLUS1p-OFL.txt`) for every type. The font in
  guest memory is one plain TrueType sfnt (`.bfttf` decoded, a `.ttc` cut to the chosen face), allocated once per distinct
  font through `guest_alloc` (types that resolve to the same bytes share one copy) and given back at destroy.
  `SYSHOST_E_NOT_FOUND` (still no fatal, one `[pl]` error line) only when even the embedded font is missing or invalid.
- The player's files: `NXGLUE_FONT=<slot>:<file>,...` (slots `std`, `cn`, `tw`, `ko`, `ext`; an entry without a slot
  word is `std`; the first entry of a slot wins).
- Order, Standard: the `std` file (any sfnt, no outline check) -> console dump in `NXGLUE_FONT_DIR` (default `fonts`;
  the dump's Standard font file, names in `src/front/pl.c`) -> user and OS fonts from the back end -> embedded. A typed font: its own file
  (`NXGLUE_FONT` slot `cn` / `tw` / `ko` / `ext`; NintendoExt also the dump's Ext font file), then the OS font for its
  language (`zh-cn`, `zh-tw`, `ko`), then whatever Standard resolved to. No extra fonts are bundled for Chinese or Korean.
- OS and user fonts are taken only as TrueType (`glyf`) with a `cmap`; CFF (`OTTO`, `CFF `/`CFF2`) and variable fonts
  (`fvar`) are refused and the next candidate is tried. An `NXGLUE_FONT` file is the player's choice and only has to be an sfnt.
- `NXGLUE_FONT_SOURCE`: `auto`, `system` (no file setting, no dump), `bundled` (embedded only, same bytes everywhere).
- One `[pl]` log line per distinct font: `[pl] font source: <environment|console dump|user fonts|system font|bundled M+ 1p>:
  <path> (<n> bytes, TrueType outlines) [type N]`.
- Back end, by platform: Linux fontconfig through dlopen (sans-serif ranked for the language, TrueType entries) then
  `/usr/share/fonts`, `/usr/local/share/fonts`, `/run/host/fonts` by file name; macOS CoreText through dlopen (by PostScript
  name) then `~/Library/Fonts`, `/System/Library/Fonts`, `/Library/Fonts`; Windows the Fonts registry keys (user, then machine;
  `(TrueType)` entries only). Windows and macOS are compile-checked only (`make cross-check`), not run.
- Tests: `t_font.c` (front end over fakes: order, outline rules, ttc, per type, settings, never fatal, reset, ILP32, the
  embedded font), `t_font_os.c` (the real OS source over scratch folders and, when installed, a real fontconfig).

### 4.2 audren / audout

(Served by audio-host, `modules/audio-host/CONTRACTS.md` 3. sys-host opens the services by name and forwards every request, release and reset; object ids a port sees are sys-host ids. `SyshostConfig.audio` names the audio-host instance the embedder made; NULL = sys-host makes one on `.audio_out` (NULL: silent) with the port's settings prefix; audio-host reads its own settings (`AUDIOHOST_<X>`, then `<prefix>_<X>`). The text below is that behaviour.)

- `audren:u` cmd 0 OpenAudioRenderer returns an IAudioRenderer object; IAudioRenderer cmd 4 RequestUpdate.
- Effect out-status: REV9 and later clients (EffectInfoVersion2) get 0x90 bytes per effect (state, reserved, 0x80
  result state); REV8 and earlier 0x10. The section size word (out header word 5) is `effects x stride`. The library
  never writes past the out-buffer. Source: the ports' `audio.c` (fix a77728a / cf9f2e2, which follows Ryujinx's
  AudioRenderer, MIT) and the stride the game's own SDK client walks.
- Objects: `syshost_service_open("audren:u")` / `("audout:u")` return a root object id; IAudioRenderer, IAudioDevice
  and IAudioOut come back in `SyshostResp.objects`. `syshost_object_release` stops and frees a renderer or audio out
  (timer, stream). `syshost_reset` / `syshost_destroy` stop every renderer and audio out first; their ids then answer
  `SYSHOST_E_NOT_FOUND` and a release of them is a no-op (the service roots too: the guest sessions went with the boot). Guest memory only through `SyshostHost.g2h`; events through
  `event_create` / `event_signal` (signalled once per rendered frame / released audout buffer).
- Output: the port's `SyshostAudioSink` (`SyshostConfig.audio_sink`; NULL = the null sink): streams of interleaved
  float frames, `queued()` in frames or `SYSHOST_SINK_NO_QUEUE` (real-time pacing). Device choice, gain and capture
  are the port's (inside its sink). A stream's calls come only from its own timer thread (or, in lockstep, the guest
  thread), so the sink may reopen a device there.
- Pacing: the renderer is the `audren` timer (period = sample count / rate); with a device queue it renders while the
  queue is below max(4 frames, 2 device periods + 1 frame), at most 4 frames a tick; without one, one frame a tick.
  The audout timer (`audout`, 1 ms) releases a buffer when the device queue is at most 2 periods, or in real time.
- `NXGLUE_DEBUG_TEST=audio_lockstep`: one frame per RequestUpdate, right after it (deterministic for hash compares);
  `NXGLUE_DEBUG_LOG=audio_hash`: `[audren] hash f<N> <hex>` every 256 frames (FNV-1a 64 of the submitted frames).
- Work buffer: GetWorkBufferSize answers `SyshostConfig.audren_work_buffer` (0 = 0x200000), `SYSHOST_AUDREN_WORK_BUFFER` wins.
- Reverb switch: `syshost_audio_set(inst, SYSHOST_AUDIO_REVERB, 0/1)` (the port's menu), default on.
- Threads: the renderer and audout threads are named `audren` and `audout` (benches and schedparse read them).
- Tests: `t_rev9_effect_out_status_stride_0x90`, `t_rev8_effect_out_status_stride_0x10`,
  `t_effect_out_status_stops_at_buffer_end`, `t_renderer_timer_frames_and_reset`, `t_work_buffer_profile_value`;
  golden row game-a-title audren:u (pass with timing masks, `tests/golden/expect.tsv`).

### 4.3 Setup engine (`include/syshost_setup.h`)

The first-launch flow. Headless: it
draws nothing, links no SDL, needs no instance; a binder in the port copies `SyshostSetupView` into the screen library's view
and turns its navigation events into `SyshostSetupNav`. Linux and macOS (POSIX); Windows returns `SYSHOST_SETUP_E_UNSUPPORTED`.
Code: `src/front/setup_core.c` (states, pages, view, script), `setup_fs.c` (facts, roots, browser, validation, scan),
`setup_run.c` (worker, EXEC protocol, CALL), `setup_journal.c` (journal, keys, lock, pair publish, timings, ETA, migration).

| Rule | Test (`tests/unit/t_setup.c`) |
|---|---|
| `syshost_setup_check`: READY when every needed phase is done with its current key and the library + `.id` pair matches `lib_id`; NEED_SETUP (no journal or dump), DUMP_GONE (the recorded folder or its exefs/main is gone, or no longer passes the light check), RESUME (in-progress marker set), UPDATE (only code phases stale and the installed `.id` names another id), NEED_BUILD, BUSY (another process holds `<data>/setup/lock`) | every test; `t_lock_busy` |
| `syshost_setup_explain(port, dump_dir, view)` : the problem page's own title and body for a folder (NULL: none chosen = `PR_NOT_FOUND`), from the picker's validation, with no lock, journal, folder or thread; returns the `PR_*` (0: fine, page DONE). Exit codes every port uses when the game cannot start: `SYSHOST_EXIT_NO_GAMEDATA` 3 (files missing or wrong), `SYSHOST_EXIT_NO_GAMECODE` 4 (files fine, game code missing), `SYSHOST_EXIT_DATA_ROOT` 5 (data folder unusable); 0 stays a normal quit, 1 a fatal error, 2 an SDK/ABI mismatch | `t_setup` t_problem_pages (each problem: explain = the page, line by line), t_explain |
| The dump is always used where it is: no copy, no import; the journal keeps the path, `SyshostSetupCfg.dump_chosen` lets the port save it | `t_scan_finds_dump` |
| A relaunch in READY opens no page: the first `syshost_setup_tick` returns `T_BOOT` | `t_build_phases_ready_relaunch` |
| Problem pages of design 4.3 (NOT_FOUND, PACKAGED, WRONG_GAME, WRONG_VERSION named from `other`, UPDATE_ONLY, INCOMPLETE, NO_SPACE, NO_ACCESS, NO_BUILDER, DUMP_GONE); pages that name a folder re-check it every `recheck_ms` (5 s) | `t_problem_pages`, `t_problem_recheck`, `t_no_builder_no_space` |
| Phase keys hold only what changes the phase's output: build id, `lib_id` (code phases), the value of `SyshostSetupPhase.setting`. A runtime-only change (same `lib_id`) never rebuilds | `t_app_update_auto_rebuild` |
| App update: code phases only, at once, Cancel row, no prompt, never the welcome page; `SYSHOST_SETUP_F_UPDATE_ASK` would ask first (unused) | `t_app_update_auto_rebuild` |
| Dump moved: "Game files not found" page with Find them again / Choose another folder, never the welcome page | `t_dump_gone` |
| Crash safety: journal written temp + fsync + rename at each phase edge; in-progress marker kept on cancel and crash (next launch RESUME, `{resume}` given to RESUMABLE EXEC phases), cleared on a reported failure (next launch FAILED with Try again); the EXEC child runs in its own process group with PDEATHSIG, so a kill of the app stops it | `t_cancel_then_resume`, `t_crash_resume`, `t_error_then_retry` |
| The library + id pair: the code phase's tool writes `{lib}` = `<library>.new` and `<library>.new.id`; the engine journals `publish`, renames the library, then the id; startup rolls forward (new id = this app's) or back. A torn pair is "needs rebuild", never a load | `t_publish_pair_recovery` |
| More than one accepted build id: each version has its own library `<stem>-<build id><ext>` (`SyshostSetupReport.lib`) and its own journal phase records; the current and the newest other version are kept | `t_two_versions` |
| EXEC protocol `nxp 1` on the named pipe `{progress}` the engine makes per run and passes on the command line (design 5.2; windows-android plan P3: every OS, no inherited fd); exit codes 0 ok, 2 cancelled, 3 input, 4 tool missing, 5 compile, 6 space; `hang_ms` without a line = FAILED; a protocol above 1 = FAILED; success without the pair = FAILED | `t_hang_and_protocol` |
| Details view code facts (owner 12-10): the tool's `isa` and `code` lines (guest-lifter CONTRACTS r7) show on the details page and the verbose building page, one line each, updating: `Target: <triple> <cpu flags>`, `Module: <name> (D of N parts compiled)`, `Module code: <in> in the game, <out> compiled so far`, `Compiled code so far: <total>`; the terse page never shows them. Protocol keys are matched whole (`out` != `mod_out`) | `t_terse_verbose` |
| The options page shows the items of `SyshostSetupPort.lists` flagged `SETDESC_F_SETUP` (available, max 6); sys-host flags `language` and `setup_jobs` (new row `NXGLUE_SETUP_JOBS`, Build speed) | `t_build_phases_ready_relaunch`, `t_syshost_rows_flagged` |
| Jobs: min(cores, (MemAvailable - 1.5 GB) / job RAM), at most 4 without a fan; quiet = half; fastest = all RAM allows | `t_jobs_formula` |
| The bar weights phases by expected seconds (this device's `timings.tsv`, else the port's hint, else 60 s) and never moves backwards; ETA after 20 s and 4 % | `t_eta_monotone` |
| Browser roots: `SyshostSetupCfg.roots`, the data folder, `$ROMS` (+ ports, switch), real-filesystem mounts from mountinfo (USB from `/sys/block/*/removable`), home folders | `t_mount_roots`, `t_browse` |
| `syshost_setup_migrate`: ini migrations run once, marked under `[migrated]`; a fresh ini gets every marker without running any | `t_settings_migration` |
| Setup art and music: `syshost_setup_art` gives the background loop as RGBA8 frames (w, h, n_frames, frame_ms, the text-safe rectangle, the 4:3 crop) and `syshost_setup_music` the music loop as 16-bit PCM (rate, channels, frames); both decode once on the first call (any thread), stay until `syshost_setup_assets_free`, and carry `SYSHOST_SETUP_ASSET_CREDIT` (CC BY 4.0, `assets/setup/LICENSE-assets`). The engine itself plays and draws nothing: the binder does (`core/binders/nxglue_setup.h`: music on by default, row `setup_music`; Y on the pad, Space or F3 mutes) | `tests/unit/t_setup_assets.c` (`t_art`, `t_music`) |
| The picker's footer no longer offers Y (drives): B at a top folder goes back to the drives list; Y belongs to the binder's music toggle | (footer text: S4 screenshots) |
| r35: a CALL phase flagged `SYSHOST_SETUP_PH_SKIPPABLE` shows "Skip (finish while playing)" above Cancel while it runs (script action `skip`); Skip makes `cancelled()` true and the phase counts as done whatever `run()` returns (`[setup] phase <id>: skipped by the player`); the port finishes the work itself later. `SyshostSetupIo.detail(io, row, text)` (appended, read by size) sets up to 3 rows shown under the build facts on the details page and the verbose building page, cleared at each phase start | `t_skip_phase` |
| Test hooks: `NXGLUE_DEBUG_SCRIPT=setup_script` (`<ms>:<action>`, ms after the previous step; actions up down left right accept back x y details quit pgup pgdn, `pick:<path>`, `set:<key>=<text>`, `cancel`, `skip` (r35), `wait:<page>`, `wait:phase:<id>` (r35: until that phase runs)), `NXGLUE_DEBUG_SCRIPT=setup_fail=<phase id>`, pages logged as `[setup] |` lines | `t_script_hook`, `t_forced_fail` |

### 4.4 Platform layer (plat)

What a port's runtime needs from the host OS, one copy for every port. Header `include/syshost_plat.h`,
optional POSIX shims `include/syshost_plat_compat.h`. Sources `src/plat/`:
`common.c` (config, knobs, fatal message, quit handler), `linux.c`, `macos.c`, `windows.c` (each empty on the other OSes).
It links no SDL and names no port: every port-specific value comes in through `SyshostPlatConfig`.

- **Ownership.** Process-global, no `SyshostInstance` (the platform exists before any instance, and the crash handler
  outlives them). `syshost_plat_init(cfg)` is the first call in `main()`; it copies the strings (the port's buffers are
  free when it returns) and keeps the callbacks. sys-host owns the per-thread 1 MB alternate signal stacks (allocated
  by `_crash_handler_install`, freed by `_crash_handler_uninstall`), the write-tracking state, the big-core sets and
  the log path.
- **Init.** `SYSHOST_E_INVALID`: `cfg` NULL, `size` below `sizeof(SyshostPlatConfig)`, unknown `flags` bits, `reserved`
  not 0. `SYSHOST_E_ABI`: `abi` other than `NXGLUE_ABI`. Once per process: a second
  successful call changes nothing and returns `SYSHOST_OK`. A NULL or empty string takes a neutral default (prefix
  `SYSHOST`, names `app`); `bundle_id` NULL takes `data_dir_name`. Calls made before init use the defaults.
  Linux init: malloc's mmap threshold fixed at 256 KB unless `NXGLUE_DEBUG_TEST=malloc_default` is set; the quit handler when
  `SYSHOST_PLAT_F_QUIT_HANDLER` (a second signal 500 ms or more after the first ends the process with 128 + signal; a
  repeat sooner, e.g. timeout(1)'s pid + group forward, is the same request [t_plat_quit_handler]); the log policy (below); the x86-64-v3 CPU check when
  `SYSHOST_PLAT_F_REQUIRE_X86V3` (FATAL line and exit 1; Windows: a message box and exit 1).
- **Config.** `env_prefix` (knob names), `app_name` (FATAL text, message-box title), `exe_label` (backtrace
  `(<label>+offset)`), `data_dir_name` (the Linux data folder), `bundle_id` (macOS log folder), `log_name` (Windows and
  macOS: the log file name; NULL: `<prefix in lower case>.log`; a name given on Linux, deprecated until v0.4.0: `<data root>/<log_name>` becomes a link to the standard
  file); callbacks
  `fault_watch` (true = handled, resume), `fault_report` (must not return), `fatal_trace` (Windows fatal paths: heap
  check, `abort()`, CRT invalid parameter; must not return), `host_fn_name` (names the executable's own frames),
  `fatal_extra(fatal_line)` (a paragraph for the fatal message, or NULL), `show_fatal(title, text)` (a message box; NULL:
  Windows `MessageBoxA`, elsewhere nothing beyond stderr). With `fault_report` / `fatal_trace` NULL, or when one
  returns, sys-host prints a FATAL line and the backtrace, shows the fatal message and aborts.
- **Log policy** (one policy for every port, `shared/logpolicy/nxglue_logpolicy.h`, vendored in
  `src/plat`; Linux; macOS and Windows keep their file for now). stdout and stderr stay where the process got them
 . A copy of both goes to one file: `NXGLUE_LOG_FILE`
  (a path; `1` = the standard file; `0` = none), else, when stderr is no terminal and not in dev mode (an `extracted`
  folder in the working directory and no `_DATA_ROOT`), the standard file `<data root>/logs/<prefix in lower case>.log`.
  The copy is a tee process (it drains after a crash); `NXGLUE_LOG_APPEND=1` appends, else the previous file is kept
  as `<file>.1`. The first line is `[log] v1 file=<path|-> append=<0|1> tee=<0|1|inherited>`; a re-exec keeps the tee
  (`NXGLUE_LOG_TEE`); `syshost_plat_terminate` and exit wait up to 2 s for the tee.
- **Fault note**. `syshost_plat_set_fault_note(note)`: one process-wide function for memory sys-host
  cannot explain, registered by the layer that owns it (core/rt's bridge registers `nxrt_fiber_fault_note`: a fault in
  a fiber's guard page). Every fault the crash handler reports (not resumed by `fault_watch`) calls `note(fault_addr)`
  first, then `fault_report` / the FATAL line. The note writes its own line when it knows the address and must be
  async-signal-safe. Allowed before `syshost_plat_init`; NULL removes it; the last call wins. sys-host names no caller.
- **Governors** (owner 12-12). `syshost_plat_governors_start()`: once per process, at game start (core/port, before the
  first boot: the game list and the setup screens never call it). Setting `NXGLUE_GOVERNOR` (env, then profile `[hos]
  governor`): `auto` (default; on for Linux aarch64, off on x86-64 desktops, where the OS governs), `on`, `off`. On, and
  where the process may write the nodes (root; `access(W_OK)`, never sudo): each cpufreq policy to `performance`; each
  `/sys/class/devfreq/*gpu*` node to its SoC's governor from the device-fact table in `src/plat/governor.c` (matched on
  `/proc/device-tree/compatible`: `rockchip,rk3588` and `qcom,qcm6490` / `qcom,qcs6490`: `simple_ondemand`; another SoC:
  `simple_ondemand` when offered, else `performance`), only when the node offers it. `performance` and `userspace` (a
  pinned clock) are never replaced. The old values are saved and restored when the process ends on any path (exit,
  signal, crash, SIGKILL, exec): a double-forked restorer (own session, terminal signals ignored, every descriptor closed
  but the pipe and a stderr that is no pipe) waits for EOF on a pipe whose only write end (O_CLOEXEC) the game holds, then
  puts back each node still on our value (a value changed meanwhile is kept). Log: `[gov] cpu <old>-><new> gpu <node>
  <old>-><new> (<fact>; restored on exit)`, or `[gov] cpu .. gpu ..: not writable (not root), left to the OS` /
  `already set, nothing to change` / `[gov] off (...)`; the restorer: `[gov] restored (the game ended): <node> <set>-><old>, ...`
  (to the log file when stderr is a pipe). Test root: `NXGLUE_DEBUG_TEST:gov_root`. macOS / Windows: no-op.
- **Knobs** (read with `getenv`; launcher names in tools/env-launcher.tsv): `NXGLUE_WRITE_TRACKING` (`auto` default: the
  kernel's way from the first query, the soft way where it is missing; `kernel`: the kernel's way only; `soft`: the soft
  way only; `off`; gfx-host reads the same value for its heap import), `NXGLUE_BENCH` (`uncap[:<hz>|:immediate]`: the
  vsync timer thread's bench tick, below), `_PCORE` (0: no big-core placement),
  `_PCORE_GUEST` (0: guest threads on all cores), `_DATA_ROOT` (the data root, where the log goes), `_LOG_APPEND` (deprecated alias of
  `NXGLUE_LOG_APPEND` until v0.4.0, warned once), `_MALLOC_DEFAULT`, `_HEAPCHECK` (Windows), `_AFFINITY` (Windows, tests). `_HEAP_HIST` stays the port's
  (it calls `syshost_plat_heap_histogram`).
- **Calls** are 1:1 with the old `plat_*` set (36 with `syshost_plat_quit_requested`); a port keeps its spellings with
  `#define plat_x syshost_plat_x` lines, in core/rt compat `nxglue_platform_names.h`, no port file (guest-lifter's `hooks.h` declarations then
  name the same functions, unchanged). Guest window bounds are arguments (A32 and A64 windows differ); `SDK_BASE` and the
  module layout are not the platform layer's.
- **Guarantees.** `now_ns` is one `clock_gettime(CLOCK_MONOTONIC)` (not inline; no hot-path change). Write tracking
  (Linux): kernel (userfaultfd asynchronous write protection + PAGEMAP_SCAN, Linux 6.7+) or soft (mprotect + SIGSEGV
  through the crash handler; `os_write` / `os_write_begin` / `_end` open pages the OS or a driver writes); it starts at
  the first `written_pages` call; the first look at a page reports it written. `crash_handler_install` /
  `_uninstall` pair per thread (Windows: no per-thread allocation, uninstall is a no-op). The crash handler is a signal
  handler: the callbacks must be async-signal-tolerant (the existing ports' report paths). `thread_name` keeps the first
  15 characters (a longer name used to be refused by the OS and left unnamed). Big-core placement is Linux-only.
- **Not here.** No windowing, input, audio, settings files or SDL. The thread roles (which thread is game / render /
  vsync), `SDK_BASE` and the guest module layout stay in the port (the layout may move to the library later).
- Tests (`tests/unit/t_plat.c`, Linux; also built for aarch64 and run under qemu-user): `t_plat_config_checks`,
  `t_plat_strings_copied`, `t_plat_clock`, `t_plat_thread_name`, `t_plat_altstack_freed` (64 threads, mmapped bytes
  flat: the sigstack leak), `t_plat_env_prefix_pcore`, `t_plat_malloc_threshold`, `t_plat_tracking_off`,
  `t_plat_written_pages_soft`, `t_plat_written_pages_default`, `t_plat_protect`, `t_plat_crash_handler` (a watched
  fault resumes, a SIGSEGV reaches `fault_report`, in a child), `t_plat_fault_note` (a reported fault calls the note
  with its address before `fault_report`, a resumed one does not), `t_plat_quit_handler`, `t_plat_fatal_message`,
  `t_plat_spawn_wait`, `t_plat_exe_path_symbol`. `make cross-check` compiles `windows.c` + `common.c` for x86_64-windows-gnu with the tree's zig
  (`NXGLUE_WINCC`); `macos.c` is not compiled on the build boxes (no SDK: UNVERIFIED).

### 4.5 hwopus (hardware Opus decoder)

(Served by audio-host, as 4.2; its log text names `NXGLUE_DEBUG_TEST=hwopus`.)

- `syshost_service_open("hwopus")` returns a root object id; Open* commands return an IHardwareOpusDecoder in
  `SyshostResp.objects`. `syshost_object_release` frees a decoder; `syshost_reset` / `syshost_destroy` free every
  decoder and drop every hwopus object (their ids then answer `SYSHOST_E_NOT_FOUND`). Errors are Horizon results in
  `SyshostResp.result` (module 111): InvalidLength 0x66f, OpusBadArg 0x1046f, OpusInvalidPacket 0x10a6f,
  InvalidNumberOfStreams 0x7d06f, InvalidSampleRate 0x7d26f, InvalidChannelCount 0x7d46f; `syshost_object_request`
  itself returns `SYSHOST_OK`. Behaviour source: Ryujinx (MIT) HardwareOpusDecoderManager / HardwareOpusDecoder and the
  public Switchbrew command list; decoding is libopus.
- Service commands (raw in-data little-endian; MS = the multistream parameter block in the first X buffer, an A buffer
  accepted: rate, channels, streams, stereo streams, mapping[256] (0x110); Ex: ..., flags, reserved, mapping (0x118)):
  0 OpenHardwareOpusDecoder(rate, channels, work size), 1 GetWorkBufferSize(rate, channels), 2 ...ForMultiStream(work
  size; MS), 3 GetWorkBufferSizeForMultiStream(MS), 4 OpenHardwareOpusDecoderEx(rate, channels, flags, reserved, work
  size), 5 GetWorkBufferSizeEx(rate, channels, flags, reserved), 6 ...ForMultiStreamEx, 7 GetWorkBufferSizeForMultiStreamEx,
  8 GetWorkBufferSizeExEx, 9 GetWorkBufferSizeForMultiStreamExEx. The work buffer (copy handle: transfer memory) is
  accepted and not used (the decoder lives in host memory).
- Validation: rate 8000 / 12000 / 16000 / 24000 / 48000; channels 1..2 (multistream 1..255); streams > 0, 0 <= stereo
  streams <= streams, streams + stereo streams <= channels. Order per command as in Ryujinx: cmd 0, 2, 6 rate first,
  cmd 1, 3, 4, 5, 7, 8, 9 channels first; GetWorkBufferSizeForMultiStream* answer InvalidSampleRate for bad stream
  counts. A missing or short MS block is InvalidLength. A mapping libopus refuses is OpusBadArg.
- Work-buffer sizes (bytes): `dec(c) = ((c * 0x800 + 0x4800) | 0x50) + 0x2160 + (0x2030 + 480) * c + 21 * 16 + 0x54`
  (c 1, 2: 38244, 49012); `frame(rate, c) = align64(c * F / (48000 / rate))`, F = 1920 (5760 with Ex flags bit 0,
  LargeFrameSize); single stream `dec(c) + 1536 + frame`; multistream `align4(dec(1) - 0x5000) * (s - k) +
  align4(dec(2) - 0x5800) * k + 0xb920 + align64(s * 1500) + frame` (s streams, k stereo). The ExEx forms (16.0.0+)
  count the decoder part as 0.
- IHardwareOpusDecoder: 0 DecodeInterleavedOld, 1 SetContext (accepted, unused), 2 DecodeInterleavedForMultiStreamOld,
  3 SetContextForMultiStream, 4 DecodeInterleavedWithPerfOld, 5 ...ForMultiStreamWithPerfOld, 6
  DecodeInterleavedWithPerfAndResetOld, 7 ...ForMultiStreamWithPerfAndResetOld, 8 DecodeInterleaved, 9
  DecodeInterleavedForMultiStream. In: one packet in the first A (or X) buffer: big-endian u32 payload size, big-endian
  u32 final range, the payload; cmd 6-9 raw u8 reset (bit 0: the decoder state is reset before this packet). Out: s16
  interleaved samples in the first B (or C) buffer; raw u32 bytes consumed (8 + payload) @0, u32 samples per channel
  @4, cmd 4-9 u64 time @8 (always 0, as Ryujinx).
- Errors: input under 8 bytes, payload past the buffer, output smaller than samples x channels x 2, unmapped buffers:
  InvalidLength; empty payload: OpusBadArg; a packet libopus calls invalid (or code 3 with no frames):
  OpusInvalidPacket. Nothing is written past the samples. The output range is announced through `SyshostHost.os_write`
  before it is written.
- Final range: after each packet the decoder's final range is compared with the header's; a mismatch is counted and the
  first 4 per decoder are logged (WARN, "final range"), never an error. A decoder's close logs packets, samples,
  errors and mismatches (INFO); each GetWorkBufferSize* answer and a decoder's first packet are logged (INFO).
  `NXGLUE_DEBUG_LOG=hwopus_log`: one INFO line per decode call. `NXGLUE_DEBUG_TEST=hwopus=silence` (debug switch, not a profile key): packets
  decode to zeros of their length, consumed and samples as with decoding.
- Threads: decoding runs on the calling guest thread (one mutex per decoder); hot path: the game's audio thread.
- Tests: `tests/unit/t_hwopus.c` (packets encoded in the test with the vendored libopus; expected samples from a
  libopus reference decoder): `t_work_buffer_sizes`, `t_validation`, `t_decode_matches_libopus` (decode commands 0, 4,
  6, 8, every rate, mono / stereo, 10 / 20 / 60 ms), `t_decode_rate_conversion`, `t_reset_flag`, `t_multistream` (5.1,
  Open and OpenEx, commands 2, 5, 7, 9), `t_decode_errors`, `t_os_write_and_reset`, `t_silence_switch`. CPU cost: `build/hwopusbench`.

### 4.6 nfp (amiibo reader)

- Header `include/syshost_nfp.h` (outside `syshost.h`). docs/NFP.md has the player side (tag files, keyless reading, the sidecar).
- Off by default. `syshost_nfp_setup(inst, {enable, dir})` gives the port's profile value `nfp` (0 / 1) and its tag
  folder, or `nfp` in the services list (a port value: no environment name, owner 12-06). Off while the library services are on (4.17, any family:
  `syshost_services_on`): `nfp:user` / `nfc:user` open and answer as a console with no reader: IUser 0 Initialize
  and 1 Finalize ok, 2 ListDevices count 0 (the buffer is not written), every per-device command (3-18, 21, 24, 102)
  result 64 device not found, 20 GetDeviceState 5 Unavailable, 19 / 22 as below, 23 AttachAvailabilityChangeEvent an
  event never signalled; a game that calls nn::nfp at boot needs no profile value. Off with the services off:
  `syshost_service_open` answers 0 for both names, so the port keeps its own answers (version 1). Never a test of
  the game.
- `nfp:user` cmd 0 CreateUserInterface -> IUser; `nfc:user` cmd 0 -> INfc (0/400 Initialize, 1/401 Finalize,
  2/402 GetState = 1, 3/403 IsNfcEnabled = 1). IUser commands 0-24 as Ryujinx's nfp service (MIT): 0 Initialize,
  1 Finalize, 2 ListDevices (one device, handle 0), 3/4 Start/StopDetection, 5/6 Mount/Unmount (model type 0, target
  bits 1-2), 7 OpenApplicationArea, 8 Get, 9 Set (written at 10 Flush), 11 Restore (no-op), 12 Create, 24 Recreate,
  13 GetTagInfo (0x58), 14 GetRegisterInfo (0x100; 102 the same), 15 GetCommonInfo (0x40), 16 GetModelInfo (0x40),
  17/18 Attach(De)activateEvent, 19 GetState, 20 GetDeviceState, 21 GetNpadId (0 = No1), 22 GetApplicationAreaSize
  (0xD8), 23 AttachAvailabilityChangeEvent (never signalled). Output structs go to the C buffer (else B), Get
  ApplicationArea to B (else C); inputs from A (else X). Other ids: success, logged once; fatal with NXGLUE_DEBUG_TEST=strict.
- Results (module 115): 64 device not found, 65 wrong argument, 73 wrong device state, 97 tag not found, 128 need
  create, 168 already created.
- Device states 0 Initialized, 1 Searching, 2 TagFound, 3 TagRemoved, 4 Mounted, 5 Unavailable. A placed tag is found
  at StartDetection or when placed during a detection (activate event; signalled again by GetDeviceState until
  Mount). Taking it off from TagFound / Mounted: TagRemoved + deactivate event. `NXGLUE_AMIIBO_TAP=1` (default): the
  tag leaves the reader at StopDetection after it was read (one read per placement).
- Tag files (keyless): a raw NTAG215 dump (532 / 540 / 572 bytes; UID check byte and magic 0xA5 checked; UID, amiibo
  id, write counter read from the clear pages; nothing decrypted, no key) or an `.amiibo` text file (16 hex digits
  of amiibo id, optional 14 hex digits of UID). Application areas: sidecar `<tag>.appdata`, one record per access id;
  the dump is never written. RegisterInfo: a zero Mii, the file name as nickname.
- Player controls: `syshost_nfp_place` (a name or path; NULL takes it off), `syshost_nfp_cycle` (the hotkey: next tag
  of the folder, then none), `syshost_nfp_list`, `syshost_nfp_status`; `NXGLUE_AMIIBO` places one at setup.
- `syshost_reset` forgets the game's session and events; the placed tag stays.
- Tests: `tests/unit/t_nfp.c` (synthetic dumps and id files): `t_off_by_default`, `t_off_no_reader`, `t_parse_dump_clear_fields`,
  `t_parse_id_file`, `t_scan_mount_read`, `t_application_area_sidecar`, `t_tap_and_hold`, `t_folder_list_cycle`,
  `t_finalize_reset_and_nfc`, `t_strict_unknown_is_fatal`.

### 4.7 Account applets (`include/syshost_account.h`)

- Symbol level, no instance, no guest memory, no Horizon calls: a port hooks `nn::account::ShowUserSelector` and
  `nn::account::ShowUserCreator` (the symbol names are `SYSHOST_ACCOUNT_SYM_*`) and calls `syshost_account_applet`.
- `syshost_account_local_user(uid)` writes the one local user (16 bytes, never zero; the value ports have always
  answered, so an existing save keeps its user).
- `syshost_account_applet(which, uid, log, user)`: `SYSHOST_ACCOUNT_USER_SELECTOR` writes the local user to `uid` (NULL
  allowed) and returns 0; `SYSHOST_ACCOUNT_USER_CREATOR` returns 0 and writes nothing; any other `which` returns
  `SYSHOST_ACCOUNT_E_UNKNOWN` and leaves `uid` untouched. `log` (optional) gets one line per call.
- Tests: `tests/unit/t_account.c`.

### 4.8 csrng (random bytes)

- `syshost_service_open("csrng")` returns the root object. Command 0 GenerateRandomBytes fills the first non-empty output
  buffer (B, else C) with bytes from the host CSPRNG (Linux `getrandom`, Windows `BCryptGenRandom`, else `arc4random_buf`;
  internal `syshost__plat_random`, not a public call). The output range is announced through
  `SyshostHost.os_write` before it is written. A buffer the host cannot map, or a failing OS source: result 0x66f.
- Any other command, and a request with no output buffer: result 0, nothing written. No state; `syshost_object_release`
  frees nothing.
- Why: the ports' stubs answered success and left the buffer untouched, so a game that seeded from csrng read
  uninitialised memory.
- Tests: `tests/unit/t_csrng.c` (`t_fills_the_buffer`, `t_other_cmd_and_empty`).

### 4.9 SDK table (`include/syshost_sdk.h`, row format `include/nx_sdk_row.h`)

- What: rows for SDK API functions sys-host implements in place of the lifted SDK code (design: research
  sdk-hle-design-20261119 sections 2.1-2.6). The port build's `tools/sdkbind` matches rows against the names the
  user's own dump exports and writes the bind plan and the thunks; core/rt registers the rows (`nxrt_sdk_register`,
  core/rt CONTRACTS 9) and refuses a plan that names a row the linked libraries do not have.
- Row: `NxSdkRow {family, tier, flags, mangled, sig, fn, variants}`, written with
  `SYSHOST_SDK_FN(family, tier, "mangled", "sig", fn)` in `src/sdk/<namespace>.c` beside the implementation.
  `syshost_sdk_table(&count)` returns every row (static storage, the same pointer on each call); `syshost_sdk_families`
  the families (`NxSdkFamily {family, tier, flags, type}`). The format header is shared: `shared/sdk/nx_sdk_row.h` in
  the monorepo, a byte-identical copy here (`tools/vendored.sha256`).
- Function: `ret fn(const NxSdkEnv *env, args...)`: one C parameter per sig letter; guest addresses are `uint64_t`;
  guest memory only through `env->g2h` / `env->os_write` (the bridge fills them from `SyshostHost`; `env->lib` is the
  instance). No `Cpu`, no port type: the library stays standalone.
- Sig grammar: `[B][t]{p i l f d L}*[>{i l p f d}]`: `p` guest pointer / reference, `i` 32-bit or smaller integer,
  bool or enum (int32_t), `l` 64-bit integer, `f` float, `d` double, `L` 128-bit (two `uint64_t`), `t` the `this` of a
  member function (first only), `B` can block. No result letter = void. Variadic functions get no row.
- Tiers: L0 (pure: binds on the name), L1 (host state behind a guest handle: name + the whole family), L2
  (guest-visible struct: name + family + a confirmed layout variant; such a row has `variants`). A family binds only if
  every exported member in the dump has a row (members: exported functions whose mangled name contains
  `NxSdkFamily.type`), unless `NX_SDK_F_PARTIAL_OK`. L0 families have no type.
- Names: one row per function sys-host implements, written by hand. Never an extracted or generated
  name list, never an address, never a row for a function without an implementation.
- Audio: nn::audio rows are not sys-host's: they live in the separate module audio-host's own table; sdkbind and core/rt take several libraries' tables.
- `SyshostSync` + `syshost_set_sync(inst, sync)`: the guest thread services of the nn::os rows (S4a). Each member has
  the semantics of the matching SVC (ArbitrateLock / Unlock, WaitProcessWideKeyAtomic, SignalProcessWideKey,
  WaitForAddress, SignalToAddress, WaitSynchronization, SleepThread, the tick) and returns the kernel's result;
  `cur_tls` (S4a, appended before any caller existed: `size` tells it apart) is the calling guest thread's TLS block.
  core/rt/bridge fills it (`nxrt_bridge_sync`: every member is the kernel's SVC entry, so the kernel is still the only
  place a guest thread blocks, with its unwind points, core gates and trace). The call copies the struct (NULL
  clears; a size below the first two members: `SYSHOST_E_INVALID`). NULL instance: the process default, used by rows
  whose env has no instance (a port that registers the rows without a sys-host instance).
- nn::os rows (S4a, `src/sdk/os.c`): families `os.ics`, `os.icv` (the SDK's internal critical section and condition
  variable under every nn::os object), `os.mutex` (partial-ok: other libraries take a `MutexType *` as a parameter),
  `os.condvar`, `os.sdkmutex`, `os.sdkrmutex`, `os.sdkcondvar`, `os.lightevent`, `os.barrier`; tier L2, layout
  variant `os1` (offsets in the file's head comment), bound only on the sdk builds its rows list.
  The rows run the SDK's own user-space algorithm on the SDK's structs in guest memory, so lifted code (inline header
  code, the families left lifted) works on the same objects at the same time. Left lifted: Event and Semaphore (their
  signal walks the MultiWait holder list and calls MultiWait code; a row cannot call lifted code), MultiWait,
  MessageQueue, TimerEvent, ReaderWriterLock, BusyMutex, Thread. They run on the bound `os.ics` / `os.icv` rows.
  Tests: `tests/unit/t_sdk_os.c` (a pthread fake of the kernel's sync SVCs; contention, recursion, no lost wake-up,
  timeouts, auto / manual clear, barrier rounds, Initialize bytes, all-zero static objects; clean under TSan).
- Rows: family `util` (L0): `nn::util::ReferSymbol(void const*)` and
  `nn::util::ConvertCharacterUtf8ToUtf32(unsigned int*, char const*)` (the pilot pair; the family comes with step S2 and
  its mode-F harness).
- Rows (tier L0, no state between calls; host side zlib 1.3.1, `third_party/zlib`, inflate files only, built with
  `Z_PREFIX` so no symbol meets a system libz): family `zlib.inflate`: `nn::util::DecompressZlib`, `DecompressGzip`,
  `DecompressDeflate` `(void*, unsigned long, void const*, unsigned long, void*, unsigned long)` (windowBits 15 / 31 /
  -15; true only on Z_STREAM_END; sizes cut to 32 bits; false when the work buffer cannot hold the guest's inflate
  state, 0x1BF8 bytes, with 64-bit wrapping sums; dst keeps what inflate wrote before a failure) and
  `nn::util::GetGzipDecompressedSize(void const*, unsigned long)` (the 32-bit trailer, unchecked); family `zlib.check`:
  `nnutilZlib_crc32`, `_crc32_z`, `_adler32`, `_adler32_z` (NULL buffer = the start value; the input's upper 32 bits are
  ignored). Compression, zlib's own stream API and the combine functions have no row (src/sdk/zlib.c head comment).
- Rows (tier L0: no guest SDK state, no closure): family `account.query`: `nn::account::GetUserCount(int*)`,
  `ListAllUsers` / `ListQualifiedUsers(int*, Uid*, int)` (writes all n entries, the users first then zero uids, when n >= 1;
  *count = the user count, not cut to n), `GetUserExistence(bool*, Uid const&)`, `GetLastOpenedUser(Uid*)`,
  `GetNickname(Nickname*, Uid const&)` (33 bytes, zero padded; the one profile for any uid, as the service front answers). The
  answers are the one local user of `src/front/account.c` (`syshost_account_local_user`, nickname "Link"), the same as
  every port's acc:u0 service front. Initialize, the UserHandle family, the open-user table and profile images stay lifted.
- Rows (PROPOSED, unlift-jpeg): family `image.jpegdec` (tier L2, partial-ok, type fragment `11JpegDecoder`, layout
  variant `jd1`: the sdk builds listed in `src/sdk/image_jpeg.h`): one row,
  `nn::image::JpegDecoder::Decode(void*, unsigned long, int, void*, unsigned long)` of the SDKs whose decoder takes the
  caller's work buffer. The setters, `Analyze` and the getters stay lifted and share the object's guest bytes with the
  row (+8 state, +0x10 data, +0x18 size, +0x20 denominator, +0x24 pixel format, +0x28 analyzed width and height).
  Host side IJG libjpeg 8c (`third_party/libjpeg`, decompression files, upstream sources unmodified but two
  `jmorecfg.h` options, MAX_COMPONENTS 5 and no block smoothing, as the SDK build's struct sizes; `jconfig.h` ours:
  one-byte boolean and 32-bit INT32 as in the SDK build, every symbol `sh_` via `sh_jprefix.h`), with the SDK's bump
  pool over the work buffer emulated (the same out-of-memory point, status -64). Statuses -32 / -33 / -64 / -65 as the
  SDK maps libjpeg's message codes; rows already written stay on an error; the SDK's aborts (not analyzed, pixel format,
  work buffer not over the RGBA strip) are fatal. The work buffer is not written. The newer SDKs' decoder
  (`JpegDecoder(nn::MemoryResource*)`, `Decode(void*, unsigned long, int)`, libjpeg 9d) has no row.
- C-named rows: a row's name is the Itanium-mangled name, or for a C function the plain C identifier the SDK exports
  (the `nnutilZlib_` checksums). The lint reads a C row's prototype from `tests/sdk/cprotos.tsv` (one line per C
  row, the function as c++filt prints a C++ one); a C row without a line there fails the lint.
- Tests: `tests/unit/t_sdk_table.c` (`t_rows_sane`: mangled names or C identifiers, sig grammar, no duplicates, family and tier agree,
  L2 rows have variants; `t_sig_grammar`; `t_util_utf8_to_utf32`; `t_set_sync`) and `make sdk-lint`
  (`tests/sdk_lint.sh`): every row is demangled with `c++filt` (or `llvm-cxxfilt`) and its parameter types must give
  the sig's argument letters (types beyond plain C in `tests/sdk/types.tsv`); a const member needs `t`. Without a
  demangler the lint prints SKIPPED (not a pass). Open: the lint does not check the C prototype against the sig (the
  generated thunk is the only caller); a non-const member function written without `t` is not caught.

### 4.10 irs (IR camera seam)
- Header `include/syshost_irs.h` (outside `syshost.h`). docs/IRS.md has the port side.
- The library moves bytes: processor configs and state records are never interpreted. No game or port knowledge.
- Default "no IR camera": with no provider, `syshost_irs_status` answers `SYSHOST_IRS_UNSUPPORTED` for every npad, runs
  succeed, polls return no data. `syshost_irs_set_provider(inst, npad | -1, p)` (NULL = back to the default).
- IPC object `irs`: off by default like nfp (profile value `irs` through `syshost_irs_setup`; `NXGLUE_DEBUG_TEST=irs` wins; off,
  `syshost_service_open` answers 0 and the port keeps its own answers). Commands as Ryujinx's irs service (MIT): 302/303
  Activate / Deactivate, 304 shared memory (one zeroed 0x8000-byte block from the port's `shmem_create`, copy handle),
  305/318 stop, 306 moment, 307 clustering, 308 image transfer, 310 plug-in processor (the processor's config bytes,
  from data offset 16, go to the provider's `mode`), 309 image state (B buffer from the provider's `state`; data: u64
  sampling number, u32 ambient noise 0, u32 0), 311 npad id -> camera handle (players 0-7, handheld 0x20 -> 8; else
  709), 314/319 success. Unknown: success and one warning (fatal under `NXGLUE_DEBUG_TEST=strict`). Argument offsets UNVERIFIED on
  a console (Ryujinx stubs them all).
- Port-hook seam (a port that hooks the guest's own IR getters): `syshost_irs_notify_mode` (kind + raw config; the
  provider's `mode` fires on a change; a new kind clears the ring), `syshost_irs_mode`, `syshost_irs_poll` (asks the
  provider for one state at the next sampling number 1, 2, ...; kept in a 5-record ring), `syshost_irs_states`
  (newest first, above a sampling number). Works with the IPC object off.
- Provider callbacks run with no sys-host lock held. `syshost_reset` stops every npad (the provider hears kind NONE),
  clears the rings and forgets the shared memory; the providers stay.

### 4.11 Button prompts (type 5)
- Type 5 order: `NXGLUE_FONT` slot `ext` (the player's file) -> the console dump's Ext font only when the row `button_prompts`
  is `console` ("Console font") -> sys-host's own glyph bank `assets/buttons/syshost_buttons.ttf` (embedded; made by
  `tools/art/mkbuttonfont.py` at release time; drawings CC BY 4.0, letters DejaVu Sans Bold) -> the
  Standard font only if the bank is missing. `NXGLUE_FONT_SOURCE` `system` / `bundled` skip the first two. Log:
  `[pl] font source: sys-host button prompts: embedded syshost_buttons.ttf ... [type 5]` and once per new outcome
  `[pl] button prompts: <set> (<why>), binding <pad|keyboard|the console's positions>` [t_per_type_os_fonts, t_console_font_row].
- The bank: every host button of four pad families (Nintendo letters, Xbox-style letters, PlayStation-style shapes,
  positional dots) x outline / filled, keycaps by USB key usage, a "?" mark, hex rings for codes not mapped. Its cmap is
  format 4 with one segment per code U+E000..E0FF (idDelta only); the private `NXBG` table (version 1, layout in
  `src/front/pl.c`) lists the bank, each code's console control and style, and the console's default positions. A
  selection rewrites only the idDelta of the mapped codes (at most 512 bytes) [t_later_change_rewrites_in_place].
- Rule: glyph(code) = drawing[set][host control bound to the console control the code names][style]; a control with
  no binding shows "?"; an unmapped code keeps its hex ring [t_rebinding_moves_the_label, t_unbound_control_is_marked,
  t_unmapped_code_keeps_hex_ring].
- Set: row `button_prompts` (Auto, Nintendo, Xbox, PlayStation, Keyboard, Positional; Console font listed by
  `syshost_menu_rows` only when the dump has the Ext font, after Positional so the values never move; the port's
  profile default is a `syshost_menu_set(..., SYSHOST_ORIGIN_PORT)`). Auto with facts: keyboard -> keycaps of the bound
  keys; pad family Nintendo -> Nintendo, Xbox / Steam -> Xbox, PlayStation -> PlayStation, generic / built-in ->
  positional unless `letters` (a device fact) names a layout. Auto without facts (or device NONE):
  Nintendo letters at the console's positions. A forced pad set still goes through the pad
  binding [t_auto_follows_the_family, t_builtin_letters_device_fact, t_keyboard_shows_bound_keys, t_forced_sets_keep_position].
- `syshost_pl_buttons(inst, facts)` (NULL forgets them), any thread. Read at the game's first type-5 request; a later
  call or row change rewrites the guest copy in place (only when it is the bank). Engines tested so far read their
  glyphs once: the change shows after a restart (row `live` 0). `E_INVALID`: NULL inst, size below the full struct.
- sys-host reads no input library; the nxglue binder `core/binders/nxglue_buttons.h` makes the facts from input-host.
- Tests: `t_buttons.c` (13 cases), `t_font.c` (type-5 order), `t_menu.c` (the row).

### 4.12 Mods (`include/syshost_mods.h`; RomFS layers: `include/syshost_romfs.h`)
Formats shared with the rest of the
framework (layout, `mod.toml`, state file): `docs/MODDING.md`. File reads and the state file's writes only: no
instance, no Horizon calls, any thread for one `SyshostMods` at a time. Standalone: a port that is not on core/rt gets
RomFS mods from these two headers alone.
- **Tier** (`SyshostModsScan.tier`; `SYSHOST_MODS_PROFILE` reads the library constant `NXGLUE_DEBUG_TEST=mods_tier`, default
  `data`): `off` returns an empty list and reads nothing (not the folder, not the state
  file): the game runs as without this feature; `data`: files, aliases, options, watches, HUD lines; `full`: also the
  permissions `mem_write`, `hooks`, `hook_override`, each after the player's grant. A tier saved in the state file
  (`syshost_mods_set_tier`, the Mods page row) wins over the setting unless the setting is `off`
  [t_off, t_tier_setting].
- **Folder** (`SyshostModsScan.dir`, the port's `<data root>/mods`; `NXGLUE_MODS_DIR` / `[hos] mods_dir` wins when
  set). A missing folder is an empty list. Layouts (each sub-folder of the mods folder, sorted; names starting with
  `.` skipped): `<Mod>/romfs/` (PLAIN), `<Mod>/contents/<tid>/romfs/` and `<Mod>/atmosphere/contents/<tid>/romfs/`
  (CONTENTS; the game's title id is picked when several are there), `contents/<tid>/<Mod>/romfs/` (RYUJINX),
  `romfs/` (LOOSE, id `loose`, no manifest). A folder with only `exefs/` / `exefs_patches/` is listed `CODE_ONLY`;
  with romfs too it loads and `has_code` is set (never applied). A folder with none of romfs, code or `mod.toml` is
  not a mod. Another title id (folder or `title`): `OTHER_GAME` [t_layouts].
- **`mod.toml` format 1** (`SYSHOST_MODS_MANIFEST_VERSION`): optional; the strict TOML subset of docs/MODDING.md s3,
  at most 64 KiB of UTF-8. Errors (the first one, with its line): duplicate keys or tables, bad values, dotted or
  quoted keys, floats, dates, inline tables, multi-line or literal strings, a wrong type for a known key, an id
  outside `[a-z0-9._-]{1,64}`, `title` not 16 hex digits, `build` not 16-64 hex digits, an unknown permission,
  `[[watch]]` / `[[hud]]` / `[[hook]]` without `build`, `[[hook]]` without the `hooks` permission, a table header
  where `[[...]]` is required, an `[[option]]` without a key or with a duplicate key or a type other than
  bool / choice / int, a `[[romfs.alias]]` without path and from -> `BAD_MANIFEST`. Unknown top keys, unknown table
  keys and unknown tables are warnings (`SyshostMod.warnings`; `[[texture]]` / `[[shader]]`: "needs a newer host").
  Then in this order: `api` above the host's -> `API_TOO_NEW`; `title` other than the game's -> `OTHER_GAME`; `build`
  not a prefix of main's build id (case-insensitive; no build id known counts as a mismatch) -> `WRONG_BUILD`
  [t_manifest_keys, t_manifest_errors]. The id defaults to the folder name lower-cased with other characters `-`; a
  second folder with a taken id is `BAD_MANIFEST` [t_ids]. `manifest_hash` = FNV-1a 64 of the file's bytes.
- **Counting** (at the scan): regular files of the romfs folder within 32 folders and 65536 files a mod, 262144 in
  all (`TOO_BIG` otherwise); a mod whose only entries are unsafe names (backslash, over 255 bytes, path over 512,
  `.nxmod-delete`) and that has nothing else -> `UNSAFE_PATH` [t_limits]. At most 256 mods are listed (more: left out).
- **Order** (the state file's `[order]`, top wins): known mods keep their place; a new mod goes above the first known
  mod with a lower `priority`, new mods by priority (high first) then id; with no state file all are new
  [t_order_state]. `syshost_mods_move` / `_set_on` / `_grant` / `_set_tier` / `_option_set` write the state file at
  once (temp file + rename; a mod no longer found drops out of it) and apply at the next start
  (`syshost_mods_changed`); `_move` also rebuilds `syshost_mods_layers`.
- **Statuses after the order**: a switched-off mod that would be OK -> `OFF`; asks for permissions under the `data`
  tier -> `NEEDS_TIER`; under `full` without the grant -> `NEEDS_GRANT` (its data part still loads); `requires`
  (`id` or `id>=version`, dotted integers) missing, not usable or older -> `MISSING_DEP`, repeated until stable;
  `conflicts` with a usable mod higher in the list (either side names the other) -> the lower one `MOD_CONFLICT`
  [t_requires_conflicts]. A grant is stored as `<version>:<manifest hash>`; a change of either asks again
  [t_grants]. Options: `[option.<id>] key = value`, checked against the option's type and choices; the manifest
  default otherwise [t_options]. `NEEDS_REGEN` and `FAILED` are never set here (core/rt bridge, CONTRACTS 12).
- **Layers**: `syshost_mods_layers` = the mods with status OK or NEEDS_GRANT, on, with romfs files or aliases, in load
  order (`syshost_mods_layer_mod` maps back); `SyshostRomfsOpen.layers` / `n_layers` take them (at most
  `SYSHOST_ROMFS_LAYERS_MAX` 256). Rules (syshost_romfs.h): the first layer to reach a path wins, the base folder is
  last; exact bytes, else a single ASCII case-insensitive base match (folders: any single match) replaced under the
  base spelling, two candidates added as new (`mod_ambiguous`); new files and folders added; no deletes
  (`.nxmod-delete` skipped); names with a backslash or over 255 bytes, paths over 512, symlinks whose target leaves
  the layer folder, names starting with `.` and anything but files and folders skipped (`mod_skipped`). Aliases
  (after their layer's files): the base file at `from` (its own bytes even when a layer replaced it) served at
  `path` (base, replaced or new); a missing `from` or an unsafe path skipped. Files are served from their host files
  as base files are (no read cost; the fd LRU counts them). `syshost_romfs_conflicts` lists every path more than one
  layer provides (winner, losers in layer order) [t_layers_merged_image, t_layers_case_fold, t_layers_alias,
  t_layers_unsafe, t_fixture].
- **No layer = no change**: an open with `n_layers` 0 (or a version 2 caller's smaller struct) gives the version 2
  image byte for byte; a version 2 caller's smaller `SyshostRomfsStats` gets only its own fields
  [t_layers_v2_callers, the t_identical_* cases]. With layers the image is the one the ports' romfs_build() writes for
  the folder merged by hand [t_layers_merged_image].
- `syshost_mods_describe`: "mods: N found, K on (ids), P need(s) permission, F off, E not used (tier T)" ("mods: off");
  `syshost_romfs_describe` appends "; mods: L layers, F files, R replaced, A added, S shadowed, K skipped" when there
  are layers. `syshost_mods_set_hash`: FNV-1a 64 over the enabled mods' id, version and manifest hash in order (the
  `mods-<hash>` save folder for `saves = "own"`, the crash notice's mod set).
- `tools/romfscheck <romfs> --mods <dir> [--state f] [--title hex]`: the scan, each mod's status, the layered layout
  line and the conflicts, on the player's own files (nothing kept).
- `syshost_mods_settings(m, folder)`: the Mods page as one settings_desc.h list, owner "syshost",
  section "mods", every item page "mods" (gfx-host's menu: Gameplay tab, section "Mods"). Items: id 0 key `tier`
  ENUM Off / Data only / Full (texts off / data / full), def data; id 1 key `folder` STRING (the folder argument,
  NULL "mods"), locked; ids 2.. one BOOL per mod in load order, key `mod_<id>` (characters outside [a-z0-9_] as `_`),
  label = the mod's name (printable ASCII, at most 26), player_help = "<state word>[: why]. Version v. By a.
  <description>" (printable ASCII, at most 240). Every item NO_PERSIST (the state file holds the choices) and, but
  the folder row, RESTART. `set` writes the state file at once (syshost_mods_set_tier / _set_on) and returns
  SETDESC_PENDING; `state.pending` = the value differs from the one this run started with; a mod the scan cannot
  use (status other than OK / OFF / NEEDS_GRANT) reads 0 and is locked (set: SETDESC_E_LOCKED). Built once per scan,
  valid until syshost_mods_free [t_page].
- `syshost_mods_features(m)` = the runtime switches the scan read for nxmod (core/rt CONTRACTS 12): `SYSHOST_MODS_F_MEM_WATCH` (library constant `NXGLUE_DEBUG_TEST=mod_mem_watch`: mods' `[[watch]]` / `[[hud]]` parts) and `SYSHOST_MODS_F_HOOKS` (`NXGLUE_DEBUG_TEST=mod_hooks`, the M4 hook registry); both OFF by default, read once per scan, 0 when the tier is off. Settings rows in 6.
- Tests: `t_mods.c` (15 cases), `t_romfs.c` (5 layer cases), fixtures `tests/mods/` (hand-written, no game data).

### 4.13 prepo (play reports)

- `syshost_service_open("prepo:u")` (also `prepo:a`, `prepo:a2`) returns the root object. Every report command
  (SaveReport*, SaveSystemReport*, RequestImmediateTransmission) answers result 0 and the report is dropped: nothing is
  read, kept or sent. Queries answer as an idle console: 10300 GetTransmissionStatus u32 0, 10400 GetSystemSessionId u64 0,
  40100 IsUserAgreementCheckEnabled false. Any other command: result 0, nothing written. No state.
- Why: ports logged it as "not in the library yet" and kept their own accept-all stubs (dup-fix B4).
- Tests: `tests/unit/t_prepo.c` (`t_reports_dropped`, `t_queries_idle`).

### 4.14 Movie HLE (`include/syshost_movie.h`)
The SDK movie library (MediaData, Buffer, Extractor, Decoder) on FFmpeg, ONE implementation for every port (ports keep no
runtime/hle/movie.c). Own archive `libsyshost_movie.a` (`make movie DEPS=<FFmpeg
prefix>`): the only sys-host code that needs FFmpeg; libsyshost.a does not change. Layer `sys-host-movie`.
- **Binding.** core/rt's header-only binder `core/rt/binders/nxglue_rt_movie.h`, included by one port file: one HLE row
  per SDK name in `SYSHOST_MOVIE_NAMES` (hand written; a row binds where the dump exports the name), one host function
  per entry (`SYSHOST_MOVIE_ENTRIES`, also the vtable slots the library builds through `make_fn`), the guest calls,
  the reset hook. The library sees no Cpu: `SyshostMovieCall` = the guest's x registers + the runtime's cpu pointer.
- **Configuration helpers.** `movie::CreateVp9DecoderConfigurationData(width, height, frame rate x 1000, MediaData *)` (entry VP9_CONFIG): returns true and fills the MediaData (mime video/x-vnd.on2.vp9, width, height, frame-rate, the library codec parameters, one per size, kept for the run) that a title demuxing its own WebM passes to Decoder::Configure; a size outside 1..8192 returns false. SYSHOST_MOVIE_VERSION unchanged (a new name row).
- **Lock rule (library invariant).** No library lock is held while the library calls the guest (`guest_call`:
  SignalEvent, ClearEvent, the game's allocator) or waits for another guest thread. A signal counts itself in flight
  under the decoder lock, calls the guest unlocked, then re-checks: if a Stop landed meanwhile it clears the event
  again. Stop waits for signals in flight only with its core given back (`block_begin` / `block_end`); without those
  hooks it does not wait. `SyshostMovieStats.lock_violations` counts guest calls made with a lock held (0).
  Tests: `tests/movie/t_movie.c` (a fake runtime with one guest core: a Stop racing a preempted signal ends with every
  event clear, no entry holds the core 50 ms or more while a signal is off its core for 300 ms).
- **Profile values** (`[hos] MOVIE_<X>` in nxglue.profile, or the port's compiled profile; environment `SYSHOST_MOVIE_<X>` or `<prefix>_MOVIE_<X>`, except the port values `EOS_RESULT`, `BUFFER_LAYOUT`, `EX_SLOT2`, `EX_SLOT3` and `GAME_ALLOC`: facts of the game's movie library, profile only, no environment name, owner 12-06):

| key | values (default first) | what |
|---|---|---|
| `MOVIE_EOS_RESULT` | 0x2000, any number | a sample call's result at the end of the stream (the library's 0x2000; 1 = "not yet" as older ports answered) |
| `MOVIE_BUFFER_LAYOUT` | opaque, nx30 | movie::Buffer as the library's own opaque object, or the 0x30-byte layout a game reads inline |
| `MOVIE_OUTPUT` | pool, copy | GetOutputBuffer points the game's Buffer at our NV12 frame, or copies the frame (NV12 packed tight; GetOutputFormat / GetOutputBufferFormat then describe the tight layout too: nv12-y-stride = width, nv12-uv-offset = width x height) into the game's own buffer when the game gives one big enough (nx30: whenever it gives one) |
| `MOVIE_EX_SLOT2` | log, path | Extractor(ContainerType) vtable slot 2: unimplemented, or SetDataSource(const char *path) (a newer library behind the older constructor) |
| `MOVIE_EX_SLOT3` | log, mem | Extractor(ContainerType) slot 3: unimplemented, or SetDataSource(const void *data, int size) |
| `MOVIE_SLOT14` | cached, buffered | the older constructors' slot 14s: GetCachedDuration / counts, or GetBufferedRange / GetOutputBufferSize |
| `MOVIE_OUT_SIZE` | none, real | Decoder slot 14 (either constructor): 0, 0 (the library keeps its own buffers), or GetOutputBufferSize(int *size, int *alignment) = the largest output buffer (audio: the codec's largest decoded packet x channels x s16; video: the frame as GetOutputBuffer gives it) and 4096, for a game that allocates its own buffers from it |
| `MOVIE_SKIP` | "", a path part | a movie whose path contains it ends with A / B / Plus (the port's `buttons` / `press_plus`) |
| `MOVIE_GAME_ALLOC` | 0, 1 | decoder buffers from the game's SetAllocator allocator (a game that reads them as GPU memory) |
| `MOVIE_DECODE_THREADS` | 4, 0..16 | FFmpeg decoder threads |
| `MOVIE_CONVERT` | gpu, cpu | texture-mode frames: NV12 to the host's `upload_nv12` (GPU conversion; the CPU path when the host declines or lacks it), or always swscale to RGBA + `upload_rgba` |
| `MOVIE_COLOUR` | stream, bt601, stream-hd | the YUV matrix and range of texture-mode frames: the stream's (the frame's, else the decoder's, else the container's; undeclared = BT.601 limited, as before), bt601 = always BT.601 limited, stream-hd = as stream but an undeclared matrix is BT.709 from 720 lines up. Game-converted frames (`MOVIE_OUTPUT`, the pool) are not changed |
| `MOVIE_HWDEC` | auto, off, a method list | video decode on hardware first, software fallback (below); off (also 0 / no / software) = software only |
| `MOVIE_HWDEC_DEVICE` | "", a device | the hwaccel device (`/dev/dri/renderD129`, a Vulkan device index); "" = FFmpeg's default |
| `MOVIE_FFMPEG` | auto, system, bundled, off | which FFmpeg the library loads when the process has none linked (below); off = none (no movies) |
| `MOVIE_CODEC` | "h264,vp9", a list | the codecs of this game's movies (FFmpeg codec names): a system FFmpeg is chosen only if it decodes every one of them on hardware here |
| `MOVIE_FFMPEG_DIR` | "", folders | the bundled FFmpeg's lib folders (':'-separated, tried in order); "" = the soname through the search path |
| `MOVIE_FFMPEG_SYSTEM_DIRS` | the distro lib folders, folders | where a system FFmpeg is looked for (tests) |

- **Pacing and the NV12 upload:** `SyshostMovieHost.upload_nv12` (optional, size-gated) and `SyshostMovieStats.tex_gpu` / `tex_cpu`. The binder sets `upload_nv12` to gfx-host's `renderer_upload_nv12` unless the port gives its own `NXRT_MOVIE_UPLOAD` (or `NXRT_MOVIE_NO_NV12`). A version 1 host table keeps the CPU path. Test: `t_texture_output_nv12`.

- **Colour word.** `SyshostMovieHost.upload_nv12_cs` (optional, size-gated, appended last): `upload_nv12` plus the frame's colour
  word, bits 0-7 an ITU-T H.273 MatrixCoefficients value (1 BT.709, 4 FCC, 6 BT.601, 7 SMPTE 240M, 9 / 10 BT.2020; 0 or
  anything else = BT.601), bit 8 full range. Word 0 = BT.601 limited = the `upload_nv12` conversion. Set, it gets every
  texture-mode frame instead of `upload_nv12`; a host with only `upload_nv12` converts every frame as BT.601 limited. The CPU
  path (`MOVIE_CONVERT=cpu`, a declined frame) sets swscale to the same word. One log line per decoder and word
  (`[movie] video colour BT.709 limited (stream: matrix 1 range 1, ...)`). The binder sets the hook to gfx-host's
  `renderer_upload_nv12_cs` unless the port gives its own `NXRT_MOVIE_UPLOAD` / `NXRT_MOVIE_UPLOAD_NV12_CS`. The zero-copy
  DMA-BUF path (`present_dmabuf`) converts as word 0 until its frames carry one. Tests: `t_texture_output_nv12_cs`,
  `t_movie_colour_<major>` (four synthetic clips decode to RGB 0xC03050 within 2 per channel through the word's rows and through
  swscale), gfx-host `tests/capture/movcolour`.

- **FFmpeg at run time (per major).** `libsyshost_movie.a` needs FFmpeg's headers to build and no FFmpeg to
  link (`-ldl` only). Every FFmpeg call goes through one table (`src/movie/movie_ff.h`). The FFmpeg-facing code
  (`movie.c`, `movie_ff.c`, `movie_hw.c`) is compiled once per FFmpeg major against that major's headers (backends
  FFmpeg 9 = libavcodec 63, 8 = 62, 7 = 61; `src/movie/movie_bk.h` gives each its own symbol suffix), and
  `src/movie/movie_sel.c` (no FFmpeg headers) owns the public calls and picks, at the first movie call, ONE FFmpeg for
  the process and with it the backend of its major; a library of a major with no backend is never loaded, and two
  majors are never used in one process (candidates are opened one at a time and closed before the next). Order
  (`MOVIE_FFMPEG=auto`): 1. the FFmpeg already in the process if a port links one (its major's backend; none = no
  movies); 2. a system FFmpeg, newest major first (.so.63, .so.62, .so.61), with a usable hardware decoder here for
  every codec of `MOVIE_CODEC` (in this machine's `MOVIE_HWDEC` order; usable = that FFmpeg's own decoder for the
  codec has the method (Fedora's H.264 decoder is libopenh264: none), its device node is there and, for a hwaccel, its
  device opens); 3. the bundled one (`MOVIE_FFMPEG_DIR` folders, any major with a backend; else the
  FFmpeg 9 sonames through the search path); 4. the first system one that loaded, in software. `system` = 2 and 4,
  `bundled` = 3, `off` = none. Logged: one `[movie] ffmpeg: <origin> (libavcodec <v>, FFmpeg <N> backend): <reason>`
  line, and one line per candidate not taken. Public FFmpeg API only, dynamic: the LGPL terms hold whichever FFmpeg it
  is (a system build may be GPL-configured; the library calls only LGPL API). The bundle ships the backends and the
  bundled FFmpeg 9, never a system FFmpeg.
- **Hardware decode (`src/movie/movie_hw.h`).** Video only; audio stays software. Methods: FFmpeg wrapper
  decoders (`rkmpp`, `v4l2m2m`: `<codec>_<method>`) and hwaccels on FFmpeg's own decoder (any hwdevice type name:
  `vaapi`, `vulkan`, `cuda`, `v4l2request`, `drm`). Order `auto` from device facts read live
  (`/proc/device-tree/compatible`): Rockchip `rkmpp,v4l2request,v4l2m2m`; Qualcomm `v4l2m2m,v4l2request`; other
  device-tree boards `v4l2request,v4l2m2m,vulkan`; PCs `vulkan,vaapi,cuda`. A method is skipped (and named in the log line)
  when its device node is missing, the loaded FFmpeg lacks it for the codec, or the device / decoder does not open.
  Hardware frames are downloaded (`av_hwframe_transfer_data`) and packed NV12 like software frames (other formats
  through swscale). Fallback: a hardware error before the first frame replays the packets so far into software (no frame
  lost; the next method of the order first); after it, the packets since the newest key frame already handed out are
  replayed into software and the frames already shown dropped, so the movie goes on with no gap and no frame twice
  (keyreplay). The history (copies of the packets while on hardware) is capped at 2048 packets / 64 MiB; past a cap,
  or for a codec whose key frames it cannot read (H.264 IDR, HEVC IRAP, VP8, VP9 are read; the game sends no key flag),
  software starts at the next key frame as before. MOVIE_HWDEC_FAIL_AT=N (tests and board checks) fails any hardware
  method at its frame N. A hwaccel that FFmpeg
  declines for a stream (`get_format`) decodes in software and says so once. Stats (size-gated, appended):
  `hw_frames`, `sw_frames`, `hw_fallbacks`. Zero-copy: below.
- **Zero-copy (`src/movie/movie_zc.h`).** With a host that offers `SyshostMovieHost.present_dmabuf` (appended,
  size-gated, optional; the core/rt binder fills it when the linked gfx-host has `renderer_upload_dmabuf`, a weak
  symbol) and `MOVIE_ZEROCOPY` not `off`, hardware frames for a texture-mode output buffer (`VAAPI`: `vaExportSurfaceHandle`
  DRM_PRIME_2 separate layers, libva by dlopen; `DRM_PRIME`: the frame's `AVDRMFrameDescriptor`) go to the renderer as
  `SyshostDmabufFrame` (NV12: plane 0 Y, plane 1 UV; one NV12 layer or R8 + GR88; modifier never INVALID). The fds stay
  the library's, valid during the call. Decode completion: a sync_file (`DMA_BUF_IOCTL_EXPORT_SYNC_FILE`, merged for two
  objects) the GPU waits on; else `vaSyncSurface` (VA-API) or a 200 ms dma-buf poll (DRM-PRIME). Return 0 = taken,
  `release(arg)` exactly once on any thread when the GPU is done (it drops the frame reference: the surface goes back to
  the decoder); >0 = not now; <0 = never for this decoder. Every failure (export, layout, renderer, more than
  `MOVIE_ZC_MAX_HELD` = 4 frames held) converts that frame the old way (download, CPU conversion, `upload_rgba`), logged
  once a process (`[movie] video zero-copy off: <why>`; the first taken frame logs `[movie] video zero-copy: ...`). With
  zero-copy on, hwaccel decoders get 10 extra surfaces (`extra_hw_frames`: 6 output slots + 4 held), the VA-API device
  is the renderer's (`render_node`, unless `MOVIE_HWDEC_DEVICE`), and buffer-mode readers get the bytes (downloaded at
  GetOutputBuffer). Without the callback nothing changes (frames downloaded inside the seam). Stats (appended):
  `zc_frames`, `zc_fallbacks`. Tests: `t_zc_planes_layouts`,
  `t_zc_enabled_rules`, `t_zc_contract`, `t_zc_held_cap`, `t_zc_renderer_declines`, `t_zc_export_fails`,
  `t_zc_keep_hw_software_frames` (MOVIE_ZC_SELFTEST: a memfd stands in for the dma-buf).

### 4.14.1 The host-side loop player (`include/syshost_movie_loop.h`)
A video file played on a loop for the host's own screens (first case: the AAA theme's setup / loading background,
core binder `nxglue_setup.h`). In `libsyshost_movie.a` (layer sys-host-movie code; the header has no FFmpeg types).
- **Calls.** `syshost_movie_loop_open(path, max_w, max_h, &loop)` (blocks until the first frame; 0 or
  `SYSHOST_MOVIE_LOOP_E_*`: INVALID, FILE (missing, no video stream, first packet not a key frame, over 64 MB of
  packets), FFMPEG (none usable), DECODER, MEMORY), `syshost_movie_loop_frame(loop, &rgba, &w, &h, &stride, &seq)`
  (the newest frame, RGBA8 sRGB-encoded top-down, valid until the next call or close; 1 new, 0 same, < 0 the worker
  failed), `syshost_movie_loop_stats`, `syshost_movie_loop_close`. One thread per loop. Audio streams are ignored.
- **Decode.** The movie seam's decoder (`movie_hw.h`: MOVIE_HWDEC order, software fallback) with ONE decode thread,
  on a worker at nice +10, paced by frame count at the file's rate (a frame more than one frame time late restarts
  the clock and counts `late`). RGBA via one swscale context (bilinear; BT.709 unless the stream says BT.601;
  full / limited range from the stream), frames fitted into max_w x max_h keeping the aspect.
- **Wrap.** The file's video packets are read into memory at open; after the last packet the first is sent again
  (it must be a key frame) with its timestamps moved on by one loop, so the decoder is never flushed or reset and the
  seq counter never goes back. No seek.
- **Memory.** Open allocates the packets, three RGBA buffers (triple buffer: the worker's, the middle, the reader's;
  swapped atomically, no lock across a copy) and the decoder. After open our code allocates nothing; swscale is
  re-made only on a decoder output format change (a hardware fallback). FFmpeg's own small reference objects stay
  (test: 0 allocations of 4 KiB or more in the whole process during the second loop; 12-79 small ones a frame).
- **FFmpeg choice.** The movie dispatcher's (4.14). A loop opened before any movie call makes the choice (an
  empty host table when the port has not called `syshost_movie_init`: settings from the environment and the profile);
  the last loop's close forgets a choice a loop made, so the game's first movie chooses with the game's own host.
  A missing file returns FILE before any FFmpeg is loaded.
- Tests: `tests/movie/t_movie_loop.c` per backend major (`make test-movie`): the errors (fallback inputs), the wrap
  (2 x 48 frames, seq monotonic, frame 48 = frame 0's picture), no frame-sized allocation, max size.

### 4.15 Game-data sources (`include/syshost_gamedata.h`, `include/syshost_romfs.h`)
Sources: in place and extract, in place by default; the shared formats are in framework CONTRACTS 5. File reads only: no instance, no Horizon
### 4.14.2 The per-box movie transcode (`include/syshost_movie_transcode.h`, in libsyshost_movie.a), r34 PROPOSED (movie-transcode, owner rule 11-22)
- New calls only (SYSHOST_MOVIE_VERSION and SYSHOST_ABI unchanged): `syshost_movie_transcode_plan` (dry run: how many
  movies still need a transcode on this box, > 0 = run the setup phase) and `syshost_movie_transcode_run`, both with a
  `SyshostMovieTranscode` (romfs folder read only, cache folder, progress / cancel / log callbacks). Meant for a setup
  CALL phase (`SyshostSetupPhase.run` / `.needed`); nothing calls them by itself.
- The rule, per box: the runtime's FFmpeg choice (4.14 "FFmpeg at run time") is probed for hardware decode of H.264
  and VP9 (`hw_usable`, one codec at a time). A movie (romfs files with extension `MOVIE_TRANSCODE_EXT`, default
  mp4,webm,mkv,mov,m4v) is transcoded when its codec has no hardware path and the other one has one (H.264 -> VP9, or
  VP9 -> H.264). Both or neither: nothing. With no H.264 hardware decode the log names the RPM Fusion drivers that
  restore it with no transcode.
- The transcode: video re-encoded at the same size, frame rate, frame count and timestamps; every audio stream copied;
  other streams dropped; mp4 sources stay mp4, the rest matroska. After each file the written video timestamps are
  compared with the source's (same count, each within 1 us), else the file is deleted and the run fails. Written as
  `<out>/<rel>.part`, renamed when checked; the original is never written.
- The FFmpeg that transcodes: the first with a decoder for the source codec, an encoder from the target's list and the
  mp4 + matroska muxers: the runtime's choice, then a system one, then the bundled one (a backend major already in use
  for another FFmpeg is skipped). Encoders (`MOVIE_TRANSCODE_ENCODERS` replaces the list): VP9 `libvpx-vp9` (crf
  `MOVIE_TRANSCODE_CRF`, default 33, deadline good, cpu-used 4, row-mt); H.264 `h264_rkmpp,h264_v4l2m2m` (hardware
  only, at twice the source's bit rate, at least 8 Mb/s). Never a software H.264 encoder (libx264, libopenh264 are
  skipped even when listed). Encoders that need hardware frames (vp9_vaapi, h264_vaapi) are not used. We ship no
  encoder: the bundled FFmpeg has none, so on a stock Fedora box the system FFmpeg (ffmpeg-free: libopenh264 decoder,
  libvpx-vp9 encoder) transcodes.
- The cache: `<out>/manifest.tsv` (format in `src/movie/movie_tcman.h`: rel, original size, key = FNV-1a 64 of the
  size and the first and last 64 KiB, source codec, target codec, frames, cached file). Rewritten (tmp + rename) after
  every file, so a cancelled run resumes; a movie whose original's size or key changed is done again.
- Run time: the folder given by `syshost_movie_transcode_use(dir)` (the setup binder's phase cache, core CONTRACTS 8.5;
  a typed value, owner 12-06), unless setting `MOVIE_TRANSCODE_DIR` (env `SYSHOST_MOVIE_TRANSCODE_DIR`, port prefix,
  profile, host: a player's or test's override) names one; neither = off. `MOVIE_TRANSCODE=off` turns the lookup off. SetDataSource of a movie with a manifest entry whose cached file exists and whose size + key match the
  original (a RomFS-image source is keyed through `romfs_read`) opens the cached file; `GetTrackConfiguration` still
  tells the game the original's codec ("video/avc"); the decoder is configured from the real stream. Log:
  `[movie] open <path> -> <cached file> (transcoded from <codec>)`; a changed original: one line and the original.
- Settings: `MOVIE_TRANSCODE` auto (default) | off | vp9 | h264 (vp9 / h264: every movie of the other codec to this one,
  whatever the probe says; tests and measurements), `MOVIE_TRANSCODE_DIR`, `MOVIE_TRANSCODE_EXT`,
  `MOVIE_TRANSCODE_ENCODERS`, `MOVIE_TRANSCODE_CRF`.
- Tests: tests/movie/t_movie.c `t_transcode_lookup` (copy opened, codec told as the original's, changed original and
  no setting = the original); tests/movie/t_movie_tc.c per backend major (forced plan/run on the test clips; SKIP of
  the run when no loaded FFmpeg has a VP9 encoder; off; bad arguments). `t_movie_tc <romfs> <out> [plan]` is also the
  measurement tool.

### 4.15 Game-data sources (`include/syshost_gamedata.h`, SYSHOST_ABI 10; `include/syshost_romfs.h` version 4), r21 PROPOSED
Sources: in place and extract, in place by default; the shared formats are in framework CONTRACTS r4. File reads only: no instance, no Horizon
calls, any thread. No key, package format or container word is in sys-host: an image is a plain RomFS image.
- **Base source** (`SyshostRomfsOpen.source`, size-gated; NULL = the folder, the version 3 behaviour byte for byte
  [t_folder_unchanged, t_romfs]). `walk` lists every file (path, size, id; a path ending in `/` is a folder, so empty
  folders are kept), `read(id, dst, n, off)` is thread-safe. Its files go into the same tree as the folder walk's,
  then the same mod layers, sort, flatten and tables run: the served image is our layout of those files, the same
  bytes the folder gives when the files are the same [t_source_equivalence: folder = plain image file = slow cached
  image, with layers and aliases on top]. The open takes the source over, also when it fails (one `close`).
  `SyshostRomfsFile.host` is NULL for a source's file. The folder read path changes by one pointer test.
- **Image source** (`syshost_gamedata_image_source`): reads the header (header size must be 0x50) and the folder /
  file entry tables and walks them from the root. Refused at open, with the reason, never indexed: a table or file
  data past the end of the image, an entry or name outside its table, a folder or file reached twice (a loop), an
  empty name, `.` / `..` or a `/` in a name, folders over 64 deep, tables over 512 MB [t_corrupt]. The image's hash
  tables are not read. A compressed image is refused by the file reader.
- **Block cache**: blocks of the reader's `unit`, else 256 KiB; `cache_mb` (default 16; `SYSHOST_GAMEDATA_CACHE_OFF`
  none) in 8 shards, CLOCK; a shard lock covers lookup, insert and the copy out of a hit, never a reader call. Reads
  of whole blocks go straight to the caller. A reader flagged
  `SYSHOST_IMAGE_F_DIRECT` (a plain file) gets no cache. Counters in `SyshostRomfsStats` (`cache_hits`,
  `cache_misses`, `cache_bypass_bytes`, `cache_fill_bytes`; bypass + fill = every byte read from the reader after the
  parse) [t_cache_threads: 8 threads against the bytes, 8 misses on one shard overlap in time; clean under TSAN].
- **Choice** (`syshost_gamedata_open`, `_open_root`): `mode` folder reads `romfs/` only; else the override (the
  `NXGLUE_GAMEDATA`: `folder`, an image file (sniffed) or a description file), then `<data root>/gamedata.src`
  (framework CONTRACTS section 5), then `<data root>/romfs/`. A source that can't be used (a plug-in: none can be
  installed in this version; a missing or changed (fingerprint) or bad image; an unknown `source`): `romfs/` when it
  exists, with one line in `note`; else the open fails with the reason, which names the plug-in and says to install
  it or extract the game to folders [t_choose_source]. `mode` and `cache_mb` are reserved for the profile values
  `[hos] gamedata` and `[hos] gamedata_cache_mb`; no setting is read for them.
- **Stats / log**: `src_kind`, `src_generation`, `src_reads`, `src_read_bytes`, `src_read_us`, the cache counters;
  `syshost_romfs_describe` says `romfs: source image <file> (plain), no cache: ...` for a source.
- `syshost_romfs_file_replaced(r, i)`: a layer file serving a path the base has (the bridge's mod tallies, no folder
  needed).
- **Game files in setup.** The setup browser and scan list files a plug-in in the
  port's `<data dir>/plugins/` (or the other search places) claims, beside folders; the scan probes files of 1 MB
  and up at depth 2 or less, and also looks in `~/Emulation/roms/switch` (EmuDeck's `emulationPath` read from its
  settings) and `~/retrodeck/roms/switch`. Picking a file (or a folder holding one and no extracted dump): update
  files of the same game are paired from the same folder, its `updates/` and `../updates/`; the variant whose build
  id the port runs is chosen (plug-in `variants`, ABI 1.1); `<data dir>/gamefile/gamedata.src` is written (only when
  it changes; temp + rename) with `source = plugin:<name>`, `base`, `update`, `[options]`, then exefs/ is synced
  (4.15.3) and the dump check runs on that folder, which becomes the dump. Pages: no plug-in = PR_PACKAGED (as before);
  the plug-in's need_option = PR_KEYS (its label, its reason, Try again); a file holding only an update =
  PR_UPDATE_ONLY; another game = PR_WRONG_GAME; no variant the port runs = PR_WRONG_VERSION with the found version
  and a hint to put the update file beside the game. Review row "Game data": read from the game file (default where
  the CPU has AES instructions) or copy as folders (the RomFS copied through the plug-in into romfs/ before the first
  phase, `gamedata.src` renamed to `gamedata.src.copied`). Keys are never copied; a `keys=` option holds a path only.
  [t_setup_gamefile]
- **Plug-ins.** `source = plugin:<name>` loads the plug-in of
  framework CONTRACTS section 5 (`include/nxglue_gamedata.h`, its own `NXGLUE_GAMEDATA_ABI`). Refused with the reason, and then the fallback rule above: no plug-in file ("... the optional plug-in
  '<name>', which is not installed; install it or extract the game to folders"), a bad name, no entry symbol, the entry
  returns NULL ("needs a newer nxglue"), another `abi_major`, `size` below `NXGD_PLUGIN_SIZE_V1_0`, a required call
  NULL (`open`, `close`, `image_open`, `image_size`, `image_read`, `image_close`), a table naming another plug-in,
  `probe` 0 ("does not read") or -1 (its reason), `open` or `image_open` failing (its reason); a fingerprint mismatch
  is checked before the plug-in loads [t_plugin_refused, t_choose_source]. The program image becomes an image reader
  without `SYSHOST_IMAGE_F_DIRECT`, so the block cache sits in front (block = `image_unit` at offset 0, else 256 KiB)
  [t_plugin_plain: = the folder; t_plugin_threads: 8 threads, 1 MB cache]. Describe line: `plug-in <name> <version>
  (<licence>, <file>; index loaded|built|none): <base>`; plug-in log lines go to stderr (`gamedata: plug-in <name>:`).
- **Index store.** `NxgdOpen.index` (valid during `open`): `load(format)` gives the bytes saved for exactly the
  same key, `save(format, bytes)` stores them (-1: not stored, never fatal). File `<data root>/.gamedata-index/<name>.idx`:
  header `NXGDIDX1`, the full key (plug-in name + version, base and update path + size + mtime, fingerprint,
  options) compared byte for byte, the format, FNV-1a 64 of key and data; any difference = no index. Written to
  `<name>.idx.tmp.<pid>.<n>`, fsynced, renamed: a run starting at the same time sees a whole index or none
  [t_plugin_index: built, loaded, rebuilt after an mtime change and after a damaged byte, unused with an option;
  t_index_store: key / format / hash checks, 2 writers + 2 readers, no torn read].
- **Block cache:** every slot's buffer is allocated at open (one arena of `cache_mb`); a miss claims an idle slot
  under the shard lock, reads into it outside the lock and publishes it; when every slot of a shard is being filled
  the read goes to the reader uncached and counts as bypass. No allocation on the read path.

### 4.15.1 NUP packages (`include/syshost_nup.h`)

A NUP (NX Package, a55uka/nup SPEC.md version 1, MIT) is an unencrypted container the player makes from their own dump
with the existing tools: base and update packages as file trees (exefs/, romfs/), each file raw or one zstd frame.
sys-host reads it in place and never writes it.
- **Version 1 only** (N1): magic `NUP` 01, header size 0x80, header version 1, superblock flags 0, codecs 0 (raw) and 1
  (zstd, content size in the frame header, no dictionary, window up to 128 MiB), codec flags 0, package kinds 0-4.
  Anything else is refused at open with the reason. The TOC SHA-256 is checked before any TOC value is used; every
  record is bounds-checked; every folder's children must be sorted and unique; names are labels (no `/`, `\`, NUL,
  `.`, `..`), refused at the walk [t_nup_refused]. One base package; an update-only NUP is refused.
- **View** (N3): the newest update of the base's title (`title_id & ~0xFFF`, highest version) is laid over the base,
  path by path: a path the update has (file or folder) hides the base's. Add-on packages are not served (no port
  asks; `SyshostNupInfo.addons` counts them) [t_nup_update_overlay].
- **romfs**: `syshost_nup_source` is a base source (4.15) whose walk is the view's romfs tree (empty folders kept); the
  served image is our layout, byte for byte the folder's for the same tree [t_nup_equals_folder].
- **exefs** (N4): `syshost_nup_extract(nup, "exefs", dest)` copies the view's exefs (update over base) into a folder
  (whole files, then rename), where the loader and the code phase read it as today.
- **Reads**: raw files = pread at the extent; zstd files through a pool of decoding streams (default 8, each keeps
  the last window of output: a read inside it or ahead of it never restarts; behind it = restart from the nearest
  checkpoint of the seek index, else from the file start). Thread-safe; no allocation per read once a stream exists
  [t_nup_zstd_reads, t_nup_threads]. Stats: `cache_blocks` = streams, `cache_hits` = reads served by a stream in place,
  `cache_misses` = stream restarts, `cache_bypass_bytes` = raw bytes, `cache_fill_bytes` = bytes decoded.
- **Seek index** (N2, our file, never committed, never inside the NUP): `syshost_nup_index_write` decodes the zstd romfs
  files over the interval once and writes a checkpoint every interval (decoder tables + the last window of output, each
  checked by XXH64), bound to the NUP's size + TOC SHA-256 and to the decoder build. Place: `<data root>/.gamedata-index/
  nup-<file name>.nxidx` (the game-data index folder) or `<nup>.nxidx` beside it. A damaged, foreign or
  other-build index is not used (the source opens; `describe` says why); a damaged checkpoint falls back to the file
  start [t_nup_seek_index]. The port build / setup writes it (the same machine that has the dump).
- **Choice** (4.15 additions): `gamedata.src` `source = nup`, `base = <file>`, optional `fingerprint`, optional `index =
  <file>`; an override path whose first bytes are the NUP magic. Failures take the 4.15 folder fallback [t_nup_choose].
- **Decoded-file cache**: a zstd file of at most the file limit (default 16 MiB = the
  default index interval, and at most a quarter of the cache) that a read would restart from its first byte again
  (started before, or the read needs half of it) is decoded whole, once, into a bounded cache (default 128 MiB,
  `syshost_nup_source_open` `cache_mb` / `cache_file_max_mb`; the chooser passes `[hos] gamedata_cache_mb`; OFF =
  none), then served from it. One arena and all bookkeeping are made at open (no allocation on the read path; pages
  are touched only as files fill it); least recently used files are evicted first, never one being read; a second
  reader of a file being filled waits for that fill. Raw files never use it. Counters: `syshost_nup_source_stats`
  (hits, misses, fills, evictions, no-room, waits, failed fills, bytes held / peak, plus the stream counters);
  `cache_hits` of the romfs stats also counts its hits [t_nup_file_cache].
- **Decoder**: libzstd 1.5.7 decompress side vendored unmodified (shared/third_party/zstd, BSD-3-Clause), built as one unit
  with hidden symbols; no encoder in sys-host.

### 4.15.2 3DS RomFS layout (`include/syshost_romfs.h`, `include/syshost_gamedata.h`)

- A RomFS handle serves one of two layouts of the same tree (`SyshostRomfsOpen.layout`, the former `reserved` field,
  so no struct size or offset changes; 0 = `SYSHOST_ROMFS_LAYOUT_NX` for every older caller, byte-identical to
  version 4; another value fails the open, "unknown layout"). `SYSHOST_ROMFS_LAYOUT_CTR` is the 3DS
  level-3 image, the bytes a 3DS game reads from its RomFS archive at offset 0: a 0x28-byte header of ten u32 (0x28,
  dir hash, dir entries, file hash, file entries as offset / size pairs, data offset), the four tables right after it,
  file data from the next 16-byte boundary, each file 16-byte aligned. Entries have the NX shapes; names are UTF-16LE
  and hashed per UTF-16 unit with the NX hash and bucket counts. Tables and the data offset must fit u32. A name that
  is not valid UTF-8 is stored with U+FFFD per bad byte. No IVFC levels are served.
- Mod layers, aliases, base sources, the fd LRU and the file views (`syshost_romfs_file`, `_find`, `_file_at`) work
  the same in both layouts. Stats append `layout`, `src_format` (`SYSHOST_ROMFS_FMT_*`) and `data_start`.
- Image sources detect the format (`syshost_gamedata_open_file`, `syshost_gamedata_image_source`, the `gamedata.src`
  image sniff): NX (u64 0x50 at 0), 3DS level 3 (u32 0x28 at 0) or 3DS with its IVFC header ("IVFC", version 0x10000;
  level 3 at 0x60 + master hash size rounded up to 2^(u32 at 0x4C), level-3 size u64 at 0x44). IVFC hashes are not
  checked. 3DS names become UTF-8 paths; a lone surrogate or an odd name length refuses the image. The other image
  checks (tables and data in bounds, no loops) are the NX ones.
- `SyshostGamedataOpen.layout` (the former `reserved` field, 0 = NX) passes the layout to every source `syshost_gamedata_open` picks.
  `syshost_gamedata_open_root` stays NX.
- Not a hot path: the layout runs once at open; reads are the NX read path with a different head size.
### 4.15.3 Playing from a game file with no extracted folders (`include/syshost_gamedata.h`)

- `syshost_gamedata_exefs(data_root, override, why, n)`: when the description a run uses (the override when it is a
  description file; else `<data root>/gamedata.src`) names a plug-in (`source = plugin:<name>`), `<data root>/exefs/`
  is made to hold exactly the plug-in's code files (`code_count` / `code_stat` / `code_read`, nxglue_gamedata.h).
  Current = every listed file present at its size and main's first 0x100 bytes equal to the plug-in's; then nothing
  is written (0). Else each file is written to `.<name>.part` in exefs/ and renamed in, and regular files the plug-in
  does not list are removed (1). Names are `[A-Za-z0-9._-]`, 1-64 bytes, at most 64 files of at most 512 MiB; a
  plug-in without the code calls, a missing `main`, a failed fingerprint check or a failed write return -1 with the
  reason, and exefs/ is left as it was. A folder, image or NUP install (or override `folder`) returns 0 untouched.
  [t_plugin_exefs]
- Why exefs/ stays a folder (design s6): the loader (core/rt `nxrt_load`, `main.npdm`, `nxrt_peek_build`), the setup
  checks and the code generator (glgen, sdkbind, gamebuild: separate processes) all read it by path. The folder is
  written by the library from the plug-in, never by the player, and is a few tens of MB.
- `syshost_dump_check` calls `syshost_gamedata_exefs(dir, NULL)` before its exefs checks (a failure is logged and the
  checks report what is there), and takes the RomFS marker through `syshost_gamedata_has` when `<dir>/romfs/<marker>`
  does not exist. `measure_dir` / `romfs_floor` apply to a romfs/ folder only. The setup engine's journal check
  (setup_core.c `evaluate`) syncs exefs/ the same way before it looks for exefs/main.
- `syshost_gamedata_has(data_root, override, path)`: 1 when `<data root>/romfs/<path>` exists (no override, or
  `folder`), else when the source `syshost_gamedata_open` picks holds the file `path` or any file under the folder
  `path` ("" = any file); 0 no; -1 no source opens. Opens and closes a handle (no cache): a start-up check, not a
  read path. [t_plugin_exefs]
- core/port `setup_ready` (the template ports) calls both with `NXGLUE_GAMEDATA` as the override.

### 4.16 Data root and shipped resources (`include/syshost_paths.h`)

The rule 14 ports carried in `runtime/paths.c`, with the port's values in `SyshostPathsConfig` (size-gated; additive).

| rule | test |
|---|---|
| `syshost_paths_init`: the root is, first match: env `NXGLUE_DATA_ROOT`; `root` (a profile value); dev mode = the starting directory has `<dev_marker>/` (default `extracted`), or the executable's parent has; the platform default (Linux `$XDG_DATA_HOME/<data_dir_name>`, else `~/.local/share/<data_dir_name>`; macOS `~/Library/Application Support/<bundle_id>`; Windows the exe folder). It is made, must be writable, and becomes the working directory (not with `SYSHOST_PATHS_F_NO_CHDIR`); `syshost_paths_source` says which rule. Linux portable (rule 4, a tarball): the exe's folder, or with `SYSHOST_PATHS_F_PORTABLE_SUBDIR` (additive flag; no ABI change) `<exe folder>/<data_dir_name>` so an app package's units each get their own folder | `t_paths` t_order, t_portable |
| A root that cannot be made, written or entered: `SYSHOST_PATHS_E_ROOT`, `why` = the player's text ("<app> can't write to its data folder: <root>"), nothing recorded; the port shows it and exits `SYSHOST_EXIT_DATA_ROOT` (5) | t_unwritable |
| No `env_prefix` / `data_dir_name`, NULL, a short size: `SYSHOST_PATHS_E_INVALID` | t_invalid |
| `syshost_paths_remove_game_file(s)`: only in `<root>/<dev_marker>` itself (links resolved; a linked folder refused), only names in `game_files`, never a link; anything else stays; `syshost_paths_game_files_size` counts the same names, links not followed | t_remove_guards |
| `syshost_paths_resource(name, dev_rel)`: next to the exe, `../Resources/` (a .app), then `dev_rel` under the starting directory or the exe's parent | t_resource |

### 4.17 The library services (`include/syshost_services.h`)

The Horizon services every title opens, answered by the library (ports keep no `runtime/services/`), and the vsync event of nn::vi. The port gives its facts once
(`SyshostServicesConfig`, size-gated; core/port does it for every port on the entry, CONTRACTS core/port 2.2).

| rule | test |
|---|---|
| Names: `acc:u0`, `appletOE`, `apm`, `lm`, `fsp-srv`, `hid`, `hid:sys`, `set`, `set:sys`, `time:u`, `time:a`, `time:s`, `pctl`, `pctl:s`, `pctl:a`, `pctl:r`, `aoc:u`, `caps:u`, `caps:su`, `nim:eca`, `btm:u`; objects of kind `SYSHOST_OBJ_SVC`, each sub-interface its own object (released by `syshost_object_release`) | `t_services` t_account, t_applet |
| On / off: setting `NXGLUE_DEBUG_TEST=services` (a developer list id) `auto` (default) = on only after `syshost_services_setup` with `port_services` 0; `on` / `off` force it. Off: `syshost_service_open` answers 0 for these names (a port with its own copies keeps them). On: core/rt still looks the port up first (core/rt CONTRACTS 7), so a port's own entry wins | t_off_unless_template, t_setting_forces |
| Lists: the value may name families, `,` or space between them: `acc` (acc:u0), `am` (appletOE, apm, lm), `fs` (fsp-srv), `hid` (hid, hid:sys), `set` (set, set:sys), `time`, `pctl`, `aoc`, `caps`, `nim`, `btm`, and `nfp` (the amiibo reader, 4.6); a service name of the table selects its family. Only the named families answer; the others answer 0 as with `off`. `on` = every family but `nfp`. An entry that names nothing is logged (WARN) and skipped; a list naming nothing is `auto`. The port value `nfp` (syshost_nfp_setup) turns the reader on too; it has no environment name. Value order: the setting `NXGLUE_DEBUG_TEST=services` (environment, then profile `[hos] services`), then the port's own value `syshost_services_select` (core/rt's bridge passes `NxrtHosBridgeConfig.services`, core/rt CONTRACTS 8), then `auto`. A port that still answers some of these names itself selects only the families it does not, so nothing is served twice (the gates' shadow check) | t_list_select |
| am: the queue starts with FocusStateChanged (15) and its event signalled; ReceiveMessage empties it, then result (128, 3); PopLaunchParameter(PreselectedUser) once (0x88 bytes, the local user), then (128, 2); GetDesiredLanguage = `syshost_system` (6.2); GetDisplayVersion = `display_version`; Exit calls `quit`; a reset starts the queue over; GetDefaultDisplayResolution 1920x1080, the width from `NXGLUE_DEBUG_FACT=display_w` (r32; 1..16384, the ports' `NXGLUE_DEBUG_FACT=display_w` test knob) | t_applet, t_h2lite_values |
| acc: one user (`syshost_account_local_user`); the nickname is the menu row `user_name` (6.1: default "Player", the player types it, the ini keeps it; env `NXGLUE_USER_NAME` locks it, profile `[hos] user_name` is a port default; at most 31 bytes), read at each Get / GetBase and logged once per new value (`[syshost] acc GetNickname = "<name>" (<origin>)`); ListOpenContextStoredUsers writes zeros over the whole buffer | t_account |
| fsp-srv: OpenDataStorageByCurrentProcess = the `romfs_open` hook's RomFS, opened once per boot (NULL: result (2, 1001)); save data in `<NXGLUE_SAVE_DIR>/save_<type>/`, the SD card in `<NXGLUE_SAVE_DIR>/sdcard/` (default `save`, relative to the data root), the ports' layout; a path with `..` is refused (2, 6001); OpenDataStorageByDataId (r32) = `syshost_sysdata_open` (`syshost_sysdata.h`: `<NXGLUE_SYSDATA_DIR>/<data id>.romfs`, default `sysdata` in the data root, else the listed empty stand-in), one IStorage per open (Read, GetSize), closed with it; neither: (2, 1001) as before | t_fs, t_h2lite_sysdata |
| hid: shared memory 0x40000 once per boot; SetNpadJoyHoldType also writes the Npad condition block (+0x3E200: +8 type, +0xC 1); SendVibrationValue(s) go to the `vibration` hook (amplitude low, high) | t_hid_vibration_vsync |
| set: GetLanguageCode / GetRegionCode = `syshost_system`; MakeLanguageCode over the console's 18-language list | t_time_set_misc |
| time: system clocks = the back-end wall clock, steady clock = monotonic seconds; ToCalendarTime(WithMyRule) / ToPosixTimeWithMyRule over the host's rules; shared memory 0x1000 with the clock contexts | t_time_set_misc |
| aoc:u: no add-on content, base id `title_id + 0x1000`; pctl restrictions off; caps / nim:eca answer success; btm:u GetCore gives IBtmUserCore, whose Acquire*Event commands return true and an event never signalled (BLE off) | t_time_set_misc |
| mii: `mii:u`, `mii:e`, family `mii`, served by `on` and auto too; `off` and a list without it do not. GetDatabaseService gives IDatabaseService with ONE placeholder Mii: the database source holds it (nickname Player, a fixed create id), the default source the console's six default Miis; GetCount / Get / Get1 / Get2 / Get3 honour the source flags (database first; BufferTooSmall when the buffer is short), UpdateLatest / UpdateLatest1 answer NotUpdated for the placeholder and NotFound otherwise, BuildDefault 0-5 a default (else InvalidArgument), BuildRandom the default of the asked gender, FindIndex / GetIndex 0 for the placeholder, ConvertCoreDataToCharInfo / ConvertCharInfoToCoreData convert; adds, moves, deletes, imports and the rest succeed and keep nothing. Records: CharInfo 0x58, CoreData 0x30 bit-packed, StoreData 0x44 with the data CRC and the device CRC (CRC-16/CCITT, the library's own author id); layouts, ranges, default faces and CRC rules from Ryujinx's Mii service (MIT). Games that need at least one Mii (Mario-Kart style) find it. The boot's command counts are logged once at a reset or destroy (`[mii]` line) | t_h2lite_mii, t_mii |
| `syshost_vsync_event`: one event per boot (a reset forgets it), signalled at 60 Hz by a back-end timer (`hh-vsync`) | t_hid_vibration_vsync |


### 4.18 Warp front end (`include/syshost_warp.h`)

Dev warps, the route arrival line and the port's unlocks. Spec and lines: docs/WARP.md. The base:
env, local table, request / retry / scene-changed state, `[route]` lines, `builds[]` gate.

| rule | test |
|---|---|
| `SyshostWarpPort.size` >= the first layout's size and `version` `NXGLUE_ABI` (2 is accepted too; it never decides a field); the later fields (`unlocks`, `nunlocks`, `arrive_hold`, `arrive_timeout`) are read only when the size covers them; `SyshostWarpBackend.install_unlocks` only for a port whose size covers them | t_v1_port_size, t_bad_port |
| Arrival: after each `syshost_warp_requested`, `syshost_warp_controllable(ok)` (the backend's per-frame gameplay hook) must hold ok for `arrive_hold` frames (default 120; a gap of more than 2 frames between calls restarts it); then one `[warp] arrived <name> controllable frame=<f> (play since frame <f0>)` (`syshost_warp_arrival_pending` is true from the request until the arrived or failed line); name = `syshost_warp_arrival_name`, else the point's scene, else its id. No arrival `arrive_timeout` frames (default 3600) after the request: `[warp] failed: <name> ...: not controllable` and `[route] failed` | t_arrival_hold, t_arrival_timeout |
| Unlocks: `unlocks[]` (id 1-40 bytes, no comma, unique; label 1-26 printable ASCII) is the one declaration; a bad entry is refused with one line, the rest stay. `syshost_warp_unlock_settings(unlocks, n)` (the same array; before or after init, stable over a re-init with it): owner syshost, section and page `cheats`, one SETDESC_ACTION row per unlock, key `unlock_<id>`, NO_PERSIST, player audience; available = the backend's build and its unlock hooks in; set(id, 1) queues (E_LOCKED when not available) | t_unlock_rows_normal_run, t_unlock_rows_off |
| With unlocks declared and the build ok, init installs `install_unlocks` (else `install`) even with no env armed; with a warp armed the full install serves the rows. `syshost_warp_unlock_due` gives the env unlock first, then the queue in order; `_run` pops it and logs `source=menu` / `source=warp` | t_unlock_rows_normal_run, t_unlock_list_and_env |
| Table `needs=<id>[,<id>]` (column 9, or column 8 written `needs=...`): an id not in `unlocks[]` refuses the row (one line); a due point queues its needs and is not handed out until they ran, at most `SYSHOST_WARP_NEEDS_WAIT` 1800 frames (then one line and the request goes ahead) | t_needs |

#### 4.18.1 Level select (`SyshostWarpPort.levels`, `syshost_warp_level_settings`; r35)

| Rule | Test |
|---|---|
| `SyshostWarpPort.levels` (appended after `reserved`) is read only when `size` covers it; the version-2 fields go by `offsetof(levels)` | t_levels_gate_and_refusals |
| The level table (docs/WARP.md "Level select": `#build_id` lines 1-8, 6 columns, at most 64 rows / 16 KiB) is parsed once per text; a bad table: one `[warp] level table refused: ...` line, no list | t_levels_gate_and_refusals |
| `syshost_warp_level_settings(text)`: owner syshost, section and page `level_select`, one SETDESC_ACTION row per destination, key `warp_<id>`, NO_PERSIST, player audience; the same text again keeps the list | t_levels_menu |
| Available = the main is one of the table's builds and the backend's, and the backend's `install` ran (init installs it in every run when the table is on its build); set(id, 1) queues the pick (E_LOCKED otherwise), the game thread arms it at the next `syshost_warp_due` with nothing in flight; needs first; no `[route]` line for a pick | t_levels_menu |
| Level ids resolve before the local table for `<PREFIX>_WARP` and `<PREFIX>_ROUTE` | t_levels_env_id |

### 4.19 SDK diagnostics (`include/syshost_diag.h`)
nn::diag assertion / abort reports, sead's halts and debug output, and wrappers of the SDK's heaps (nn::lmem unit and
frame heaps, nn::mem::StandardAllocator), ONE implementation for every port (ports keep no
runtime/hle/diag.c or heaps.c). In libsyshost.a; no dependency. Layer `sys-host-diag`.
- **Binding.** core/rt's header-only binder `core/rt/binders/nxglue_rt_diag.h`, included by one port file. diag: the
  names in `SYSHOST_DIAG_NAMES` are called from inside the SDK, so the generator replaces their bodies with calls to
  `hle_<name>` (the port's `runtime/hle/hle_symbols.txt` keeps listing them); the binder defines those functions.
  heaps: one HLE row per name in `SYSHOST_HEAPS_NAMES` (an import binding; a row binds where main imports the name).
  The library sees no Cpu: `SyshostDiagCall` = the guest's x0..x30, sp and the runtime's cpu pointer.
- **Why not SDK rows (4.9).** A row replaces a function, gets at most 8 register arguments and no stack, no Cpu, and
  cannot run the SDK's own body (a player build has no lifted twin). The heaps wrappers must run the SDK's body with
  changed arguments, and the diag reports read printf arguments from the stack, so both bind like the movie HLE (4.14).
- **diag.** `syshost_diag_entry` logs `[diag] <what>: <condition>`, `in <function>`, `at <file>:<line>`, the Result
  (module, description), the caller chain (`lr <addr> <- <frame return addresses>`, at most 12 frames, through g2h) and
  the printf text (integer, `%s`, `%p` conversions; arguments from x registers then the stack, AAPCS64; floats and
  va_list not decoded), then returns 1 with the reason `SDK <what> (see [diag] lines)`: the binder dumps the guest
  threads and stops the game. sead `Halt()` (ExpHeap failure callback: heap in x21, size in x20) also logs the heap
  chain (a vtable inside main's range, `main_lo`/`main_hi`) and the ExpHeap's own free / largest-block / list checks
  (guest calls; skipped without `guest_sym` / `guest_call`). sead `PrintStringImpl` logs `[sead] <text>` and returns 0.
- **heaps.** `syshost_heaps_entry` runs the SDK's own body exactly once (`call_orig`) between its steps: a unit heap
  gets `UNIT_HEAP_SCALE` times the size in a buffer of the library (the game's buffer stays unused; freed at
  DestroyUnitHeap and `syshost_heaps_reset`); a StandardAllocator Initialize with a null address and a size over
  `STDALLOC_CAP_MB` gets that size; heap creation is logged with `LOG_HEAPS`; a failed allocation logs one line per
  caller (return address, at most 64). Without `call_orig` an entry returns 0 (one log line).
- **Lock rule (library invariant).** No library lock is held while the SDK body or a guest function runs. Test:
  `t_body_runs_without_library_lock` (the fake body takes every library lock).
- **The profile file**: `syshost_profile_use(path)` names the file before the library's first lookup
  (which can come before `syshost_create`: `syshost_menu_rows_all`); the movie archive's readers take
  `syshost_movie_profile_use(path)` (the dispatcher and every linked backend). NULL = beside
  the executable, "none" = no profile; NXGLUE_PROFILE still wins; the same file again is SYSHOST_OK, another one after
  the read SYSHOST_E_LOCKED (nothing changes). Test: t_sysdata `t_profile_use`.
- **Profile values** (`[hos] <X>` in nxglue.profile; order: the port's lookup of `<PREFIX>_<X>` (binder
  `NXRT_DIAG_PREFIX`, its environment and ini: the port's own name wins), environment `SYSHOST_<X>`,
  environment `<profile [port] prefix>_<X>`, profile `[hos] <X>`, the port's typed defaults
  (`SyshostDiagHost.stdalloc_cap_mb`, appended and size-gated: the port table's
  `NxgluePort.stdalloc_cap_mb`, handed over by the binder's `NXRT_DIAG_STDALLOC_CAP_MB`; 0 = none), the port's compiled
  defaults string (`NXRT_DIAG_PROFILE`), the library default; read once, at the first heaps entry):

| key | values (default first) | what |
|---|---|---|
| `UNIT_HEAP_SCALE` | 4, 1..n | unit heaps get n times their size (1 = the game's own sizes; below 1 = 1) |
| `STDALLOC_CAP_MB` | 0, MB | a null-address StandardAllocator Initialize bigger than this gets this (0 = off; a game fact, e.g. the room the alias region has) |
| `LOG_HEAPS` | unset, any non-empty | log heap creation (`[heaps] unit heap ...`, `frame heap ...`, `standard allocator ...`; with a cap also `standard allocator init: ...`) |

- Tests: `tests/unit/t_diag.c` (reports with stack arguments, caller chain, unmapped strings, sead output and halt chain,
  scale + free + reset, log and fail-once, the cap, the value order, the lock rule, no body). The binder compiles in
  core/rt `make binders-check` (`binders/tests/compile_diag.c`). A32 guests: not bound (32-bit pointers, other mangled
  names); an A32 port keeps its own files until the A32 binder variant exists.

## 5. Back end and the seam

- `src/back/` is the back end: clock and timers, audio sinks, files (read-only data root with a mods overlay, writable
  save roots), OS font sources (a file finder and reader; the front end judges the fonts). Its interface (`src/back/syshost_back.h`, `syshost__back_*`) is internal and may change
  freely until a second front end or another library needs it; then it is lifted out with its tests.
- `make seam-check`: every file in `src/back/` compiles with only `src/back/` on the include path, includes nothing
  outside it, and contains no word of `tools/deny-words.txt` (service names, SDK and IPC words, the public API's type
  names), comments included. `--selftest` proves that each rule refuses a file in `tests/seam/`.
- The library's own threads are back-end timers (`timer_start(name, period, fn)`): the real clock runs one named thread
  per timer with absolute deadlines; the fake clock fires them in deadline order inside `fake_clock_advance`, so a test
  is deterministic. `timer_stop` returns only when the callback is not running, and it never runs again.
- Sinks: the null sink (benches, audio off) and the hashing sink (FNV-1a 64 of the submitted bytes, frame and non-silent
  frame counts) for tests and audio soaks.
- Tests: `t_back.c` (real back end), `t_fakes.c` (the fakes themselves).

## 6. Settings

- One name per setting, `SYSHOST_<X>`, listed in `src/settings/settings.tsv` (name, type, port default allowed,
  default, description). `docs/SETTINGS.md` is generated (`make settings-doc`). `make settings-check` fails on a name
  read but not listed, a row never read, or a stale `docs/SETTINGS.md`.
- The library reads a setting only through `syshost__setting(inst, "SYSHOST_<X>")`: `SYSHOST_<X>` wins, then
  `<prefix>_<X>` with the port's `settings_prefix` (`t_settings_prefix`). A port default comes from the port profile; the menu writes the ini.
- Settings by area (settings.tsv is the full list): `NXGLUE_DEBUG_TEST=strict` (3.2); the fonts `NXGLUE_FONT`, `_FONT_DIR`,
  `_FONT_SOURCE` (4.1); the library services `NXGLUE_USER_NAME`,
  `NXGLUE_DEBUG_FACT=display_w`, `NXGLUE_SYSDATA_DIR` (4.17); `NXGLUE_DEBUG_TEST=mods_tier` (off / data / full, default data) and
  `NXGLUE_MODS_DIR` (4.12). The audio and hwopus settings are audio-host's (`AUDIOHOST_<X>`).
- The menu row `NXGLUE_BUTTON_PROMPTS` (System, `button_prompts`, Button prompts, restart; 4.11).
- The menu rows `NXGLUE_VOLUME`, `_AUDIO_DEVICE`, `_REVERB`, `_MOVIE_AUDIO`, `_GAME_LANGUAGE`, `_REGION` (6.1); the setup engine (4.3) has `NXGLUE_SETUP_JOBS` and the apply word `setup` (`SETDESC_F_SETUP`) on `_GAME_LANGUAGE` and `_SETUP_JOBS` (settings.tsv rows with an audience, key, page and label). Their env names set and lock the value.

### 6.1 Menu rows

sys-host owns the standard Audio and System rows of every port's menu: the same keys, labels, ranges and order. The
pattern is input-host's `inputhost_menu_rows` (input-host CONTRACTS 1.7): a row table in the library, a static form for
settings lists made before the instance, and the shared `settings_desc.h` lists in `include/syshost_setdesc.h`.

| key | section / page | type | default | range / choices | live | applied by |
|---|---|---|---|---|---|---|
| `volume` | audio | int, step 5, unit `%` | 100 | 0..200 | yes | the port's sink gain (sys-host does not scale samples) |
| `audio_device` | audio | device (name) | `""` = OS default | the port's devices (`syshost_setdesc_audio_devices`) | yes | the port's sink; rule `syshost_audio_device_pick` |
| `reverb` | audio | bool | 1 | - | yes | sys-host: the audren reverb switch, at once (same flag as `syshost_audio_set`) |
| `movie_audio` | audio | bool | 1 | - | yes | the movie player (sys-host's movie HLE, 4.13: the binder's `movie_audio`) |
| `language` | system | choice | `auto` | auto ja en-US es fr de it nl ru ko zh-CN zh-TW | restart | sys-host answers it: `syshost_system` (6.2) |
| `region` (advanced) | system | choice | `auto` | auto jpn usa eur aus chn kor twn | restart | sys-host answers it: `syshost_system` (6.2) |

- `syshost_menu_rows(inst, section, out, cap, &count)` / `syshost_menu_rows_all(section, ...)`: rows in order;
  `order` = section x 100 + position. `E_LIMIT` with `*count` = rows needed when `cap` is short; a row `size` below
  its version-1 size is `E_INVALID`. Every row is listed on every port (`t_rows_order_and_sections`).
- `src/settings/settings.tsv` carries the same rows (key, `page:order`, apply, label, default, range, choices);
  `t_rows_match_settings_tsv` fails when the two differ.
- Values live in the instance: `syshost_menu_get` / `syshost_menu_set(inst, key, text, origin)`. Text forms: bool
  `0 1 on off true false yes no`; int a whole number or `N%`, and on a `%` row a decimal fraction (`1.00` = 100: the
  v0.2.1 ini form of every port); choice the text or the label, any case (`en-us` and `en-US`); device any name below
  160 bytes. Anything else is `E_INVALID` and changes nothing (`t_values_forms`).
- Volume ini form: the text form (`syshost_menu_get`, the lists' `get_text`, what the ini stores) of a
  `%` row is the v0.2.1 fraction, `0.80` for 80 %; the menu value and display stay whole percent, step 5 (`80%`).
  A v0.2.1 / RC binary reads a newer ini at the same level (`t_volume_ini_form`). A port aggregator that writes the
  static list itself (before the instance is bound) writes `%` rows with scale <= 1 as that fraction too.
- Origins (the settings_desc.h numbers): default, port, ini, menu, env. `SYSHOST_<X>` (or `<prefix>_<X>`) sets a row
  at create with origin env; a lower origin then gets `E_LOCKED` (`t_env_locks`). A bad env value is logged and ignored.
  A menu-origin change logs `[syshost] menu <key> = <text>`.
- `syshost_setdesc_static(section)`: owner `syshost`, section `audio` / `system`, no callbacks; `syshost_setdesc_list(inst, section)`:
  the same items with callbacks on the instance (state: locked = env). Flags: `legacy` on volume, reverb, movie_audio,
  language (v0.2.1 flat keys); `restart` on language, region. The Audio output choices are "System default" (text `""`)
  then the port's device names (`t_setdesc_lists`). `settings_desc.h` is the framework's one copy in
  `shared/settings/` (`SETDESC_INC`; no module copy).
- Audio output rule: `syshost_audio_device_pick(saved, present, n)` = the saved device's index when it
  is present (exact name, then any case), else -1 = the OS default; `""` follows the OS default (`t_audio_device_pick`).

### 6.2 The language and region the game sees

- `syshost_system_resolve(language, region, locale, &out)` and `syshost_system(inst, &out)`: `out.language` is the
  code `set:GetLanguageCode` and `am GetDesiredLanguage` answer (`language_code` = the same bytes packed little-endian),
  `out.set_language` its index in the console list (ja en-US fr de it es zh-CN ko nl pt ru zh-TW en-GB fr-CA es-419
  zh-Hans zh-Hant pt-BR, `MakeLanguageCode`), `out.region` the `set:GetRegionCode` value (SetRegion 0 JPN 1 USA 2 EUR
  3 AUS 4 CHN 5 KOR 6 TWN).
- Auto language: the host locale (Linux LC_ALL, LC_MESSAGES, LANG; other hosts en-US): ja ko ru nl de it fr es as
  themselves, zh_TW / zh_HK / zh-Hant as zh-TW, other zh as zh-CN, anything else en-US. When the game's locales are
  known and that language is not among them: en-US if the game has it, else the game's first in the Language row
  order (`source` = `game`).
- Auto region: from the user's own game dump at run time. The port reads the game's locales and gives
  them with `syshost_system_game(inst, &g)`: `syshost_game_locales_nacp` (control data: SupportedLanguageFlag at
  0x302C, bit order of Ryujinx's TitleLanguage, MIT; flag 0: the named title entries) or `syshost_game_locales_names`
  (folder names such as `USen` `EUfr` `JPja`, or `en-US` / `ja`). Release regions = the given regions, else the
  regions of the given languages (ja jpn; en-US usa eur aus; es fr usa eur; de it nl ru eur; ko kor; zh-CN chn;
  zh-TW twn), else all; an EUR release counts for AUS. One region: that one. Several: the OS locale's country (en_GB
  eur, en_AU aus, ...), then the effective language's region (ja 0; en-US, es-419, fr-CA, pt-BR 1; en-GB fr de it es
  nl pt ru 2; zh-CN / zh-Hans 4; ko 5; zh-TW / zh-Hant 6; else 1); with a Language setting the language's region
  comes first; neither among them: the first of usa eur jpn aus kor chn twn. `out.region_source` says which rule.
  Without game locales every region counts (the rule for several regions above).
- Nothing derived from a dump is committed or shipped: the locales are read from the user's files at each start;
  the tests use synthetic inputs (`t_system_auto_from_game`).
- `syshost_system` logs each new outcome once: `[syshost] system: language <code> (<source>), region <name>
  (<region source>); game locales <source>: languages ..., regions ...`. The library services of 4.17 (`am`, `set`)
  answer from `syshost_system`; a port with its own copies calls it (or `syshost_system_resolve` with the same locales).

### 6.3 The game's identity

- `syshost_game_identity_dir(inst, control_dir, language, out)` reads `<control_dir>/control.nacp` (at least 0x3070
  bytes, at most 64 KiB; 16 title entries of 0x300 bytes from 0: name 0x200, publisher 0x100, UTF-8, NUL-padded, in
  the order AmericanEnglish BritishEnglish Japanese French German LatinAmericanSpanish Spanish Italian Dutch
  CanadianFrench Portuguese Russian Korean TraditionalChinese SimplifiedChinese BrazilianPortuguese; DisplayVersion
  0x10 bytes at 0x3060). Entry choice: `language` (a Language row choice 1..11; 0 = the instance's `syshost_system`
  language, or American English without an instance) maps to its entries, best first (ja: Japanese; en-US: American,
  then British English, British first when the resolved region is not USA; es: LatinAmerican then Spanish for USA,
  else the other way; fr: CanadianFrench then French for USA, else the other way; de it nl ru ko zh-CN zh-TW: their
  one entry). An entry counts when its name is not empty. None of them: American English, else the first entry with
  a name; no entry with a name: E_NOT_FOUND. `out.language` = the Language row choice of the entry taken (0 for the
  Portuguese entries). Control characters in the strings become spaces. `out.icon_path` = `<control_dir>/icon_<entry
  name>.dat` when it is a file, else American English's, else the first present in entry order, else "".
  [t_pick_language, t_icon_fallback_and_bad_icon]
- With an instance the control data's locales go to it first (`syshost_game_locales_nacp` + `syshost_system_game`,
  6.2), so the Language / Region rows and the identity come from one read. [t_instance_language]
- Missing control folder or control.nacp, or a file shorter than 0x3070: E_NOT_FOUND and nothing logged (absence is
  normal: extraction tools do not always produce the control data). NULL, `out->size < sizeof(SyshostGameIdentity)`,
  `language > 11`: E_INVALID. [t_errors]
- `syshost_system_game_identity(inst, id)` keeps a copy and decodes the icon (JPEG only, at most 4096 x 4096 and 8 MiB;
  vendored stb_image, internal linkage) into the instance; an icon that does not decode is logged
  (`[syshost] game identity: the icon does not decode as a JPEG; no icon`) and dropped, the identity stays. NULL
  forgets it. Log line `[syshost] game identity: language N, icon WxH (source)`: never the title, publisher or path
  of the dump (logs get shared). The identity survives `syshost_reset`. [t_icon_export]
- `syshost_game_identity_export(inst, out_dir, stem)` writes `<out_dir>/<stem>.png` (the decoded icon, RGBA PNG; only
  when one decoded) and `<out_dir>/<stem>.title` (the title and a newline), each as `.<stem>.<ext>.part` then
  renamed. `stem`: 1-64 bytes of `[A-Za-z0-9._-]`, not starting with '.'; `out_dir` must be an existing folder:
  E_INVALID otherwise. No identity given: E_NOT_FOUND. A failed write: E_IO (new result -8), the part file removed.
  [t_icon_export, t_errors]
- Callers: the port entry (core/port) after the game files are ready, with `<dump>/control` (core/port CONTRACTS).
  The data comes from the player's own dump on the player's machine only; it is never shipped, committed or uploaded
  (deny rows `.nacp`, `icon_*.dat`), and the tests use a synthetic control file and a JPEG they draw.

## 7. Tests

### 7.1 Kinds of truth

(a) layouts from Ryujinx's MIT source, cited per row; (b) the game's own lifted SDK client as the oracle for sizes and
strides, run locally from the user's dump, never committed; (c) characterisation recordings of today's port code
(section 7.4). No console traces. Code from GPL-licensed emulators: never a source.

### 7.2 Harness

`tests/th.h`: one forked child per test, a scratch folder per test, a timeout (`TH_TIMEOUT`, default 60 s). Verdicts
PASS, FAIL, SKIP, XFAIL, XPASS. `TH_XCASE(fn, ref, why)` marks an expected failure: a FAIL prints `XFAIL` and does not
fail the run; a PASS prints `XPASS` and fails it, so the commit that makes a test pass also removes its mark.

### 7.3 Game data

Nothing derived from a game is committed: no recordings, dumps, fonts, sounds or shaders. Unit tests and committed
fixtures are synthetic (`tests/golden/synth.c` writes the recording the replay tests use, at test time). Recordings
live in `tests/golden-local/` (git-ignored).

### 7.4 Recordings and golden replays

- Format and port-side calls: `tools/rec/hhrec.h` (HHREC001). The port records IPC request / reply pairs per service
  (payloads, buffer contents and hashes, returned objects), audio frames (hash per frame, the first frames raw) and
  shared-memory snapshots, only in a scratch build and only with `NXGLUE_DEBUG_TRACE=rec` set.
- `hhreplay golden` replays the IPC records of one root service against sys-host: in-buffers get the recorded bytes,
  out-buffers are compared by hash (by byte where stored whole). Masks name bytes that depend on timing.
  Exit status: 0 all equal, 1 a difference, 3 the library has none of the services yet, 2 error.
- `make test-golden` runs the rows of `tests/golden/expect.tsv`: `pass` rows must exit 0, `xfail` rows must not
  (an xfail that passes is XPASS, a failure). A missing local recording is a SKIP.
