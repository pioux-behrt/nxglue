# gfx-host contracts: what a test may rely on

This document is for someone who writes tests from the documentation and `include/gfxhost_next.h` (with its Vulkan
part, `include/gfxhost_vulkan.h`, §1.13) alone. Each public
call has a table of preconditions, results, postconditions and the threads it may run on (§1). The state machines
are transition tables (§2). §3 says how a test observes timing, §4 lists the test seams, §5 the oracles, §6 every
limit with its number, and §7 the synthetic shader emitter that replaces game data in tests.

Where this document and other prose differ, this document is the contract and the prose is a
bug. It describes the present; its history is in git and CHANGELOG. Section numbers are stable (code cites them;
some sections sit out of numeric order for that reason). Values marked **provisional** may still change; a test uses the value given here.

## 0. Common rules

**Lanes.** "Lane" names the thread state a call is made from:

| Code | Thread state |
|---|---|
| **P** | a port thread outside every library callback (includes guest threads) |
| **G** | a guest thread that is recording an NVN command buffer (a subset of P; needed by `GFXHOST_CMDBUF_CURRENT`) |
| **R** | inside `GfxhostHost.present_record` (the present lane, on the render thread) |
| **I** | inside an inline-lane callback (`on_draw`, `on_texture`, `on_target_create`, pass `enabled` / `record`) |
| **W** | inside a worker-lane callback (`on_shader`, `on_texture_data`) |
| **S** | a plugin's own thread, holding a supplier (not detectable: to the library it looks like P) |
| **H** | inside the port's guest fault handler: a POSIX SIGSEGV / SIGBUS signal handler, a Windows vectored exception handler, or a macOS Mach exception thread (which is not the faulting thread) |

A public `gfxhost_*` call (not a service) from I or W returns `GFXHOST_E_WRONG_LANE`; so does one from R unless the
table lists R. The exceptions callable from every lane are `gfxhost_version`, `gfxhost_abi`, `gfxhost_result_name` and
`gfxhost_last_error`. Under `GFXHOST_VALIDATE` a wrong-lane call is fatal (`GfxhostHost.fatal` with the call's name).
Services (`c->svc->...`) are callable only from their own lane; a service reached from another lane returns
`GFXHOST_E_WRONG_LANE`.

**Results that any call may give**, so the tables don't repeat them:
- **C1 `GFXHOST_E_INVALID`:** `inst` NULL; a required pointer NULL; a struct whose `size` is smaller than the
  version-1 struct; an array element whose `size` differs from `sizeof` of the header's struct; a count
  over its array; a nonzero count with a NULL array. **The version-1 size** of a struct is its `sizeof` in the
  first release that has it (pinned in `tests/abi/layout_*.h` at `ABI_BASE`; until 1.0 it is this header's
  `sizeof`). A larger `size` is accepted: on input the unknown tail is ignored; on output the library writes the
  fields it knows and leaves the rest. **Output arrays** (`events_poll`, `threads`, `hook_stats`, ...): the
  library writes `.size` = `sizeof` into every element it writes; the caller sets nothing.
- **C2 `GFXHOST_E_WRONG_LANE`:** as above.
- **C3 `GFXHOST_E_DEVICE_LOST`:** after device loss, from every call except those marked **survives loss**: those
  keep working, so the port can read state, drain events and destroy. Guest memory calls survive loss, because
  guest threads still run until the port destroys.
- **C4 `GFXHOST_E_NO_MEMORY`:** from any call marked **allocates**.
- **C5 All or nothing:** a call that returns an error changed nothing, unless its table says otherwise, and
  `gfxhost_last_error` on that thread has the reason.
- **C6 Use after destroy:** using the instance, or any handle from it, after `gfxhost_destroy` is undefined. A handle
  closed while its instance lives (an event queue, a pack, a supplier) is, as far as the library can tell, logged and
  ignored by the void calls and `E_INVALID` elsewhere; a closed handle whose address was reused reaches the new
  object, which only `GFXHOST_VALIDATE` detects (it keeps a registry of freed handles and calls `fatal`).
- **Unknown flag bits are ignored, unknown values are refused** (ABI rule 2). Unknown bits in a flags or
  mask argument or field (`flags`, quirks, `stats_level`, `interest`; `prot` is the one exception, refused in §1.3) and an
  unknown struct tail (a larger `size`) are ignored. An unknown *value* in a selector (a pacing policy, a scale
  mode, a stage, a role, a hook, a format version) is refused with the code its row gives, and `E_INVALID` where
  the row gives none. `gfxhost_abi` (0) and `gfxhost_signal` (ignored, OK) are the two calls that accept unknown
  selectors. Reserved fields are ignored on input and written as 0 on output. The exceptions are
  `GFXHOST_CFG_RESERVED_DEVICE_RECREATE` and `device_recreate_reserved`, which must be 0.
- **Precedence** when several errors apply: C2 `E_WRONG_LANE`, then C1 `E_INVALID`, then C3
  `E_DEVICE_LOST`, then the row's codes in this order: `E_NOT_FOUND` (an unknown handle, id, plugin or command
  buffer), `E_NOT_RECORDING`, `E_UNSUPPORTED`, `E_LIMIT`, then content checks (`E_INVALID` on content,
  `E_GLSL_ABI`, `E_HASH_*`, `E_CONFLICT`, `E_MODULE_VERSION`). Within content checks the first bad item in
  array order wins. So `rule_enable_at(CURRENT, translation rule)` off a recording thread is `E_NOT_RECORDING`, an
  unknown rule there is `E_NOT_FOUND`, and `add_variants` over the size limit is `E_LIMIT` whatever its content. Likewise `add_shader_rules` with two rules, one with hash 0, when one rule slot is left is `E_LIMIT`, not `E_HASH_ZERO`; a test of all or nothing without two errors makes the bad batch fit.
- **`gfxhost_last_error`** (one rule for every call): **every public call that can fail sets the calling
  thread's last error when it fails and clears it when it succeeds**, whatever its return type. Calls that can't
  fail (`gfxhost_version`, `gfxhost_abi`, `gfxhost_result_name`, `gfxhost_last_error`, `gfxhost_vk_instance_extensions`,
  the void calls) and `gfxhost_handle_fault` (lane H) never touch it. The text is
  `<call>: <GFXHOST_E_ name>: <detail>`, for example `gfxhost_create: GFXHOST_E_GLSL_ABI: plugin "x" snippet 0:
  #version`; a test may match the call and the code name, and the details the rows name (plugin name, line
  number), never the rest of the wording.
- **Code ranges:** 0x00-0x0F are `GfxhostResult` success codes (`GFXHOST_OK` 0, `GFXHOST_PENDING` 1, `GFXHOST_FROZEN`
  2); 0x10-0xFF are never an `GfxhostResult` (`on_texture`'s own return values `GFXHOST_TEX_EDITED` 0x10 and
  `GFXHOST_TEX_WANT_DATA` 0x11 live there; it shares only `KEEP` = 0 and `PENDING` = 1 with results); 0x100 and up
  are errors. Tests and ports check with `GFXHOST_SUCCEEDED(r)` / `GFXHOST_FAILED(r)`, never `r == GFXHOST_OK`, so
  `GFXHOST_FROZEN` and `GFXHOST_PENDING` count as success.

**Calls that don't return `GfxhostResult`**:
- **void calls never fail observably:** misuse (a NULL or freed handle, a wrong lane, a precondition broken) is
  logged and ignored, and is fatal under `GFXHOST_VALIDATE`. With a NULL instance there is no host to log to or to
  call `fatal` on: the call does nothing, in every build.
- **Calls returning a count, an id, a state or a handle** return 0, NULL or the sentinel below on failure and set
  the thread's last error; like every call that can fail, they clear it on success, so where 0 is also a valid
  answer, `gfxhost_last_error(...) == 0` right after the call means it succeeded.

| Call | Returns | Failure value | Can 0 also mean success? |
|---|---|---|---|
| `gfxhost_reset`, `gfxhost_cancel_waits`, `gfxhost_os_write_begin` / `_end`, `gfxhost_events_close`, `gfxhost_pack_close`, the `log` services | void | none (logged; fatal under VALIDATE) | n/a |
| `gfxhost_version`, `gfxhost_abi` | a value | `gfxhost_abi`: 0 for an unknown selector | no |
| `gfxhost_version_string()` | static string (`MAJOR.MINOR.PATCH`, then `-dev.N+gHASH`, `.dirty` or `+gHASH` for builds that aren't a clean release tag) | none | n/a |
| `gfxhost_quit(inst)` (§1.24) | none (void) | none; `inst` may be NULL | any thread | n/a |
| `gfxhost_result_name` | static string | `"GFXHOST_UNKNOWN"` | n/a |
| `gfxhost_last_error` | length | none (0 = no error) | yes: that is its meaning |
| `gfxhost_vk_instance_extensions` | count | none; never fails | no |
| `gfxhost_threads` | total | 0 with last error set | yes: no library thread (every B2 build; `SYNC_WORKERS` + `GFXHOST_TEST_MANUAL_RENDER`); last error clear |
| `gfxhost_plugin_rule_id` | rule id | 0 | no (ids start at 1) |
| `gfxhost_device_state` | `GFXHOST_DEVICE_*` | 0 (inst NULL, wrong lane) | no (states are 1 and 2) |
| `gfxhost_handle_fault` | 1 handled / 0 | 0 | yes: 0 also means "not the library's fault"; never touches the last error (lane H) |
| `gfxhost_events_poll` | events written | 0 | yes: empty (check last error) |
| `gfxhost_stats_passes` | pass count | 0 with `E_NOT_FOUND` (unknown frame, as `gfxhost_stats`) | yes: a frame without passes (last error clear) |
| `gfxhost_hook_stats` | records | 0 | yes: no plugin hooks |
| `gfxhost_queue_stats` | 3 | 0 | no |
| `gfxhost_run_jobs`, `gfxhost_test_run_frames` | jobs / frames run | 0 | yes: nothing queued |
| `gfxhost_last_setter_seq` | sequence number | 0 | yes: no setter yet on this thread |
| `gfxhost_blocked_ns` | ns | 0 | yes |
| `gfxhost_vk_instance` | `VkInstance` | `VK_NULL_HANDLE` | no |
| `gfxhost_proc`, `gfxhost_proc_name` | entry / name | NULL | no |
| `gfxhost_proc_count` | count | 0 | no |

**Thread-safe** in the tables means the call may run on several threads at once, with the same instance, without
external locking.

**Strings and OS values**. Every string that crosses the API, in either direction, is UTF-8 and
NUL-terminated: paths (`cache_root`, the util paths, `files->read`'s argument), setting keys and values, plugin and
module names, `last_error`, log lines, `device_name`, the `GfxhostCacheState` paths, `GfxhostThreadInfo.name`. The
library converts at the OS boundary (UTF-16 and long-path prefixes on Windows). Paths it returns use the OS's
native separator; paths it takes accept `/` on every OS. No POSIX or Windows constant crosses the API: protections
are `GFXHOST_PROT_*` (§1.3), fault kinds `GFXHOST_GUEST_FAULT_*`, placement `GFXHOST_CPU_*` / `GFXHOST_PRIO_CLASS_*`; the
few fields that carry an OS's own value (`cpu_mask`, `priority`, `os_tid`) say what it is per OS in the header.

## 1. Per-call contract

### 1.1 Versions, errors, environment

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_version()` | none | the packed version | none | any, incl. H | yes; survives loss |
| `gfxhost_result_name(r)` | none | a static string, the macro's name (`"GFXHOST_E_INVALID"`); `"GFXHOST_UNKNOWN"` for any other value, including 0x10-0xFF (`GFXHOST_TEX_EDITED` / `_WANT_DATA` are not results); never NULL | none | any | yes |
| `gfxhost_last_error(inst, buf, n)` | `inst` may be NULL (after a failed create); `buf` may be NULL if `n` is 0 | the full length of the message (0: no error on this thread) | the message is truncated to `n - 1` bytes and NUL-terminated; it stays until the next call on this thread that can fail: a failure replaces it, a success clears it (§0). Calls that can't fail leave it | P, R, I, W | yes (per thread); survives loss |
| `gfxhost_vk_instance_extensions(out, max)` | `out` may be NULL with `max` 0 | the count | the first `min(count, max)` names written (static strings) | P | yes |

### 1.2 Create and teardown

**`gfxhost_create(cfg, out)`**, P, not thread-safe. Only one instance may exist at a time; see §6. What a B2 build
of create does is in §1.12. **The minimal config** is valid: `size`, `host_abi`, `host`, `cache_root`, and nothing
else (no regions, plugins, settings, placements, `vk` or `testing`); B2 tests build on it.

| | |
|---|---|
| Pre | `cfg->host_abi == NXGLUE_ABI` (the one library version, top-level CONTRACTS 3); every plugin's `abi == GFXHOST_PLUGIN_ABI`; `cfg->cache_root` set (the port gets the platform default from `gfxhost_util_default_cache_root`); `*out` is ignored |
| Results | `OK`. `E_INVALID`: C1 (a region whose `size` isn't `sizeof(GfxhostGuestRegion)` included); `game_id_len` > 32; a region with zero length, misaligned (2 MB / host page) or overlapping another; a region with an unknown `reserve_kind`, with `GFXHOST_RESERVE_PORT` and a nonzero `os_reserved`, or with `GFXHOST_RESERVE_LIBRARY` that `gfxhost_guest_reserve` didn't make (checked in B2); a setting key that isn't `GFXHOST_*`, or **a key given twice** (`last_error` names it); a setting with an unknown `origin`, or with `GFXHOST_SETTING_ORIGIN_PORT` for a key the library knows as a knob (knobs take no port default; `last_error` names the key); `cache_root` NULL; two placements for one role, an unknown role, or an unknown `cpu_kind` / `prio_class` (a placement the OS can't honour is **not** an error: placement is best effort, §1.4); a plugin whose `interest` bits disagree with the hooks it sets (a `WANT_*` bit without its hook, or a hook without its bit: ABI rule 5); `vk` (§1.13) with a `size` below its version-1 size, a nonzero `instance_extension_count` with `instance_extensions` NULL, or a NULL name in it; `testing` non-NULL in a library built without `GFXHOST_TESTING` gives `E_UNSUPPORTED` instead. `E_ABI`: a version mismatch. `E_CONFLICT`: two plugins claim one `GFXHOST_EXCL_*`. `E_MODULE_VERSION`: a `GfxhostModuleReq` that isn't met: the module is absent from the config, or its `api` is older. `E_GLSL_ABI`: a snippet or config rule replacement outside the ABI (`last_error` names the plugin, the snippet or rule index, and the construct). `E_HASH_VERSION`, `E_HASH_ZERO`: in config rules. `E_LIMIT`: any §6 limit (`cache_root` longer than `GFXHOST_MAX_CACHE_ROOT_BYTES` included; a relative `cache_root` is joined to the working folder first, and any cache path built from it that doesn't fit `GFXHOST_CACHE_PATH_MAX` is `E_LIMIT`, never cut short; a `usage_manifest` path of `GFXHOST_CACHE_PATH_MAX` bytes or more). `E_UNSUPPORTED`: `GFXHOST_CFG_RESERVED_DEVICE_RECREATE` set, `device_recreate_reserved` ≠ 0, or `nvn_api` newer than the library knows. `E_DEVICE`: no usable Vulkan device (none has what §1.15 lists; `last_error` names, per device, what it lacks). `E_NO_PRESENT`: `vk->surface` set and no device can present to it. `E_BUSY`: an instance exists. `E_IO`: a cache folder couldn't be made; `last_error` is `gfxhost_create: GFXHOST_E_IO: mkdir <path>: <strerror>`. `E_NO_MEMORY`. |
| Post | OK: `*out` is a live instance (§2.1 LIVE), every config array has been copied, the device exists, the library's threads have started (none in B2, §1.12), the shared caches are open, and the per-game layers are open when a config id exists (its folder `games/id-<hex>` exists when create returns, §2.5). Plugins are registered; none of their hooks has been called yet. **Cache folders**: create makes the whole path like `mkdir -p`, private to the user (mode 0700 on POSIX, the user's default ACL on Windows): `cache_root`, the driver folder, and the per-game folder when the id is known (CONFIG). Error: `*out` is NULL, nothing is left allocated, no thread is left running, nothing was written to the cache root (the folders create itself made are removed if they are empty; folders that existed before are never removed), and `gfxhost_last_error(NULL, ...)` has the reason. The driver-env variables are read once, here. |

**`gfxhost_destroy(inst, flags, time_limit_ms)`**, P (not R, I or W), survives loss.

| | |
|---|---|
| Pre | no other call on `inst` is in progress on another thread, except supplier calls (they are waited for) and `fatal` |
| Results | `OK`. `E_TIMEOUT`: with `GFXHOST_DESTROY_FAST`, the limit was hit; some saves were dropped and `last_error` / the log say which. `E_IO`: a save failed, or the usage manifest couldn't be written (`last_error` names it); the previous file is intact, and the instance is destroyed all the same. |
| Post | Every ticket is CANCELLED, then all are freed. In-flight supply calls and pack reads have returned. The library's threads are joined. The caches are saved, unless `NO_SAVE` (under the §2.5 "Locks" rule: the root lock shared while writing, the per-file pipeline lock for the merge). Event queues, packs and suppliers are closed. No callback is called after the return. The instance and all its handles are invalid (C6). |

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_reset(inst)` | every guest thread stopped; LIVE or LOST | (void) | Guest objects, pools, textures, targets and markers are cleared, and every WAITING ticket becomes CANCELLED (`EV_TICKET` per ticket, lossless). Rules, plugins, settings, caches, the game id and the surface stay. Queued re-translations stay (they are keyed caches); prewarm restarts. `GfxhostFrameRecord.serial` keeps counting. In B2 it only restarts the guest frame count (§1.12). | P | no |
| `gfxhost_cancel_waits(inst)` | none | (void) | Every library wait a guest thread is blocked in (fences, syncs, vsync) returns now as if timed out; later waits block normally. With no waiter it does nothing. A waiter exists only from B3 (guest threads in library waits), so B2 tests only the void-call rules | P | yes; survives loss |
| `gfxhost_plugin_rule_id(inst, plugin_id, rule_index)` | none | the rule id, or 0 if `plugin_id` or `rule_index` is unknown | none | P, R | yes; survives loss |
| `gfxhost_setting_get(inst, key, buf, n, source)` | `key` and `buf` non-NULL (C1); `source` may be NULL | `OK`: the effective value after snapshot → device policy → default, and `*source` = `GFXHOST_SETTING_FROM_SNAPSHOT` (a user-origin snapshot entry) / `_PORT` (a port-origin entry, only ever for a key the library doesn't know) / `_POLICY` / `_DEFAULT`. `E_NOT_FOUND`: neither a knob the library knows nor a key in the snapshot (a snapshot key the library doesn't know is reported as given, from SNAPSHOT). `E_LIMIT`: `n` < length + 1 (`buf` gets ""). | `buf` NUL-terminated; the value is fixed at create (typed setters are not settings) | P, R | yes; survives loss |

**Setting origins**. `GfxhostSetting.origin` (the field was `reserved0`, so zeroed arrays keep
working) says who chose a value: `GFXHOST_SETTING_ORIGIN_USER` (0: the player or a bench, through the environment,
a menu or a command line) or `GFXHOST_SETTING_ORIGIN_PORT` (1: the port's tested default). Create refuses a
port-origin value for any knob of the library (the device-policy rows below, `NXGLUE_DEBUG_FEATURE=cb_vec4`,
`GFXHOST_CACHE_RESET`), which enforces §3.4's "no knob defaults" instead of stating it; a port default for a key the
library doesn't know is kept and reported as `FROM_PORT`. The util layer builds such a snapshot:
`gfxhost_util_settings_from_env` tags USER, and `gfxhost_util_settings_merge(user, n, port_defaults, m, &out,
&count)` copies every user entry (USER), then each port default whose key no user entry has (PORT), so the player's
value wins and the port keeps no separate record of where a value came from. `E_INVALID` from the merge: `out` or
`count_out` NULL, a count with a NULL array, an element `size` other than `sizeof`, a NULL key or value, a key twice
within one list. It doesn't know the library's knobs: a port default for one passes the merge and is refused by
create.

**The B2 policy knob** (until M3's generated table): `NXGLUE_DEBUG_FEATURE=cb_vec4` (constant buffers as `vec4` arrays). Its
device-policy value is `"1"` on `GFXHOST_DEVCLASS_LIBMALI` and its core default `"0"`; no other class sets it. So
with no snapshot entry, `force_device_class = LIBMALI` gives `"1"` from POLICY, `SOFTWARE` gives `"0"` from
DEFAULT, and a snapshot `NXGLUE_DEBUG_FEATURE=cb_vec4=0` gives `"0"` from SNAPSHOT on either.

**Device-policy rows**. Each is a knob read through `gfxhost_setting_get`, like
`NXGLUE_DEBUG_FEATURE=cb_vec4`. Its value comes from two inputs: the **class row** (the forced or detected device class) and a
**feature floor**: on a device without the row's feature, any value other than the row's fallback becomes the
fallback, from POLICY. Forcing a class (§4) changes the class row only; the features are always the real device's.
A row whose mechanism the core doesn't have yet (B3 / M1b) still exists and reports the choice; the core uses the
value once it has the mechanism. A snapshot value wins over both (no floor applies to it).

| Knob | Values (core default first) | Class rows | Feature (floor → fallback) |
|---|---|---|---|
| `GFXHOST_COND_RENDER` | `gpu` (`VK_EXT_conditional_rendering`), `cpu` (wait for the query result, then record or drop the draws) | LIBMALI `cpu`, APPLE `cpu` | `conditionalRendering` → `cpu` |
| `GFXHOST_TIMESTAMP_SOURCE` | `gpu` (timestamp queries mapped to host time with calibrated timestamps), `host` (the host clock at submit and retire) | TURNIP `host` | `VK_KHR_` / `VK_EXT_calibrated_timestamps`, `timestampComputeAndGraphics` and queue timestamp bits → `host` |
| `GFXHOST_GEOMETRY` | `native` (a Vulkan geometry stage; a passthrough GS becomes an ordinary generated GS), `emulate` (no geometry stage) | PANVK `emulate`, APPLE `emulate` | `geometryShader` → `emulate` |
| `GFXHOST_DUAL_SRC_BLEND` | `native` (`dualSrcBlend`), `emulate` | none (libmali differs per GPU) | `dualSrcBlend` → `emulate` |
| `GFXHOST_COMPRESSED_ALIAS` | `view` (rendering into a BC texture through a block-sized unsigned-integer view), `decode` (the texture is held decoded; the render writes a uint shadow that is decoded into it) | none (BC differs per SoC) | `textureCompressionBC` → `decode` |
| `GFXHOST_VS_BALLOT` | `native` (subgroup vote and ballot in vertex shaders), `emulate` (per-invocation results: a subgroup of one) | LIBMALI, PANVK, QCOM, SOFTWARE `emulate` | vertex-stage subgroups with `BALLOT` and `VOTE` → `emulate` |
| `GFXHOST_GUEST_LAYOUT` (B3 sparse) | `chunks` (one VkBuffer per backed chunk, the shaders' chunk table), `sparse` (one sparse buffer per 2 GiB window of each GPU region, chunks bound into it, the shaders' base-address form) | none (opt-in until measured on a second board) | `sparseBinding`, `sparseResidencyBuffer`, `bufferDeviceAddress` and a queue family with the sparse-binding bit → `chunks` |
| `GFXHOST_GUEST_CHUNK_MB` (B3 sparse, D51) | `4` (the sparse layout's backing chunk in MB: a power of two in 1–1024, never below the windows' sparse block; other values log a WARN and become 4 or the next power of two) | none | none (the chunk layout ignores it: its chunk stays 64–256 MB) |
| `NXGLUE_DEBUG_FEATURE=quad_deriv` (core) | `0` (fragment quad shuffles as subgroup shuffles), `1` (a quad xor of lane 1 / 2 / 3 as the neighbour's value from fine derivatives, the lane from the pixel's position, other fragment shuffles as the invocation's own value) | none | subgroup shuffles in the fragment stage (`subgroupSupportedStages` with FRAGMENT and `subgroupSupportedOperations` with SHUFFLE) → `1` |
| `NXGLUE_DEBUG_TUNE=chunk_passes` (core) | `8` (with the render thread, a submission every 8 render passes; `0`: one per command list; without the render thread or with the whole heap as one userptr import always `0`) | TURNIP, QCOM `0` | none |
| `NXGLUE_DEBUG_FEATURE=cs_fold` (core) | `0`, `1` (compute shaders with 1x1x1 workgroups that share nothing run as lanes of 64-wide workgroups, a pipeline per grid size, the plain one until it is built) | LIBMALI, PANVK, TURNIP, QCOM `1` | none |
| `NXGLUE_DEBUG_FEATURE=feedback_blit` (core) | `0` (feedback snapshots of several levels with `vkCmdCopyImage`), `1` (colour ones with one `vkCmdBlitImage`, nearest and same size, per level); only with `NXGLUE_DEBUG_TEST=feedback_levels=1` | LIBMALI `1` | none |
| `NXGLUE_DEBUG_FEATURE=feedback_skip` (core) | `0` (a draw sampling the one level of an attachment it renders into reads a snapshot copy taken in a pass break), `1` (it samples the attachment itself: no copy, no pass break; undefined by the spec) | LIBMALI, TURNIP `1` | none |
| `NXGLUE_DEBUG_FEATURE=fast_minmax` (core) | `0` (fmin / fmax / saturate as the NaN-exact helpers), `1` (the GPU own min / max / clamp) | TURNIP `1` | none |
| `NXGLUE_DEBUG_FEATURE=gather_nudge` (core and the B2 translator) | `0`, `1` (gathers on 2D textures and 2D arrays move each coordinate by 1 / (level-0 size × 2^(subTexelPrecisionBits + 1)) before `textureGather`: Maxwell's rounding to 1/256 texel; the layer, the depth reference and cube gathers unchanged; the B2 translator's key carries the bits) | TURNIP `1` | none |
| `NXGLUE_DEBUG_FEATURE=region_import` (core) | `1` (vertex and index data read in place through one host import per memory pool), `0` (copied into each submission) | PANVK `0` | none (the core also needs `VK_EXT_external_memory_host` and the whole heap off; without them the data is copied whatever the row says) |
| `GFXHOST_POOL_DMAHEAP` (core) | `0` (off), `1` / `2` (CPU_CACHED pools, with `2` also the CPU_UNCACHED and CPU_NO_ACCESS ones, moved onto dma-bufs and read in place), `3` (the census: CPU_CACHED pools moved; one is read in place, vertex / index data only, once `GFXHOST_POOL_DMAHEAP_HEAVY_MB` (32) MB a second are bound from it, never after a uniform buffer is bound from it) | LIBMALI `3` | none (the core also needs Linux, /dev/dma_heap/system, `VK_EXT_external_memory_dma_buf` + `VK_KHR_external_memory_fd`, an accepted import, pools read in place by the overlap safety, and for `3` MemTotal of 6144 MB or more; otherwise off whatever the row says, one log line) |
| `NXGLUE_DEBUG_FEATURE=varying_compact` | `0` (varyings keep the translator's Locations), `1` (each pipeline's last pre-rasterization stage + fragment shader pair renumbered from 0 when a fragment input is at Location 16 or above) | DESKTOP, PANVK, TURNIP, SOFTWARE `1` | a Mesa driver (`driverInfo` starts with "Mesa ", or a Mesa `VkDriverId`; not a Vulkan feature) → `0` |

A class row is set only where every captured device of the class agrees (`tests/profiles`);
where they differ the class sets none and the floor decides. The CI device (lavapipe, §4) has every row's feature
except vertex-stage subgroup operations, so on it `GFXHOST_VS_BALLOT` is `emulate` from POLICY for every forced
class, and every other row reads as its class row (POLICY) or the core default (DEFAULT). lavapipe is a Mesa driver,
so `NXGLUE_DEBUG_FEATURE=varying_compact` is `1` from POLICY on it (detected SOFTWARE, or a forced DESKTOP, PANVK or TURNIP) and
`0` from DEFAULT for a forced LIBMALI, QCOM or APPLE. Create logs the row's value with its reason at INFO (on, a
Mesa driver; off, not a Mesa driver; off, the device class sets none; on / off, the setting). Through the C0 bridge
the core builds with the instance's effective value, whatever its source. The floors themselves are
white-box tests (`tests/b2lib/t_lib_policy.c`).

#### Driver quirks

Every decision the library makes from the driver's identity (vendor id, `VkDriverId`, driver version, device id or
name, the build's OS) is a row of `src/device/quirks.tsv`; `docs/QUIRKS.md` is generated from it and lists every row
with its evidence, last retest and probe. The device-policy rows above stay the per-class defaults of named settings;
a quirk row is a driver fact (a bug, a workaround or a preferred path), and may narrow by version or device.
- **Columns.** id, driver (`VkDriverId` suffixes or `*`), vendor, version (`<lo>..<hi>`, lo inclusive, hi exclusive,
  driverVersion decoded per vendor: NVIDIA 10/8/8/6 bits, Intel's Windows driver 18/14, the rest `VK_VERSION_*`;
  `api:` tests apiVersion), device (`name:`, `info:`, `pci:` nibble patterns, `integrated`, `discrete`, `mesa`), os, effect
  (an `GfxhostDevInfo` field), value (0..255), evidence, retest date, probe, note.
- **Resolution.** Once, in `gfxhost__dev_info` (core device pick and B2 create): rows in table order, a later match
  overriding an earlier one for the same field; a field no row sets is 0. The code reads the resolved field like any
  other constant; per-draw paths never match rows, compare names or read the identity facts. `tools/gen_quirks.sh
  check` (in `settings-check`) fails when code outside `src/device` reads `.arm`, `.qualcomm`, `.intel`, `.amd`,
  `.nvidia`, `.radv` or `.amd_driver`.
- **Override.** `NXGLUE_DEBUG_FACT=quirks=+<id>,-<id>` (env or profile; for tests): `+id` (or a bare id) applies the row on any
  device, `-id` skips it; the last word for an id wins; unknown ids are named in the log and ignored. A setting a row
  feeds (for example `NXGLUE_DEBUG_FEATURE=split_barrier`) still overrides the row's value as before.
- **Log.** One line at device pick: `[vk] driver quirks (<driverName>): table <cksum>: driver id <n> version <decoded>;
  rows <ids>[; forced on <ids>][; forced off <ids>][; unknown ids <ids>]` (core: the `[vk]` log; B2: INFO).
- **Retest.** `make quirks-retest` prints each row with its probe and retest date. After a driver update the named
  probes run on the board; the row's version range or retest date changes with the result (a library proposal).
- **Tests.** `tests/core/t_core_quirks.c`: the table, the decode per vendor, the version / api / pci / name / os
  matching, the override and the line, and every captured kind of device on Linux and Windows against the checks the
  rows replaced (field by field).

### 1.3 Guest memory

All of these **survive loss**. `off` and `len` are relative to region `id`.

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_guest_reserve(r, flags)` | no instance needed (callable before create); `r->size`, `r->reserved_len` set; `r->host_base` NULL (anywhere) or the wanted address | `OK`. `E_INVALID`: `r` NULL, C1, `reserved_len` 0 or not a multiple of 2 MB, `host_base` not 2 MB-aligned. `E_NO_MEMORY`: no address space, or the wanted range is in use (never replaced). `E_UNSUPPORTED`: the OS isn't implemented in this release (Windows today) | OK: `host_base` is a 2 MB-aligned inaccessible reservation of `reserved_len` bytes, `reserve_kind` = `GFXHOST_RESERVE_LIBRARY`, `os_reserved` holds the OS data (copied unchanged into the config); nothing else in `*r` changes. Error: `*r` unchanged (C5) | P (any thread; no lane marker needed, it reaches no instance) | yes |
| `gfxhost_guest_release(r)` | no instance uses the region (after `gfxhost_destroy`, or a failed create) | `OK`. `E_INVALID`: `r` NULL, C1, or not a reservation `gfxhost_guest_reserve` made (a port's own, or released already) | the address space is given back; `*r` becomes `GFXHOST_RESERVE_PORT` with `host_base` NULL and `os_reserved` 0 | P | yes, for different regions |
| `gfxhost_guest_commit(inst, id, off, len, prot)` | none | `OK`. `E_NOT_FOUND`: unknown `id`. `E_INVALID`: `len` 0; `off` or `len` not a multiple of the region's `page`; `off + len` > `reserved_len` (out of range); a `prot` other than `GFXHOST_PROT_NONE`, `GFXHOST_PROT_READ` or `GFXHOST_PROT_READ \| GFXHOST_PROT_WRITE` (the library's own values, never POSIX `PROT_*` or Windows `PAGE_*`; `WRITE` alone and any other bit, an EXEC bit included, are refused). `E_NO_MEMORY`. | Committed pages are accessible with `prot` and read 0. That is all commit means: whether and when they are physically backed is the library's choice (on Windows it backs them lazily, a chunk at a time, from `gfxhost_handle_fault`, which then returns 1, instead of charging the system commit limit for the whole heap at boot). A range that overlaps pages already committed is allowed: those pages keep their contents and get `prot`. The commit is rounded up to the host page / chunk, so neighbouring guest pages may become readable 0. | P | yes, for disjoint ranges; overlapping concurrent calls on one region are serialised by the library |
| `gfxhost_guest_decommit(inst, id, off, len)` | as commit | as commit, without `E_NO_MEMORY` | The pages become inaccessible again (as `GFXHOST_PROT_NONE`) and their contents are gone. Decommitting pages that were never committed is OK (no-op). | P | as commit |
| `gfxhost_guest_protect(inst, id, off, len, prot)` | the range is committed | `OK`; `E_INVALID` as commit, or when a page in the range isn't committed | the range has `prot`; tracking is kept (the library re-applies its write protection on top) | P | as commit |
| `gfxhost_guest_alias(inst, id, off, len, alias_guest_addr)` | the range is committed; the alias lies in a region of kind `MAPPED`, page-aligned | `OK`; `E_NOT_FOUND`; `E_INVALID` (range, alignment, alias not in a region, alias overlapping another alias); `E_UNSUPPORTED` on a backing that can't alias (placed maps) | both addresses map the same pages | P | as commit |
| `gfxhost_guest_zero(inst, id)` | every guest thread stopped | `OK`; `E_NOT_FOUND`: unknown `id` | every committed page of the region reads 0; commits and protections stay | P | no |
| `gfxhost_handle_fault(inst, addr, is_write, kind)` | none. `kind` (replaces the POSIX signal number): `GFXHOST_GUEST_FAULT_ACCESS` (no permission: SIGSEGV, macOS SIGBUS on a protected page, `EXCEPTION_ACCESS_VIOLATION`, `EXC_BAD_ACCESS`) or `GFXHOST_GUEST_FAULT_NO_BACKING` (Linux SIGBUS on a memfd / udmabuf / placed map, `EXCEPTION_IN_PAGE_ERROR`); a hint, the library decides from `addr`; `ACCESS` when the port can't tell. `is_write` 1 when the port can't tell | 1: handled (the faulting access may be retried; Windows: `EXCEPTION_CONTINUE_EXECUTION`; Mach: resume the thread). 0: not the library's: an address outside every region, an access the guest's own protection forbids (`GFXHOST_PROT_NONE`, a write to `GFXHOST_PROT_READ`), a page the guest never committed, an unknown `kind`, `inst` NULL. The port then handles or chains it. | 1: the page is accessible as the guest committed it and marked dirty (or, on a backing that commits lazily, now backed: §1.3 commit) | H, any thread: no lock, no allocation, no blocking, no thread-local state (it may run on a thread other than the faulting one); async-signal-safe on POSIX | yes |
| `gfxhost_os_write_begin(inst, p, n)` / `_end(inst)` | pairs on one thread, not nested | (void) | between the two calls, the range accepts kernel writes (`read()` into guest memory) and is marked dirty at `_end` | P | yes, per thread |

**Page write tracking: who asks** (core). The core calls the host table's `written_pages` only for a
consumer that needs the answer: the vertex cache, the storage write watch, the GPU overlap and the region mirrors
(`NXGLUE_DEBUG_FEATURE=region_mirror`, on copy paths). The texture upload checks use the answers only once one of those has
asked (`NXGLUE_DEBUG_FEATURE=tex_watch=1` lets them ask first; unset, dynamic textures (changed once) ask first where `GFXHOST_TRACK_OUTSIDE` is on and the kernel gives the tracking, userfaultfd asynchronous write protection + PAGEMAP_SCAN, never on a soft mprotect fallback), and a page they see for the first time counts as written. So a
port may start its tracking lazily, at the first `written_pages` call: on a path with none of those consumers (pools
imported in place, no vertex cache) it is never started. A port that starts late must report as written every page
written before the start that a query covers (a page it never protected is not clean). GPU-written pages are
remembered from the first submission, whether or not tracking has started.

### 1.4 Threads and devices

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_threads(inst, out, max)` | `out` NULL allowed with `max` 0 | the total number of library threads; 0 (last error clear) when there is none (§0) | the first `max` records written. Worker roles: with `max_threads` 0 the library starts at least one and at most one per CPU it places the role on (the mask; all-zero mask: the CPUs of `cpu_kind`; `GFXHOST_CPU_ANY`: the creating thread's affinity), the number within that range being device policy; with `max_threads` m, at most m. **Placement is best effort**: each thread applies its placement at start; a part the OS refuses or lacks (no affinity on Apple, an Android cpuset excluding the mask, a priority the process may not raise) is skipped, logged once as `GFXHOST_LOG_WARN`, and reported in that thread's `placement` (`GFXHOST_PLACED_CPU_FAILED`, `GFXHOST_PLACED_PRIO_FAILED`); 0 = everything asked took effect. `os_tid` is the OS's thread id (Linux / Android `gettid`, Windows `GetCurrentThreadId`, Apple `pthread_threadid_np`) | P, R | yes; survives loss |
| `gfxhost_vk_instance(inst)` (§1.13) | none | the `VkInstance` (the port's, if it passed one in `vk->instance`) | none | P, R | yes; survives loss |
| `gfxhost_vk_handles(inst, out)` (§1.13) | `out->size` set | `OK`; C1 (the version-1 size is the struct up to `present_format`) | handles written, only the fields that fit `out->size`, and `out->size` set to what was written; `effective_api_version` / `vk_flags` as §1.15; they stay valid until destroy. The port synchronises its own use of `queue` with `gfxhost_*` calls only through `present_record` | P, R | yes; survives loss |
| `gfxhost_device_state(inst)` | none | `GFXHOST_DEVICE_OK` or `GFXHOST_DEVICE_LOST` (terminal) | none | P, R | yes; survives loss |
| `gfxhost_caps(inst, out)` | none | `OK`; `E_WRONG_LANE` from R, I or W | caps written. `driver_id` is the backend's driver number (Vulkan: the `VkDriverId`); `driver_name` is the driver's name as the backend reports it (Vulkan: `VkPhysicalDeviceDriverProperties.driverName`), UTF-8, NUL-terminated, cut to 63 bytes, `""` when there is none. Both are informative (menus, logs): behaviour keys on `device_class` (§0, N3.2) | P only | yes; survives loss |

**`gfxhost_vk_surface_set(inst, surface, w, h)`** (§1.13), P, not thread-safe with
itself (one surface owner).

| | |
|---|---|
| Pre | `surface` is NULL or was created on `gfxhost_vk_instance(inst)` |
| Results | `OK`. `E_NO_PRESENT`: the device picked at create can't present to it, and the state is unchanged. `E_INVALID`: `w` or `h` is 0 with a non-NULL surface. `E_NO_MEMORY`. |
| Post | Non-NULL: §2.6 ATTACHED; a new swapchain is made for the next present. NULL: §2.6 NONE. **Release point**: when the call returns (OK or not), the library has destroyed every swapchain it made on the previous surface and will never use that surface again; the port may destroy it at once (Android `surfaceDestroyed`, a window closing). The port owns every surface; the library never destroys one. To reach that point the call waits for the frames in flight on the old swapchain to retire (bounded by `frames_in_flight`), never for the whole GPU; frames recorded after it present to the new swapchain, or execute without presenting while there is none. The surface given at create (`vk->surface`) is released the same way by the first `vk_surface_set`, or when `gfxhost_destroy` returns. After `VK_ERROR_SURFACE_LOST_KHR` (§2.6) the library has stopped presenting to the surface; it is released when the port's next `vk_surface_set` returns. `format_generation` bumps if the format changed. |

### 1.5 Shader code, variants and rules

**`gfxhost_prep_add(inst, blobs, n, flags)`**, P, thread-safe, allocates.

| | |
|---|---|
| Pre | `n` ≤ `GFXHOST_MAX_PREP_BATCH`; `n` 0 is allowed, with `blobs` NULL or not (with `GFXHOST_PREP_LAST`: "no more code"; without it, a no-op returning OK) |
| Results | `OK`. `GFXHOST_FROZEN` (success): the fallback id was already frozen and at least one blob was new to the id set; the code is still accepted for translation. `E_INVALID`: a blob with `const_offset` 0 (no code), `len` < `const_offset + const_size`, a `stage` other than 0 and `GFXHOST_STAGE_VS`..`CS` (`GFXHOST_STAGE_ANY` included), or more than `GFXHOST_MAX_BLOB_BYTES`; the whole batch is rejected (C5). `E_LIMIT`: `n` over the batch limit. |
| Post | Every blob is copied and queued as a BACKGROUND translation job, keyed by its `GFXHOST_HASH_V1`. **What reaches `on_shader`:** every blob that passes these checks. The job computes the hash, calls `on_shader` (with the hash and `stage`) before it decodes anything, then translates; a blob that turns out not to be decodable Maxwell code (stage 0 with a bad header, garbage) is logged, counted and marked FAILED (§2.7), and `on_shader` has still run once. So synthetic byte blobs are enough for hash, rule-match and lane tests (B3). **A duplicate** (same hash, in this batch or an earlier one) is accepted and adds nothing. A fallback id that is OPEN gains the new hashes. With `GFXHOST_PREP_LAST`, an OPEN id freezes when the call returns: FROZEN with at least one hash, OFF with none (§2.5). A config id ignores all of this. |

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_add_variants(inst, plugin_id, text, len, format_version)` | `len` ≤ `GFXHOST_MAX_VARIANT_TEXT` | `OK`. `E_NOT_FOUND`: unknown plugin. `E_UNSUPPORTED`: unknown `format_version`. `E_INVALID`: **any malformed line rejects the whole text** (all or nothing); `last_error` has the first bad line number. | records copied and merged into the plugin's seed; duplicates are ignored; prewarm picks them up as BACKGROUND jobs | P | yes; allocates |
| `gfxhost_add_shader_rules(inst, plugin_id, rules, n, hash_version, first_id_out)` | the rules' total stays ≤ `GFXHOST_MAX_RULES`; `n` 0 is allowed with `rules` NULL (OK, nothing added, `*first_id_out` = 0); `first_id_out` may be NULL | `OK`. `E_NOT_FOUND`: unknown plugin. `E_INVALID`: a rule with an unknown `stage` (`GFXHOST_STAGE_ANY` is valid). `E_HASH_VERSION`, `E_HASH_ZERO`. `E_GLSL_ABI`: a replacement outside the ABI, **checked here**. `E_LIMIT`: the rule count over `GFXHOST_MAX_RULES`, a replacement over `GFXHOST_MAX_SNIPPET_BYTES`, a `note` over `GFXHOST_MAX_RULE_NOTE_BYTES`, or the instance's total GLSL (every snippet and replacement so far) over `GFXHOST_MAX_GLSL_BYTES`. All or nothing: on any error the call adds nothing. | ids `*first_id_out` .. `+ n - 1`. Draw-time quirks apply at the next recorded present; translation quirks queue VISIBLE re-translations (§2.4) | P | yes; allocates |
| `gfxhost_rule_state(inst, rule_id, out)` | none | `OK`; `E_NOT_FOUND`: unknown id | `out` filled (§2.4) | P, R | yes; survives loss |

**Rule kinds** (`GfxhostRuleState.kind`), fixed when the rule is added:
- `GFXHOST_RULE_DRAW_TIME` if the quirks include `SKIP`, `HOOK`, `ASYNC_ONLY` or `BLOCKING` (the build policies
  change what a draw does while its pipeline builds, not the code);
- `GFXHOST_RULE_TRANSLATION` if the quirks include `HOOK`, `NO_OPT` or `PRECISE`, or the rule has a `replace` or a
  nonzero `variant`.

`HOOK` sets both bits (it routes `on_draw` and `on_shader`), so a HOOK rule is a translation rule: `rule_enable_at`
refuses it with `E_UNSUPPORTED`. A rule with neither bit (no quirks, replacement or variant) is accepted and has
no effect; `rule_enable_at` accepts it. Only the `TRANSLATION` bit decides `rule_enable_at` and PENDING (§2.4).

### 1.6 Setters and markers

Common to this section:
- every call is thread-safe and never blocks;
- a plain setter applies at the first present recorded after it returns;
- an `_at` / marker form applies at its place in the stream of `nvn_cmdbuf`, or of the buffer the calling thread
  is recording when `nvn_cmdbuf == GFXHOST_CMDBUF_CURRENT`;
- the plain setters that take a number are `present_set`, `rule_enable` (also with the same state again),
  `pacing_set` and `set_render_scale`. `set_guest_clock` takes none: it isn't frame-aligned (it applies to
  reads after it returns), so `gfxhost_last_setter_seq` doesn't change;
- every successful **plain** setter of that list takes the next number of one instance-wide counter, assigned under the lock
  that orders recorded presents, so setter n is in present P exactly when it returned before P was recorded;
  `setter_seq_applied` = n means all setters ≤ n are in that frame and none above. Markers (`_at`, `scene_set`,
  `cmd_marker`, `signal`) take no number: their effect is tied to their stream position. The counter starts at 1
  and is never reset (not by `gfxhost_reset`);
- re-submitting a command buffer replays the values its markers captured when they were recorded.

| Call | Pre | Results | Post | Lanes |
|---|---|---|---|---|
| `gfxhost_present_set(inst, s)` | none | `OK`; C1. `E_INVALID`: an unknown `rotation` (not `GFXHOST_ROTATE_*`) or `filter`, for a field selected by `set`. `E_UNSUPPORTED`: `GFXHOST_PRESENT_FLIP` with any `flip` bit (reserved) | the fields in `s->set` (`GFXHOST_PRESENT_*`) apply at the next recorded present. `rotation` is the content's rotation; the library composes it with the surface's `currentTransform` (Android pre-rotation) when it sets up the swapchain, so ports never pre-rotate | P, R |
| `gfxhost_present_set_at(inst, cb, s)` | `cb` is a guest command buffer, or CURRENT | `OK`; `E_NOT_RECORDING` (CURRENT on a thread that isn't recording); `E_NOT_FOUND` (an unknown `cb`) | marker recorded | P (G for CURRENT) |
| `gfxhost_scene_set(inst, cb, s)` | as above | as above | marker recorded (marker only) | P (G) |
| `gfxhost_rule_enable(inst, rule_id, on)` | none | `OK`; `E_NOT_FOUND`: unknown id. The port may toggle **any plugin's** rule | §2.4. The same state twice is OK, with no generation bump | P, R |
| `gfxhost_rule_enable_at(inst, cb, rule_id, on)` | the rule has only draw-time quirks | `OK`; `E_NOT_FOUND`; `E_NOT_RECORDING`; `E_UNSUPPORTED`: the rule has translation quirks | marker recorded | P (G) |
| `gfxhost_cmd_marker(inst, cb, plugin_id, value)` | none | `OK`; `E_NOT_FOUND`: unknown plugin or `cb`; `E_NOT_RECORDING`; `E_LIMIT`: more than `GFXHOST_MAX_MARKERS_PER_DRAW` since that plugin's last draw (the marker is not recorded) | delivered in the plugin's next `GfxhostDraw.markers` | P (G) |
| `gfxhost_signal(inst, cb, sig, arg)` | none | `OK`; `E_NOT_FOUND`; `E_NOT_RECORDING`; an unknown `sig` is ignored (OK) | marker recorded | P (G) |
| `gfxhost_pacing_set(inst, p)` | none | `OK`; `E_UNSUPPORTED`: `GFXHOST_PACE_SKIP` (reserved) or an unknown policy; `E_INVALID`: `GFXHOST_PACE_FIXED` with `display_ticks` and `target_interval_ns` both 0; `E_LIMIT`: `display_ticks` over `GFXHOST_MAX_DISPLAY_TICKS` (any policy) | next recorded present | P, R |
| `gfxhost_set_render_scale(inst, s)` | none | `OK`; `E_INVALID`: an unknown `mode`; FIXED with `width` or `height` 0 (either one); FACTOR with a `factor` that is ≤ 0, NaN or infinite. MATCH ignores `width`, `height` and `factor`; FIXED ignores `factor`; FACTOR ignores the sizes | next recorded present; targets are re-created lazily | P, R |
| `gfxhost_set_guest_clock(inst, num, den, offset_ns)` | none | `OK`; `E_INVALID`: `den` 0 or `num` 0 | applies to reads made after the return (not frame-aligned); takes no setter number. B3 (the guest clock is read by guest calls; the call and the clock landed in B3 H9) | P, R |
| `gfxhost_blocked_ns(inst, guest_ctx)` | none | ns this guest thread spent blocked in library waits since create | none; survives loss | P |
| `gfxhost_last_setter_seq(inst)` | none | the number the calling thread's last successful plain setter took from the instance-wide counter; 0 = none yet on this thread | none; survives loss | P, R |

**What `GFXHOST_PACE_FIXED` means**. FIXED paces presents by the port's value alone: with
`display_ticks` n > 0, one present every n-th display refresh (n = 2 is 30 fps on a 60 Hz display, whatever the
panel's exact rate), `target_interval_ns` ignored; with `display_ticks` 0, one present every `target_interval_ns`.
It **ignores the game's interval** (the swap interval and any minimum-vsync value the game sets) and **never holds**:
`hold_threshold_ns` and `hold_recover_ns` are ignored, and GPU times and counters read by the game are the real ones
plus `counter_adjust_ns`, as under TRUTHFUL. TRUTHFUL and HOLD ignore `display_ticks` (it is still range-checked);
`reserved0` is ignored (§0). In B2 the call validates and takes a setter number; pacing presents is B3.

### 1.7 Tickets and readback (§2.2)

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_ticket_state(inst, t, state, user)` | none | `OK` with `*state` set to WAITING, DONE, CANCELLED or UNKNOWN (never issued, retired, or the slot was reused); `E_INVALID`: `t` is `GFXHOST_TICKET_NONE` | `*user` is the ticket's user value (0 for UNKNOWN) | P, R | yes; survives loss |
| `gfxhost_readback_request(inst, d, user, out)` | none | `PENDING`; `E_INVALID`: an unknown `what` or `target_id`; `E_LIMIT`: `GFXHOST_MAX_READBACKS` in flight, or `GFXHOST_MAX_TICKETS` | `*out` WAITING; DONE once the GPU has copied it (`EV_TICKET`) | P, R | yes |
| `gfxhost_readback_take(inst, t, dst, cap, info)` | none | `OK`: copied, and the ticket is retired. `PENDING`: still WAITING. `E_STALE`: CANCELLED, or already taken. `E_INVALID`: `cap` < `row_pitch * height` (`info` is still filled, so the caller can size its buffer; the ticket stays DONE). | | P, R | yes |
| `gfxhost_supply_texture(s, t, e)` | `t` came from `on_texture` returning `PENDING` | `OK`: applied to the texture's next use, and the ticket is DONE. `E_STALE`: CANCELLED, already supplied, or an older generation. `E_INVALID`: `t` is a `WANT_DATA` or readback ticket, or the edit is bad. `E_UNSUPPORTED`: an unknown `src_format`. `E_NO_MEMORY`. | the data is copied before the return | S (or any thread outside callbacks) | yes; supply calls in flight are waited for by destroy |
| `gfxhost_supply_ticket_state(s, t, state, user)` | none | as `gfxhost_ticket_state` | | S | yes |
| `gfxhost_supply_readback_take(s, t, dst, cap, info)` | the ticket came from this plugin's `readback_request` | as `gfxhost_readback_take`; `E_NOT_FOUND`: another plugin's ticket | | S | yes |

**Readback surfaces in target rules**. `GfxhostTargetRule.rule_flags` (`GFXHOST_PLUGIN_ABI`
2; the struct grows from 48 to 56 bytes with `rule_flags` and a reserved word) with `GFXHOST_TARGET_RULE_READBACK`
declares that a matching render target is a readback surface: the library creates it CPU-readable, as if
`on_target_create` had set `GfxhostTargetPolicy.cpu_readable`, and the rule needs no `WANT_TARGET` callback. It
requests nothing: the port or plugin still asks with `gfxhost_readback_request` (or the inline `readback_request`),
whose row above is unchanged, and a readback of a target no rule marks keeps working as before. When a target matches
several rules, the flag of any of them makes it a readback surface.
Create checks `size` (`sizeof`, 56) as for every array element; unknown `rule_flags` bits and `reserved0` are ignored
(§0). In B2 the rule is validated and kept (no surface exists, §1.12); creating targets with it is B3.

### 1.8 Events, stats, state

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_events_open(inst, mask, depth, stats_level, out)` | at most `GFXHOST_MAX_EVENT_QUEUES` open | `OK`. `E_INVALID`: `depth` 0 or > `GFXHOST_MAX_EVENT_DEPTH`; `mask` 0 or only unknown bits. `E_LIMIT`: too many queues. Unknown `stats_level` bits are ignored. | §2.8 OPEN; events from the next one generated after the return | P | yes; allocates |
| `gfxhost_events_poll(q, out, max)` | one thread per queue; `out` NULL allowed with `max` 0; the caller needn't set `.size` (§0 output arrays) | the number written (0: empty) | lossy kinds are coalesced (`dropped` = merged count); lossless kinds are never dropped (merged entries have `dropped` ≠ 0: re-read the state); `dropped` saturates at `UINT64_MAX` | P, R | no (per queue); survives loss |
| `gfxhost_events_close(q)` | not concurrent with a poll on `q` | (void) | `q` is invalid | P | no (per queue); survives loss |
| `gfxhost_stats(inst, serial, out)` | none | `OK`; `E_NOT_FOUND`: `serial` older than `GFXHOST_STATS_HISTORY` frames, or not finished (`serial` 0 = the last finished one) | record copied | P, R | yes; survives loss |
| `gfxhost_stats_passes(inst, serial, out, max)` | none | the pass count of that frame; 0 with `E_NOT_FOUND` for an unknown frame (as `gfxhost_stats`) | the first `max` records | P, R | yes; survives loss |
| `gfxhost_hook_stats(inst, out, max)` | none | the number of records: one per (plugin, hook) for every hook a plugin sets (non-NULL), ordered by `plugin_id`, then by `GFXHOST_HOOK_*`; a hook never called has a record with `calls` 0 | since create, never reset by `gfxhost_reset` | P, R | yes; survives loss |
| `gfxhost_queue_stats(inst, out, max)` | none | 3 (one per class) | since create | P, R | yes; survives loss |
| `gfxhost_cache_state(inst, out)` | none | `OK` | §2.5; also the id and paths in use: `id_name`, `game_dir`, `pipeline_file` (§3) | P, R | yes; survives loss |
| `gfxhost_run_jobs(inst, max_jobs)` | `GFXHOST_CFG_SYNC_WORKERS` set | the number of jobs run; 0 with `last_error` `E_UNSUPPORTED` without the flag | jobs run on this thread in scheduler order; worker-lane callbacks see `worker_index` 0 | P | no |

**`GFXHOST_EV_THREAD`** (lossless; the state is `gfxhost_threads`) is sent when a library thread starts or ends
after `gfxhost_create` has returned (a thread started on demand, a worker that exits). Threads started inside create
send nothing (no queue can exist yet), and neither do the joins inside `gfxhost_destroy` (queues are closed first).
So a queue opened after create sees EV_THREAD only for later changes; a test reads `gfxhost_threads` for the rest.
The event's `a` is the thread's role (`GFXHOST_ROLE_*`) and `b` is 1 when it started, 0 when it ended (B3: the I/O
thread, started on demand for cache work and ended when idle).

### 1.9 Packs and NVN entry points

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_pack_open(inst, mem, len, flags, out)` | `mem` stays valid and unchanged until close (unless `GFXHOST_PACK_COPY`) | `OK`. `E_INVALID`: a bad header or checksum. `E_UNSUPPORTED`: another pack format, translator or decoder id, key version or device class (also logged: the pack is ignored, never trusted). `E_LIMIT`: `GFXHOST_MAX_PACKS`. | items are found by content key from the next upload on | P | yes; allocates |
| `gfxhost_pack_close(inst, p)` | none | (void) | waits for the pack's in-flight reads; uploads after the return decode normally | P | yes |
| `gfxhost_proc(inst, name)` | none | the entry point, or NULL for an unknown name. After loss: that entry point's no-op (the row below), never NULL for a known name | | P | yes; survives loss |
| `gfxhost_proc_count` / `gfxhost_proc_name(inst, i)` | none | the count; the name, or NULL for `i` out of range | | P | yes; survives loss |
| an `GfxhostProc` (an NVN call) | called on a guest thread with `GfxhostArgs.inst` set | NVN semantics (§5 oracles) | after loss: a no-op returning the NVN "success" value, so the game reaches the port's destroy | G | NVN's rules |

**Guest calls from inside an NVN call.** An `GfxhostProc` is an AAPCS64 call from the guest's point of view. The
port needs only what any AAPCS64 call site provides: x0-x8 and v0-v7 (the arguments), sp and x29 current in the
register file that `GfxhostArgs` views; callee-saved registers (x19-x28, v8-v15) may be stale there (a port whose
generated code keeps them in locals). `GfxhostHost.call_guest` runs guest code as a nested AAPCS64 call on the same
guest thread: the port loads `args[0..n)` into x0..x(n-1) of `guest_ctx`'s registers and returns x0; nothing else about
the register file is promised either way, so a port may run the callee on the very registers the proc's view points
at, and the callee may clobber every caller-saved register. The library owns its arguments' survival: around each
`call_guest` from inside a proc it saves the view's x0-x8 and v0-v7 and puts them back, so the proc reads the same
`x[i]` / `v[i]` after the callback as before (and the port's caller sees the proc's result in x0 / v0 as usual).
Every command-recording proc can reach the callback (the out-of-command-memory event when its
record does not fit), so this holds for all of them; the cost is two copies of 200 bytes, only when a callback fires.
Guest memory the callback changes is not restored. The C0 bridge passes the instance's `call_guest` on to the core.
Test: `tests/b2lib/t_lib_callguest.c`. A port need not save and restore x0-x7 itself around the callback.

### 1.10 Services (lane handles)

| Service | Lane | Results |
|---|---|---|
| `cb_read(c, stage, slot, off, dst, len)` | I | `OK`. `E_NOT_FOUND`: no buffer is bound at `slot`. `E_INVALID`: the range is outside the bound size. |
| `cb_scan(c, stage, slot, pattern, len, off)` | I | `OK` and `*off` set; `E_NOT_FOUND`: no match up to the buffer's end; `E_BUDGET`: no match within `GFXHOST_CB_SCAN_MAX_BYTES` (`*off` advanced); `E_INVALID`: `len` 0 or > 256 |
| `vtx_read(c, stream, first, count, dst, cap)` | I | `OK`; `E_NOT_FOUND`: the stream isn't bound; `E_INVALID`: out of range, or `cap` too small |
| `vs_sim(c, first, count, clip, cap_vertices)` | I | `OK`; `E_BUDGET`: instructions × `count` > `GFXHOST_VS_SIM_BUDGET_OPS` (nothing computed); `E_UNSUPPORTED`: the VS uses something the interpreter lacks (textures, a geometry stage); `E_INVALID`: `cap_vertices` < `count` |
| `format_info(c, fmt, bpb, bwh)` | I | `OK`; `E_NOT_FOUND`: an unknown format |
| `tex_lookup(c, key, key_version, out)` | I | `OK`; `E_NOT_FOUND`: no live texture with that key; `E_HASH_VERSION`: an unknown key version |
| `rule_enable(c, rule_id, on)` | I | `OK`; `E_NOT_FOUND`: unknown, **or another plugin's rule** (a plugin can't see others' ids) |
| `present_set(c, s)` | I | as `gfxhost_present_set` (lands one or two frames after this draw) |
| `readback_request(c, d, user, out)` | I | as `gfxhost_readback_request`; taken with `gfxhost_supply_readback_take` |
| `log(c, level, msg)` | I, W | (void); enqueued, written later. Over 256 queued lines per frame they are dropped and counted. |
| `astc_decode` / `bc_decode(c, ...)` | W | `OK`; `E_INVALID`: `cap` too small or bad dimensions; `E_UNSUPPORTED`: an unknown block size or BC number |

### 1.11 The rules text form (`GFXHOST_RULES_FMT_V1`, `gfxhost_util_rules_parse`)

UTF-8 text, one rule per line, `\n` or `\r\n` line ends. Blank lines and lines whose first non-blank character is
`#` are skipped; a `#` after a rule starts a comment. Tokens are separated by spaces or tabs.

```
file    := [header] { line }
header  := "hash=" ("v1" | <decimal>)        first non-comment line only; default v1 (GFXHOST_HASH_V1)
line    := stage hash { option }
stage   := "vs" | "tcs" | "tes" | "gs" | "fs" | "cs" | "any"     (case-insensitive; GFXHOST_STAGE_*)
hash    := ["0x" | "0X"] 1*16 hex digits                          (either case, normalised to lowercase; 0 is refused)
option  := "q=" quirk { "," quirk }       quirk := "skip" | "hook" | "no_opt" | "async_only" | "blocking" | "precise"
         | "v=" ("0x" hex | decimal)      the variant bits
         | "replace=" path                relative, forward slashes, no spaces (below)
         | "off"                          enabled = 0 (default 1)
```

Each option at most once per line. Results: `OK`; `E_INVALID`: any line that doesn't match (an unknown stage,
quirk or option, a bad hash, a repeated option); `last_error` has the 1-based line number. All or nothing, like
`add_variants`. `E_HASH_ZERO`: hash 0. `E_HASH_VERSION`: a `hash=` the library doesn't know. `E_NOT_FOUND`: a
`replace=` file that `files->read` can't read. Empty text and comment-only text give `count` 0.

**Build-hang limit** (2026-11-08). `GfxhostShaderRule.build_hang_ms` is appended after `note`; a
rule whose `size` ends before it reads 0. 0 means the library default (`GFXHOST_BUILD_HANG_MS`, 30 s). A pipeline's
limit is the largest of the default and the values of all matching rules of its stages: a rule can raise the limit,
never lower it. When a rule raises it, the build's log line names the rule id and plugin. The value is per shader, not
per device.

**Local-memory size** (2026-11-08). `GfxhostShaderRule.lmem_bytes` is appended after `build_hang_ms`; a
rule whose `size` ends before it reads 0. 0 means the size from the shader's header (SPH or QMD local-memory size;
1 KB where the header gives none). Otherwise it is that shader's local memory in bytes, rounded up to 16 and at most
the translator's maximum (1 KB today); it may be lower than the header's. It is part of the shader key, and the translation's
log line names the rule id and plugin. Several matching rules with different values: `E_INVALID` at
`add_shader_rules`.

**Notes and strict mode**. `GfxhostShaderRule.note` (`GFXHOST_PLUGIN_ABI` 2) is an optional
UTF-8 string saying why the rule exists; the library copies it (at create, or in `add_shader_rules`), never matches or
keys on it, and puts it in the rule's log lines: in B2 the `GFXHOST_LOG_DEBUG` line `gfxhost_rule_enable` writes when
a rule's state changes (`rule <id> (plugin <name>, <stage> <16 hex>) on|off: <note>`); from B3 also the lines for
matches, re-translations and replacement mismatches. A note over `GFXHOST_MAX_RULE_NOTE_BYTES` (512, §6) is
`E_LIMIT`. The parser fills it: a rule's note is the run of whole-line `#` comments **directly above** it (no blank
line between them and the rule; lines joined with one space), then its own trailing comment, each without the `#`
and the blanks around it; `NULL` when there is none. A blank line or the `hash=` header ends a run, and a run
belongs to the one rule below it. **Strict mode**: `GfxhostUtilRules.flags` (an input, the field was `reserved0`)
with `GFXHOST_UTIL_RULES_STRICT` makes a rule line without a non-empty comment line directly above it `E_INVALID`
with its line number (a trailing comment alone doesn't count: it is not the "why" above the rule). Unknown flag bits
are ignored; the parser leaves `flags` as given. A note over the limit is `E_LIMIT` with the line number.

**`replace=` paths**: forward slashes only; `gfxhost_util` joins the path to `base_dir` with cwalk
(`third_party/cwalk`), and `files->read` receives the joined path. An absolute path (`/x`, `C:/x`, `C:\x`, `//host/x`, `\\host\x`)
or any `..` segment is `E_INVALID` with the line number. A backslash is an ordinary character in a POSIX file name,
so it is refused only as part of a drive or UNC prefix.

### 1.12 What a B2 build does

B2 ships a minimal `gfxhost_create`: a headless instance and device on any Vulkan driver (lavapipe in CI). It runs
**no library thread**: every call is synchronous, whatever the flags, and `gfxhost_threads` returns 0.

| In B2 | Behaviour |
|---|---|
| config validation | every §1.2 result code that doesn't need a region or a surface, all or nothing (nothing allocated, no file written on error) |
| plugins and effect modules | registered, checked (ABI, interest bits, exclusivity, module requirements, GLSL ABI of snippets and replacements), never called |
| results, `last_error` | §0, §1.1 |
| settings snapshot | §1.2; no `getenv` for settings (§5) |
| rules with owners and ids | `add_shader_rules`, `rule_state`, `rule_enable` (generation, `enabled`, `kind`; with no shaders and no presents a translation rule stays PENDING with `pending` 0), `plugin_rule_id`; matching code is B3 |
| setters and markers | results, validation and the setter counter; markers return `E_NOT_FOUND` for a guest command buffer address and `E_NOT_RECORDING` for `CURRENT` (nothing records in B2); what a setter does at a present is B3 |
| event queues | open, poll, close, limits, destroy closing them; `EV_CACHE` from the B2 `prep_add` is the one event source, so lossless delivery and filtering are tested with it. Lossy coalescing (no lossy kind is sent in B2) is B3 |
| placement data | validated and copied; applied only from B3, when threads exist |
| `prep_add` | only `n` 0 with `GFXHOST_PREP_LAST`: the freeze step, OPEN → OFF (no code), prewarm OFF, `EV_CACHE`; a config id ignores it (OK). Any other call is B3 |
| settings lookup | `gfxhost_setting_get` with the B2 policy knob (§1.2) |
| state queries | `cache_state` (id CONFIG, OPEN or OFF, paths), `caps`, `stats` (`E_NOT_FOUND`: no frame yet), `hook_stats`, `queue_stats`, `device_state`, `vk_instance`, `vk_handles` |
| `gfxhost_vk_present_target` | complete (§1.13): it only reads the target it is given. With no `present_record` in B2 the contract tests reach its refusals; the accepted path is a white-box test (`tests/b2lib/t_lib_present.c`) |
| limits | every §6 row reachable through the above |
| `gfxhost_destroy` | §1.2, with the saves of a run that built nothing |
| `gfxhost_reset` | §1.2 row; in B2 it only restarts the guest frame count (rules, ids, settings, the setter counter and `serial` are unchanged) |
| cache folders | create makes them (§1.2, `E_IO`); `GFXHOST_CACHE_RESET` is only stored and visible through `gfxhost_setting_get` (its effect is B3, §2.5; landed in H6) |

**Still B3:** guest regions, the surface and present, library threads (and placement applied), `prep_add` with
code (so the freeze to FROZEN, prewarm and every worker-lane callback), tickets, the guest clock, `cancel_waits` with a
waiter. A B2 test uses no region and no surface; what a B2 build does with them is not part of the contract.

**B3 status** (this list grows with each increment, and the rows above stay as the B2 baseline):

| Increment | Now in the library |
|---|---|
| H1 lanes | every public call checks its lane first (§0 C2 before C1); `E_WRONG_LANE` / sentinel / log-and-ignore per the §0 tables |
| H2 scheduler | the worker scheduler behind `queue_stats` and `run_jobs` (classes, aging, DRR, coalescing, staleness, I/O cap) |
| H3 `prep_add` with code | the whole of §1.5: blobs checked and copied, one BACKGROUND job per new hash, `on_shader` on lane W with the hash and stage before decode (stage 0: the header's ShaderType), `WANT_FILTERED`, `hook_stats` for `on_shader`; the fallback id (OPEN → FROZEN with `games/fb-<32 hex>`, `GFXHOST_FROZEN`, `CACHE_F_GAME_DIR_FAILED`); prewarm WAITING → RUNNING → DONE with `EV_CACHE` (its work list is empty until H6). Translation itself is X1: until then a shader with a graphics stage stays prepared and one without is FAILED (logged) |
| H4 worker threads | `SHADER_WORKER` and `PIPELINE_WORKER` pools started by create (none with `SYNC_WORKERS`), placement applied in each thread at start and reported (`gfxhost_threads`), the §1.4 worker counts, destroy joining them first; render and vsync threads come with C2, the I/O thread with H7 |
| H5 destroy | `NO_SAVE`; `FAST` with no GPU teardown (the device is left to the process's exit); threads joined before anything else; `make nm-check` on the release archives. `E_TIMEOUT` needs the saves (H6, H7) |
| H6 seen list and reset | the seen list read at create (CONFIG) or the freeze (FROZEN) as prewarm's work (`prewarm_total`); `GFXHOST_CACHE_RESET=1` clears this game's caches only, under the shared root lock; `GFXHOST_FAULT_LOCK_BUSY`. Records are appended from X1 |
| H7 pipeline cache | one `VkPipelineCache` per instance, loaded at create from `pipelines-<id>.bin` (or `_noid`; a damaged or foreign file is not used, counted in `io_errors`, and replaced at the next save) and used by every pipeline the library builds, the C0 core's included; destroy merge-saves it: root lock shared, `pipelines-<id>.lock` exclusive, the file reloaded and merged (`vkMergePipelineCaches`), temp + `fsync` + rename; nothing new: nothing written. `GFXHOST_KILL_MID_MERGE` (after the reload), `_IN_DESTROY` (before the saves), `_AFTER_TEMP_WRITE` / `_AFTER_RENAME` placed. FAST: the lock waits and the reload count against `time_limit_ms` (the OS's monotonic clock); a save stopped by it is dropped and logged, `E_TIMEOUT` naming it. `GFXHOST_CACHE_PRIVATE=<dir>` is the root instead of `cache_root`. The size cap: `v<N>/size` is the size index; over `GFXHOST_CACHE_MAX_MB` a prune removes whole files, oldest mtime first (a use bumps it at most daily: no atime), down to 3/4 of the cap, never this run's pipeline file; temp files of processes that ended are removed (D33) |
| H9 guest clock | `set_guest_clock` OK (no setter number), the mapping rebased at each change and never going back; the core reads it from C1 |
| H8 device loss | LOST from the library's one submit wrapper (`GFXHOST_FAULT_DEVICE_LOST`, or the driver's `VK_ERROR_DEVICE_LOST`), `gfxhost_device_state`, `EV_DEVICE_LOST` once (lossless), C3 after C1 in every call not marked survives loss (`stats_passes`, `plugin_rule_id`, `last_setter_seq` and `blocked_ns` survive; `proc`, `proc_count` and `proc_name`). The first real submit is C4 |
| C1 scripted guest | `tests/util/nvnscript.h` (§8) and the worked example to `QueueFinish`; the core's `nvnDeviceGetCurrentTimestampInNanoseconds` reads the guest clock (`set_guest_clock`). The draw / present half is C2 |
| C2 frames | a recorded present (the guest's `nvnQueuePresentTexture`) takes the next serial and guest frame and `setter_seq_applied`, and freezes an OPEN id (`id_frozen_by` 2); an executed frame keeps its `GfxhostFrameRecord` (`gfxhost_stats`, 64 frames) and sends `EV_FRAME` (`a` = serial). `MANUAL_RENDER`: `gfxhost_test_run_frames(n)` runs the queued work up to the n-th present; a guest wait that needs queued work runs it inline (§4). The C0 bridge's core threads are joined by the attached instance's destroy. `present_record` (lane R) on the library's present target: the presented texture copied into a library image of its size, `COLOR_ATTACHMENT_OPTIMAL`, frame slots from `frames_in_flight` (0: 2), submitted after the callback (D18). The RENDER thread (role `GFXHOST_ROLE_RENDER`, placed, listed by `gfxhost_threads`) starts with create unless `GFXHOST_TEST_MANUAL_RENDER`, and the core's frames run on it (D19). Each recorded present keeps the plain setters' values as of its `setter_seq_applied`; `GFXHOST_PACE_FIXED` paces executed frames (`display_ticks` at a nominal 60 Hz with no surface, D20). The VSYNC thread (role `GFXHOST_ROLE_VSYNC`, `nvnh-vsync`, with the RENDER thread) runs the display clock, and FIXED `display_ticks` counts its ticks (D24). Rotation applied (D25). Render scale applied to the core's scalable (16:9) targets from the frame after the present that carries it (D26). The marker forms record into the guest's command buffer (CURRENT or an address the core knows) and act when it executes, replayed on resubmission; `rule_enable_at` makes the rule APPLIED at its marker and a plain draw-time `rule_enable` at the next recorded present; `cmd_marker` E_LIMIT per (buffer, plugin) since its last draw; scene and cmd markers' delivery is M1b (to D27) |
| C3 surface | `vk_surface_set` makes the library's swapchain (the `GFXHOST_VK_PRESENT` knob's mode, MAILBOX by default, else FIFO, D24; `TRANSFER_DST`), releases the old surface when it returns OK or not, `E_NO_PRESENT` without `VK_KHR_swapchain` or presentation support; attached, the present target is the swapchain's size and format, the frame's crop, bars and filter applied by the blit onto the swapchain image; out-of-date / suboptimal re-make the swapchain, surface lost goes to NONE. Create's `vk->instance` (the port's, never destroyed) and `vk->surface` (ATTACHED at create; a surface without its instance is `E_INVALID`; D23). Rotation: the content's turn on the target, `currentTransform` by a pre-rotated swapchain (D25). Render scale (D26) |
| C4 guest waits and loss | `cancel_waits` ends every guest wait the core has open (`nvnSyncWait` answers a timed-out result (2), `nvnQueueFinish` returns) and the pacer's waits for a refresh or an interval; later waits block as usual; `nvnSyncWait` honours its timeout. `blocked_ns(inst, guest_ctx)` is the time that guest context spent in those waits (64 contexts kept). Every submission of the core goes through the library's submit wrapper, so `GFXHOST_FAULT_DEVICE_LOST` and a driver's `VK_ERROR_DEVICE_LOST` enter LOST from a real submit; after loss an NVN call is a no-op with NVN's success value (§1.9). `gfxhost_proc`, `proc_count` and `proc_name` survive loss: a lookup after loss returns the entry point's no-op, so a port that resolves lazily never hands the game a NULL |
| C5 tickets and readback | the ticket table (§2.2: generation and slot, retired → UNKNOWN); `readback_request` with `what` 1 (the presented image of the next executed frame) → WAITING → DONE with `EV_TICKET` once the GPU copy is done → `readback_take` copies RGBA8 pixels (`nvn_format` RGBA8 or RGBA8_SRGB, `row_pitch` = width × 4) and retires; `E_LIMIT` while `GFXHOST_MAX_READBACKS` are not taken; reset and destroy cancel WAITING tickets. `what` 2 (target ids) and the READBACK rule's surfaces need target identity (M1b); texture tickets need `on_texture` (M1b) |
| C0 core bridge | testing builds only: `gfxhost_proc`, `proc_count` and `proc_name` answer from the core's entry-point table; the first `gfxhost_proc` that finds a name attaches the core to that instance's device, once per process; that instance's destroy leaves its `VkDevice` and `VkInstance` to the core (`GfxhostTestLive.bridge_vk`, §4); another instance in the process gets `E_UNSUPPORTED` from `gfxhost_proc`. A release B2 library has no core: `proc` NULL with `E_NOT_FOUND`, `proc_count` 0 with `E_UNSUPPORTED` |

### 1.13 The Vulkan header (`gfxhost_vulkan.h`, Option C)

The core headers (`gfxhost_next.h`, `gfxhost_util.h`, `gfxhost_testing.h`, and the core entry `gfxhost.h`) name no Vulkan
type and compile without `<vulkan/vulkan.h>` (`make abi-check` builds `tests/abi/no_vulkan.c`,
which fails if any of them pulls Vulkan in). Everything that is Vulkan by nature is in `include/gfxhost_vulkan.h`,
which includes `gfxhost_next.h`:

- **`GfxhostVkConfig`**, linked from `GfxhostConfig.vk` (a typed pointer, like `testing`): the port's instance
  extensions, its `vkGetInstanceProcAddr`, and optionally its own `VkInstance` and `VkSurfaceKHR`. NULL is the same
  as an all-zero struct: the library makes its own instance with the system loader and starts headless (§2.6
  NONE). Copied by create like the rest of the config; C1 applies to it (§1.2).
- **`gfxhost_vk_instance_extensions`**, **`gfxhost_vk_instance`**, **`gfxhost_vk_surface_set`**, **`gfxhost_vk_handles`**:
  the rows of §0, §1.1 and §1.4, unchanged except for the header and the surface call's name.
- **`gfxhost_vk_present_target`**: the Vulkan view of the target `present_record` is handed. `GfxhostPresentTarget`
  itself is neutral: `backend` (`GFXHOST_BACKEND_VULKAN`), size, frame slots, `format_generation`, and an opaque
  `native` pointer that only the backend's accessor reads.

| Call | Pre | Results | Post | Lanes | Thread-safe |
|---|---|---|---|---|---|
| `gfxhost_vk_present_target(inst, t, out)` | `t` is the target of the `present_record` call in progress | `OK`. `E_INVALID`: C1 (`inst`, `t` or `out` NULL; `out->size` or `t->size` below the version-1 size); `t->backend` is not `GFXHOST_BACKEND_VULKAN`; `t->native` NULL or not the library's Vulkan block | `out` gets `format` (a `VkFormat`), `cb`, `image`, `view`, valid until `present_record` returns; on error nothing is written | P, R (outside `present_record` no valid `t` exists) | yes |

A second backend, if one is ever added (not planned, N3.5), gets its own header, its own
`GFXHOST_BACKEND_*` value, its own config pointer appended to `GfxhostConfig` and its own accessor; no core struct
changes.

### 1.14 Settings by name, port prefixes, user-only settings, the region limit

- **One name per setting.** The core reads only `GFXHOST_<X>` names, through `GfxhostHost.setting` (core) or
  `GfxhostConfig.settings` (B2). Their one list is `src/settings/settings.tsv` (name, VK bit, type, port flag,
  default, description); `docs/SETTINGS.md` and `util/settings_table.c` are generated from it (`make settings`), and
  `make settings-check` (a prerequisite of every library) fails when the core reads a name that is not listed, a row
  is read nowhere, or a generated file is stale. The core never asks for LAS-lineage `<P>_[VK_]<X>` names
  and each port mapped them; those names are gone from the core (bridge.c's map of them too).
- **The profile file**: `gfxhost_util_profile_use(path)` names the port profile file before
  `gfxhost_util_settings_from_env_spec` reads it (an app of many port units: the selected unit's); NULL = beside the
  executable, "none" = no profile; NXGLUE_PROFILE still wins; the same file again is GFXHOST_OK, another one after the
  read GFXHOST_E_INVALID (nothing changes). (libgfxhost_util.a)
- **Port prefixes are data.** `gfxhost_util_settings_from_env_spec` takes one prefix `P`: for each table entry it reads
  `P_VK_<X>` (VK bit set) or `P_<X>`, never both forms. Per key (the more specific name wins): the prefixed name or an
  explicit rename wins, then a set `GFXHOST_<X>`, then the port default (`GFXHOST_SETTING_ORIGIN_PORT`). A set `P_*` name that is no table entry, no
  rename and not in `port_names` is warned about once (the message names the right form when only `VK_` is off). A
  rename that gives a key the prefix rule already gives is `GFXHOST_E_INVALID` (two names for one knob). Example: a port
  with the prefix `MYPORT` reads `MYPORT_VK_<X>` and `MYPORT_<X>`.
- **User-only settings.** A table entry without the port flag (today `NXGLUE_DEBUG_TEST=whole_heap`) may come only from the user
  (the player or a bench: `GFXHOST_SETTING_ORIGIN_USER`). A port default for it is `GFXHOST_E_INVALID` naming the key,
  both in `gfxhost_util_settings_from_env_spec` and at `gfxhost_create` (tests: `t_util_env_prefix_refusals`,
  `t_setting_user_only_port_default_refused`).
- **Port values** (owner 12-06 "no setenv to configure a library", port-field typed 12-11). A table entry with port
  column `2` (`GFXHOST_SETTING_INFO_PORT_ONLY`, with `GFXHOST_SETTING_INFO_PORT`) is a game fact only the port gives:
  its profile `[nvn] <X>` or its compiled defaults (`NXGLUE_PORT_NVN_DEFAULTS`), origin `GFXHOST_SETTING_ORIGIN_PORT`.
  It has no environment name: `gfxhost_util_settings_from_env[_spec]` never reads `GFXHOST_<X>`, `P_<X>` or
  `P_VK_<X>` for it (a set name is warned about, never read), a rename to it is `GFXHOST_E_INVALID`, and
  `gfxhost_create` refuses it with origin `GFXHOST_SETTING_ORIGIN_USER`. The rows: `docs/SETTINGS.md` "port value
  only" (tests: `t_util_port_values`; guard `tools/check-port-values.sh`).
- **Per-game settings** (tiles, 2026-11-10). A port-flagged setting whose right value depends on what the game
  relies on, not on the device, is a per-game setting: the core default is the safe Switch behaviour, a port sets
  another value as its port default (`GFXHOST_SETTING_ORIGIN_PORT`) only for a game it has been checked on, and a set
  `GFXHOST_<X>` (or `P_<X>`) wins over it for tests. `NXGLUE_DEBUG_TEST=honor_discards` (`off` | `depth` | `color` | `all`,
  default `off`) is the first: with `off`, `DiscardColor` clears to zero and `DiscardDepthStencil` keeps the contents,
  as games may rely on (seedds/nxnative's notes name The Great Ace Attorney Chronicles, colour target 0, and
  Re:ZERO; not checked here); the other values let the next load of a discarded target be `DONT_CARE`. Check a game
  with `NXGLUE_DEBUG_LOG=tile_census=1` first: its `[tiles] discard #n ... then <what>` lines say whether a discarded target
  is read before it is cleared. One game and LAS Recomp call neither discard (census 2026-11-10), so no port sets
  it.
- **Translator semantics settings**. `NXGLUE_DEBUG_FEATURE=shfl_segment` and the S2R settings `NXGLUE_DEBUG_FEATURE=s2r_lane`,
  `NXGLUE_DEBUG_FEATURE=s2r_lanemask` and `NXGLUE_DEBUG_FEATURE=s2r_thread_kill` (all default `1`, port-flagged, no device-policy row) choose a
  Maxwell instruction's emulation; `=0` gives the translator's earlier text exactly, for A/B tests. A Maxwell warp is
  the invocation's 32-lane slice of its host subgroup: SR_LANEID is `gl_SubgroupInvocationID & 31`, and SHFL (IDX,
  UP, DOWN, BFLY) applies the segment mask and clamp of its c operand within that slice, writes Maxwell's in-bounds
  predicate, and on a subgroup narrower than 32 lanes reads the invocation's own value for a source lane at or past
  `gl_SubgroupSize` (the predicate unchanged). In a stage without subgroup shuffles the invocation is lane 0 of a warp
  of its own. Tests: `t_core_s2r`, `t_core_shfl` (the helper against a Maxwell SHFL model for subgroups of 8-128
  lanes), `make test-shfl-gpu` (the same on a Vulkan device). `GFXHOST_QUAD_SWAP` (default `1`, same class): a
  fragment quad xor (BFLY lane mask 1 / 2 / 3 that stays in its quad) is `subgroupQuadSwapHorizontal` / `Vertical` /
  `Diagonal`, which include helper invocations, where the device lists the quad operations for the fragment stage and
  `NXGLUE_DEBUG_FEATURE=quad_deriv` is off; elsewhere, and with `=0`, `subgroupShuffleXor` as before.
- **Whole heap.** `NXGLUE_DEBUG_TEST=whole_heap` is off when unset. `=1` maps the whole guest heap as one
  GPU region: a debug path, unsupported. Create logs one WARN line ("whole guest heap as one region: debug only,
  unsupported, not for bug reports"; core: its log at the first use) and the usage manifest gets the line
  `whole_heap	on (debug only, unsupported)` (`t_usage_whole_heap`).
- **Region limit.** With the whole heap off, one GPU region is one game memory pool and may be at most
  `GFXHOST_MAX_POOL_REGION_BYTES` (2 GiB, §6). Core: `nvnMemoryPoolInitialize` of a bigger pool returns false and
  logs an ERROR naming its size. B2: registering a bigger pool with the chunk layout fails (`t_lib_gmem_pool_limit`).
  Known pools stay far below it (one game: under 16 MB each, a 100 MB pool the GPU never sees; another:
  about 164 MB at most). A B2 guest region (`GfxhostConfig.regions`) is an address-space reservation, not a GPU
  region, so its size is not limited; whether it backs a pool is only known per pool, which is where the check is.
- **stencil ops** (setting `NXGLUE_DEBUG_TUNE=stencil_ops`): default `1` for every port: while an image stencil holds nothing, or only a whole clear nothing has tested since, a pass binds it DONT_CARE; the first stencil test, a copy, a sampling draw or a dispatch keeps or restores it, so the image is unchanged. `NXGLUE_DEBUG_TUNE=stencil_ops=0` is the old load-and-store-always behaviour.
- **dma-heap pools** (text only, no ABI change; settings `GFXHOST_POOL_DMAHEAP`, `NXGLUE_DEBUG_TUNE=pool_dmaheap_clean`, `NXGLUE_DEBUG_TUNE=pool_dmaheap_mb`, `NXGLUE_DEBUG_TUNE=pool_dmaheap_ubo`
  and `NXGLUE_DEBUG_TEST=pool_dmaheap_verify`, `GFXHOST_POOL_DMAHEAP_HEAVY_MB` in `docs/SETTINGS.md`). Default (
  v0.2.3): the device-policy row, `3` (the census) on libmali, `0` elsewhere; a port profile or the user sets another
  value (a port whose pools change in flight under `NXGLUE_DEBUG_TEST=pool_dmaheap_verify` sets `0`); the library never arms it from
  a port name or from port tracking. The census reads a moved pool in place only once it is heavy (bound vertex / index
  bytes a second, looked at about once a second; sticky), never once a uniform buffer is bound from it (copied for good),
  and never reads uniform buffers in place; heavy pools are read in place also under the in-place guard (no tracking
  covers a dma-buf mapping). On Linux, with `GFXHOST_POOL_DMAHEAP=1`, CPU_CACHED pools are
  backed by /dev/dma_heap/system buffers at their guest address and read in place; it stays off, with one log line, when
  the system heap or the dma-buf and fd extensions are missing, the import is refused, or the overlap safety reads no pool
  in place (Turnip default). Guest-visible behaviour is unchanged; the pages read are cleaned at each submission.
- **Fence waits by wait group (text only, no ABI change; setting `NXGLUE_DEBUG_FEATURE=overlap_group` in `docs/SETTINGS.md`).** With
  the GPU overlap on, a `SyncWait` returns once the fence the game waited on before it is complete (one fence late). With
  `NXGLUE_DEBUG_FEATURE=overlap_group=1` the waits are taken one wait group late instead (the SyncWaits made with no SubmitCommands
  between them), so a game with two fences a frame overlaps too; with one fence a frame both modes answer the same. The
  default comes from a device fact (`overlap_group_default`, never a port name): 1 on every driver but libmali (Turnip, PanVK,
  RADV, other desktop drivers), 0 on libmali, whose default safety reads pools in place. `NXGLUE_DEBUG_FEATURE=overlap_group=0|1` forces
  either. One log line states the value and why. Guest-visible: a fence reports done at most one frame (group) later than
  by-fence on those drivers; nothing the GPU reads is exposed (copies are made at translation).

### 1.15 Device capabilities: a feature table, no Vulkan version floor

There is no Vulkan version requirement. One table of the features the library uses (`src/device/vk_setup.c` `g_rows`, written from
the Vulkan specification's feature, extension and promotion lists; no driver names). Each row names the core version
that has the feature, the extension that gives it on an older device (and that extension's own dependencies), and
whether it is **REQUIRED** or **OPTIONAL** (then what the library does without it). A device is usable when every
REQUIRED row is present, whether from core or from its extension.

- **The version a device is used at** (`api`) = min(its `apiVersion`, the instance's, 1.3, the `NXGLUE_DEBUG_TEST=force_vk12`
  cap); Vulkan 1.1 is the floor of the mechanism itself (`vkGetPhysicalDeviceFeatures2`, subgroups), not a policy. A
  row whose core version is above `api` comes from its extension; a 1.1 / 1.2 feature on a device used at 1.1 is read
  and enabled through its own promoted struct (`VkPhysicalDevice16BitStorageFeatures`, ...), never through
  `VkPhysicalDeviceVulkan11/12Features` (1.2 structs).

| Row | Core | Extension | Class | Without it |
|---|---|---|---|---|
| `timelineSemaphore` | 1.2 | `VK_KHR_timeline_semaphore` | REQUIRED | |
| `bufferDeviceAddress` | 1.2 | `VK_KHR_buffer_device_address` | REQUIRED (enabled only when a lazy heap, heap probe or sparse layout uses it) | |
| `storageBuffer16BitAccess` | 1.1 | `VK_KHR_16bit_storage` | REQUIRED | |
| `dynamicRendering` | 1.3 | `VK_KHR_dynamic_rendering` (below 1.2 also `VK_KHR_depth_stencil_resolve`, `VK_KHR_create_renderpass2`) | REQUIRED | |
| `synchronization2` | 1.3 | `VK_KHR_synchronization2` | REQUIRED | |
| `extendedDynamicState`, `extendedDynamicState2` | 1.3 (no bit) | `VK_EXT_extended_dynamic_state`, `_2` | REQUIRED (every pipeline lists their dynamic states) | |
| `shaderTerminateInvocation` | 1.3 | `VK_KHR_shader_terminate_invocation` | OPTIONAL | GLSL `discard` is `OpKill` (the SPIR-V target is then 1.5 or lower; 1.6 needs a 1.3 device, which has it) |
| `maintenance4` | 1.3 | `VK_KHR_maintenance4` | OPTIONAL | no `maxBufferSize` to read: sparse guest windows at most 1 GiB |
| `shaderDemoteToHelperInvocation` | 1.3 | `VK_EXT_shader_demote_to_helper_invocation` | OPTIONAL | not used by the translator today; `GfxhostVkHandles.vk_features` says whether it is on |
| `shaderInt8`, the two 8-bit storage bits, `scalarBlockLayout`, `samplerMirrorClampToEdge` | 1.2 | `VK_KHR_shader_float16_int8`, `VK_KHR_8bit_storage`, `VK_EXT_scalar_block_layout`, `VK_KHR_sampler_mirror_clamp_to_edge` | OPTIONAL | off (as before) |
| the five descriptor-indexing bits of the pool set | 1.2 | `VK_EXT_descriptor_indexing` | OPTIONAL | pool lookups off, or the plain pool set (as before) |
| `pipelineCreationFeedback`, `formatFeatureFlags2` | 1.3 (no bit) | `VK_EXT_pipeline_creation_feedback`, `VK_KHR_format_feature_flags2` | OPTIONAL | no cache-hit column in the slow-frame log; a depth format that can be sampled counts as comparable |
| `spirv_1_4` | 1.2 (no bit) | `VK_KHR_spirv_1_4` (below 1.2 also `VK_KHR_shader_float_controls`) | OPTIONAL | SPIR-V 1.3 |

- **SPIR-V target, per device.** The shader compilers (the core's `vk_glsl_to_spirv`, B2's translation, spirv-opt's
  target environment) make modules for the highest version the device takes, by the specification: 1.6 when used
  at 1.3, 1.5 at 1.2, 1.4 at 1.1 with `VK_KHR_spirv_1_4`, else 1.3. The target is in the core's SPIR-V cache hash
  salt (1.6 salt 0, 1.5 its own fixed value) and in the B2 translation key (1.6: no
  byte; 1.5 `VSPV12`; 1.4 and 1.3 their own). The translator emits GLSL only; glslang writes
  each construct for the target version (descriptor indexing, physical storage buffers, demote / terminate as their
  SPIR-V extensions below the version that has them in core), so nothing above the target is emitted; the library's
  hand-written modules (the rotation pass) are SPIR-V 1.0. **The device-fact rule** (`NXGLUE_DEBUG_FEATURE=spirv_above_api=1`,
  default 0, user only): on a Mesa-family driver (a Mesa driver ID or `Mesa` driverInfo, or `malisx2` in driverInfo)
  whose rules gave 1.3 / 1.4, SPIR-V 1.5 when a test compile at 1.5 (a shader module and a compute pipeline)
  succeeds. It is outside the specification (the validation layer reports such modules) and is logged by name.
- **Logs.** The pick writes, per device: `[vk] gpu <i> features (used at Vulkan 1.x): <row>=core 1.y | <extension> |
  no | hidden, ...` (the whole table), `[vk] gpu <i> optional, absent: <row> (<extension>): <fallback>, ...` when any,
  and `[vk] gpu <i>: <name> (api x.y.z): usable; SPIR-V 1.n (<rule>)` or `not usable, missing required <row>
  (<extension>), ...`. Create adds `[vk] device used at Vulkan 1.x (its apiVersion ...); SPIR-V 1.n (<rule>)` and
  the extension list it asks for. The rule is one of `Vulkan 1.3 core`, `Vulkan 1.2 core`, `VK_KHR_spirv_1_4`,
  `Vulkan 1.1 core`, `NXGLUE_DEBUG_TEST=spirv_max`, `NXGLUE_DEBUG_FEATURE=spirv_above_api: ...`.
- **Rejected, with every missing REQUIRED row named.** With no usable device B2 create fails `E_DEVICE` with
  `last_error` `gfxhost_create: GFXHOST_E_DEVICE: no usable Vulkan device (required features missing, CONTRACTS
  §1.15): gpu 0 <name>: missing dynamicRendering (VK_KHR_dynamic_rendering), ...`; the core ends with the same text
  (FATAL). There is no "Vulkan 1.3" message any more. Dynamic rendering (render-pass emulation), synchronization2
  (sync1 lowering) and the extended dynamic states stay REQUIRED: their fallbacks are Tier 2, not implemented.
- **Entry points.** Every 1.2 / 1.3 command the library calls goes through one table (`GfxhostVkFn`, read with
  `vkGetDeviceProcAddr` after `vkCreateDevice`): the core names where the device is used at that version, else the
  KHR / EXT names (`vkCmdBeginRenderingKHR`, `vkQueueSubmit2KHR`, `vkCmdSetCullModeEXT`; also
  `vkWaitSemaphores(KHR)`, `vkSignalSemaphore(KHR)`, `vkGetSemaphoreCounterValue(KHR)`,
  `vkGetBufferDeviceAddress(KHR)`). A missing entry point fails create with `E_DEVICE`. VMA and the core's ImGui
  glue get the version the device is used at.
- **Instance version.** The library's own instance asks for the loader's version, at most 1.3. A port that makes the
  instance asks for at least that much.
- **Test settings** (user only: no port default, §1.14). `NXGLUE_DEBUG_TEST=force_vk12` (int): 1 or 12 use the device at 1.2,
  11 at 1.1. `NXGLUE_DEBUG_TEST=spirv_max` (int): 13..16 caps the SPIR-V target. `NXGLUE_DEBUG_FACT=vk_hide` (string):
  table rows treated as absent (`maintenance4,shaderTerminateInvocation` makes any GPU look like malisx2 0.5.x for
  the optional rows; a REQUIRED row hidden refuses the device by name).
- **The port's view.** `GfxhostVkHandles`: `effective_api_version` (now 1.1, 1.2 or 1.3) and `vk_flags`
  (`GFXHOST_VK_KHR_ENTRY_POINTS` below 1.3; `GFXHOST_VK_KHR12_ENTRY_POINTS` below 1.2: the 1.2 commands by their
  KHR names). Then `spirv_version` (the module header word, `0x00010300` .. `0x00010600`: the most a
  port's own shaders may use on this device) and `vk_features` (`GFXHOST_VK_FEAT_TERMINATE`, `_DEMOTE`,
  `_MAINTENANCE4`). Read them only when `GFXHOST_HAS(out, GfxhostVkHandles, vk_features)`. `api_version` stays the
  device's own. Core: `gfxhost_vk_api_version(inst)` answers the version the device is used at.
- **Size.** A port built against an older header passes a shorter `GfxhostVkHandles.size` and gets the fields it
  covers.
- **Tests.** `t_vk_caps_table` (FORCE_VK12=11 with two optional rows hidden: used at 1.1, both KHR flags, SPIR-V 1.3
  or 1.4, the features off; SPIRV_MAX=13; `dynamicRendering` hidden refuses create with `E_DEVICE`),
  `t_vk_handles_path_fields`, `t_vk_force12_path` (`tests/b2/t_vulkan.c`), `t_script_present_rotated_vk12` and
  `_vk11` (the scripted clear, present and rotated copy at 1.2, and at 1.1 with SPIR-V 1.3: the same pixels),
  `t_create_host_abi_oldest_accepted`.

### 1.16 The debug HUD (`NXGLUE_HUD`; four modes and a size)

- `NXGLUE_HUD` = `off` (default; also unset, `0`, empty) | `fps` (`1`) | `frametime` (`2`) | `full` (`3`, `on`); an unknown
  value logs one `[hud]` line and leaves it off. Read at the first present, and live through the menu's Debug page
  (§1.17). A core setting like any other (§1.14: port flag yes, VK bit no, so a port with prefix `P` reads `P_HUD`).
  (nothing stores the mode number: the menu's value is the mode itself).
- `NXGLUE_HUD_SIZE` = `small` (default; also unset, `0`, empty) | `medium` (`1`) | `large` (`2`): the overlay's text scale
  keeps the 720p proportion at every height, in steps of 0.5: window height / 720 (small), / 480 (medium) or / 360 (large),
  at least 1 (1080p: 1.5, 2, 3; 1440p: 2, 3, 4; 720p: 1, 1.5, 2). (S2L F1c: the debug row
  that fixed the scale is gone; a saved `hud_scale` is read as `hud_size`.) The menu keeps its own scale, height / 360. Read at the first present, live through the menu's "Overlay size" row.
- `NXGLUE_HUD_CORNER` = `top-left` (library default, today's place; also unset, `0`, empty) | `top-right` (`1`) | `bottom-left` (`2`) | `bottom-right` (`3`)
  (text only, no ABI change, no CONTRACTS bump beyond this note): the window corner the overlay box sits in, one text pixel
  from the edges. Order: the environment, then the player's choice (the menu's "HUD corner" row, the ini key `hud_corner` in `[video]`), then
  the port's default (an `ORIGIN_PORT` value for `hud_corner`, or `NXGLUE_HUD_CORNER` in the port's settings snapshot), then the library
  default. A value that is not a corner is logged and reads as `top-left`. Live through the menu. Notices (`gfxhost_toast.h`) keep their own corner
  (`gfxhost_toast_mode`, bottom-left by default); when the HUD is on and shares that corner, the notice stack starts beyond the HUD box
  (one text pixel clear) and still grows away from the corner.
- Off: one branch per present, no pipeline, no readings. On: the text is drawn into the window image after the game
  image and before the port's overlay (`window->overlay`), top-left. One pipeline, push constants only, Vulkan 1.2
  features only; frames made by frame interpolation do not carry it.
- The numbers are over the last second (readings every 0.5 s, the newest against the one two back; the percentiles over
  the frames, present to present, in that span, up to 512). One unit per row, never two in a column.
  - `fps`: one line, `60.0 fps`.
  - `frametime`: a table, label 10 characters then three 7-character right-aligned value fields (`avg`, `p99`, `max`),
    one decimal, a blank field is 7 spaces: `fps (1%lo)` (average; the 1% low = 1000 / p99 frame ms in the p99 column;
    the max column blank), `frame ms` (average from the frame count, p99 by nearest rank, longest present gap), `game ms`
    and `render ms` (CPU time per frame of two threads, from their thread CPU clocks: the render thread is the one that
    translates, submits and presents; the game thread is the guest's heaviest thread that the library did not start, or
    the one whose name contains `NXGLUE_HUD_GAME_THREAD`; with no render thread the game row is the present thread's
    and render is blank), `GPU ms` (average per frame of the game's and the window's submissions; blank without a GPU
    timer). The GPU row ends with `GPU-bound` when the GPU's time is at least 85% of the frame time (or, with no GPU
    timer, the CPU waited on the GPU for at least half of it), else `CPU-bound` when the busier of the two threads is at
    least 85% of it, else nothing (capped by vsync or pacing).
  - `full`: that table, then three columns of label 11 and a 7-character field (gap 2): draws / passes / flushes per frame;
    upload MB/s, feedback copies/s, shader compiles/s; textures live, new/s, reused/s (image heirs adopted); RSS MB,
    Vulkan heap MB, CPU GHz; GPU MHz, temperature C. Then `res <render> -> <output>  DRS on|off  scaler on|off` (the
    render size = the presented texture at the render scale; DRS = Adaptive performance's render scale lever (§1.33); scaler = FSR 1 chosen and the image upscaled) and
    `<name> <info> / <device>` (the text only, no label). CPU GHz (the fastest core), GPU MHz and temperature are read from sysfs once a
    second on Linux (devfreq, AMD `pp_dpm_sclk`, kgsl, thermal zones, hwmon) and are blank where the files are not there.
  - At most 62 characters a line (the box adds one blank column each side: 64); counts have no decimals, ms / fps / MB/s / GHz one.
  - `full` (and `frametime`, whose box is then 24 cells wider; the internal switch `HUD_GRAPH_FRAMETIME` in `hud_text.h`
    drops it there) also draws a frame-time graph inside the box, right of the table (column 36 to the last but one,
    from the header row to the `GPU ms` row, a few pixels short of the row under): four lines, one point per frame
    (present to present, newest on the right, one text-scale pixel wide, up to 240), an automatic vertical scale (the smallest of 20, 25, 33.3, 50, 100, 200 ms that holds the window's p99: up at once, down after 3 s; its value in small text in the top right corner; a longer frame sits on the top):
    frame ms, game ms, render ms and GPU ms (the timer total over the last 4 presents / 4; left out without a GPU timer),
    in the colours of their row labels in the table (the key). A frame-ms segment is in the warning colour where the frame
    is over 1.5x the window average. The 16.7 and 33.3 ms limits are dashed lines with `16.7` / `33.3` in small text on the
    graph (a limit above the top is left out; no fps on it). Faint dashed verticals mark each whole second of wall time (from the frames' timestamps, scrolling with the data). Quads from a second pipeline with the text layout and push constants, no buffers, no
    per-frame allocation; `fps` is unchanged.
- **Overlay.** `frametime` and `full` are drawn as panels, not the text
  box above (whose rows stay the log's and the tests' text): `full` = a `frame` panel (fps and `1% low` on the first row,
  the `avg` / `p99` / `max` table of frame, game, render and GPU ms, the label of the limiting row bright instead of a
  `(B)` tag, a frame-time graph right of it with axis labels 2 x budget / budget / 0) over a `load` panel (`CPU` and `GPU`
  busy % as 10-segment meters with the numbers; GHz of the core the game thread last ran on, GPU MHz; the temperature in
  its bottom border) and a `mem` panel (`RSS` against system memory and `VRAM` = the Vulkan heaps' use against their size,
  each `803M/16G`; texture count and upload `up 8.3M/s` in its bottom border). `frametime` = the compact overlay: the
  same three panels in one column with the fps row, frame ms and GPU ms, the graph under the table and the load / mem
  meters. The frame panel's top border carries `frame` and the output height (`1080p`); the full panel's bottom border
  the driver and device without the driver's version (`RADV RENOIR`, `Turnip Adreno 643`, `Mali-G610`) and the graph's span
  in seconds. CPU busy = the busier thread's ms / frame ms, GPU busy = GPU ms / frame ms.
  The graph is one bar a frame (frame ms, newest at the right, one colour), full height = twice the frame budget
  (1000/60 ms; 1000/30 or 1000/20 when the window's average is over 1.25 x the budget below), with a dashed line at
  mid-height = the budget, drawn over the bars. Layout (`hud_text.c gfxhost__hud_ov_layout`, the mock
  `art/ui-style/scripts/overlay_v3.py`): everything in units of the face's pixel t, its cell (grid cell + t) and row, so
  the scales are the same picture; the full overlay's lower row is exactly as wide as the frame panel (a solver picks the
  two meter pitches, at least 5 t); sizes at Tiny5 x1 / x2 / x3 (plate edge to plate edge): full 310x131, 616x258,
  926x389; compact 140x187, 278x373, 418x560 (`t_core_hud`, with the fit check at every font-ladder rung). The font, the
  size and the corner rules above are unchanged. Theme (the Menu theme row): Pixel draws the frame rings with their
  cut-in titles, AAA the plates only. Off is still one branch per present; on, the panels are the rectangle pipeline's
  quads (a rounded / ring / segmented mode in its fragment shader, push constants only) and one text draw per glyph.
  Clocks: the HUD logs `[hud] clocks: cpu0-3 1.8 GHz schedutil, ..., gpu 1000 MHz simple_ondemand` when a governor changes.
- No API or ABI change (the game-thread choice is a setting, not a call) and nothing changes for the guest. A test sees
  the HUD only in the window image; the pure part (`src/nvn/hud_text.c`) is tested without a GPU
  (`tests/core/t_core_hud.c`); the OS readings are `src/nvn/hud_sys.c`.

### 1.17 The in-game menu (`gfxhost_menu.h`: settings rows, COMBO_EXTERNAL, menu defaults, apply marks, confirm rows and Restore defaults, tabs and look)

**Menu v2 (the look and tabs, the default for every port).** The bullets after it give the rules of combos, the
game's pad, rows, values, marks, confirm, Restore defaults, Vsync and GPU.
- **View model.** `src/nvn/menu.c` builds a view (tabs, the active tab, every row of the list with its kind, mark,
  label, value, range place and flags, the notes about the cursor row, its help, the legend, the restart note, the
  hints, the prompt, peek) on the feeding thread; `src/nvn/menu_layout.c` (CPU only) turns view and window size into
  rectangles; `vulkan/hud.c` draws them with the rectangle and text pipelines that exist (no new pipeline or pass).
  `NXGLUE_DEBUG_LOG=menu_text_log` and the goldens read a text dump of the view: the tab strip (`[Active]` in brackets,
  wrapped at 56 columns, ` > Advanced` in the sub-list), the rows in view (gutter, label, value,
  `< value >` `[A]`, ` lock`), `(first-last of n)` when the list scrolls, the notes, the legend, the restart note,
  `Help: <text>`, the hints and the prompt.
- **Tabs (q2).** One tab per page with a shown row, in this order: the port's pages (`gfxhost_menu_add_page`, then
  settings pages with an id outside the list below, in their order), then `display`, `performance`, `audio`,
  `controls`, `system`, `cheats`, `mods`, `debug` (SETTINGS-STANDARD.md). There is no page list: the menu opens on the
  tab where it was last closed (the first tab the first time), each tab keeps its cursor while the process runs. L / R
  shoulders (`GFXHOST_PAD_LSHOULDER` / `RSHOULDER`; input-host maps Q / Page Up and E / Page Down to them while the
  menu is open) switch tabs at every level, wrapping; a switch leaves the Advanced list, drops a pending value, cancels
  an armed confirm and clears the Restore defaults lines. Not while the keep-or-revert prompt is up.
- **Keys.** B (SOUTH) drops a pending value, else cancels an armed confirm, else leaves the Advanced list, else closes
  the menu; Start and Guide close it from anywhere. ZL / ZR (the trigger bits) move the cursor 8 rows, clamped. NORTH
  (Switch X; key R) moves to the page's `Restore defaults` row and arms it; NORTH or A again confirms. WEST held
  (Switch Y; key F) hides the menu and its dim (peek, q10) while the game still gets nothing. Space is A, Escape /
  Backspace B (input-host).
- **Quit (q5).** `Quit game` is a library row (`GFXHOST_MENU_ITEM_QUIT`, CONFIRM: A twice) and the last row of the
  System tab (the library's `system` page, folded into a settings page `system` when one exists, after its Advanced
  and Restore defaults rows). The second A raises `GFXHOST_MENU_EV_QUIT`, runs the bound `apply` and closes the menu,
  as before. A binding with `HIDDEN` hides it.
- **Size (q3, q4).** Cells of a logical canvas drawn at k window pixels a cell: `k = max(1, floor(H / 360))`, lowered
  until the canvas is at least 352 x 240 cells; the Menu size row (Display; `NXGLUE_MENU_SIZE` / the `[video]`
  `menu_size` item: auto 0, large 1, small 2; live, saved by the port as any `[video]` item) gives k + 1 (only while
  the canvas still fits) or k - 1 (at least 1); Auto on a window at most 480 lines high picks Large. The panel is
  `min(canvas - 8, 608) x min(canvas - 8, 340)` cells, centred: a tab strip (18 cells), rows of 16 cells (16 in view
  at 640 x 360 cells, 9 at 400 x 240), a three-line help box and a footer.
- **Look (q1).** The built-in Pixel look is the default: Pixel Operator (body, row 13 cells) and m5x7 (small, row 11)
  at k, so the pixel faces stay whole-pixel at every window size; the panel plate #0E131A at 90 %, a 27 % dim over
  the game, a blue frame, the active tab and the cursor row a #346AAA block with white text, marks and the restart
  note amber, a lavender frame around the Advanced list, a coral help box. Choice values show `<  value  >` (arrows
  faint until the row is selected), toggles a two-state switch, ranges a 12-segment bar and the number, a changed
  settings item a small amber square before its value, locked rows dim with `locked`. The Standard and Workbench
  looks are later built-in themes (P8); the colours are roles in one struct already.
- **Help (design 3.2).** The help box shows the notes about the cursor row (Vsync, a lock's reason, the Resolution
  split, a missing device, the last Restore defaults) and then the row's help (`SetdescItem.help`; a few library rows
  have their own), wrapped to its lines with `..` when cut.
- **Keep or revert (q11).** A on a live Resolution row (`[video]` `resolution`, or the bound
  `GFXHOST_MENU_ITEM_RES_MODE`) or a live item with the key `fullscreen` (any list) that changed the value opens a
  prompt `Keep <label>: <value>? Reverting in <s> s` for 15 s (timed from the pad's `t_ns`). A keeps it (`[menu]
  <label>: kept`). B, Start, Guide, closing the menu or the timeout set the old value back through the same path as a
  menu change (the row's `set` and `apply`, or the list's `set` with `SETDESC_ORIGIN_MENU`; the port saves it) and log
  `[menu] <label>: reverted (<why>)`. While it is up no other input acts. Restart and rebuild rows never ask (the
  library's own `fullscreen` item is a restart item).

A plain text menu the library draws over the window image with the HUD's text box (§1.16), opened by a controller
chord the library detects. The calls
are in `include/gfxhost_menu.h` (includable next to `gfxhost.h` or `gfxhost_next.h`) and are built into the
core; the B2 library does not have them.

| Call | Pre | Results | Post | Threads |
|---|---|---|---|---|
| `gfxhost_menu_pad(inst, in, out)` | `in->size`, `out->size` at least the header's | `OK`; `E_INVALID`: `in` / `out` NULL or too small | `out->open`, `out->mask_game`, `out->events` (since the previous call), `out->game` as below; the rows' callbacks ran on this thread | any, one at a time (locked) |
| `gfxhost_menu_add_page(inst, title, rows, n)` | `n` <= 24, at most 12 pages | `OK`; `E_INVALID`: NULL title / rows, a row of a wrong size or type, a CHOICE without names, a TOGGLE with fewer than two names, a RANGE with max < min; `E_LIMIT` | the page after the earlier ones, before the library's; everything copied but `value` and `ctx` | any |
| `gfxhost_menu_bind(inst, item, binding)` | `binding->size` | `OK`; `E_INVALID`: `item` not 1..10 (9 VSYNC, 10 GPU), a wrong size, names with a zero count | the library row `item` reads and writes the port's value (`value`, or `get` / `set`), runs its `apply`, takes its `flags` (added to the row's own, `HIDDEN` excepted) and names | any, before the first pad |
| `gfxhost_menu_set_pages(inst, pages, n)` | `n` <= 32; each spec's `size`, a lower_snake page id under 32 characters, a title under 48, audiences 0..3 | `OK`; `E_INVALID`; `E_LIMIT` | the settings pages' order, titles and audiences, copied; may be called again | any |
| `gfxhost_menu_add_settings(inst, list)` | a `SetdescList` v1 with every required callback (§1.20), items of a v1 size up to `item_stride`, `choices` when a DYNENUM is in it, page ids lower_snake | `OK`; `E_INVALID` (also the same list twice); `E_LIMIT` (16 lists, 32 pages) | the list's items are rows on their pages; the list is kept by pointer (static storage) | any |

- **Pad in.** Buttons by position (`GFXHOST_PAD_*`: bit n = SDL3's `SDL_GamepadButton` n for 0..14, the triggers at 16 /
  17), sticks -32767..32767 with y up, the sample's host time (0: the library reads `now_ns`). A controller library can
  feed the same struct. The port calls it at least once per presented frame (the hold and the tap are timed from these
  calls) and may call it on every controller event.
- **Combos** (`GFXHOST_MENU_COMBO`, or the port's bound value: 0 both = L3 + R3 and the Start hold,
  1 Back + Start, 2 L3 + R3, 3 Start hold, 4 L3 + R3 and the Start hold (the same chords as 0),
  5 external: the port's controller layer detects the chord and sets GUIDE for one feed; the library detects
  nothing but Guide, Start reaches the game unheld, the three Controls rows are hidden and no deadzone is applied;
  `GFXHOST_MENU_COMBO=external` or 5; 6 all = Back + Start, L3 + R3 and the Start hold). Texts:
  `both`, `back_start`, `l3_r3`, `start_hold`, `l3_r3_hold`, `external`, `all`, or the digit; unset, empty or unknown
  text = `l3_r3_hold` (the same chords as both), a bound value outside 0..6 acts as both. The row "Menu button" names 0..4 and 6 Standard, Back + Start, L3 + R3,
  Hold Start, L3 + R3, Hold Start, All three.
- **Menu defaults.** Back + Start is the Batocera / ROCKNIX exit chord and some pads have no L3 / R3,
  so the default opens the menu with L3 + R3 or a Start hold and never with Back + Start; a port that wants all three
  asks for 6. Guide always toggles the menu. A chord opens it when both buttons are down and one of them was pressed in
  this call. With the Start hold on (0, 3, 4 or 6), Start is never in `out->game` while it is held: held
  `NXGLUE_DEBUG_TUNE=menu_hold_ms` (default 800, 200..5000) it opens the menu; released sooner it is in `out->game` for 50 ms
  from the release (the tap). A Start that was part of a chord or the hold gives no tap.
- **The game's pad.** While the menu is up, and after it closes until a call with no button down, `out->mask_game` is
  1 and `out->game` is all zero (the B or Start that closed it never reaches the game). Otherwise `out->game` is `*in`
  with Start held back / the tap as above; the library applies no stick deadzone of its own: input-host's
  `stick_deadzone` owns the deadzone. The deadzone row is hidden until the port binds it; a port
  binds it with `get` / `set` onto input-host's value (`inputhost_setting_get` / `_set` of `stick_deadzone`) and the
  library then applies none (input-host already did). No pause: the game keeps running. `GFXHOST_MENU=0`: never opens, `out->game` = `*in`.
- **Navigation.** No top list: the tabs above. A library page whose id (`display`, `performance`, `controls`, `debug`) is also a settings
  page's (`gfxhost_menu_set_pages`, or an item's page) has no entry of its own: its shown rows come on that settings
  page after the lists' items and before `Advanced >`. The standard pages are Display, Audio, Controls, System and
  the port's page: sys-host's lists name `audio` / `system`, input-host's `controls`, gfx-host's `[video]` list
  `display`, and the legacy Controls rows (Menu button, Start hold time, Stick deadzone) join `controls`. D-pad or left stick (past half way) up / down move the cursor, wrapping; held, they repeat after
  400 ms every 110 ms. Left / right make a pending value (TOGGLE flips, CHOICE wraps, RANGE steps and clamps), shown
  `< value >` with `[A]`; moving off the row drops it. A (east) on a pending value stores it (`value` / `set`) and then
  calls `apply(ctx, id, v)`; A on a TOGGLE with nothing pending flips and stores it; A on an ACTION calls `apply`; A on a
  READONLY row does nothing. Each store sets `GFXHOST_MENU_EV_CHANGED` and logs `[menu] <label> = <value>`. B (south)
  drops a pending value, else goes back to the list, else closes. Start or Guide close it. Quit needs A twice:
  `GFXHOST_MENU_EV_QUIT`, the bound `apply` if any, and the menu closes; the port ends the game its own way.
- **Confirm rows.** An ACTION row with `GFXHOST_MENU_CONFIRM` (16) is a
  destructive action (reset bindings, delete a save). The first A logs `[menu] <label>: press again to confirm` and
  shows `Press again to confirm` in the row's value column; a second A within `GFXHOST_MENU_CONFIRM_MS` (3000 ms, timed
  from the pad's `t_ns`) calls `apply` as a plain ACTION does. Any other newly pressed button or a fired direction,
  the timeout (`[menu] not confirmed (timed out)`), leaving the page or closing the menu cancels it; `apply` does not
  run. The bit is ignored on other row types. A library that does not have the bit ignores it: there one A
  runs the action, so a port that must not lose the confirm pins a library that has it.
- **Restore defaults.** `GfxhostMenuPageSpec.flags` (the former `reserved` word,
  still readable under that name: an anonymous union) with `GFXHOST_MENU_PAGE_RESTORE` (1) ends that settings page
  with a `Restore defaults` row (after `Advanced >`), confirmed twice as a `CONFIRM` row. `gfxhost_menu_add_settings`
  copies each item's default (`def`; a DYNENUM's `def_text`) when the list is added. The second A sets every item of
  the page and of its Advanced list (`available`, audience up to `advanced_audience`) whose value differs from that
  copy back to it, with the list's `set` (`set_text` for a DYNENUM) and `SETDESC_ORIGIN_MENU`, so the port records
  and saves it as any menu change. Never touched: ACTION and STRING items (paths, the game path), NO_PERSIST items,
  locked items, debug items above the Advanced audience, other pages' items and the legacy library rows folded into
  the page. Game saves are not settings items; bindings change only from the page that holds them. The page then
  shows ` Defaults restored: <n> changed` and, when a RESTART / REBUILD item changed, ` Restart needed: <mark><label>,
  ...` (list order, cut with ` ...`) until B leaves the page; the log has `[menu] Restore defaults (<page>): <n>
  changed[; restart needed: ...]`, a refused `set` `[menu] Restore defaults: <label> not changed (...)`. Any change
  raises `GFXHOST_MENU_EV_CHANGED`.
- **Apply marks.** Every row of a page (legacy rows, settings items,
  `Advanced >`, actions) starts with a one-character gutter, then a space, then the label at column 3 of the text:
  `*` for a `RESTART` row (`SETDESC_F_RESTART` item), `#` for a `REBUILD` row (`SETDESC_F_REBUILD` item: applies at
  the next start after the port rebuilds its game code, the setup screen's stale check §1.21), a space for a live
  row, so labels stay aligned and the class shows before any change. `GFXHOST_MENU_REBUILD` alone is a rebuild row
  too; a port sets it with `RESTART` so that an older library (which ignores the bit) still marks restart. The
  top list's entries start at the same column with an empty gutter. A page that has marked rows (all its rows, not
  only those in view) gets a legend line: `* applies after a restart`, `# applies after a restart that rebuilds the
  game code`, or both as `* applies after a restart  # also rebuilds game code`. A marked row waits while its value
  differs from the value in effect (a legacy row: the one it had when the menu first drew it or listed the waiting
  rows; an item: `state.pending`); while any row of any list (pages and their Advanced lists) waits, every list,
  the top list included, gets the footer `Restart to apply: <mark><label>, ...` (page order, cut to the box with
  ` ...`), and it goes when the values are set back. Values carry no trailing mark any more.
  `GFXHOST_MENU_APPLY_CLASS(flags)` gives `GFXHOST_MENU_APPLY_LIVE` 0 / `_RESTART` 1 / `_REBUILD` 2 for a port that
  draws its own (structured) menu from the same rows. `NXGLUE_DEBUG_LOG=menu_text_log=1` logs the rows with their gutter.
- **Library rows.** Unbound: the HUD row (off / fps / frame time / full) sets the HUD's level live and the overlay size row (small / medium / large, no public id) its size (§1.16: no restart needed from
  the menu); menu button, hold time and deadzone keep library values read from their `GFXHOST_` settings (not saved);
  game dynamic resolution, render scale (the `GFXHOST_OPT_RES_MODE` values) and upscaler (Bilinear 0, FSR 1 2) are
  hidden until bound.
- **Vsync (`GFXHOST_MENU_ITEM_VSYNC` 9, Display page).** A CHOICE row: Auto (4, the default), On = FIFO (2),
  Adaptive = FIFO_RELAXED (3), Fast = MAILBOX (1), Off = IMMEDIATE (0); the values are the `VkPresentModeKHR` numbers
  (`GFXHOST_VSYNC_*`). Shown bound or not (unbound: Auto, not saved). Auto picks MAILBOX, then FIFO_RELAXED, then FIFO
  among the offered modes, skipping those in the known-bad table (`src/device/policy.c` `gfxhost__dev_present_bad`:
  ROCKNIX (`/etc/os-release` ID) + libmali: FIFO and FIFO_RELAXED, ~1 fps through ARM's wsi-layer under Weston); when
  every one of those is bad or missing, MAILBOX if offered, else IMMEDIATE, logged with the reason. The row shows
  `Auto (<mode>)` and the page `Auto: <mode>` (plus `(skips <modes>: known bad here)`). An explicit offered choice wins
  over Auto, known bad or not (logged; the page says `Vsync <x> is known bad here`); one not offered gets Auto's pick. Left / right step past the modes the window surface does not report
  (`vkGetPhysicalDeviceSurfacePresentModesKHR`, as of the last swapchain; before the first one every mode is shown), and
  the page shows `Vsync here: <offered> (no <missing>)`, plus `Vsync <x> is not offered: <y> in use` when the value is
  not what the swapchain uses. A stored value is live: the next frame begin waits for every queued present and
  submission and the device to be idle, then makes a new swapchain with `oldSwapchain` (the resize path), and logs
  `[vk] present mode <old> -> <new> (the Vsync row): new swapchain` and `[vk] swapchain WxH, n images, <mode>`.
  Binding the row hands its value to the swapchain at once, so the port's saved choice is the first swapchain's when the
  port binds before the first frame (later: a new swapchain at the next frame). `NXGLUE_PRESENT` (fifo / on,
  fifo_relaxed / adaptive, mailbox / fast, immediate / off; user only, no port default) wins over the row, which is then
  shown with that value and locked (`auto` allowed). Frame interpolation keeps FIFO (or FIFO_RELAXED when chosen).
- **The GPU row (: two new calls).** `GFXHOST_MENU_ITEM_GPU` (10), Display page, label
  `GPU` (the restart mark says it applies on restart), a CHOICE with the `RESTART` flag: it never switches the device live. Values: 0 Auto (the
  default choice: discrete first), k = the k-th physical device of this start (1-based, enumeration order), shown by a
  short name (vendor words and a parenthesised driver suffix dropped). Hidden while unbound (nothing would save it) and
  when the machine has fewer than two physical devices (ARM boards); locked (`READONLY`) when `NXGLUE_GPU` is set,
  showing what it picked. `gfxhost_menu_gpu_saved(inst, sel)` hands the port's saved choice in before the device is made
  (core: before `gfxhost_window_open`); `NULL`, `""` and `auto` mean Auto; `E_INVALID` past 255 bytes. The device
  choice: `NXGLUE_GPU` if set (wins), else the saved choice (logged `[vk] gpu: the port's saved choice "<sel>"`), in
  the forms `NXGLUE_GPU` takes; one that matches no usable device is logged (`[vk] gpu: the saved choice "<sel>" is not
  here ...: Auto`) and Auto is used. After the pick the row holds the picked device's value, or 0 when Auto chose.
  `gfxhost_menu_gpu_name(inst, v)` is what the port saves from its `apply`: `auto` for 0 or a value past the list, else
  the device's full `deviceName`, so the choice survives the devices being numbered differently.
- **Settings rows.** Rows made from the items of the lists given to `gfxhost_menu_add_settings`
  (normally the port's wrapped copies, §1.20), placed by `item.page` and sorted by `item.order` (ties: list order, then
  item order). Pages: those of `gfxhost_menu_set_pages` in its order, then pages the items name that were not listed,
  titled from the id (`hud_extra` -> `Hud extra`). The top list is Resume, the pages of `gfxhost_menu_add_page`, the
  settings pages, the library's legacy pages, Quit game; a page with no row is left out. Every draw reads the values,
  `state` and dynamic choices again, so a list that changes while the menu is up (a device unplugged) shows at the
  next feed. Per item: `state.available` 0 hides the row; an item whose audience is above the page's `max_audience`
  (default player) and at most its `advanced_audience` (default advanced; 3: debug rows too) is in the page's
  `Advanced >` sub-list (A opens it, B returns to the page), above that it is not shown. Values: BOOL Off / On; INT
  the fixed-point text (§1.20) with the unit; ENUM the choice's label; DYNENUM the current choice's label, or
  `(not here)` when the stored name is no current choice (footer `Saved: <name> (not here)`); STRING the text, read
  only; ACTION no value (A runs `set(id, 1)`). UTF-8 shows one `?` per character outside printable ASCII. A locked
  item (`state.locked`), a STRING and an unknown type are marked ` lock` and cannot change; the highlighted locked row
  gets a footer: `Locked: set by <OWNER>_<X>` for origin ENV (`<PORT>_<X>` for the port's own list), `Locked: set on
  the command line` for CLI, else the item's help. RESTART / REBUILD items get the gutter marks, the legend and the
  `Restart to apply` footer as legacy rows (Apply marks, above; no trailing `*` and no line `* applies at
  the next start` are gone). Left / right make a pending value as for legacy rows (ENUM and DYNENUM wrap, INT
  steps and clamps; the [video] `present_mode` item skips modes the surface does not offer and shows `Auto (<mode>)`
  and the Vsync lines, as the Vsync row); A stores it through `set(id, v, SETDESC_ORIGIN_MENU)` (A on a BOOL with
  nothing pending flips it), sets `GFXHOST_MENU_EV_CHANGED` and logs `[menu] <label> = <value>` (with
  ` (after a restart)` for RESTART items, ` (after a restart and a game code rebuild)` for REBUILD items and rows); a refused `set` logs `[menu] <label>: not changed (...)` and raises nothing.
  The callbacks run on the thread of `gfxhost_menu_pad` under the menu lock (lock order: menu, the port's config, the
  library). Adding the library's own list (owner `gfxhost`, section `video`) retires the legacy Render scale,
  Upscaler, Vsync and GPU rows and the HUD and overlay size rows; Game's dynamic resolution and the Controls rows stay.
- **Scrolling.** A page shows at most 24 rows and the top list 26 entries; past that it scrolls with the cursor
  and the title says which rows are shown (` (8-31 of 40)`). A settings page holds up to 64 rows (and as many in its
  Advanced list); `gfxhost_menu_add_page` keeps its 24-row, 12-page limits.
- **Deprecated.** `gfxhost_menu_add_page`, `gfxhost_menu_bind` and the `GFXHOST_MENU_ITEM_*` rows remain for ports not
  on the lists; they go with combo values 0..4 and the detector (design section 5.3) at a real break of `NXGLUE_ABI`.
- **Drawing.** While the menu is up, its rows are drawn centred after the HUD and before the port's overlay, at the
  HUD's text scale (smaller if the box would not fit), the cursor row highlighted. The text is built on the feeding
  thread and handed to the render thread as a copy under its own lock (a callback never holds up a present). Frames
  made by frame interpolation do not carry it. Closed: one load and branch per present.
- **Test seams.** `NXGLUE_DEBUG_SHOT=window_shot` takes a list (`build/window_<frame>.png` each); `tests/core/t_core_menu.c`
  drives the pure part (combos, masking, rows, navigation, text) with made-up pads and times;
  `tests/core/t_core_menu_settings.c` compares whole text snapshots with `tests/core/golden/menu_*.txt`
  (`MENU_GOLDEN_UPDATE=1` rewrites them) for the settings rows and checks COMBO_EXTERNAL.

### 1.18 BC decode on upload (`NXGLUE_BC_DECODE`)

- `NXGLUE_BC_DECODE` = `auto` (default; also unset or empty) | `force` | `off`; another value logs one `[vk]` line and
  acts as `auto`. Read once, at the first BC texture. Port flag yes, VK bit no (§1.14: a port with prefix `P` reads
  `P_BC_DECODE`).
- `auto`: a BC1-BC7 texture whose Vulkan format the device can't sample and copy into (no `textureCompressionBC`, or
  the format lacks `SAMPLED_IMAGE` / `TRANSFER_DST` with optimal tiling) is held decoded: RGBA8 (UNORM or SRGB as the
  texture) for BC1 / BC2 / BC3 / BC7, R8 for BC4, RG8 for BC5 (SNORM for the signed ones; signed RGTC2 follows
  `NXGLUE_DEBUG_TEST=bc5_unorm`), RGBA16F for BC6H (alpha 1). `force`: every BC texture, on any device (a test seam for BC GPUs).
  `off`: never (an unsupported BC format gets an RGBA8 image that is never filled).
- The guest's blocks are decoded on the CPU (`src/nvn/texdec.c`, bcdec) on every path that writes them: the texture
  upload from guest memory (each level, layer and 3D slice, pool-backed or not, its change detection unchanged), a copy
  from a buffer into the texture (block-aligned region, any level / layer), and texel copies between two decoded
  textures whose decoded texels have the same size. The ASTC LDR fallback (desktop GPUs) is the same mechanism.
- What the guest can tell: sampling gives the decoded values (§5.5 tolerances). A copy **from** a decoded texture to a
  buffer is skipped and logged (nothing re-encodes the blocks; the buffer keeps its contents), and so is a copy between
  a decoded texture and one whose texels don't match (blocks read as integer texels). Views of a decoded texture in
  another BC format use that format's decoded twin (an sRGB view of BC1).
- Cost: VRAM x8 for BC1, x2 for BC4 and BC5, x8 for BC6H, x4 for BC2 / BC3 / BC7; CPU time per upload, logged with
  the renderer stats as `[texdec]` (uploads, Mtexel, ms per format). No API or ABI change.
- BC1 / BC3 as ASTC 4×4 (`NXGLUE_DEBUG_TUNE=tex_direct`, 12-01, additive, no revision step): a BC1 or BC3 texture held decoded
  gets ASTC 4×4 blocks instead of RGBA8 texels where the device samples ASTC 4×4 (`textureCompressionASTC_LDR`, and
  `SAMPLED_IMAGE` + `TRANSFER_DST` for `ASTC_4x4_UNORM` and `_SRGB`): `auto` (default; unset or empty) only on a device
  without `textureCompressionBC`; `force` on every decoded BC1 / BC3 texture (a test seam, with `NXGLUE_BC_DECODE=force`);
  `off` RGBA8 as before. Read once; one `[vk] BC1 / BC3 -> ASTC 4x4:` line. Port flag yes. Each BC block becomes one ASTC
  block, no search (§5.5 tolerances); the image's format is `ASTC_4x4_UNORM` / `_SRGB`, its views of the same BC kind
  the ASTC twin, copies between two such images plain image copies; a copy from a buffer must be block-aligned (else
  skipped, counted). The decode pool's late mode (`NXGLUE_DEBUG_TUNE=texdec_async=late`) always lands these in the submission
  that queued them (an ASTC image can't be cleared). Image creation failing falls back to the RGBA8 decode. Cost:
  VRAM x2 of the BC1 blocks (x1 for BC3), a quarter of RGBA8's; `[texdec] ASTC 4x4 blocks from BC1 ...` counts the
  block paths.

### 1.19 System font lookup (`gfxhost_font.h`)

A port-side helper (`util/font.c`, in `libgfxhost_util.a` and `libgfxhost_port.a`) for ports whose guest asks for the
console's shared fonts. It has **its own header** with plain C types: no `Gfxhost*` struct of the other headers, no
`GfxhostResult`, no instance; outside `tests/abi/layout_*.h` (the layout generator
reads the four core headers only). The header and file are written to move unchanged into the shared system-services
library (`sys-host`). Tests: `tests/b2/t_font.c`.

| Call | Pre | Results | Notes |
|---|---|---|---|
| `gfxhost_font_find(q, out)` | `q->size >= sizeof *q`, `out->size >= sizeof *out` | `GFXHOST_FONT_OK`, `out` filled; `E_INVALID` (NULL, small size); `E_NOT_FOUND` only when even `q->bundled_path` is missing or not TrueType | Order: env file (any sfnt), console dump names in `fonts_dir` (`.bfttf` decoded, `.ttc` cut to one face), user font folders by file name, the OS's sans font, the bundled file. Steps 3, 4 and 5 take TrueType (`glyf`) outlines with a `cmap` only: a CFF font is skipped, never an error. Linux step 4: fontconfig through `dlopen` (`GfxhostFontQuery.fontconfig_lib` names the library; a failed load goes on to the folder walk), then `/usr/share/fonts`. macOS and Windows: the OS font folders by file name (no CoreText or DirectWrite). No logging: the port logs `out->source` and `out->path`. |
| `gfxhost_font_read(path, require_truetype, out)` | as above | `OK`; `E_NOT_FOUND` (no file); `E_BAD_FONT` (not a font, or CFF with `require_truetype`) | the port's second font (button glyphs) |
| `gfxhost_font_free(f)` | | | frees `data`, zeroes the struct, keeps `size` |
| `gfxhost_font_last_error()` | | the per-thread text of the last failure | |

### 1.20 Settings descriptors (`settings_desc.h` v1; `SETDESC_F_REBUILD`)

gfx-host
publishes its `[video]` list (`include/gfxhost_settings.h`, below) and the menu takes settings lists (§1.17).
`GfxhostSettingInfo` ends with the fields below.

**Minor step: settings format 1.1 (menu redesign stage 1, 11-28; revision number taken at landing).** `SetdescItem` gains
`player_help` (the player's text for the menu's description panel, at most 240 printable ASCII; NULL none: the menu shows
`help`), `cost` (`"gpu:N,cpu:N,vram:N[;note]"`, N 0..3; NULL: not measured) and `section` (the section id inside the page;
NULL none) at its end. `SETDESC_ITEM_V1_SIZE` is the v1 end: a consumer reads the three
only when `SETDESC_HAS(it, field)`, so a v1-size producer (an older port or library) shows no panel text. A producer that fills `SetdescItem` with positional initialisers adds the three (NULL) under
`-Wmissing-field-initializers`. gfx-host's `[video]` items carry them from `src/settings/settings.tsv` columns 15 to 17
(the one settings format, sys-host `docs/SETTINGS-FORMAT.md`).

**Files.** `settings_desc.h` (types, constants and macros; no functions; includes only `<stddef.h>` and
`<stdint.h>`) and `setdesc_conformance.h` (header-only checks, plain C11, also C++17): one file each, in the
framework's `shared/settings/` (framework CONTRACTS.md 5), read through `SETDESC_INC` (default `../../shared/settings`;
a build outside the monorepo sets it); the SDK bundle ships them once in `include/settings/`. No library holds a copy.
Libraries never include each other. The neutral prefix `Setdesc` / `SETDESC_` names no library. The include guard is
`SETTINGS_DESC_H_V1`, not `#pragma once`, because a port includes several identical copies in one translation unit.

**Model.** A library publishes one or more **lists**. Each list is one ini section (`owner`, `section`, optional
`variant` sub-section). It holds a constant array of **items** (pure data) and one set of callbacks shared by every
item in it. A library exports two calls named with its own prefix:
- `<lib>_settings_static(&count)` returns the **static lists**: items only, `ctx` and every callback NULL. They are
  valid without an instance, from load to process end, so `--list-settings` and ini parsing work before create.
- `<lib>_settings_lists(instance, out, cap, &n)` returns the **instance lists**: the same items, plus `ctx` and the
  callbacks.

**Layout and versions.**

| Rule | Text |
|---|---|
| Types | Structs hold fixed-width integers, pointers and `char` arrays only (no `long`, `bool`, enum or bit-field). Offsets depend only on the pointer size: pinned in `tests/setdesc/hdr_check.c` for P = 4 (ILP32) and P = 8 (LP64, LLP64). Sizes: item 80 / 120, list 64 / 112, state 24, choice 12 / 24, dynamic choice 212 |
| Size prefix | `SetdescItem`, `SetdescList` and `SetdescState` start with `size`, the producer's `sizeof` (for a state, the caller's). A size below `SETDESC_ITEM_V1_SIZE` / `_LIST_V1_SIZE` / `_STATE_V1_SIZE` is refused. A field appended after v1 is read only when `SETDESC_HAS(p, field)` holds |
| Stride | Items are walked by `item_stride` (the producer's `sizeof(SetdescItem)`) with `SETDESC_ITEM_AT(list, i)`, never by index. `item_stride >= SETDESC_ITEM_V1_SIZE`, a multiple of the pointer size, and each item's `size <= item_stride` |
| Fixed structs | `SetdescChoice` and `SetdescDynChoice` carry no size. Their layout is fixed for the whole of major version 1 |
| Minor step | Append fields to the end of item, list or state, or add a type, flag or origin value. `SETDESC_VERSION` stays 1. A consumer shows an unknown type read-only as text and ignores unknown flag bits. A producer sets only `SETDESC_F_KNOWN_V1` bits and types up to `SETDESC_TYPE_LAST_V1` of the header it was built with |
| Major step | A field changes meaning or moves: `SETDESC_VERSION` 2 and a new include guard. The aggregator skips a list whose `version` is not its own (`setdesc_conf_accepts` is the sample consumer) and logs one line; that library runs on its defaults and its own env names |

**Items.** `key`: lower_snake, unique within the list's section + variant. `env`: UPPER_SNAKE suffix `X` or NULL. The
library reads `<LIB>_<X>`, the port alias is `P_<X>` (`P_VK_<X>` with `SETDESC_F_VK_ALIAS`). `X` is unique across every
non-variant list a port aggregates, and it is present in the owner's `settings.tsv`. `label`: 1 to 26 printable ASCII
characters. `help`: one printable line of at most 200 characters. `page`: lower_snake, required except on ACTION items.
`unit`: NULL or at most 8 characters. `audience`: 1 to 3. `order`: a sort hint inside the page.

| Type | Value (`get` / `set`) | Text form (`get_text` gives it, `set_text` accepts it) | Table rules |
|---|---|---|---|
| BOOL | 0 / 1 | `0` / `1`; `set_text` may also accept `true` `false` `on` `off` | `def` 0 or 1 |
| INT | `min..max` in steps of `step` from `min`; an off-step value is out of range | scale 0 or 1: `%d`. Scale 10^k (k = 1..6): sign, integer part, `.`, exactly k decimals (80 at scale 100 = `0.80`, -5 = `-0.05`). `setdesc_conf_int_text` is the reference. The unit is not part of the text | `min <= max`, `step >= 1`, `def` in range and on a step |
| ENUM | a choice's `value` | the choice's `text`, `[a-z0-9][a-z0-9_.%:-]*` (`%` and `:` keep the v0.2.1 ini forms `75%` and `16:9` as they are) | 1 or more choices, values and texts unique, labels 1 to 16 printable ASCII, `def` is a choice |
| DYNENUM | the `value` of the current choice whose `text` equals the stored name, or -1 when none does (a missing device) | the stored name, saved by name. `set_text` keeps any name; `set(v)` picks the current choice with value v | `def_text` non-NULL (`""` = system default / auto) |
| STRING | `get` / `set` give `E_INVALID` (wrong type) | the text, UTF-8 | `def_text` non-NULL |
| ACTION | `get` gives 0. `set(id, 1)` runs it (stored as a request for the owner thread), any other value is `E_RANGE` | `get_text` gives `""`, `set_text` gives `E_INVALID` | `SETDESC_F_NO_PERSIST` set, `SETDESC_F_RESTART` not set |

**Strings.** Every `const char *` in items, choices and lists is static storage of the producer: never freed, never
changed. Dynamic names never travel as borrowed pointers. `choices()` fills the caller's `SetdescDynChoice` array
(label up to 47 bytes, text up to 159 bytes, both NUL-terminated, UTF-8 allowed). `get_text(id, buf, n)` returns the
full length without the NUL, like `snprintf`. It writes at most `n` bytes including the NUL, writes nothing when n is
0, and returns a negative result on error. `set_text` copies the text before it returns.

**Callbacks** (instance lists; `get`, `set`, `get_text`, `set_text` and `state` are required, `choices` is required when
any item is DYNENUM, `generation` is optional):

| Call | Threads | Results | Rules |
|---|---|---|---|
| `get(ctx, id, &v)` | any, any time after create | `OK`; `E_INVALID` (unknown id, NULL, STRING) | never blocks, no I/O, never calls the host table; returns the **stored** value (the one the ini will hold), not the one in effect |
| `set(ctx, id, v, origin)` | any; one call at a time per list (the aggregator serialises with its own lock) | `OK` (in effect now), `PENDING` (stored; applied later by the owner thread, or at restart), `E_RANGE` (out of range, off step, not a choice: nothing changed), `E_INVALID`, `E_LOCKED` | stores and returns. No device opening, swapchain rebuild or SDL call inside. A failed later apply never bounces back into `set` |
| `get_text`, `set_text` | as `get` / `set` | as above, `E_RANGE` for an unparsable text or unknown choice | `set_text(get_text())` changes nothing |
| `state(ctx, id, &s)` | as `get` | `OK`; `E_INVALID` (unknown id, NULL, `s->size` below the v1 size) | the library fills `locked`, `pending` (stored differs from in effect), `available` (0 = hide the row), `reserved` = 0; it writes at most `s->size` bytes. The aggregator's wrapper fills `origin` and ORs in its env / command-line lock |
| `choices(ctx, id, out, cap, &n)` | as `get` | `OK` with `*n` = the full count and `min(cap, *n)` entries written; `E_INVALID` (not DYNENUM, `n` NULL, `out` NULL with `cap` > 0) | `cap` 0 asks for the count |
| `generation(ctx)` | as `get` | a number | changes when choices, availability or the list set changed; otherwise the same on every call |

Further rules (design section 2.6):
- **Live apply belongs to the owning thread.** gfx-host applies at the next present, sys-host on its audio thread,
  input-host at its next poll. A RESTART item never applies live: `state.pending` is 1 while the stored value differs
  from the value in effect, and 0 again once they match.
- **Rebuild items (a minor step).** `SETDESC_F_REBUILD` (bit 6; `SETDESC_F_KNOWN_V1` is 0x7f) marks an item that
  takes effect only after the port rebuilds (re-lifts) its game code at the next start. It is always set together
  with `SETDESC_F_RESTART` (`setdesc_conformance.h` refuses it alone), so the pending rules above and any consumer
  that does not know the bit treat it as a restart item. `--list-settings` shows it as `rebuild`. No library list has
  one today: the flag is for a port's own lists (lifter / code-generation settings).
- **Raw environment items (a minor step).** `SETDESC_F_RAW_ENV` (bit 8; `SETDESC_F_KNOWN_V1` is 0x1ff) marks a
  `SETDESC_STRING` item with `SETDESC_F_NO_PERSIST` whose environment value the aggregator hands out whole: the stored text
  is limited to 256 bytes (`CFG_TEXT_SIZE`), and a longer environment value used to be refused ("is not a value of ...:
  ignored"), which dropped every scripted input route (1-16 KB). With the flag the env value is kept as is and
  `cfg_env()` returns it; the menu, the ini and `--list-settings` see the stored (cut) text. A consumer that does not know
  the bit behaves as before.
- **Text items.** `SETDESC_F_TEXT_EDIT` (bit 9; `SETDESC_F_KNOWN_V1` is 0x3ff) marks a
  `SETDESC_STRING` item the player types: A on it opens the on-screen keyboard (§1.36) on the current text (`max`:
  the most characters, 0 = 64; the item label as the title); OK goes through the list's `set_text` with ORIGIN_MENU
  (EV_CHANGED, the ini keeps it), a cancelled keyboard changes nothing; left / right do nothing; Restore defaults puts
  `def_text` back. A STRING item without the bit stays read-only. First user: sys-host `user_name` (Player name). A
  consumer that does not know the bit shows the item read-only, as before.
- **Changes that start in the library** (hotplug, a capture ending) raise `generation`. The library then uses its
  existing optional host entry (input-host `settings_dirty`), which only sets a flag in the port. There are no
  callbacks into the aggregator during `set`.
- **Lock order:** menu lock, then the aggregator's lock, then a library's internal lock. A library never holds its
  internal lock while it calls its host table.
- **Saving is the port's job,** never done inside `set`: at menu close, at quit, and at most every 2 s while the menu
  is open, written as a temp file plus rename. Before create, values go in through each library's create-time path,
  not through `set`.
- **Precedence per item:** default < port default (`SETDESC_F_PORT_DEFAULT`) < ini (menu changes land here) < env
  (`<LIB>_<X>` over `P_<X>` over old aliases) < command line. An env- or command-line-set value is locked in the menu
  and never written to the ini: the save keeps the ini's own value.
- **No aggregator:** a library works without any descriptor call. It applies its defaults and its own env names, as
  it does today.

**gfx-host's lists.** `gfxhost_settings_static(&count)` gives one list (`owner` "gfxhost", `section` "video",
no variant), items only. `gfxhost_settings_lists(inst, out, cap, &n)` gives the same list with callbacks (`OK`;
`E_INVALID` for `n` NULL or `out` NULL with `cap` > 0; `cap` 0 asks for the count). One set of values per process, as
the menu and the HUD; `inst` may be NULL. The items are generated from `src/settings/settings.tsv`: every row with an
audience is one item (columns audience, key, page:order, apply, label, choices; `tools/gen_settings.sh items` writes
`src/nvn/settings_items.inc`; ids are 1.. in name order, stable within a build, never saved: the key is the stable
name). `make settings-check` fails when a menu row breaks the column rules (key lower_snake and unique, page
`<id>:<order>`, apply `live` / `restart` plus `legacy` / `nopersist` / `bench`, label 1 to 26 printable ASCII, choices
`text|value|label[|aliases]` with labels of at most 16 and the default among them), when a row without an audience
has any menu column set, when a live item has no handler in `src/nvn/settings_video.c` (its `live-keys` list) or a
handler has no live row, and when a generated file is stale. `GfxhostSettingInfo` gains `audience`, `item_flags`,
`key` and `page` (appended; walk `gfxhost_util_setting_info` by the entries' `size`).

| Key (env) | Type | Page, audience | Apply | Values (text: label) | In the library |
|---|---|---|---|---|---|
| `resolution` (`NXGLUE_RESOLUTION`, new; values §1.29) | ENUM, legacy | display, player, label `Resolution` | live | `auto` 14 (the device default; the core reads it resolved: Console on integrated GPUs and before the device is known, Match display on discrete ones; the menu shows "Auto (Console)" / "Auto (Match display)"), `console` 13, `display` 0 (Match display; alias `match` from the environment / menu), `75%` 10, `50%` 12, `25%` 11, `540p` 0x1000+540, `720p`, `1080p` (alias `1x`, `1`), `1440p`, `2160p` (`2x`), `3240p` (`3x`), `4320p` (`4x`..`8x`, `4`..`8`), `dynamic` 9. Default: `auto` (the writer stores `auto` for players who have not chosen). From the ini or a port default, the v0.2.x forms `match` / `1x`..`8x` are migrated once (§1.29; a plain `match` becomes `auto`) | `gfxhost__option(GFXHOST_OPT_RES_MODE)`, read each frame by output_scale.c / hud.c |
| `scene_drop` (`NXGLUE_SCENE_DROP`) | ENUM | display, advanced, label `Heavy scene size` | live | `follow` 0, `off` 1 (default off since 12-04; presets: low, balanced follow; game, high, ultra off) | read by `gfxhost_game_size_pick` (§1.29) |
| `sharpness` (`NXGLUE_SHARPNESS`, sharpness rows) | ENUM | display, player, label `Sharpness` (after the upscaler rows) | live | `auto` 0 (default), `off` 1, `low` 2, `medium` 3, `high` 4 | the game image's upscale (the whole frame with the scene / UI split off; the scene's in-frame upscale with it on): auto = as before (FSR 1 RCAS 0.2 stops, Arm ASR / FSR 3.1 sharpness 0.2, none for SGSR2 / bilinear / native size); off = none; low / medium / high = RCAS 1.0 / 0.5 / 0 stops on every path, native size included (Arm ASR / FSR 3.1: their own sharpness 1 - stops / 2, never a second pass); `[post] sharpness <v>` line on change |
| `ui_sharpness` (`NXGLUE_UI_SHARPNESS`, sharpness rows) | ENUM | display, player, label `UI sharpness`; available when the window image has 1440 lines or more (1440p, 1600p, 2160p; hidden below); it acts only where the UI image is below the window size (none at the window's size) | live | as `sharpness` | with the split on: the upscale of the image holding the UI to the window (none at the window's size; no native-size pass); auto = as before (FSR 1 RCAS 0.2 stops, none with bilinear); split off: unused, `sharpness` applies |
| `upscaler` (`NXGLUE_UPSCALER`, new) | ENUM, legacy | display, player | live | `bilinear` 0, `fsr1` 2 (`metalfx`, `sharp`, `fsr` read as fsr1), `gsr1` 3 (Snapdragon GSR 1, one pass, in FSR 1's place at the present, the in-frame upscale and the fused input upscale; Sharpness auto / off = its own sharpen only, low / medium / high = one RCAS pass after it; library-internal value, the port option list is unchanged); default fsr1 | `GFXHOST_OPT_UPSCALER`, exec.c |
| `antialias` (`NXGLUE_ANTIALIAS`, new) | ENUM, legacy | display, player | live | `off` 0, `smaa` 1 | `GFXHOST_OPT_ANTIALIAS`, exec.c |
| `dither` (`NXGLUE_DITHER`, 12-01, additive) | ENUM | display, player, label `Dithering` | live | `off` 0 (default: as before), `on` 1 (blue-noise dither at the final quantisation: the present into an 8/10-bit UNORM window image, the HDR encode in place of its ordered dither), `deband` 2 (a deband on the image as shown, folded into the present (deband-opt 12-04: no pass; radius 24), then the dither), `grain` 3 (deband-opt 12-04: a triangular blue-noise grain in place of the dither, a few steps at black, less in the lights; the HDR encode as `on`) | `gfxhost__sv_dither`, exec_present.c, device.c |
| `present_mode` (`NXGLUE_PRESENT`, VK alias) | ENUM, legacy | display, player | live | `auto` 4, `fifo` 2 On, `fifo_relaxed` 3 Adaptive, `mailbox` 1 Fast, `immediate` 0 Off (the §1.17 aliases) | `set` stores `gfxhost__present_want`: a new swapchain at the next frame (the Vsync row's path) |
| `gpu` (`NXGLUE_GPU`) | DYNENUM, legacy, restart | display, player | restart | choice 0 Auto (text `""`; `set_text("auto")` stores `""`), k = device k by its full `deviceName`, label the short name | before the device is made the stored name is the pick's choice (it wins over `gfxhost_menu_gpu_saved`); after it, `pending` while the stored name is neither the choice the pick used nor the picked device's name; `available` 0 with fewer than two devices; `generation` changes when the device list arrives |
| `render_skip` (`NXGLUE_RENDER_SKIP`, new, next revision) | ENUM | display, player | live | `off` 0, `safe` 1, `fast` 2; default off, a port default may set it | read by the frame skip at each present (vulkan/frameskip_exec.h): with `fps_cap` 30 or less, one tick in floor(60 / cap) drawn and presented (30 -> 2, 20 -> 3, 15 -> 4, at most 4; a cap above 30, e.g. 40 or 45, or none: nothing skipped, so the presented rate is never below the cap), the game keeps its tick rate; safe strict, fast small history targets one drawn tick old; refused with frame interpolation on (`[frameskip] render skip refused`); debug overrides `NXGLUE_DEBUG_TEST=frameskip`, `_LAG_PX` |
| `hud`, `hud_size`, `hud_corner` (`NXGLUE_HUD`, `_HUD_SIZE`, `_HUD_CORNER`) | ENUM | debug, player | live | §1.16 (`off` `fps` `frametime` `full`; `small` `medium` `large`; `top-left` `top-right` `bottom-left` `bottom-right`) | the HUD's level, size and corner, as the Debug rows |
| `fullscreen` (`NXGLUE_FULLSCREEN`) | BOOL | display, player | restart | `1` on (default), `0` a window | stored only, as `bc_decode`: the window is the port's, which reads the stored value (its aggregator's `video.fullscreen`, or the list's `get`) before it opens the window; its own window / hidden switches still win; `pending` while it differs from the value read at start |
| `bc_decode` (`NXGLUE_BC_DECODE`) | ENUM | display, advanced | restart | `auto`, `force` Always, `off` Never | stored only: the port's ini holds it and hands it in as `NXGLUE_BC_DECODE` at the next start; `pending` while it differs from the value read at start |
| `hud_game_thread` (`NXGLUE_HUD_GAME_THREAD`) | STRING | debug, debug | restart | text | as `bc_decode` |
| `aniso` (`NXGLUE_ANISO`) | ENUM | display, player | restart | `game` 0 (default), `off` 1, `2x` 2, `4x` 4, `8x` 8, `16x` 16 | as `bc_decode`; textures.c applies it where a sampler descriptor becomes a VkSampler (linear, mipmapped, non-compare samplers only; clamped to maxSamplerAnisotropy) |
| `lod_bias` (`NXGLUE_LOD_BIAS`) | ENUM | display, advanced | restart | `sharper` -4 (-1), `sharp` -2 (-0.5), `0` 0 Game (default), `soft` 2 (+0.5), `softer` 4 (+1) | as `aniso` (the same samplers; clamped to maxSamplerLodBias) |
| `shadow_scale` (`NXGLUE_SHADOW_SCALE`) | ENUM | display, advanced | restart | `0.5` 1 Half, `1` 0 Game (default), `2` 2 Double | as `bc_decode`; textures.c: power-of-two depth render targets >= 1024 (or `NXGLUE_DEBUG_TEST=shadow_targets`) in their own scale group |

- **Render scale, upscaler, anti-aliasing change owner.** Until a port calls `gfxhost_settings_lists` the core reads
  them from the port (`GfxhostHost.option`, as in v0.2.1). After the first call, or when the library's own
  `GFXHOST_<X>` is set, `gfxhost__option` returns the list's stored value for `GFXHOST_OPT_RES_MODE`, `_UPSCALER` and
  `_ANTIALIAS` instead (logged once: `[settings] the port uses the settings lists: ...`). Other options are the port's.
- **Environment.** The library reads its `GFXHOST_<X>` names once, at the first list, menu or option use (never inside a
  callback). A set one is the stored value, `state.locked` 1 and `state.origin` `ENV` (a library may report `ENV` for its
  own names; the aggregator overwrites `origin`); `set` / `set_text` with origin below `ENV` give `E_LOCKED`, with `ENV`
  or `CLI` they are accepted (the aggregator's own resolution). A value that is not one of the item's forms is logged
  and the default used, unlocked.
- **Results.** `set` / `set_text` give `PENDING` for every stored value (live ones are applied by the present path at
  the next frame), `E_RANGE` for a value or text that is not a choice / alias, a name of 160 bytes or more.
- **Not in the list**, because the library does not hold the behaviour (VERIFIED by reading the core, 2026-11-13):
  `deband` (no such code in gfx-host), `frame_interp` and `aspect` (no such code in gfx-host). They stay port items. `fullscreen` is a
  stored item (the table above): the port keeps the window and drops its own `fullscreen` row.
- **Legacy flat keys.** `resolution`, `upscaler`, `antialias`, `present_mode` and `gpu` carry `SETDESC_F_LEGACY_FLAT`
  with the v0.2.1 value forms. The v0.2.1 `show_fps = 1` is read by the port's aggregator as `hud = fps` (an alias row
  of the port, not a library key) and written as `hud`.

**Ini sections.** One section per list (`[video]` gfx-host, `[input]` input-host, `[audio]` and `[system]` sys-host,
`[net]`, `[game]` port). A variant is a sub-section (`[input.pad.serial:ABCD]`). A key before any section header
matches the items flagged `SETDESC_F_LEGACY_FLAT`. Unknown sections and keys are kept and written back unchanged.

**Tests.** `make test-setdesc` runs `tests/setdesc/t_setdesc.c`: the conformance header on a fake list with every
type, a restart item, a deferred live apply and a slow fake device behind the owner tick, then broken variants (table,
callbacks, static list, slow `set`, clashes between lists) that each check must catch. It also runs the threads case
under TSan, `make setdesc-hdr-check` (C11 and C++17, `-Wall -Wextra -Werror`, x86_64, aarch64, ILP32 armhf and i686,
Windows LLP64, Apple arm64, two copies in one translation unit, layout pins) and `make vendor-check`.
`make test-setdesc-a64` runs the unit test under qemu-aarch64. Each library runs `setdesc_conf_list(static, instance,
opts)` on every list it publishes, on a fresh instance (the checks change values and put them back). It runs
`setdesc_conf_threads` under TSan, and `setdesc_conf_lists` over the lists one port aggregates (the port's
`config-check`). A failing check prints `setdesc-conf: FAIL <name> <owner>/<section> item <id> (<key>): <what>`.

### 1.21 The setup / loading screen (`gfxhost_setup.h`)

Before the game boots a port may hand the library its dump check, its install-time build and its window, and the
library shows a screen only when the game cannot start. The library draws plain text rows with the debug HUD's text box (the in-game
menu's font and scale, centred on a plain background) into the port's window; there is no ImGui and no port drawing.
The library's text is generic: the game's name, title id, version, romfs size, data folder, layout lines and log path
are the port's (`GfxhostSetupPort`).

- **`gfxhost_setup_check(inst, port, out)`** runs `port->check` once (out zeroed, size set) and returns the state the
  result gives: `GFXHOST_SETUP_MISSING` if any `dump` bit is set, else `NEED_BUILD` (code missing or stale and
  `port->build` set) or `NO_BUILDER` (no build hook), else `READY`. A port of a wrong size or without `check`: `QUIT`.
  No window, no frame.
- **`gfxhost_setup_run(inst, port)`** (main thread, before the game's first thread; never while the game runs):
  the check. `READY`: returns `READY` at once; `open_window`, `poll` and `on_state` are not called and no frame is
  presented (state (d): the normal start is unchanged). Otherwise `open_window` runs once and the screen loops at
  about 30 frames a second (`poll`, then the input, then one frame) until it returns `READY` (the game can start in
  the open window) or `QUIT` (the player quit or the window closed: the port ends without the game). A port without
  `open_window` or `poll`: `QUIT`, nothing called.
- **States and moves.** `on_state(ctx, s)` runs at every entry (the same state again after Check again too):

  | from | event | to |
  |---|---|---|
  | (start) | check | READY (return, no screen), MISSING, NEED_BUILD, NO_BUILDER |
  | MISSING, NO_BUILDER | Check again (or MISSING's own check every 5 s, unless `GFXHOST_SETUP_F_NO_RESCAN`) | the check's state; READY returns |
  | NEED_BUILD | (at once) | BUILDING: `port->build` starts on a library thread |
  | BUILDING | the hook returns non-zero | FAILED (`why` and the log's last line shown, `log_path` named) |
  | BUILDING | the hook returns 0 | the check again: READY returns; MISSING / NO_BUILDER as checked; still NEED_BUILD: FAILED ("the build finished, but the game code is still missing or stale": never a build loop) |
  | FAILED | Try the build again | the check again; NEED_BUILD builds again |
  | any | Quit, Back + Start, Esc, the window closed (`in->closed`) | QUIT (returns) |

  A build still running at QUIT is left to the process's end (the hook has no cancel). Only one build runs at a time.
- **Input.** `poll` gets an `GfxhostSetupInput` zeroed but `size`; the port ORs every controller's buttons into
  `pad.buttons` (the menu's `GFXHOST_PAD_*` bits), puts one left stick in `pad.lx/ly` and the keys pressed since the
  last poll in `keys`. Edges only: a button held over several polls acts once. D-pad / stick up and down move the
  cursor, EAST (Switch A) runs the cursor's row, L3 + R3 or Guide shows or hides the paths view (the whole data
  folder and log paths, wrapped, nothing cut), SOUTH (Switch B) closes it, Back + Start quits. Keys: arrows, Enter /
  Space select, R / F5 Check again (Try again on the error screen), P / Tab paths, Backspace back, Esc / Q quit. The
  build screen has no rows (A never stops a build): Back + Start or Esc quits.
- **Rows.** MISSING / NO_BUILDER: Check again, Show the full folder paths, Quit. FAILED: Try the build again, Show
  the full folder paths, Quit. Paths view: Back. Every screen is at most 30 rows of at most 60 characters, so at 720p
  it is drawn at the menu's scale 2 (16 x 18 pixel cells); a smaller window steps the scale down.
- **Build progress.** `io->progress(io, done, total, permille, step)` from any thread at any time during the build:
  the screen shows "Building game code... done/total" (units; total 0: no count), a bar and percentage from permille
  (0..1000; below 0: from done / total; neither: no bar), the step text, the elapsed time and the last line of
  `log_path` (read every 0.5 s).
- **Observability.** `[setup] check: <state> (dump bits, code, title, version, romfs bytes, note)`, `[setup] screen:
  <state>` at each entry, the whole screen as `[setup] |` lines (the cursor row marked `*`) whenever the state, the
  paths view or the cursor changes, `[setup] building done/total: step (s)` when the step changes or every 5 s,
  `[setup] build done|FAILED after N s`. Test hooks (user-only settings): `NXGLUE_DEBUG_SCRIPT=setup_script=<ms>:<action>,...`
  (time since the screen came up; up, down, select, retry, paths, back, quit, or the pad buttons a, b, l3r3) and
  `NXGLUE_DEBUG_SHOT=setup_shots=<folder>` (the 10th frame of each new screen as `setup-NN-<state>[-paths].png`, through the
  port's PNG writer).
- **Tests.** `tests/core/t_core_setup.c` (in `make test-core`): the state from each check, the text of every state
  (fits 720p, names the port's facts), input edges and chords, the script parser, and the run loop against a fake
  port (ready opens no window; missing then quit; missing then Check again with the files there; a build with
  progress; a failing build then Try again; a passing build the check disagrees with; no build hook; a closed window;
  a port without its callbacks).
- **The dump check** is the port's: the screen does not read the game files. sys-host's dump helper (proposal
  `prop/main/dump-check`) answers the exefs / romfs / title id / build id / size part for ports that link it.

### 1.22 Frame rate: the game's interval and the fps_target pacer (`gfxhost_entry.h`)

One call, one struct, and the game-interval call as a contract.

- **`gfxhost_game_present_interval(inst)`** (any thread) returns the present interval the game last set
  (`nvnWindowInitialize`'s builder value, then each `nvnWindowSetPresentInterval`): 1 = 60 fps, 2 = 30 fps in
  vsyncs of the Switch's 60 Hz display; 0 before the game set one. Reading it changes nothing.
- **`gfxhost_frame_rate_declare(inst, fr)`** (main thread, once, before the game's first present) copies the port's
  declaration `GfxhostFrameRate {size, timing_class, flags, fps_max}` (read by size). Without it, or without
  `GFXHOST_FR_LIBRARY_PACES` in `flags`, the library does not pace (the port's own pacing) and the
  `[video]` list's `fps_target` item reports `available = 0` (hidden in the menu).
- **One frame-rate row** (S2L F1c: the Frame rate cap row merged into it; a saved `fps_cap` is read as `fps_target`
  through core/port/config's migration row). Where the library paces a `TIME` / `MIXED` port, `fps_target` is the
  pacer's rate. Everywhere else (no declaration, or `FIXED` / `UNKNOWN`) its fixed rates (30, 40, 45, 60, 120) cap
  the presents (the present sleeps before the window image is acquired so that presents are at least 1/n s apart,
  `[vk] frame rate cap: n fps`; `render_skip` follows that rate) and `native` / `unlocked` are not offered.
- **Timing class** (`GFXHOST_TIMING_*`): `TIME` (the game steps by measured time) and `MIXED` (the port vouches its
  hooks keep game time in every mode) allow any rate; `FIXED` and `UNKNOWN` allow native only and the `fps_target`
  item is hidden (`available = 0`; the library still paces at native, or by auto's ladder with `CATCHUP`). `GFXHOST_FR_CATCHUP` (the port runs extra ticks when frames are
  slow) lets auto go below native for `FIXED` / `UNKNOWN`, unless the port value `GFXHOST_FPS_NATIVE_FLOOR=1` (profile
  `[nvn] FPS_NATIVE_FLOOR`) keeps auto at native: the clock then keeps game speed at whatever rate the frames reach.
  `fps_max` (0: none) caps every rate above native.
- **Catch-up driver**: `gfxhost_catchup_allowed(inst)` (gfxhost_entry.h; game thread, once per loop;
  core/rt's `nxrt_catchup_install` calls it) answers whether a port's catch-up clock may run extra game ticks now: false
  while render skip (the `render_skip` row, or the `NXGLUE_DEBUG_TEST=frameskip` debug override) or the bench uncap is in effect,
  read from the library's own settings, with one `[catchup] extra game ticks off: <why>` / `allowed` line on each change.
  Its first call adds `GFXHOST_FR_CATCHUP` to the declaration (now and at every later declare); auto's ladder goes below
  native for it only while the answer is true.
- **Where the wait is.** Once per present on the game's presenting thread, after the present is queued and before
  the port's `GfxhostHost.frame_end`; it sleeps through `GfxhostHost.sleep_until_ns`. The wait is to a deadline one
  period after the previous one; a frame late by a whole period starts the deadlines over (no catching up).
  Where the library does not pace, the fixed rates cap the presents instead (see "One frame-rate row").
- **Targets** (`fps_target`, live; env `NXGLUE_FPS_TARGET`, port default allowed, default `auto`):
  - `native`: 60 / the game's interval (clamped to 1..4; 0 counts as 1), following each change.
  - `30`, `40`, `45`, `60`, `120`: that rate for `TIME` / `MIXED`, at most the refresh R (a stored rate above R
    runs at R); native otherwise. The menu offers a fixed rate only while it is at most R (once R is known; while it
    is not known, every rate); auto, native and unlocked always.
  - `unlocked`: `TIME` / `MIXED` only: no wait but a 2 ms floor (at most 500 presents a second); native otherwise.
  - `auto`: a ladder of rates, highest first. The top is the display's refresh R (the port window's `refresh_hz`,
    60 when unknown, `NXGLUE_DEBUG_FACT=refresh_hz` for tests) for `TIME` / `MIXED` (capped by `fps_max`), native for the
    others. The floor is 20 fps where the class or `CATCHUP` allows below native, else native. Without VRR the rungs
    are R/k (k = 1, 2, ...) inside top..floor, with a cap between two divisors as its own top rung; with VRR
    (`NXGLUE_DEBUG_TUNE=vrr=on`, or `auto` = the output reports VRR active: Linux DRM `vrr_capable` + the CRTC's `VRR_ENABLED` read with GET ioctls only, EDID range; re-checked every 30 frames with the refresh poll; elsewhere off; the top is then min(refresh, panel max) - 3 Hz and there is no VRR rung under the range minimum when it has no LFC; the Frame rate row's footer line names the source) the top is R - 3 Hz and each rung is about 0.8x the one
    above. Native is inserted where it falls between two rungs. Auto starts at the top rung.
  - **Only under Adaptive performance (§1.33).** With `adaptive = off` auto stays at its top rung and never
    steps. With a Favor mode the rules below find the frames that need a step, and the arbiter
    decides whether this lever or the render scale moves (a step it refuses starts the two windows over).
  - **Step down** one rung after two 1 s windows in a row in which over a quarter of the frames were late (a
    frame's own time, from the end of the previous wait to this present, over 1.1 periods of the current rung).
  - **Step up** one rung after a stable spell at the current rung: every frame's own time counted against 0.85 of
    the higher rung's period, under 5% over (more and the spell starts over), for 10 s; a step up followed by a
    step down within 30 s doubles the spell (at most 5 min); a step up that holds 30 s puts it back to 10 s.
  - **Fast step up** one rung when the frames fit the higher rung with wide room: under 5% of them over half its
    period for 2 s (logged `[fps] auto: 30 -> 60 fps (fast: ...)`). A fast step that falls back within 30 s blocks
    the fast path for one (doubled) spell, so it cannot flap.
  - Each step is logged once (`[fps] auto: 144 -> 72 fps (...)`), and so is each new ladder (`[fps] fps_target ...`:
    refresh, VRR, native, class, rungs). A change of refresh, VRR, native or setting rebuilds the ladder; auto then
    keeps the rung it was on, or the next lower one.
- **Bench unlock ("we don't need real physics for playability in a scripted bench").**
  `NXGLUE_BENCH=uncap` (also `uncap:<hz>`, `uncap:immediate`: sys-host's vsync timer rate), read through the host setting
  lookup (the process environment; never a menu row, a saved setting or a port default; unset or `off` = off), is a
  measurement mode: the game runs **faster than real time**.
  For EVERY timing class and every `fps_target` value: the pacer above returns no wait and has no 2 ms
  floor; the present cap's wait returns at once; the instance API's `FIXED` pacer (`gfxhost__frame_pace`, its
  display-clock tick wait included) does not wait; the present mode is `IMMEDIATE` ahead of `NXGLUE_PRESENT`, the
  Vsync row and frame generation (the surface's fallback when it is not offered, as for any wish). Not touched: the
  game's own clock queries (wall-clock time stays real), the swapchain's acquire (it blocks only when the GPU is
  behind). The port's vsync timer thread (sys-host plat, `syshost_plat_thread_realtime`: the timer that signals the
  game's `nn::vi` vsync event) ticks at `<hz>` (default 1000; `immediate`: no wait), and sys-host logs
  `[bench] uncap vsync-event: ...`. It is announced once (`[bench] NXGLUE_BENCH=uncap: ...`), on every
  statistics line (`... [bench-unlock: faster than real time]`) and on the HUD's first line (`BENCH UNLOCK`).
  Figures taken with it are labelled uncapped (faster than real time) and never compared with real-time runs.
  Off, each call site costs one cached-int branch; no profile key. `NXGLUE_BENCH=unlocked` keeps real-time pacing but
  lets `fps_target` unlocked release a fixed-step port too (its game then runs faster than real time; the 2 ms floor
  stays): the bench profiles' real-time runs.
- **Menu text** (menu only; the static choice labels stay): `Auto (144 Hz)` at the refresh, `Auto (72 of 144 Hz)`
  on a lower rung (`, VRR` with VRR), `Native (30)` with the game's rate; before the first present, the plain label.


- **Hidden-folders toggle (additive).** `GFXHOST_SCREEN_EV_HIDDEN` (10) is the pad's Select
  (`GFXHOST_PAD_BACK`) pressed alone, or `GFXHOST_SCREEN_KEY_HIDDEN` (0x4000, suggested H / F4); with Start held Select is
  the quit chord and gives no HIDDEN. The picker's page says what it does (footer `Select: hidden on/off`), the state is the
  engine's (sys-host `SyshostSetupCfg.show_hidden` / `hidden_changed`). Event order: QUIT, DETAILS, TEXT, BACK, X, Y,
  HIDDEN, ACTIVATE / CHANGE, MOVE. A caller that never maps it is unchanged.

### 1.28 Device memory facts (`gfxhost_device_memory`)

One call and one struct, declared identically in `gfxhost_next.h` and `gfxhost_entry.h` (so in the core entry
`gfxhost.h`; the struct under the guard `GFXHOST_DEVICE_MEMORY_DEFINED`, whichever header comes first). One body
(`src/nvn/devmem.c`).

- **`uint32_t gfxhost_device_memory(inst, GfxhostDeviceMemory *out)`** (any thread; `inst` may be NULL in the
  core). `GfxhostDeviceMemory {size, discrete, integrated, reserved0, device_local_bytes}`. Returns 1 and fills `out`
  once the device exists (the device_created event); 0 with `out` zeroed before that, with a too-small `out->size`
  (less than through `device_local_bytes`), or in the B2 library (no such fact yet). Fields past `out->size` are not written.
- `device_local_bytes` is the largest `VK_MEMORY_HEAP_DEVICE_LOCAL_BIT` heap. On an integrated GPU that heap is system
  RAM (GTT-sized), so a VRAM threshold must require `discrete`.
- The library logs `[vk] device memory: ...` once at device creation.

### 1.23 On-screen notices (toasts) (`gfxhost_toast.h`, `host_notice.h` v1)

The calls are built into the core (`libgfxhost.a` /
`libgfxhost.so.0`); the B2 library does not have them.

- **Who posts, who draws.** The library owns the overlay, so it owns the queue and the drawing. The port posts with
  `gfxhost_toast_post`. sys-host, input-host and net-host never link gfx-host (the menu-rows pattern: the port wires
  the libraries together): they carry a byte-identical copy of `include/host_notice.h` (vendored,
  `tools/vendored.sha256`), keep a `HostNoticeSink` the port hands them at start
  (`gfxhost_toast_sink` fills one: a context and a `post` callback) and post through `HOSTNOTICE_POST(sink, &n)`,
  which is `HOSTNOTICE_SUPPRESSED` with no sink. Each library's sink setter is that library's own (later) step.
- **A notice** (`HostNotice`, read by `size`): `severity` INFO / WARN / ERROR (the box colour: dim black, dark amber,
  dark red; a larger value counts as ERROR); `key` (required, at most 47 bytes, lower_snake words joined by `.`,
  e.g. `adaptive.cpu_limited`, `input.pad_connected`): the kind, for the merge, ONCE, the interval and the strings;
  `text` (English fallback) and optional `detail` (a second, indented line); `arg` replaces each `{0}` in both;
  `duration_ms` (0: 4000) on screen, counted from the first frame that draws it; `interval_ms` (0: 10000);
  `flags` `HOSTNOTICE_ONCE`. Text and detail are cut at 56 characters; the font draws printable ASCII, so each
  other UTF-8 character shows as `?` and a control character as a space.
- **Strings by key.** `gfxhost_toast_strings(inst, lookup, ctx)`: the port's lookup is asked for `<key>` and
  `<key>.detail` on the posting thread, outside the library's lock (it may take its own locks); its result wins over
  the post's text / detail. A post with no text and no string is `HOSTNOTICE_E_INVALID`.
- **Rules, in this order, for a post of key K** (results: `HOSTNOTICE_OK` 0, `HOSTNOTICE_SUPPRESSED` 1 (not an
  error), `HOSTNOTICE_E_INVALID` 0x100):
  1. K was posted with ONCE before in this process: suppressed (`once`), also once it has gone. An ERROR is exempt: its ONCE flag is ignored, so an error is never once-per-session.
  2. K is on screen or waiting: merged (OK): the newest text (and detail, when the post has one), the higher
     severity, the count + 1 (drawn `text (x2)`), and on screen its time starts again. For an ERROR this is the
     dedupe: the same key never shows twice, it counts.
  3. K went away less than `interval_ms` ago: suppressed (`interval`). ERROR is exempt: it shows again at once.
  4. The rate limit, over all keys: a bucket of 6, one more every 5 s; ERROR is not limited and does not draw on the
     bucket: suppressed (`rate`).
  5. Two stacks on screen, each with its own limit: up to 3 INFO / WARN (`GFXHOST_TOAST_OTHERS`) and up to 5
     ERROR (`GFXHOST_TOAST_ERRORS`; 5 different keys), 8 in all (`GFXHOST_TOAST_VISIBLE`). Within a stack the oldest is
     farthest from the corner and the newest nearest; the errors are nearest the corner. The rest wait in order
     (16 places, so 5 errors + 3 others on screen leave room for 8 more of each kind: an error waits only for an
     error place, and a full stack of one kind never holds the other kind back). With 16 waiting, the oldest
     waiting one of the lowest severity gives way, if that severity is not above the new one's; else suppressed
     (`full`).
  The library remembers 64 keys (ONCE and the interval); when full it forgets the oldest plain key that is not up.
- **Placement**: the port's choice, not a player setting. `gfxhost_toast_mode(inst, flags)` takes, with
  `GFXHOST_TOAST_EXTERNAL`, the corner bits `GFXHOST_TOAST_TOP` and `GFXHOST_TOAST_RIGHT`: 0 (the default) is
  bottom-left, RIGHT bottom-right, TOP top-left, TOP | RIGHT top-right (no new call: the mode call already is the
  port's one-time choice for the toasts; any other bit is `HOSTNOTICE_E_INVALID` and changes nothing). It may be
  called at any time; the next frame draws in the new corner. The stack grows away from its corner (up from the
  bottom, down from the top).
- **Drawn** in that corner, a margin of 2 text pixels, one box per notice (the HUD's text box, §1.16, one blank
  column each side, and 5 pixels of the box's colour above and below the text, so the text is not flush with the
  box edge), with the HUD off too (no setting hides them), after the HUD and before the
  menu. Text scale: the overlay's (§1.16) at the medium size or larger (720p 1.5, 1080p 2). In the window image only: `NXGLUE_DEBUG_SHOT=window_shot` shows them, `NXGLUE_DEBUG_SHOT=shot_at` (the game image) does
  not. The first notice of a run makes the text pipeline when the HUD and the menu have not (one pipeline build).
- **Threads, cost.** Any thread may post, also before the instance or the window exists (inst may be NULL: one
  queue a process). A post copies a few hundred bytes under a small lock and allocates nothing. The render thread
  only try-locks: when a poster holds the lock it draws the previous frame's notices. With nothing queued or up,
  the present path costs one relaxed load and a branch (`gfxhost__toast_live`).
- **Front-ends that draw themselves** (Android, iOS): `gfxhost_toast_mode(inst, GFXHOST_TOAST_EXTERNAL)` stops the
  drawing (the corner bits are ignored); the queue and the rules stay. `gfxhost_toast_view(inst, out, cap, &count, &seq)` (any thread; out[0].size
  set by the caller) advances the queue, starts the time of a notice it hands out for the first time and returns
  what is up (`GfxhostToastView`: severity, id, remaining ms, count, key, text, detail), up to `GFXHOST_TOAST_VISIBLE`
  (8), oldest first and the errors after the others; `seq` changes whenever the
  list or a text changes, so a front-end polls it once a frame and redraws on a change.
- **Log.** Every notice shown: one `[toast] show <info|warn|error> <key>: <text>[ | <detail>]` line (rate-limited
  by the rules above). `NXGLUE_DEBUG_LOG=toast_log=1` adds, like `NXGLUE_DEBUG_LOG=menu_text_log`, the drawn text each time it
  changes (`[toast] text (<n>)`, then `[toast] |<severity>|<text>` and `[toast] |<severity>|  <detail>` per notice),
  every merge (`[toast] post <key> -> merged (x2)`), queue entry (`-> shown` / `-> queued`), drop
  (`[toast] drop <key> (once|interval|rate|full|gave way to <key>)`) and `[toast] hide <key>`.
- **Demo** (`NXGLUE_DEBUG_SCRIPT=toast_test`, debug): `=1` / `on`: at frame 300; `=<frame>`: at that present, the library posts
  one notice of each severity (`test.info` with `{0}`, `test.warn` ONCE with a detail, `test.error` with `{0}` and a
  detail), `test.warn` again (suppressed: once), `test.queued` (the third other), `test.info` again (merged, x2),
  `test.queued2` (waits: 3 others are up), then errors `test.error.net` (flagged ONCE: ignored), `.shader`,
  `test.error` again (merged, x2), `.audio`, `.net` again (merged) `.disk` (the fifth unique error) and `.extra` (the sixth: waits), and
  logs `[toast] test: frame <n>: <key>=ok|suppressed ...` for each post in that order. `NXGLUE_DEBUG_SCRIPT=toast_test_at=tl|tr|bl|br`
  (debug) puts the demo in a corner through the same mode call. A scripted test asserts that line, the `show` lines
  and, with a window shot, the boxes.
- **Tests:** `tests/core/t_core_toast.c` (the text, invalid posts, duration, merge, interval, ONCE, stacking and the
  full queue, the rate limit, the strings, the box rows, external mode, the placement bits, the error stack (5 unique, xN dedupe, no ONCE / interval / rate
  limit, the 16-place queue), the sink, four posting threads against the
  try-locking render side). First users planned: adaptive performance (
  §4.6: `adaptive.cpu_limited` / `adaptive.nothing_left`, WARN, ONCE), controller connect / disconnect (input-host,
  INFO), "rebuild needed", save errors (sys-host, ERROR), shader-cache warm-up (INFO).

### 1.24 `gfxhost_quit`: the backend step of a port's quit sequence

- **`gfxhost_quit(inst)`** (any thread, `inst` may be NULL; also valid before create and after destroy) does what the core's
  quit step does: the render thread stops between items, the recorder
  makes no further driver call, the GPU goes idle, the pipeline cache is saved. After it returns no image is acquired
  or presented. It is idempotent (a second call, or the library's own exit handler after it, does nothing more) and
  never creates the device: with no device it only stops the queues. It does not end the process, join threads or
  destroy the instance (`gfxhost_destroy` and the owned-core end keep their own rules).
- **Order.** The port calls it after saving its settings and stopping its outputs, before `exit()` / `_exit()`.
  A port that never calls it gets the same step from the library's exit handler.
- Declared in `gfxhost_next.h` and, identically, in `gfxhost_entry.h` (so in the core entry `gfxhost.h`). One body
  (`src/nvn/quit.c`).
- Test: `tests/core/t_core_quit.c` (the call reaches the backend step on any instance, repeatedly).

### 1.27 The screen view and the prepare call (`gfxhost_screen.h`)

Six calls and one header. The setup engine (sys-host `syshost_setup.h`)
decides what a page says; this library only draws it and turns input into events. It has no setup text of its own
beyond the default footer. `gfxhost_setup.h` (§1.21) is unchanged and stays one release for unconverted ports.

- **Threads.** `gfxhost_screen_begin`, `_input`, `_frame` and `_end` run on the main thread (the window's).
  `gfxhost_screen_show` may run on any thread; it copies the view (strings, items, progress) under the screen's lock,
  so the caller may free or reuse its view at once. No call blocks on the GPU except `_frame` (one present) and `_end`
  (the GPU goes idle before the art's image is freed).
- **Ready path.** None of these calls is made when the game can start: no window is opened by them and no frame drawn.
  `gfxhost_screen_begin` itself needs no window; `_frame` returns `GFXHOST_E_DEVICE` until the port's window and the
  device exist (and while the window is minimised).
- **Begin.** Validates `GfxhostScreenCfg` and `GfxhostScreenBg` (sizes; 1..4096 pixels a side; 1..32 frames (16 before
  11-20, no version step); `n_frames * h <= 16384`); `GFXHOST_E_INVALID` otherwise. The frames are copied: the caller may free them on return.
  A second begin replaces the art and resets the cursor; `_end` frees it. Show / input / frame before begin or after end:
  `GFXHOST_E_BUSY`.
- **Background slot.** Any native size (not fixed to 320x180), RGBA8 sRGB-encoded, `n_frames` idle frames shown
  `frame_ms` each, counted from begin; the frame for a present is picked when `_frame` is called (nothing is decoded
  per frame: the frames are one device image, laid out in a grid within the device's `maxImageDimension2D`). Placement: the smallest integer scale that covers the window, nearest-neighbour,
  centred on the 4:3 crop range (x) and the image (y), then moved by whole art pixels as little as needed to keep the
  safe rect inside the window; never letterboxed, never scaled unevenly. A device whose window format cannot be a blit
  target draws no art (logged once) and the page still shows.
- **Layouts.** `PANEL`: a light box inside the safe rect; its text scale comes from the window and the safe rect only
  (the largest whole scale of 2x or more that gives 54 columns, else 2x with 40), so all PANEL pages of one window have
  one text size. PANEL rows have a 12-unit pitch (the highlight bar is the whole row, with air around the glyphs); a page
  that does not fit that way is tried at the dense 9-unit pitch (same scale), and only then drawn as `FULL`. `FULL`: a
  black scrim at `scrim_permille` (default 700) over the whole window, then a box of 26 rows and 60 text columns (62 x
  26.5 cells) centred at the largest whole text scale (2x or more) that fits 96 % of the window; if none does, the
  columns shrink (down to 40) before the scale does, so 4:3 and 480p keep 2x; 1x only below that. Without art PANEL uses
  a centred box (80 % x 60 %). Measured (demo, art with safe rect 58,130,268,81 of 384x216): 1280x720 PANEL 2x text
  60 x 13 cells, FULL 2x 60 x 26; 1920x1080 PANEL 2x 60 x 16; 1024x768 PANEL 2x 60 x 13, FULL 2x 59 x 26; 854x480
  PANEL 2x 48 x 13; 3840x2160 PANEL 5x 60 x 13 (`t_core_screen` checks the fit at seven window sizes).
- **Page.** Lines in this order: title (error colour with `V_ERROR`), path (cut from the left), body (word-wrapped),
  progress (phase line "Step N of M: label" with the percent, the bar, "count   eta   elapsed m:ss"), the list, the
  cursor row's help line (when any row has help), tail lines (cut), the footer on the box's last row. List rows: a
  gutter mark (`#` REBUILD, `*` RESTART, as the menu), a two-character icon when any row has one, the label, the value
  right-aligned (OPTION rows: `< value >` on the cursor's row); TEXT and DISABLED rows are dim and skipped. Longer
  lists scroll with `^` / `v` marks; the cursor stays visible.
- **Cursor.** A view with a new `page` id (or `V_CURSOR`) sets the cursor from `cursor` (the first selectable row when
  that one is not); the same id keeps the library's cursor and scroll (moved to the nearest selectable row if its row
  became unselectable). No wrap at the ends.
- **Input** (one event per call, by priority QUIT, DETAILS, TEXT, BACK, X, Y, ACTIVATE / CHANGE, MOVE; `out->item`,
  `index`, `cursor` filled for every event). Pad, any pad ORed by the caller: D-pad / left stick (16000) move with the
  menu's repeat (400 ms, then 110 ms), shoulders a page, EAST accept, SOUTH back, NORTH = X, WEST = Y, L3 + R3 or Guide
  = DETAILS, Start alone and the Start hold nothing, Back + Start = QUIT only with `GFXHOST_SCREEN_F_BACK_START_QUITS`
  (desktop; on Batocera / ROCKNIX the OS owns the chord). Left / Right on an OPTION row = CHANGE -1 / +1, accept on it
  = +1. Keys (pressed since the last call, the OS's repeats included): arrows, Enter, Back, Home, End, PgUp, PgDn,
  DETAILS, X, Y, QUIT. A direction / accept / back from one source within 30 ms of the same from the other (a pad-to-key
  mapper) counts once. Mouse, in window pixels: moving over a row moves the cursor; a left click runs an ACTION row,
  CHANGE +1 on an OPTION row (right click -1), on an ENTRY row only moves the cursor and a second click within 400 ms
  opens it; the wheel moves the cursor 3 rows a notch; `text` (paste or drop) = EV_TEXT with the text.
- **Logs.** `[screen] page N: <layout>, WxH, text scale, cells, art scale` once per page and `[screen] |` rows of the
  page whenever the page or the cursor changes; `[screen] event ...` for every event but MOVE.
- **Row images** (r100, HOST_ABI 49, a minor step: one call, constants and a field at `GfxhostScreenView`'s end read
  by size; owner 12-09 gfx-screen-item-image). `gfxhost_screen_image(inst, id, rgba, w, h, stride)` keeps a copy of an
  RGBA8 image (1..512 pixels a side, `stride >= w * 4`) for `id > 0`: the same id replaces it, `rgba` NULL frees it (an
  id not kept: `GFXHOST_OK`); at most 64 ids at once (`GFXHOST_E_NO_MEMORY` past that); any thread, between begin and
  end (`GFXHOST_E_BUSY` otherwise); `_end` and a new begin free them all. `GfxhostScreenView.images` (n_items ids, NULL:
  none) names a row's image; a view of the earlier size (`GFXHOST_SCREEN_VIEW_SIZE_V22`) has none and is still taken.
  A row whose id has an image kept draws it in the icon column (which any row with an icon or an image id opens) as a
  square of the row's height (at most 2.5 cells wide), aspect kept and centred, opaque (alpha is not blended), after
  every rect and text of the page (over the cursor's bar; one suspend of the window's rendering in a frame that has
  any); its two icon cells stay empty and the `[screen] |` row shows `[]` there. An id with no image kept draws the
  row's icon. Pixel theme: nearest-neighbour; AAA theme: a filtered blit from the smallest level of a mip chain (made by
  filtered blits at upload) still at least the square's size. Each image is uploaded at the first frame that shows it
  (`[screen] row image WxH uploaded, N level(s)`), never per frame; a replaced or freed one goes after the frames in
  flight. Tests: `t_core_screen` (t_images: checks, copy, replace / free, the limit, the earlier view size, the IMAGE
  op in the icon column, the icon fallback, the theme's filter, end / begin); the demo's folder picker shows one.
- **`gfxhost_prepare_run(inst, req, progress, cancel)`** blocks until done or `*cancel`: `SHADERS` runs the start-up
  shader preparation (`shader_prep_run`: the shipped list and the player's own, translated, compiled and built into
  pipelines) from `req->romfs` with `progress(ctx, done, total)` (total 0 while indexing; done only goes up). Returns
  `GFXHOST_OK` (done or cancelled), `GFXHOST_E_DEVICE` (could not start: no device, no list), `GFXHOST_E_BUSY` (another
  run), `GFXHOST_E_INVALID`; `PIPELINES` (today part of SHADERS) and `TEXTURES` (texture prepare, not landed) are
  reserved: `GFXHOST_E_UNSUPPORTED`.
- **The install step** (r101, install-pipelines, owner-ok 12-11 ipipe-abi (HOST_ABI 50 additive), owner 12-11 "we build the game code on the playing box, why
  not have vulkan compile the shaders too"; HOST_ABI 50, a minor step: one call, one flag, one struct and four fields at
  `GfxhostPrepareReq`'s end read by size; NXGLUE_ABI unchanged). `req->flags & GFXHOST_PREPARE_F_INSTALL` (needs
  `req->size == sizeof(GfxhostPrepareReq)`, else `GFXHOST_E_INVALID`; a request of the first six fields keeps the old
  run): the same records (the port's shipped list, then the player's own list) built with `req->builders` threads (0:
  cpu_count - 1; the game's pool plus install workers that leave when the step ends), queued two per builder, no
  nice. `req->status(ctx, GfxhostPrepareStatus *)` about 4 times a second and once at the end, on the calling thread
  (done / total records, missing, failed, builders, the pipeline cache's size, the game file of the shader now), and
  `progress` with the same counts; `req->cancelled(ctx)` and `*cancel` are polled every 50 ms. Returns `GFXHOST_OK`
  when done, when stopped and when nothing was needed; `GFXHOST_E_DEVICE` with no device.
- **The prepared state** `cache/pipelines_prepared.txt` (`# gfxhost pipelines prepared 1`, then `tag` = the pipeline
  cache's own tag (the GPU's name, vendor and device id, driverVersion, pipelineCacheUUID: `pcache_tag.h`), `list` =
  the shipped list's FNV-1a id, `done` / `total` records in work order, `complete 0|1`), written every 256 records (with
  a pipeline cache save) and at the end. An unfinished state of the same tag and list resumes at `done`.
  `gfxhost_prepare_needed(inst)`: 1 when a list exists (shipped, or `cache/shader_seen.txt` not empty) and the state is
  missing, of another tag or list, or not complete; 0 otherwise; `GFXHOST_E_DEVICE` before the device.
- **At launch** (`NXGLUE_DEBUG_TEST=shader_prep` default 2 for every port, was 2 only with a shipped list): the
  background preparation (nice 19, two builds queued) starts at device creation and does its work only when
  `gfxhost_prepare_needed` would say 1 (an install step skipped or stopped, a new GPU or driver: the pipeline cache's
  tag started it empty); it then posts the notice `gfx.prepare` "Preparing graphics for this GPU: N of M" every 5 s and
  "Graphics prepared for this GPU (M)" at the end, and writes the state. A port rebuild with the same driver changes
  neither tag: nothing runs. The player's code store (`cache/shader_code.bin`) records with it on, so a seen-list
  replay after a driver change finds each stage's code on every port. `=0` turns it off.
- **Shipped list place:** `shader_variants.txt` in the folder of the port profile the library read (an app's unit:
  `usr/share/nxglue/ports/<code>/`, where `nxglue-stage.sh --unit` puts the unit's files), else the executable's folder.
- Tests: `t_core_screen` (the install request: status as the struct and as progress, stopped = OK, no device, the
  size rule, the old request), `t_core_variantlist` (the default; the state: no list, never prepared, resume, complete,
  new driver tag, no device, another list, a broken file).
- Tests: `tests/core/t_core_screen.c` (placement, navigation, de-duplication, mouse, layout fit at 720p / 1080p /
  4:3 / 4K / 480p, the calls over a stub frame, prepare over a stub). Demo: `make screen-demo`,
  `tools/screen-demo/screen_demo.c` walks every page and state of the setup design and writes a PNG of each.

### 1.29 The game render size (render-scale model)

One player choice, Display > **Resolution** (the [video] `resolution` item, §1.20), names the effective scene lines
**E** (the internal height of the 3D picture). The library splits E into the **game size g** (an entry of the port's
ladder, applied by the port's hooks on the game's size writers: the hook rows' game size kinds, core/rt CONTRACTS 16.1) and the **host scale s** on every scalable target
(textures.c), E = g x s. The two can no longer multiply by accident. A port without a ladder keeps the game's own
sizes and gets E = console lines x s (v0.2.x behaviour, except the removed "1x = 720 lines on integrated GPUs").

**Profile values** (§1.14 names, port defaults; no port names in the library):
| Name | Meaning |
|---|---|
| `GFXHOST_GAME_SIZES` | ascending `WxH` list (16:9 class), the console (docked) size marked `*` (none: the entry nearest 1080 lines, logged). Sizes that hit a game-specific branch are left out (an exact 3840x2160 that switches a game to its 4K UI) |
| `NXGLUE_DEBUG_TEST=game_size_max_safe` | the largest game size (WxH or lines) verified for the game; larger entries are not picked |
| `GFXHOST_GAME_SIZE_APPLY` | `live` (default), `load`, `restart`: how the port applies a new g (below) |
| `GFXHOST_UI_LINES` | the lines of the game's UI / display buffers (default 1080), the reference of s_ui; `follow` = the game grows its display buffer with g (read as 1080 in the split) |
| `GFXHOST_CONSOLE_LINES` | no ladder: the game's docked scene lines (default 1080; 900 for a 1600x900 game) |
| `GFXHOST_SCENE_MB_1080` | the scalable targets' MB at E = 1080, the budget's estimate before the first frame |
| `NXGLUE_DEBUG_TEST=res_budget` | `1`: the memory budget below is on (default 0 until its numbers are measured) |
| `GFXHOST_LEGACY_GAME_SIZE` | migration channel: the port's v0.2.x game-size setting in lines (or WxH), set only when it was not at its default |

**The split** (each frame in output_scale(); res_model.c `res_split`, pure, tests/core/t_core_resmodel.c):
1. Target E from the choice and the window lines W (the 16:9 box, or the window's height when reshaped): Console =
   console lines x s_ui; Match display = W; 75 / 50 / 25% = W x p; `<N>p` = N (legacy 1..8 = N x 1080); the old
   Dynamic (not a choice; a stored `dynamic` is Auto, a port's option() value 9 is read as Auto) = its
   base, Console on integrated GPUs (and before the device is known), Match display on discrete GPUs; the scale
   lever of Adaptive performance (§1.33) then multiplies s by its factor.
2. Clamp E to the memory budget (when on).
3. s_ui = W / UI lines.
4. Ladder: g = the entry nearest E / s_ui on a log scale (ties to the lower one), at most MAX_SAFE. Above the ladder's
   top (by more than 1%) s = E / g_top (supersampling with the UI); below its bottom s = E / g_min; otherwise s = s_ui
   (the UI stays at the window). No ladder: g = console lines, s = E / g.
5. s is capped by the 16384 texture limit for the largest scalable target (its guest size seen, the game size in
   effect, at least 1920x1080; was a fixed 1920x1080 reference).
- E in effect = g x s. Every menu label shows it: "Console (900p)", "Match display (1440p)", "75% of display (810p)";
  fixed choices show their name and, when a clamp moved them, "2160p -> 1080p (memory)" / "(limit)". The cursor line
  under the row shows the split: "game 1920x1080, host x1.33, UI 1440p" (no ladder: "game 1080p, ..."), with
  ", pending restart" while a restart-class change waits.
- Offered choices: Console and Match display are one row when they give the same picture (the stored one shows);
  fixed choices past the texture limit are hidden, past the budget hidden on integrated GPUs and shown with
  ", needs ~N GB" on discrete ones. (No Dynamic choice; the render scale lever is off while the game's own DRS is opted in.)
- `[scale]` log line: the v0.2.x fields first, unchanged, then `game WxH E=<lines>` (and `(memory)` / `(limit)`).

**Calls** (`include/gfxhost_next.h`):
| Call | Precondition | Result | Threads |
|---|---|---|---|
| `uint32_t gfxhost_game_size_pick(uint32_t req_w, uint32_t req_h, uint32_t *w, uint32_t *h)` | `w`, `h` not NULL (else 0, nothing written) | 1: `*w x *h` is the size to store. 0: no ladder, `*w x *h` = the request | any (the guest thread at the size writers); takes the library's split lock for a copy only |
| `uint32_t gfxhost_game_size_gen(void)` | none | a number that changes whenever the picked g changes | any; relaxed atomic |
- A request equal to the console entry returns g. Any other request is a **drop** (a forced stage size, a lighter
  map, a debug handheld size): `scene_drop` follow = g x (request / console) per axis, rounded to even; off = g.
- Before the first frame, pick splits the stored choice at a 1080-line window.
- Apply classes: `live` / `load`: g follows the choice and the window; gen bumps; a live port re-runs its size
  writers when gen differs from the value it last saw (from frame_end). `restart`: g is fixed at the first pick; a
  choice that would change g is pending (cursor line), s keeps the locked choice's split until the restart, so the
  interim picture is the old E.
- The B2 library defines both calls as no-ops (pick returns 0 with the request, gen 1).

**Budget** (`NXGLUE_DEBUG_TEST=res_budget=1`; placeholders until measured): discrete 60% of the largest device-local heap,
integrated 35% of system RAM; bytes(E) = the scalable targets' bytes counted now x (E / E_now)^2, or
`GFXHOST_SCENE_MB_1080` x (E / 1080)^2 before any; E_budget = 1080 x sqrt(budget / bytes at 1080).

**Defaults and migration** (settings_video.c): the stored value is the player's intent and is never rewritten by a
clamp. The default is `auto` (14), stored and written as `auto`: it follows the device, Console on integrated GPUs and
boards (and before the device is known), Match display on discrete ones; `gfxhost__option` returns
the resolved value, never 14. From the ini or a port default, the v0.2.x forms are migrated once (the ini holds explicit values: the
aggregator writes every item at each save, core/port/config/config.c write_section, VERIFIED 11-18; so "was it changed" is
read as "is it not at its default value"):
| v0.2.x value | Port game size (`GFXHOST_LEGACY_GAME_SIZE`) | New value |
|---|---|---|
| `match` | default (unset) | `auto` (the same picture on integrated GPUs; Match display on discrete ones) |
| `match` | g_old | g_old / 1080 = 1: `display`; under 1: the nearest of display / 75% / 50% / 25%; over 1: the nearest fixed lines of g_old |
| `Nx` (1..8) | default / g_old | the nearest fixed lines of g x N (1x on an integrated GPU: x 2/3, resolved when the device is known) |
| 75% / 50% / 25% / dynamic | any | kept |
One `[settings] resolution: v0.2.x value ...` log line; a merged port size also logs and posts one notice
(`video.resolution_merged`, "Resolution settings merged: <value>"). The ini takes the new form at its next save; a
port that passed `GFXHOST_LEGACY_GAME_SIZE` marks its settings dirty once so that happens.

### 1.30 The core entry (`gfxhost.h`, `gfxhost_entry.h`)
`include/gfxhost.h` is the core entry: `gfxhost_create` / `destroy` / `reset`, `gfxhost_guest_map` / `resize` /
`unmap`, `gfxhost_proc*`, `GfxhostHost`, `GFXHOST_OPT_*`. `libgfxhost_b2` (`gfxhost_next.h`) is the test harness, not the
renderer. There is no stage-A header and no plugin layer of the LAS Recomp kind in the core (no `gfxhost_stage_a*`,
`GfxhostStageA*` or `GFXHOST_SA_*` name); a port that needs such a hook asks for a generic one through the proposal
queue. **Guard:** `tools/stage_a_guard.sh` (the gate's classify, per port tree, and `make check`) lists every tracked
file that names one of those spellings and is not allowed (`tools/stage_a_allow.txt` only shrinks).

**The core entry's plain names.** `include/gfxhost_entry.h` (included by `gfxhost.h`, and includable next to
`gfxhost_next.h`: forward declarations only; the calls are in `libgfxhost.a` / `libgfxhost.so.0`, not in
`libgfxhost_b2`):

| name |
|---|
| `GfxhostWindow` (7 callbacks); `gfxhost_window_open(inst, w)`, `gfxhost_window_ready(inst)` |
| `GfxhostFrameRate`, `GFXHOST_TIMING_*`, `GFXHOST_FR_*`; `gfxhost_frame_rate_declare(inst, fr)` |
| `gfxhost_game_present_interval(inst)` (§1.22) |
| `gfxhost_vk_api_version(inst)` (§1.15) |
| `gfxhost_quit(inst)` (§1.24), `gfxhost_device_memory` and `GfxhostDeviceMemory` (§1.28) |
| `GFXHOST_RES_DYNAMIC` 9, `_Q75` 10, `_Q25` 11, `_Q50` 12, `_CONSOLE` 13, `_LINES_BASE` 0x1000; `GFXHOST_UPSCALE_FSR1` 2; `GFXHOST_AA_SMAA` 1 |

Calls accept a NULL `inst` where their section says so. `make abi-check` pins `gfxhost.h` and `gfxhost_entry.h`
(declarations, comments aside) to `tests/abi/core_entry.sha256`; a change there is an `NXGLUE_ABI` matter (top-level
CONTRACTS 3). The library source of the names is `src/nvn/entry/names.c`; `tests/core/t_core_entry.c` checks the
types, the values and the layouts.

## 2. State machines

Each table lists every allowed transition. Anything else is invalid: the call returns the code given, and the
state doesn't change.

### 2.1 Instance

| From | Event | To | Notes |
|---|---|---|---|
| none | `gfxhost_create` OK | LIVE | error: stays none, `*out` NULL |
| none | `gfxhost_create` while another instance exists | none | `E_BUSY` |
| LIVE | `VK_ERROR_DEVICE_LOST` from any submit or wait | LOST | `EV_DEVICE_LOST` (lossless), terminal in 1.0 |
| LIVE / LOST | `gfxhost_reset` | same | §1.2 |
| LIVE / LOST | `gfxhost_destroy` | DESTROYING → gone | `fatal` may still fire during DESTROYING; nothing after the return |
| LOST | any call not marked "survives loss" | LOST | `E_DEVICE_LOST` |
| gone | any call | undefined | C6 |

### 2.2 Ticket

| From | Event | To | Notes |
|---|---|---|---|
| (issued) | `on_texture` is called | WAITING (the ticket is in `GfxhostTexEvent.ticket`) | |
| WAITING | `on_texture` returns `TEX_KEEP` / `TEX_EDITED` | retired (UNKNOWN) | the edit applies now |
| WAITING | `on_texture` returns `PENDING` | WAITING (supplier-owned) | the original is used until supplied |
| WAITING | `on_texture` returns `TEX_WANT_DATA` | WAITING (library-owned) | a VISIBLE job (sampled in the last 3 frames) or a BACKGROUND one |
| WAITING (supplier) | `gfxhost_supply_texture` OK | DONE | applied at the texture's next use; `EV_TICKET` |
| WAITING (library) | `on_texture_data` returns | DONE | its edit applies (`set` 0: nothing changes); `EV_TICKET` |
| WAITING (library) | `gfxhost_supply_texture` | unchanged | `E_INVALID` |
| WAITING | the texture is destroyed, its pool entry rewritten, or its generation bumped (§2.3); `gfxhost_reset`; `gfxhost_destroy` | CANCELLED | `EV_TICKET`; a queued `on_texture_data` job is dropped before it runs |
| DONE / CANCELLED | supply again | unchanged | `E_STALE` |
| (issued) | `gfxhost_readback_request` | WAITING | |
| WAITING (readback) | GPU copy done | DONE | `EV_TICKET` |
| WAITING (readback) | take | unchanged | `PENDING` |
| DONE (readback) | take OK | retired | |
| DONE / CANCELLED | 64 recorded presents pass (texture tickets), or take (readback) | retired → UNKNOWN; slot reusable with the generation bumped | an old ticket value then reads UNKNOWN, never another ticket's state |

### 2.3 Texture identity and generation

Per subresource (level, layer or slice). Keys are computed only while a consumer exists: a plugin with
`GFXHOST_WANT_TEXTURE`, a texture rule, or an open pack. Without one every subresource stays
UNKEYED and no `on_texture` call is made.

| From | Event | To | Notes |
|---|---|---|---|
| UNKEYED | the CPU has written the whole subresource (one whole-level upload, or partial uploads that together cover it) | KEYED (K = `GFXHOST_TEXKEY_V1` of its swizzled bytes, generation 1) | `on_texture` kind 1; `EV_TEXTURE_ID` (lossy) |
| UNKEYED | a partial upload that leaves part of it unwritten | UNKEYED | no call; `GfxhostDraw.tex_keys` entry 0 |
| any | the GPU writes it (render target, copy / blit destination) | GPU-WRITTEN (never keyed) | gen-g tickets CANCELLED; `tex_keys` 0; target rules and ids apply instead |
| KEYED (gen g) | the CPU rewrites the whole subresource with different bytes, or the pool entry is rewritten to another image | KEYED (gen g+1, new K) | `on_texture` kind 2; gen-g tickets CANCELLED; the plugin's tags are cleared |
| KEYED | the CPU rewrites it with the same bytes | unchanged | no call |
| KEYED | the CPU rewrites part of it | UNKEYED until complete again | gen-g tickets CANCELLED |
| GPU-WRITTEN | the CPU uploads the whole subresource again | KEYED (new generation) | a texture reused for CPU data |
| any | texture destroyed, or `gfxhost_reset` | none | tickets CANCELLED |
| KEYED | a pack item for K | KEYED, data from the pack | before `on_texture`; a plugin edit still wins for tags, and a data edit replaces the pack's data |

### 2.4 Rule and re-translation

States: the rule's `enabled` (requested) and its build state, which is APPLIED (`applied_generation ==
generation`) or PENDING.

| From | Event | To | Notes |
|---|---|---|---|
| any | enable with the current value | unchanged | OK, no generation bump |
| APPLIED, draw-time rule | `rule_enable` (plain) | PENDING, gen+1, `pending` 0 | at the next recorded present: APPLIED (`applied_generation` = `generation`, `applied_serial` = that present) |
| APPLIED, draw-time rule | `rule_enable_at` | PENDING, gen+1, `pending` 0 | at the marker in the stream: APPLIED (`applied_generation` = `generation`, `applied_serial` = the present that carries the marker) |
| any, translation rule | `rule_enable_at` | unchanged | `E_UNSUPPORTED` |
| APPLIED, translation rule | `rule_enable` / added after create | PENDING, gen+1, `pending` = number of matching live shaders | VISIBLE jobs; old pipelines keep drawing |
| PENDING | a job finishes | PENDING, `pending` − 1 | |
| PENDING, `pending` = 0 | next recorded present | APPLIED | swap; `EV_RETRANSLATED` (a = rule id); `applied_serial` set |
| PENDING | toggled again | PENDING, gen+1 | stale jobs are dropped; a key already built (toggling back) is swapped without a build |
| any | replacement interface mismatch on a shader | same, `kind` gains `REPLACE_MISMATCH` | the original is kept for that shader |
| any, rule with both draw-time and translation quirks | `rule_enable_at` | unchanged | `E_UNSUPPORTED`: such a rule is a translation rule. A port that needs the draw-time part per stream position splits it into two rules |
| any | `gfxhost_reset` | unchanged | rules survive a reset |

### 2.5 Game id

| From | Event | To | Notes |
|---|---|---|---|
| (create, `game_id_len` > 0) | | CONFIG | terminal; the per-game layers open at create in `games/id-<hex>` (the folder exists when create returns) and the pipeline cache is `pipelines-id-<hex>.bin` |
| (create, no id) | | OPEN | per-game layers closed: nothing is written to any per-game file; pipelines built now go to `pipelines-_noid.bin`; prewarm WAITING |
| OPEN | `prep_add` | OPEN | the hash set grows |
| OPEN | `prep_add` with `PREP_LAST`, set non-empty | FROZEN, `id_frozen_by` 1 | layers open in `games/fb-<32 hex>` (the folder exists when `prep_add` returns), later pipelines go to `pipelines-fb-<32 hex>.bin`, prewarm RUNNING; `EV_CACHE` |
| OPEN | first recorded present, set non-empty | FROZEN, `id_frozen_by` 2 | as above; the folder exists before that present's `EV_FRAME` is queued |
| OPEN | either freeze above, and the per-game folder can't be made | FROZEN, `flags` gains `GFXHOST_CACHE_F_GAME_DIR_FAILED` | `game_dir` "", per-game caching off for the run, `io_errors` + 1, logged; `EV_CACHE` (lossless); the game continues |
| OPEN | `PREP_LAST` or the first present with an empty set | OFF | the per-game layers stay off and the pipeline cache is `_noid`; `EV_CACHE` |
| FROZEN | `prep_add` with new code | FROZEN | `GFXHOST_FROZEN`; the code is translated, the id doesn't change |
| OFF | `prep_add` | OFF | `OK` (`FROZEN` is only for a frozen id) |
| FROZEN / CONFIG / OFF | `gfxhost_reset` | unchanged | |

**One content id per instance; versions are the port's**. An instance has exactly one id: the
config's `game_id`, or the fallback id frozen from the code it sees (above). The library knows nothing of game
versions or builds. The port identifies its build (its own version table, keyed by whatever it reads from the game
files) and picks the rule set for that build before create; hash-keyed rules apply across versions wherever a shader
is unchanged, because the hash is of the code. A build the table doesn't know runs on the port's fallback rules,
and **the port** writes one log line saying so (the library can't tell an unknown build from a known one). The
library's part is create's `GFXHOST_LOG_INFO` line, which names the id: `game id-<hex>` for a config id, or `no
content id (fallback id at the freeze)` (and the pipeline-cache file it uses). The id only names cache folders: it
never selects rules, policies or settings.

**`GFXHOST_CACHE_RESET=1`** (effect from B3) clears **this game's caches only**: its per-game folder, its
pipeline-cache file in this driver folder, and the SPIR-V entries listed in its seen list (read before anything is
deleted). It runs at create for a config id, or at the freeze for a fallback id, before anything is loaded. Other
games are untouched, except that a shader identical to one of theirs is rebuilt once (content-addressed, so this
is harmless). `pipelines-_noid.bin` is never touched. Clearing the whole cache is `gfxhost_util_cache_clear(root,
0)`, an explicit action, never a setting; a reset for one port alone needs `GFXHOST_CACHE_PRIVATE` (its own root).

**The seen list**: `games/<id>/seen.txt` in the per-game folder, text versioned by `GFXHOST_CACHE_FORMAT`.
The first line is `gfxhost-seen <GFXHOST_CACHE_FORMAT>` (today `gfxhost-seen 1`); then one record per line, the shaders
and variants this game has used, in the order first seen:

```
<stage> <hash> <variant> <spirv key>       e.g.  fs 3f2a9c0011d4e5b6 0x5 0123456789abcdef0123456789abcdef
```

`stage` is a rules-text token (`vs` .. `cs`, §1.11); `hash` the `GFXHOST_HASH_V1` value as 16 lowercase hex digits;
`variant` the variant bits as `0x` and lowercase hex; `spirv key` the 128-bit key of its SPIR-V entry, 32 lowercase
hex digits, stored as `v<N>/spirv/<first 2 hex>/<key>.spv`. The library appends records and reads the file at the
id's freeze or create (prewarm, `GFXHOST_CACHE_RESET`). On reading, a file with another header is ignored (as if
empty), and so is a line that doesn't parse (a torn last line after a kill, `GFXHOST_KILL_MID_SEEN_FLUSH`). Hex is read
in either case. A test may write a seen list by hand to name SPIR-V entries for a reset.

**Locks**: the locks are advisory **shared / exclusive** file locks: `flock` (`LOCK_SH` / `LOCK_EX`) on
POSIX, `LockFileEx` (shared, or `LOCKFILE_EXCLUSIVE_LOCK`) on Windows; every target OS has both modes, so there is no
lock-file-creation fallback. `<root>/.lock` is the root lock. Every process that writes under root (saves at
destroy, pipeline merges, the seen-list flush, pruning, `GFXHOST_CACHE_RESET`) holds it **shared, only while
writing**, plus the per-file `pipelines-<id>.lock` (exclusive) for a merge; an idle running instance holds nothing.
Shared, so two games still never wait for each other. `gfxhost_util_cache_clear` takes it exclusive and non-blocking
(`LOCK_EX | LOCK_NB`, `LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY`) and returns `E_BUSY` if any writer
holds it. It can't see idle instances, and needn't: clearing under a running game is safe, because
every entry is checked on load and the game rebuilds what it misses (its next save writes a fresh file). A test
holds `<root>/.lock` itself (shared or exclusive, with the same per-OS primitive) to make the clear `E_BUSY`. On
Windows an entry another process has open can't be removed; the clear then returns `E_IO` naming it, and the rest
is still removed.

**Hex text**: the library always writes lowercase hex (`id-` / `fb-` names, `id_name`, logs, the test
vectors), two digits per byte in byte order for a config id. Wherever hex is parsed (the rules text, `0x` / `0X`,
the util parsers) either case is accepted and normalised to lowercase at once. Reason: on case-insensitive
filesystems (Windows, macOS) one folder must never have two spellings. git, the Mesa disk cache and RFC 9562
UUIDs do the same.

`GFXHOST_ID_NONE` (0) is never reported by a live instance. Files inside the per-game folder are written at saves
(destroy, merges), so a test that needs one calls `gfxhost_destroy` first; the folder itself is the observable at the
freeze. `GfxhostCacheState.id_name` / `game_dir` / `pipeline_file` give the names (§3).

Prewarm: OFF (`GFXHOST_CFG_NO_PREWARM`, or id OFF) · WAITING → RUNNING (at the freeze, or at create with CONFIG) →
DONE (`EV_CACHE`).

### 2.6 Surface

| From | Event | To | Notes |
|---|---|---|---|
| NONE (create without `vk->surface`) | `vk_surface_set(s)` OK | ATTACHED | `E_NO_PRESENT`: stays NONE |
| ATTACHED (create with `vk->surface`) | | | create already checked presentability |
| ATTACHED | `vk_surface_set(s2, w, h)` | ATTACHED (new swapchain) | in-flight frames: §1.4 |
| ATTACHED | `vk_surface_set(NULL)` | NONE | the old surface is released when the call returns (§1.4); frames execute, nothing is presented, `EV_FRAME` still sent, paced by the library's pacer without vsync. A port whose app goes to the background (Android) pauses its guest threads itself |
| ATTACHED | `VK_ERROR_SURFACE_LOST_KHR` | NONE | logged; the port calls `vk_surface_set` again |
| ATTACHED | `VK_ERROR_OUT_OF_DATE_KHR` / suboptimal | ATTACHED | swapchain re-created in the library; `format_generation` bumps if the format changed |

### 2.7 Pipeline

| From | Event | To | Notes |
|---|---|---|---|
| ABSENT | a draw needs it | BUILDING (CRITICAL) | that draw is skipped (`draws_skipped_building`) or drawn with a stand-in variant (device policy, `ASYNC_ONLY`) |
| ABSENT | prewarm / seed | BUILDING (BACKGROUND) | promoted to CRITICAL if a draw needs it first |
| ABSENT | a draw needs it, `GFXHOST_Q_BLOCKING` | READY | the render thread waits for the build; under `SYNC_WORKERS` it runs the build itself (no deadlock, §4) |
| BUILDING | build OK | READY | draws from the next one on |
| BUILDING | build failed | FAILED | logged; draws skip it for the rest of the run |
| READY | memory cap, LRU | ABSENT | rebuilt on demand (from the driver cache, usually fast) |
| READY | its rule's re-translation is ready | READY (new key) | §2.4 swap |

### 2.8 Event queue

| From | Event | To | Notes |
|---|---|---|---|
| none | `events_open` OK | OPEN | |
| OPEN | queue full, lossy kind | OPEN | coalesced to the newest; `dropped` counts |
| OPEN | queue full, lossless kind | OPEN | merged into the newest waiting entry of its kind (`dropped` + 1); with none waiting, held back (one entry per kind, `dropped` ≥ 1) and delivered by a later poll as slots free; never lost; the state call has the truth |
| OPEN | device lost | OPEN | `EV_DEVICE_LOST` is delivered |
| OPEN | `events_close` or `gfxhost_destroy` | gone | |

## 3. Observability

| What a test needs | How |
|---|---|
| the frame in which a setter took effect | `s = gfxhost_last_setter_seq(inst)` after the call. The first record (by serial) with `rec.setter_seq_applied >= s` is the frame; since the counter is linearised with presents, a record with `setter_seq_applied < s` never contains it. Markers have no number: a test plugin's `on_draw` sees them in `GfxhostDraw.markers`. |
| `serial` vs guest frame | `GfxhostFrameRecord.serial`: 1 for the first recorded present, +1 per recorded present, never reset. `.frame` (and `GfxhostDraw.frame`): the same count for the guest, restarting at 1 after `gfxhost_reset`. In 1.0, without skipping, `serial - frame` is constant between resets. `gfxhost_stats` takes a serial. |
| a texture "sampled in the last N frames" (VISIBLE) | record a draw that binds it and run the frame (with `GFXHOST_TEST_MANUAL_RENDER`: `gfxhost_test_run_frames`); or `gfxhost_test_mark_sampled(inst, key, version)` in a testing build. `N` = `GFXHOST_VISIBLE_FRAMES` (3) executed frames |
| re-translation finished | `GFXHOST_EV_RETRANSLATED` (`a` = rule id); `gfxhost_rule_state`: `applied_generation == generation`, `pending` 0, `applied_serial` |
| prewarm finished | `GFXHOST_EV_CACHE`; `gfxhost_cache_state.prewarm_state == GFXHOST_PREWARM_DONE`, `prewarm_done == prewarm_total` |
| id frozen | `GFXHOST_EV_CACHE`; `id_state`, `id_frozen_serial`, `id_frozen_by` |
| per-hook cost, budget overruns (F5.5) | `gfxhost_hook_stats`: `calls`, `total_ns`, `max_ns`, `overruns` against `budget_ns`, `budget_errors`; `GfxhostFrameRecord.hook_overruns` per frame |
| queues | `gfxhost_queue_stats` (depth, running, started, coalesced, dropped_stale, aged_up, wait totals); `GfxhostFrameRecord.queue_depth[]`, `queue_wait_max_ns[]`, `retranslations_pending` |
| a ticket finished | `GFXHOST_EV_TICKET`; `gfxhost_ticket_state` |
| a frame was skipped (after 1.0) | `GfxhostFrameRecord.flags & GFXHOST_FRAME_SKIPPED`; `EV_FRAME`.b |
| cache I/O failures | `gfxhost_cache_state.io_errors`; the log |
| the game id and cache paths in use | `gfxhost_cache_state`: `id_name` (`id-<hex>`, `fb-<32 hex>`, or "" while OPEN / OFF), `game_dir` (absolute; exists from the moment it is set: CONFIG at create, FROZEN at the freeze), `pipeline_file` (absolute; `…-_noid.bin` until a freeze; written at the save, so it may not exist yet). The fallback id's value is `id_name` without its prefix, so F4.10's "same id on 10 runs" compares `id_name`. |

**Usage manifest**. With `GfxhostConfig.usage_manifest` set to a path (NULL: none; the core
reads no environment for it, a port takes it from its own command line or `GFXHOST_*` setting), `gfxhost_destroy`
writes that file whatever its flags (it is not a cache save): to `<path>.tmp`, then renamed over `<path>`, so a
reader sees the old file or the new one, never a mix. It holds **names and counts only**: no shader hashes, no
content id, no plugin names, no setting values, nothing read from guest memory, so a manifest can be kept in a
public repository and diffed between runs. Text, UTF-8, one record per line, fields split by one tab, `#` lines are
comments; the scalar lines are `key<TAB>value`, as in a capture manifest (`tools/capture/capidx.py` reads them):

| Line | Meaning |
|---|---|
| `format<TAB>GFXHOST_USAGE <n>` | the format, `GFXHOST_USAGE_FORMAT` (1). A reader refuses another major number |
| `library<TAB>x.y.z`, `host_abi<TAB>n`, `plugin_abi<TAB>n` | the library that wrote it |
| `device_class<TAB><name>` | the device-policy row used: `desktop`, `libmali`, `panvk`, `turnip`, `apple`, `software`, `qcom` |
| `driver<TAB><name>`, `driver_info<TAB><text>` | `VkPhysicalDeviceDriverProperties` (tabs and newlines become spaces) |
| `content_id<TAB>config\|fallback\|none` | which kind of id the run ended with (§2.5), never the id |
| `subsystems<TAB><a,b,...>` | the capture subsystems (`tools/capture/subsystems.tsv` names) the run reached: `device` always, `present` for pacing / scale / present setters, `shader` for any shader rule or variant; from B3 also those of the NVN entry points and translator features below. So "which ports does this change touch" is the capture impact listing run over the ports' manifests |
| `plugins<TAB>n`, `rules<TAB>n` | plugin and effect-module count; shader rules held at destroy |
| `mech<TAB><name><TAB><count>` | a library mechanism reached, with the number of successful calls: `pacing.truthful` / `.hold` / `.fixed` / `.display_ticks`, `scale.match` / `.fixed` / `.factor`, `present.set`, `rules.add`, `rules.enable` (state changes only), `variants.add`, `events.open`, `prep.freeze`; from B3 V1 (testing builds, the C0 bridge's core) `varying.renumbered` (vertex + fragment pairs whose varyings were renumbered) and `varying.bailout` (pairs the renumbering couldn't handle and kept as they were). From B3 sparse, on a sparse-layout instance: `gmem.sparse.bind` and `gmem.sparse.unbind` (chunks bound and unbound, every GPU region), `gmem.sparse.unbound_ref` (lookups that found no pool over the range) and `gmem.sparse.bound_peak_mb` (the most bound at once, MB). Only mechanisms with a count above 0 are listed; refused calls count nothing |
| `quirk<TAB>GFXHOST_Q_<name><TAB><rules>` | a quirk held by that many shader rules (0: not listed) |
| `policy<TAB><key><TAB><value><TAB><source>` | every library knob (§1.2): its effective value and where it came from (`snapshot`, `port`, `policy`, `default`) |
| `setting<TAB><key><TAB>user\|port` | every snapshot entry's key and origin; never its value |
| `nvn<TAB><entry point><TAB><count>` | from B3 (C1, testing builds through the C0 bridge): each NVN entry point the game called through a pointer from `gfxhost_proc`, with its call count (a lookup isn't a call), in the entry-point table's name order |
| `xlat<TAB><feature><TAB><count>` | from B3: each translator feature the shaders used (names from the translator's feature table), with the number of shaders |

A reader ignores record kinds it doesn't know (later formats add kinds within a major number). Lines are in a fixed
order (the table's), and the rows of one kind in the library's table order, so two manifests diff cleanly.

Time in tests comes from `GfxhostPlatform.now_ns` (a virtual clock) and from present serials, never from sleeping.
**Clock rule:** when the platform overrides `now_ns`, every duration the library measures uses it: hook cost and
budget overruns, queue waits, aging, pacing and stats. A test forces an `on_draw` overrun by advancing its clock
past `GFXHOST_BUDGET_ON_DRAW_NS` inside the callback.

## 4. Test seams

- **Synchronous workers:** `GFXHOST_CFG_SYNC_WORKERS`. There are no worker threads, and `gfxhost_run_jobs` runs
  queued jobs on the test thread in scheduler order. Every async path (prewarm, re-translation,
  `WANT_DATA`, pipeline builds) becomes a deterministic sequence.
  **No deadlock in sync mode:** a wait on a worker job (a `BLOCKING` pipeline, a build the render thread needs)
  runs that job inline on the waiting thread, so nothing ever waits for `gfxhost_run_jobs`.
- **Frame stepping:** `GfxhostTestConfig.flags = GFXHOST_TEST_MANUAL_RENDER` (testing builds). The library starts no
  render thread; `gfxhost_test_run_frames(inst, n)` executes recorded frames (including `present_record` and the
  present) on the test thread. With `SYNC_WORKERS` too, the library runs no thread of its own, and a test is one
  deterministic sequence: record, `run_jobs`, `run_frames`, check. **No deadlock here either** (B3 C2): a guest wait
  on queued GPU work (a fence, `nvnQueueFinish`) runs that work on the waiting thread, a recorded present before it
  included, so such a frame has run before `run_frames` is called.
- **Virtual clock:** `GfxhostPlatform` (`now_ns`, `sleep_until_ns`), with the clock rule of §3.
- **Visibility:** `gfxhost_test_mark_sampled` (testing builds), or a real draw (§3).
- **The no-getenv tests** (F5.4) interpose `getenv` in the test executable and count calls from it. That works only
  against the static library, as `tests/b2/b2.mk` links it (`B2_LIB=<archive>`); against a shared-library build they
  would pass vacuously, and the `nm` check of F5.4 is the test instead.
- **Fault injection:** `include/gfxhost_testing.h`, compiled into the library only with `GFXHOST_TESTING`.
  `GfxhostConfig.testing` points to an `GfxhostTestConfig` with a fault table. Each fault has a point
  (`GFXHOST_FAULT_*`) that fires on the `after_n`-th time it is reached, `count` times. Points: device lost,
  host allocation, Vulkan allocation, cache write failure (EIO), full disk (ENOSPC after `arg` bytes), a corrupt
  cache entry (one bit flipped), a busy lock, a pack short read, and a kill (`_exit(GFXHOST_KILL_EXIT_CODE)`, 86: never 77, which harnesses read as
  "skipped") at a named point
  (`GFXHOST_KILL_*`: after the temp write, after the rename, mid-merge, mid seen-list flush, inside destroy).
  `gfxhost_test_fault_counts` says how often each point was reached and fired. A kill test runs the library in a
  child process and expects exit status 86. The kill point is the only `_exit`
  anywhere in the library, so N7.4's `nm` check runs on builds without `GFXHOST_TESTING`. A release library refuses a
  non-NULL `testing` with `E_UNSUPPORTED`.
- **Live objects** (testing builds): `gfxhost_test_live` reports, process-wide, the instances, open event queues and
  host allocations the library still holds; after `gfxhost_destroy` or a failed create they are back to 0 (F5.8,
  C5). It needs no instance and never touches the last error. The B2 tests count `VkInstance` / `VkDevice`
  themselves (`tests/util/b2.h` interposes `vkCreate*` / `vkDestroy*` in the test executable) and check at the end of
  every test that nothing is alive. `bridge_vk` (transitional until M1b) is 1 once the C0
  bridge's NVN core holds the `VkInstance` and `VkDevice` of a destroyed instance it was attached to; the end check
  allows exactly that many of each.
- **Forced device class and tier:** `GfxhostTestConfig.force_device_class` (`GFXHOST_DEVCLASS_*`) picks the
  device-policy row whatever the real device is. `force_perf_tier` sets what plugins see.
- **The CI device:** lavapipe (Mesa's CPU Vulkan driver, `GFXHOST_DEVCLASS_SOFTWARE`), with the Khronos Profiles
  layer (`VK_LAYER_KHRONOS_profiles`) masking extensions, core features, limits and formats down to a captured
  profile of one of our devices (`tests/profiles/`, listed with sources in its README, made by
  `tools/vkjson2profile.py` from Android `cmd gpu vkjson` or `vulkaninfo --json`). **CI never loads a device
  profile directly: it intersects, then layers.** The layer reports whatever the profile says, even where lavapipe
  lacks it, and has no hide-only mode (the RK3588 PanVK profile made lavapipe claim ASTC,
  `VK_EXT_map_memory_placed`, and 186 extensions instead of its 164). So `make profiles-ci` runs
  `tools/profile_intersect.py` on each device profile and lavapipe's own capture (`tests/profiles/lavapipe-host.json`),
  and writes `build/profiles-ci/<name>.json`. That file keeps only what both support: the extensions in both;
  features ANDed; format features ANDed per format and per tiling; each limit at the more restrictive value by its
  vk.xml `limittype` (host value for `exact`, `noauto` and unknown types); the host's queue families; the lower API
  version. Tests load the intersected file. `make profiles-check` runs `tools/profile_probe` under the layer with
  each one and checks the extension count (≤ host), BC / ETC2 / ASTC (= device AND host) and two limits (≤ both):

  | Profile file | Device | Device-policy row (forced) |
  |---|---|---|
  | `rgvitapro-libmali-g52.json` | RG Vita Pro: RK3576, Mali-G52, Arm g25p0, Vulkan 1.3.283 | `GFXHOST_DEVCLASS_LIBMALI` |
  | `rg476h-libmali-g57.json` | RG476H: T820, Mali-G57 | `GFXHOST_DEVCLASS_LIBMALI` |
  | `rg477m-libmali-g615.json` | RG477M: Dimensity 8300, Mali-G615 | `GFXHOST_DEVCLASS_LIBMALI` |
  | `odin2p-adreno740.json` | Odin 2 Portal: Adreno 740, Qualcomm | `GFXHOST_DEVCLASS_QCOM` |
  | `steamdeck-radv-vangogh.json` | Steam Deck: Van Gogh, RADV, Mesa 26.2.6 (gpuinfo.org export, used as is) | `GFXHOST_DEVCLASS_DESKTOP` |
  | `rp4pro-libmali-g77.json` | Retroid Pocket 4 Pro: Dimensity 1100, Mali-G77, Arm (gpuinfo.org export) | `GFXHOST_DEVCLASS_LIBMALI` |
  | `xiaomi-m332bf-adreno830.json` | Adreno 830 (8 Elite), Qualcomm 512.800 (gpuinfo.org export; stands in for the Odin 3) | `GFXHOST_DEVCLASS_QCOM` |
  | `rk3588-panvk-g610.json` (+ `-mesamain`) | Rock 5B: Mali-G610, PanVK Mesa 26.2.4 (and Mesa main) | `GFXHOST_DEVCLASS_PANVK` |
  | `qcs6490-turnip-a643.json` | Dragon Q6A: Adreno 643, Turnip Mesa 26.1.3 | `GFXHOST_DEVCLASS_TURNIP` |
  | `lavapipe-host.json` | the CI host: lavapipe, Mesa 25.2.8, LLVM 20.1.2 (Ubuntu 24.04) | none: the host side of every intersection, never loaded alone |
  | `rk3588-libmali-g610.json` | Rock 5B: Mali-G610, libmali g29p1 (Vulkan 1.4.305) | `GFXHOST_DEVCLASS_LIBMALI` |

  The vkjson profiles carry no extension feature structs (except `VK_KHR_shader_float16_int8`), so they don't
  mask extension features; gpuinfo.org profile exports and `vulkaninfo -j` captures carry them all and need no conversion.

  The layer is enabled through the loader's environment (`VK_ADD_LAYER_PATH` where it isn't installed system-wide,
  on build host `<profiles layer prefix>/share/vulkan/explicit_layer.d`; `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_profiles`,
  `VK_KHRONOS_PROFILES_PROFILE_FILE=<the intersected file>`, and `VK_KHRONOS_PROFILES_SIMULATE_CAPABILITIES` for the feature,
  property, extension and format bits). The layer reads that environment, not the library. **Masking can only
  remove features**, and after the intersection it does only that. The device-policy row still comes from
  `force_device_class` / `force_perf_tier` (the layer doesn't change the driver id lavapipe reports). A machine
  without the layer skips profile tests with a reason naming it. No B2 test needs the layer.
- **The `hw` tag:** a test that needs something lavapipe can't do is tagged `hw` (`hw_*` in its name) and runs
  only on the boards in the bench harness, never on lavapipe: every test of the dma-buf, udmabuf and host-import
  backings (lavapipe imports none of them), placed memory maps, and any feature or format the profile
  has but lavapipe lacks (ASTC sampling, for example). *(B3 note, 2026-11-08: lavapipe 25.2 does import dma-bufs
  and host pointers, so its udmabuf and import backings run on an x86_64 build host too; it has no placed map. `hw_*`
  cases run only with `TH_HW=1`. `make test-hw HW_ICD=<icd json>` runs them on the build host's lavapipe or RADV.
  The boards run the same aarch64 binary through `bench/queue-b3hw.sh` under the device lock. A backing the device
  or kernel lacks skips with "hw:".)*

## 5. Oracles

### 5.1 Three kinds of truth

| What | Oracle | How it is used |
|---|---|---|
| **Hardware behaviour:** texture sizes and alignment, block-linear swizzle, formats, translator semantics (instruction results), counters and report values | **Ryujinx (MIT)** as the reference, cited per test row (path at a pinned commit of a maintained MIT fork; TODO: pin it) | the expected value or algorithm in the test cites e.g. `Ryujinx.Graphics.Texture/SizeCalculator.cs`, `BlockLinearLayout.cs`, `Ryujinx.Graphics.Shader/Instructions/*`, `Ryujinx.Graphics.Gpu/Engine/Threed/*` (counters) |
| **NVN API facts:** what the NVN calls return to the game (`nvnDeviceGetInteger`, handle packing, storage sizes) | the MIT recomp runtimes (LASRecomp's `src/nvn`, kirikae, nathsou/nx) and public notes, **checked against Ryujinx captures** (the game's own NVN running under Ryujinx), which are kept outside the repo | `tests/data/nvn_queries.tsv` (§5.3) |
| **No regression during extraction** (M1) | the current reference port build | two games' shader corpora translated byte-identical to the pinned base (`530a4d9`, COUPLING); the 5-run bench spread; screenshot diffs (§5.7) |

Code from GPL-licensed emulators is never an oracle and never read for this; their output isn't either. **In CI the NVN-facts oracle is `la-value` only:** Ryujinx captures need the game's files and run outside
CI, so they upgrade a row to `checked` offline; a fresh test writer works against the `la-value` rows.
The planned method-stream oracle (after M1a) does this comparison mechanically, a whole
frame at a time, and is the intended way rows move to `checked`.

### 5.2 Hash test vectors

`tests/data/hash_vectors.tsv` comes from `tools/hashvec.c` (`make hash-vectors`), built against the vendored
xxHash 0.8.3 (`third_party/xxhash`); `make abi-check` regenerates it and fails on a difference. It has no game
data: each input is a generator spec that any test rebuilds, for the row's byte count `n`:
- `fill:<hex byte>`: `n` bytes of that value;
- `seq:<mul>:<add>` (decimal): byte i = (i × mul + add) & 0xff, for i = 0 .. n − 1;
- `ascii:<text>`: the text's bytes; `n` is its length;
- `words:<hex>,<hex>,...` (up to 16 words): byte i = byte (i mod 4) of word ⌊i / 4⌋ mod k, little-endian, so the
  words repeat to fill `n` bytes (`n` need not be a multiple of 4);
- `hashes:<hex>,...` (fallback rows only): the list of 64-bit `HASH_V1` values, in the order given.

The
XXH3 rows were cross-checked against the system's libxxhash 0.8.2 on 2026-11-06. The definitions:
- **`GFXHOST_HASH_V1`:** FNV-1a 64 (offset `0xcbf29ce484222325`, prime `0x100000001b3`) over the first
  `const_offset + const_size` bytes of the blob. Bytes after them don't count (vector `h-trailing-ignored`).
  `const_offset` 0 means no code (`E_INVALID`; the hash would be 0, which is never valid). The shader vectors
  were checked against LASRecomp's `shader_code_hash` (`src/nvn/shader_prep.c`) on 2026-11-06: all equal.
- **`GFXHOST_TEXKEY_V1`**: XXH3-64 (seed 0) over a 40-byte header of ten
  little-endian u32 (`1`, `nvn_format`, `width`, `height`, `depth`, `level`, `layer` (array layer or 3D slice),
  GOB height log2, GOB depth log2, the subresource's byte size) followed by the subresource's guest bytes as
  stored (swizzled). 0 is mapped to 1. Vectors `t-*`: level, layer, slice and block-height variants of the same
  bytes give different keys.
- **Fallback game id:** XXH3-128 over the sorted distinct `HASH_V1` values (each u64 LE), written as `fb-` and
  the canonical (big-endian) 32 lowercase hex digits; a config id is `id-` and its bytes in lowercase hex, two
  digits per byte in byte order (§2.5 hex rule). Vectors `f-*`: order and
  duplicates don't change it.

### 5.3 `tests/data/nvn_queries.tsv`

The file is tab-separated, with `#` comment lines. Columns:

| Column | Content |
|---|---|
| `query` | the NVN call and its argument (an index where the NVN enum name isn't confirmed yet) |
| `name` | the enum name, or `TODO(<intended source>)` |
| `value` | what the library returns (decimal, `0x` hex, or an expression for formulas) |
| `source` | an MIT runtime (file and function) or a public note (URL); never GPL code, never game data |
| `check` | the independent check: a Ryujinx capture kept outside the repo, or `TODO` |
| `status` | `la-value`: LAS Recomp's current value (the no-regression oracle; the fact isn't checked yet), `measured`: a value measured on the X1 as MIT sources carry it (`src/nvn/devinfo.h`), `checked`, or `TODO` |

The file is filled from LASRecomp's `device_integer` table (MIT), plus timestamp conversion and handle packing.
Every row is `la-value` until a Ryujinx capture checks it, except the `nvnDeviceGetInteger` rows 2-94, which hold
the X1's measured table (`measured`, pinned by `tests/core/t_core_devinfo.c`). Texture storage size and alignment and pool alignment
are `TODO` rows, with Ryujinx and kirikae as the intended sources.

### 5.4 GLSL ABI v1 corpus

Layout: `tests/glsl_abi/accept/*.glsl` and `tests/glsl_abi/reject/*.glsl`. The first lines of each file:

```
// kind: snippet:VS_PROLOGUE | snippet:FS_EPILOGUE | snippet:OUT_TRANSFORM | snippet:INSERT | snippet:PATCH | replace:VS | replace:FS
// expect: OK | E_GLSL_ABI <construct>          (reject files name the construct last_error must mention)
// original: <synthetic shader id from §7>      (replace:* only: the interface it must match)
```

Seed cases, one file each:
- accept:
  - each builtin (`gfxhost_out`, `GFXHOST_CB`, `gfxhost_pcb`, `GFXHOST_VARIANT_<n>`, `GFXHOST_TEX`, `GFXHOST_SAMPLER`);
  - fp16 types;
  - `[[unroll]]`;
  - a VS replacement and an FS replacement matching their originals.
- reject:
  - a `#version` line;
  - an `#extension` line;
  - `subgroupAdd`;
  - `image2D`;
  - `double`;
  - `int64_t`;
  - a `layout(set = 0, binding = 1)` declaration;
  - a `uniform` block;
  - a `push_constant` block.

  Size is not content: a snippet or replacement over `GFXHOST_MAX_SNIPPET_BYTES` is `E_LIMIT` (§6, precedence §0),
  tested in the limits tests, not in this corpus.
- replace, mismatch (accepted at create, then `REPLACE_MISMATCH` when the original is seen):
  - an output the original writes is missing;
  - it reads a location the original doesn't.

The same corpus runs against lavapipe and against each profile (§4). Every accept file must build on every
profile.

### 5.5 Decode and transcode tolerances

| Path | Reference | Tolerance |
|---|---|---|
| ASTC LDR → RGBA8 (run time) | the ASTC specification's decode, as implemented by Arm's `astcenc` decompressor (test tool only, never linked into the library) | bit-exact |
| BC1-3 → RGBA8, BC4 → R8, BC5 → RG8 (run time, §1.18) | the formats' exact definition in floating point (`tests/core/t_core_texdec.c`), and a BC GPU's decode of the same synthetic blocks (`tests/data/bc_ref.bin`, RADV, `make bc-ref`) | max abs error ≤ 1 per channel vs the exact decode; ≤ 2 vs the GPU (RADV's own interpolation is up to 2 off the exact values) |
| BC1 / BC3 → ASTC 4×4 (run time, §1.18 `NXGLUE_DEBUG_TUNE=tex_direct`) | the BC decode above (bcdec), against the ASTC blocks decoded by `astc.c` (bit-exact with `astcenc`; `tests/core/t_core_texdec.c`, every block path) | BC1 colour ≤ 2, alpha exact (colour under alpha 0 is the block's first endpoint, not black); BC3 with constant alpha in the block colour ≤ 2, alpha exact; BC3 with varying alpha colour ≤ 6, alpha ≤ 48 (4 alpha levels per block) |
| BC6H → RGBA16F, BC7 → RGBA8 (run time, §1.18) | a BC GPU's decode (`tests/data/bc_ref.bin`) | BC7 bit-exact; BC6H ≤ 1 ULP of half |
| ETC2 / EAC → RGBA8 (run time) | the Khronos specification's decode | bit-exact |
| prepare-step re-encode (BC7 → ASTC 4×4, BC → ETC2) | the decoded source | **provisional:** PSNR ≥ 38 dB (RGB), alpha max error ≤ 8; logged per texture |

### 5.6 `vs_sim` against the GPU

The vertex shader, run by the translator on lavapipe and on a board with transform feedback capture, against
`vs_sim` on the same synthetic input (§7). Tolerance per clip component: |Δ| ≤ 1e-5 × max(1, |x|). After the
perspective divide, at 1920×1080: ≤ 1/16 pixel.

### 5.7 Screenshot diffs

| Comparison | Threshold |
|---|---|
| M1 extraction vs the LAS Recomp build, same device and settings, deterministic scene (scripted input, fixed guest clock) | ≥ 99.9 % of pixels with max channel difference ≤ 2; none > 16 outside masks; PSNR ≥ 45 dB. Masks: the game's clock and frame-time widgets only, listed per scene |
| across devices (lavapipe vs a board) | informative only: PSNR ≥ 30 dB, reported, never failing |
| translation-quirk swap (§2.4) | the frame before `applied_serial` matches the old reference, and the frame at it the new one, at the same-device thresholds |

### 5.8 Validated records

A **validated record** says that one port build ran green on one device class and driver with one library build. It
lives in the port's repository, not the library's (the library repository keeps only its capture records,
`validated.tsv` of `tools/capture/capidx.py`, in the captures folder), as `profile/validated.tsv`: a header line naming the columns, then one
line per run, tab-separated, appended (the newest record per (port, device class, driver) is the last green one):

| Column | Value |
|---|---|
| `port` | the port's short name (`demo`, `game2`, ...) |
| `port_commit` | the port's commit (12+ hex) |
| `device_class` | as the manifest's `device_class` |
| `driver` | as the manifest's `driver`, then a space and the driver version (`driver_info`) |
| `board` | the machine, free text without tabs (`rk3588-a`, `qcs6490`) |
| `library` | the manifest's `library` version |
| `library_commit` | the library commit the port built against |
| `manifest` | the usage manifest's file name under `profile/usage/` in the port's repository (the newest per (device class, driver) is kept) |
| `date` | ISO 8601 day |
| `result` | `green` or `red` |
| `note` | free text, may be empty |

A library change is checked against the ports whose newest manifests reach what it touched (their `subsystems`,
`mech`, `quirk`, `policy` and, from B3, `nvn` and `xlat` rows); each such port's last green record per (device class,
driver) is what it must still match. No game data enters either file (the manifest rules above).

## 6. Limits

**Kinds**: **derived** = follows from a format, an API or another limit; **sized** = a margin over the corpus
or the ports we know (stays unless a port needs more); **provisional** = a placeholder measured in M1b, then fixed;
**budget** = a time or cost bound on a callback. "No basis" marks a number with no measurement behind it, with the
proposal that stands until one exists. Struct sizes are LP64, from `tests/abi/layout_lp64.h`. Corpus numbers are
from a shader census of five games (unique stages: 27,196, 25,320, 13,994, 9,006 and 8,796).

| Limit | Value | Exceeding it | Why (kind) |
|---|---|---|---|
| instances per process | 1 | `E_BUSY` | one device and one guest address space per process; more later without an API break (F5.2) (derived) |
| plugins + effect modules (`GFXHOST_MAX_PLUGINS`) | 16 | `E_LIMIT` at create | one game plugin plus the effect modules (SMAA, upscalers, interpolation, debug HUD) plus user post-effects: about 2× the modules F6.7 names. `GfxhostPlugin` 184 B, so 3 KiB copied; on_draw dispatch is linear in plugins with an interest bit, 16 × the 20 µs budget is the worst case per draw (sized) |
| shader rules per instance (`GFXHOST_MAX_RULES`) | 262,144 | `E_LIMIT` (create / `add_shader_rules`) | about 10× the largest corpus (27,196 unique stages, the next 25,320); real ports use a handful to a few hundred. `GfxhostShaderRule` 56 B (with `note`, `build_hang_ms` and `lmem_bytes`, which fills the tail padding) × 262,144 ≈ 14 MiB at the limit; matched by a hash table on (stage, hash), so the count doesn't change draw or translation cost (sized) |
| total replacement and snippet GLSL per instance (`GFXHOST_MAX_GLSL_BYTES`) | 64 MiB | `E_LIMIT` at create or `add_shader_rules`, all or nothing (the call adds nothing) | Without it 262,144 × 64 KiB ≈ 16 GiB could be accepted. The same cap as variant text: 64 MiB holds about 1,000 maximal replacements or every stage of the largest game at 2.4 KiB of GLSL each (sized) |
| display ticks per present (`GFXHOST_MAX_DISPLAY_TICKS`) | 8 | `E_LIMIT` (`gfxhost_pacing_set`) | n = 8 is 7.5 fps at 60 Hz, below any game's floor; ports use 1 to 3. **No basis** beyond that (proposal) |
| one GPU region with the whole heap off (`GFXHOST_MAX_POOL_REGION_BYTES`) | 2 GiB (one game makes a 1245 MB pool) | `nvnMemoryPoolInitialize` returns false (core); pool registration fails (B2) | known pools are under 200 MB (§1.14); the limit catches a whole heap or address space given as one pool |
| target rules per plugin | 1,024 | `E_LIMIT` at create | **no basis** (no port has them yet). Proposal: keep. `GfxhostTargetRule` 56 B → 56 KiB; scanned linearly at target creation only, ~5 µs for 1,024, inside the 50 µs `on_target_create` budget (budget) |
| texture rules per plugin | 65,536 | `E_LIMIT` at create | for texture-replacement packs, which run to thousands or tens of thousands of textures; **no corpus number** yet. `GfxhostTextureRule` 24 B → 1.5 MiB; looked up by stable key in a hash table (sized; recheck against the first real pack in M1b) |
| snippets per plugin (`GFXHOST_MAX_SNIPPETS`) | 256 | `E_LIMIT` at create | **no basis** (no port has them yet). Proposal: keep; the bytes are bounded by `GFXHOST_MAX_GLSL_BYTES`. `GfxhostSnippet` 24 B (sized) |
| bytes per rule note (`GFXHOST_MAX_RULE_NOTE_BYTES`) | 512, without the NUL | `E_LIMIT` (create, `add_shader_rules`, `gfxhost_util_rules_parse` with the line number) | a sentence or three of "why" per rule; **no basis** beyond that. At `GFXHOST_MAX_RULES` the notes could reach 128 MiB, but real rule sets are a few hundred rules (sized) |
| bytes per snippet or replacement (`GFXHOST_MAX_SNIPPET_BYTES`) | 65,536 | `E_LIMIT` | a whole replacement stage. **No measurement:** the largest translated GLSL in the corpus is to be measured in M1b; 64 KiB is the proposal (provisional) |
| inserts per `GfxhostShaderEdit` | 64 | the edit is rejected for that shader (logged, counted in `hook_stats.budget_errors`), and the shader is translated without it | `GfxhostShaderInsert` 16 B → 1 KiB per edit; one insert per snippet kind and output, with a wide margin (sized) |
| passes per plugin | 16 | `E_LIMIT` at create | each pass runs every frame: 16 × the 200 µs `record` budget = 3.2 ms, a fifth of a 60 fps frame, is the worst a plugin may cost. `GfxhostPassDesc` 48 B (budget) |
| splits per draw (`GFXHOST_MAX_SPLITS`) | 16 | the edit's split part is ignored for that draw; counted | each split is one more GPU draw; 16 bounds the expansion of one guest draw (budget) |
| `tex_subst` per draw | 32 | as splits | NVN's texture bindings per stage (32), so every binding can be substituted (derived) |
| `cb_copy_len` | 65,536 (one Maxwell constant buffer) | as splits | one Maxwell constant buffer (derived) |
| markers per plugin between two of its draws | 64 | `E_LIMIT` from `gfxhost_cmd_marker`; not recorded | `GfxhostMarker` 16 B → 1 KiB delivered per draw; **no basis** for the count. Proposal: keep (sized) |
| `GfxhostInlineCtx.scratch_len` | ≥ 65,536 (guaranteed minimum) | n/a | one constant buffer's worth, so a plugin can build a `cb_copy` in it (derived) |
| guest regions | 16 | `E_LIMIT` at create | a recomp maps code / data, heap, alias and a few mapped areas; **no count measured** (proposal: keep, check LAS Recomp's in M1a). `GfxhostGuestRegion` 48 B; up to 16 GB each (sized) |
| settings | 1,024; key ≤ 64 bytes; value ≤ 4,096 bytes | `E_LIMIT` at create | LAS Recomp reads 171 distinct variables (COUPLING), so about 6×; at the limit 1,024 × (24 B + 64 + 4,096) ≈ 4 MiB copied (sized) |
| thread placements (`GFXHOST_MAX_THREAD_PLACEMENTS` = `GFXHOST_THREAD_ROLE_COUNT`) | 6, one per role | `E_LIMIT` at create (a duplicate role within the limit: `E_INVALID`) | one per role (derived) |
| event queues open | 8 | `E_LIMIT` | subscribers: the port, plugin threads, a debug HUD, the bench harness: 2× those. At full depth 8 × 4,096 × 40 B (`GfxhostEvent`) ≈ 1.3 MiB (sized) |
| event queue depth | 1 .. 4,096 | `E_INVALID` | lossy kinds coalesce and lossless kinds merge, so depth only bounds memory: 160 KiB per queue (sized) |
| outstanding tickets (WAITING, or DONE and not yet retired) | 4,096 | `on_texture`: the event carries `GFXHOST_TICKET_NONE`, and `PENDING` / `WANT_DATA` are treated as `KEEP` (counted); `readback_request`: `E_LIMIT` | a scene load with a texture pack asks for hundreds of textures at once; **no measurement** (provisional: M1b, LAS Recomp's area loads with a pack). The slot table at ~64 B per ticket is 256 KiB |
| readbacks in flight | 4 | `E_LIMIT` | frames in flight (≤ 3) plus one; each holds a staging copy of a target, ~8 MiB at 1080p RGBA8, so ~32 MiB at the limit (derived) |
| packs open | 16 | `E_LIMIT` | the game's pack, its updates and DLC, and a few mod packs; **no basis**. Proposal: keep; each open pack costs its index (sized) |
| blob size (`const_offset + const_size`) | 4 MiB | `E_INVALID` | a bound for malformed input; Maxwell stages are far smaller. **To measure** the corpus maximum in M1b (provisional) |
| blobs per `prep_add` | 65,536 | `E_LIMIT` | 2.4× the largest game (27,196), so one batch can carry a whole game; the array is 40 B × 65,536 = 2.5 MiB (`GfxhostShaderBlob`) (sized) |
| variant text | 64 MiB | `E_LIMIT` | LAS Recomp's seed is 1,585 lines, 238 KiB (154 B per line, 0.18 lines per stage); every stage of the largest game at 10 variants is ~42 MB, so 64 MiB is about 1.5× that and 270× LAS Recomp (sized) |
| frames `gfxhost_stats` keeps | 64 | `E_NOT_FOUND` | about one second at 60 fps; `GfxhostFrameRecord` 200 B → 12.5 KiB (sized) |
| cache size cap (default, `GFXHOST_CACHE_MAX_MB`) | 2,048 MB | pruned (pseudo-LRU, per file) | 2× Mesa's 1 GiB disk-cache default, because one root is shared by every game's SPIR-V and pipelines (sized) |
| game id | 32 bytes | `E_INVALID` | the size of a main NSO's module (build) id (derived) |
| `cache_root` (`GFXHOST_MAX_CACHE_ROOT_BYTES`) | 512 bytes | `E_LIMIT` at create | so the longest path under it (driver folder, `pipelines-id-<64 hex>.bin`) fits `GFXHOST_CACHE_PATH_MAX` (derived) |
| 64-bit counters (`setter_seq`, a rule's `generation`, frame and present serials, `dropped`) | 2^64 | not expected to wrap in a process lifetime; past `UINT64_MAX` the behaviour is undefined, except `dropped`, which saturates (§1.8) | at one change per nanosecond, 2^64 is about 584 years |
| `vs_sim` cost (instructions × vertices) | 5,000 = half of the 20 µs `on_draw` budget ÷ 2 ns per op (both provisional, re-derived together in M1b) | `E_BUDGET` | derived from the `on_draw` budget (budget, provisional) |
| BACKGROUND → VISIBLE aging | 1 s | moved up, counted | provisional (M1b): long enough not to starve visible work during a load |
| VISIBLE → CRITICAL aging | 250 ms | moved up, counted | provisional (M1b): about 15 frames at 60 fps before a visible texture or re-translation is forced |
| workers reserved for CRITICAL / I/O cap | N = 1: none / none; N ≥ 2: 1 / N − 1 | n/a | one worker always free for a draw that waits (derived) |
| `cb_scan` per call | 4,096 bytes; pattern ≤ 256 | `E_BUDGET`; `E_INVALID` | at ~1 ns per byte, 4 µs, a fifth of the `on_draw` budget (budget) |
| `on_draw` budget | 20 µs, provisional | overrun counted and logged; the result still applies | about 0.1 % of a 16.7 ms frame per draw at LAS Recomp's draw counts (provisional, M1b) |
| `on_texture`, `on_target_create` budget | 50 µs, provisional | as above | once per upload or target, not per draw (provisional, M1b) |
| pass `enabled` / `record` budget | 5 µs / 200 µs, provisional | as above | `enabled` runs every frame for every pass; `record` records a pass (provisional, M1b) |
| inline log lines per frame | 256 | dropped, counted | keeps a misbehaving plugin from flooding the log (budget) |
| fault table entries (`GfxhostTestConfig`) | 64 | `E_LIMIT` | test-only; more than any test needs (sized) |
| `GfxhostCacheState` names (`GFXHOST_CACHE_ID_NAME_MAX`, `GFXHOST_CACHE_PATH_MAX`) | 72 / 1,024 bytes with the NUL | n/a (`cache_root` is capped so the paths fit) | `id-` + 64 hex + NUL; the path cap above (derived) |

All of these are macros in the header (`GFXHOST_MAX_*`, `GFXHOST_BUDGET_*`, `GFXHOST_VS_SIM_BUDGET_OPS`, `GFXHOST_CB_SCAN_*`,
`GFXHOST_STATS_HISTORY`; the fault table's in `gfxhost_testing.h`). A test uses the macro, never the number.

## 7. Synthetic shader input: the Maxwell emitter

Tests need shader code without game data. `tests/util/mxemit.{h,c}` (M1b, test-only, MIT) is a small emitter
for Maxwell (SM 5.x, as on the Switch's GM20B) that writes a complete stage blob:

- **Output:** an `GfxhostShaderBlob` in NVN's layout, as the GPU's program address holds it: for
  graphics stages the 0x30-byte NVN header, the Shader Program Header at 0x30 (0x50 bytes, layout from NVIDIA's
  open-gpu-doc "Shader Program Header", MIT) and the instruction stream at 0x80; compute code from the start; then
  the constant section. `GFXHOST_HASH_V1` starts at byte 0, as the core's hash does.
  `const_offset` and `const_size` are set as NVN lays them out. The same calls always give the same bytes, so
  hashes in tests are stable.
- **Encodings:** from envytools' gm107 tables (MIT) and Ryujinx's `InstTable` (MIT), cross-checked; the
  extracted opcode masks become `tests/util/mxemit_ops.h`, generated, in M1b. A scheduling control word is emitted before every three
  instructions with conservative stall counts, so the code is valid for the translator, not tuned for hardware.
- **API (enough for the contract tests):**
  - `mx_begin(stage)` / `mx_end(&blob)`;
  - `mx_attr_in(k)` and `mx_attr_out(k)` (IPA / AST of generic attribute *k*), `mx_pos_out()`, `mx_color_out(k)`;
  - `mx_mov32i`, `mx_mov`, `mx_fadd`, `mx_fmul`, `mx_ffma`, `mx_iadd`, `mx_shl`, `mx_lop`, `mx_fsetp` /
    `mx_isetp` with a predicate, `mx_bra` (forward only), `mx_exit`;
  - `mx_ldc(slot, byte_offset)` (constant buffer reads), `mx_tex(slot, coords)` (2D sample), `mx_const(words, n)`
    (the constant section);
  - `mx_pad_to(pc)` and `mx_nop`, so tests place an instruction at a chosen pc (the insert-at-pc and
    signature-check tests use this instead of LAS Recomp's light-tile code).
- **Uses:**
  - the `HASH_V1` vectors on real-shaped blobs;
  - translator round trips, checked against lavapipe;
  - `vs_sim` tolerance (§5.6) and its cost bound (a VS of a known instruction count);
  - replacement-interface matching (§5.4: originals with known input and output locations);
  - re-translation and rule tests (any number of distinct shaders);
  - prewarm and fallback-id tests (blob sets with chosen hashes).
- **Not in scope:** any instruction no test needs, any game's code, any captured shader.
  covers real shaders, which stay on the player's device.

## 8. Driving the guest: `tests/util/nvnscript`

Most B3 and M1b tests need command buffers, uploads, draws and presents. They drive the library the way a game
does, through the NVN entry points, by name. No Nintendo header is used or needed.

**The signature table.** `tests/data/nvn_signatures.tsv` is generated from the library's own entry points by
`tools/gen_nvn_signatures.py` (`NVN(name) { ... }` in `src/nvn`), and `make abi-check` fails when it is stale.
Columns:
- `name`;
- `x`: integer or pointer registers read;
- `v`: float registers read;
- `ptr`: which x registers are pointers;
- `obj`: bytes of the object at x0 that the call touches;
- `ret`: x, v or -;
- `indirect`: 1 when the body hands the arguments to a helper, so the counts are lower bounds;
- `where`: file and line;
- `a32`: the AAPCS32 class of each integer argument, for a port whose guest is ILP32 (A32): `p` pointer, `w`
  32-bit word, `s` signed word (ptrdiff_t, sign-extended), `D` 64-bit integer (an even register pair or an 8-byte
  aligned stack dword). It is derived from `AP()`, `AD()`, `AS()` and 32-bit casts; a body the derivation cannot see
  through (a raw `A(i)` read, or `indirect`) carries a reviewed `// a32: <class>` comment on its `NVN` line, and
  `make abi-check` fails on any entry point without a class. `tools/gen_a32_thunks.py` turns the column into the
  table and inline marshalling helpers such a port includes (`tests/abi/a32_thunks.c` checks the placement). The
  output is checked in as `include/gfxhost_a32_sigs.h` (`make nvn-signatures` rewrites it, `make abi-check` fails when
  it is stale), so a port build runs no Python.
  PLAIN entry points of cmdbuf.c are rows too.

It describes our implementation's view of each call, which is what a test of that implementation needs. Facts
about NVN itself are in `nvn_queries.tsv`, §5.3.

**Object memory.** NVN objects are guest memory the game allocates. nvnscript allocates each object from a
committed `GFXHOST_MEM_HEAP` region, as large as the biggest `obj` of any call on that object's type, rounded up to
64 bytes, and at least `NVS_OBJ_MIN` (512: the core keeps its own structs in an object,
which the `obj` column doesn't count). The region comes from `nvs_heap_region(r, id, len)`, identity-mapped (guest
address = host address) while the core runs behind the C0 bridge. Guest-visible buffers (pools, command memory) come from the same region at the alignment
the script gives.

**API** (`tests/util/nvnscript.h`, test-only):

```c
typedef struct NvsScript NvsScript;
NvsScript *nvs_open(GfxhostInstance *inst, uint32_t heap_region_id);       // objects come from this region
uint64_t   nvs_alloc(NvsScript *s, uint64_t bytes, uint64_t align);      // guest address, zeroed
uint64_t   nvs_call(NvsScript *s, const char *nvn_name, const uint64_t *x, uint32_t nx,
                    const float *v, uint32_t nv);                          // checks nx / nv against the table
GfxhostResult nvs_run(NvsScript *s, const char *text, uint64_t len);       // the script format below
uint64_t   nvs_var(NvsScript *s, const char *name);                      // a $name bound by the script
void       nvs_close(NvsScript *s);
```

`nvs_call` looks the entry point up with `gfxhost_proc`, fills `GfxhostArgs` (x, v, a guest context of its own,
`inst`), calls it on the calling thread (which must be a port thread that may act as a guest thread), and returns
x0 (or the bits of v0 when `ret` is v). It fails the test when `nx` or `nv` is below the table's `x` or `v` for a
non-indirect call.

**Script format** (one statement per line; `#` comments):

```
$name = alloc <bytes> [align <n>]          # guest memory
$name = obj <NvnType>                      # an object sized from the table
[$name =] call <nvnName> <arg> ...         # args: $var, $var+<off>, integers, hex, <float>f
write $var+<off> u32|u64|f32 <value>       # poke guest memory
upload $var+<off> <spec> <bytes>           # bytes from a generator spec (CONTRACTS §5.2)
expect <expr> == <value>                   # <expr>: call ..., $var[+off], u32|u64|f32 $var+off (guest memory),
                                           # stats.<field>; a mismatch fails nvs_run with E_INVALID
[$n =] shader $var <mxemit-id>             # an emitter blob (§7) copied to $var; : its size (emit-vs-passthrough,
                                           # emit-fs-texture0, emit-vs-fullscreen; tests/util/mx.h)
frames <n>                                 # gfxhost_test_run_frames(n) under MANUAL_RENDER
jobs                                       # gfxhost_run_jobs(0) under SYNC_WORKERS
```

**Worked example**: create a device and a queue, make a 64×64 RGBA8 texture, upload into it, record one
draw, present one frame. (The argument order is the one the table and our code use; the layouts of the
builders are whatever `obj` says, and the script fills them only through calls, never by offset. The argument
orders were checked against `src/nvn/objects.c` and `cmdbuf.c` on 2026-11-06.)

```
$devb = obj NVNdeviceBuilder
call nvnDeviceBuilderSetDefaults $devb
call nvnDeviceBuilderSetFlags $devb 0
$dev = obj NVNdevice
expect call nvnDeviceInitialize $dev $devb == 1

$qb = obj NVNqueueBuilder
call nvnQueueBuilderSetDevice $qb $dev
call nvnQueueBuilderSetDefaults $qb
$q = obj NVNqueue
expect call nvnQueueInitialize $q $qb == 1

$poolmem = alloc 0x100000 align 0x1000
$pb = obj NVNmemoryPoolBuilder
call nvnMemoryPoolBuilderSetDevice $pb $dev
call nvnMemoryPoolBuilderSetDefaults $pb
call nvnMemoryPoolBuilderSetStorage $pb $poolmem 0x100000
$pool = obj NVNmemoryPool
expect call nvnMemoryPoolInitialize $pool $pb == 1

$tb = obj NVNtextureBuilder
call nvnTextureBuilderSetDevice $tb $dev
call nvnTextureBuilderSetDefaults $tb
call nvnTextureBuilderSetSize2D $tb 64 64
call nvnTextureBuilderSetFormat $tb 0x25                     # RGBA8 (formats.c:18)
call nvnTextureBuilderSetStorage $tb $pool 0
$tex = obj NVNtexture
expect call nvnTextureInitialize $tex $tb == 1
upload $poolmem+0 seq:1:0 16384                              # level 0, as the guest would write it

$cb = obj NVNcommandBuffer
call nvnCommandBufferInitialize $cb $dev
call nvnCommandBufferAddCommandMemory $cb $pool 0x80000 0x10000   # pool, offset, size
call nvnCommandBufferBeginRecording $cb
$vs = alloc 0x1000 align 0x100
shader $vs emit-vs-fullscreen
$fs = alloc 0x1000 align 0x100
shader $fs emit-fs-texture0
# program and texture binding: nvnProgramInitialize / SetShaders with $vs, $fs; nvnCommandBufferBindProgram;
# nvnCommandBufferBindTexture with nvnDeviceGetTextureHandle(...)
call nvnCommandBufferDrawArrays $cb 4 0 3                    # mode 4 = triangles (exec.c), first 0, count 3
$handle = call nvnCommandBufferEndRecording $cb
$handles = alloc 8
write $handles+0 u64 $handle
call nvnQueueSubmitCommands $q 1 $handles                    # count, pointer to the handles

$win = obj NVNwindow                                         # window builder calls as for the others
$idx = alloc 8
call nvnWindowAcquireTexture $win 0 $idx                     # no sync; writes the index to $idx
call nvnQueuePresentTexture $q $win 0                        # queue, window, index
frames 1
expect stats.draws == 1
```

The example is the acceptance test of nvnscript itself (F6.23), on lavapipe with `SYNC_WORKERS` and
`MANUAL_RENDER`. **B3 status:** `tests/b2/t_script.c` runs it to `nvnQueueFinish` (device, queue, pool,
texture and upload, a command buffer that clears the texture and copies it into pool memory with
`nvnCommandBufferCopyTextureToBuffer`, the submit), then checks the copy in guest memory; since C2
`t_script_example_present` runs the window, the present, `frames 1` and `stats.serial`, with `stats.draws` 0. `tests/util/mx.h` now encodes
`emit-vs-fullscreen` (`mx_vs_fullscreen`: SHL, LOP32I, I2F, FMUL32I and FADD32I added; it translates, checked by
`keytest` and `t_lib_xlat_vs_fullscreen`). The draw still waits for the program and texture binding lines, which are
comments until M1b spells them out. `nvnscript.h` also has the frame
setup the frame tests share (`nvs_frames_env`, `nvs_present`).

Some lines are marked with a comment that names calls instead of spelling them out. In M1b each of them becomes
explicit calls, with the arguments the signature table gives. No line may use a builder offset directly. The
format number `0x25` is the NVN value our `formats.c` maps to `VK_FORMAT_R8G8B8A8_UNORM`; it is a fact about
NVN, so it is also an `nvn_queries.tsv` row (TODO, `la-value`).

### 8.1 Planned: command memory (not built)

Four nvnscript tests for the host-record model. They are planned, not
written: they need nvnscript (M1b). Once written they run red against the stub, and from B3 on the
library on lavapipe.

| Test | What it does | Pass when |
|---|---|---|
| `t_cmd_lm3_handle_patch` | AddCommandMemory; `u = GetCommandMemoryUsed`; `BindTexture(FS, 0, A)`; a draw that samples it; EndRecording. Write handle B at `base + u + 16`; submit, present, read back. Patch back to A, submit the same handle again | the draw shows B, then A; CPU half: the 24 bytes at `base + u` have the size table's shape and `Used` after the bind is `u + 24` |
| `t_cmd_totk_shared_block` | two command buffers record at once into adjacent slices of one block, each slice exactly the hardware size of what it records (from a measuring pass of the same calls), the rest filled with a guard pattern. Reuse variant: record h1, re-add the same command and control memory, record h2 over it, call h1 and h2 | no byte outside the shadows changes; each `Used` equals its slice size; both recordings execute (clears to two targets, read back); in the reuse variant both execute, and h1's copy is freed only when the retirement rule says so (overwrite of its position or the grace window, never the re-add; `gfxhost_test_live` counts) |
| `t_cmd_inline_pointers` | the test writes 1 at `NVNcommandBuffer+0x10` after AddCommandMemory, then records | the library never changes bytes 0x10..0x17 (guard), and the values at +0x20 / +0x28 never leave 0x30 bytes between them |
| `t_cmd_usage_accounting` | a fixed call sequence | the `Used` deltas equal the size table's rows (`src/nvn/cmd_hw_sizes.h`) |

## 9. Game profiles

The game-profile design splits a game profile three ways: the port's profile (the library
reads none of it), the library's config (copied at create), and device policy. This table says where each of its
gaps is in this contract.

| Gap | What it became | Where |
|---|---|---|
| G1 | **Deferred.** No `GFXHOST_G_*` vocabulary yet: it waits for a measured case, and the pool copy cache handles the CPU-cached pool case at run time with write tracking. When it comes: unknown bits `E_INVALID` at create, a device-policy row per flag, never a knob set directly | (none) |
| G2 | Six device-policy rows, read like `NXGLUE_DEBUG_FEATURE=cb_vec4`: `GFXHOST_COND_RENDER`, `_TIMESTAMP_SOURCE`, `_GEOMETRY`, `_DUAL_SRC_BLEND`, `_COMPRESSED_ALIAS`, `_VS_BALLOT`; a class row plus a feature floor from the real device. No new emulation path: rows the core can't act on yet report the choice | §1.2 "Device-policy rows", §4 |
| G3 | Both halves: `GfxhostSetting.origin` (USER / PORT), create refusing a port-origin value for a library knob, `GFXHOST_SETTING_FROM_PORT` from `setting_get`, and `gfxhost_util_settings_merge` tagging origins | §1.2 "Setting origins", `gfxhost_util.h` |
| G4 | `GfxhostShaderRule.note` (copied, in the rule's log lines, `E_LIMIT` over 512 bytes; `GFXHOST_PLUGIN_ABI` 2), filled by the parser from the comment directly above a rule; `GFXHOST_UTIL_RULES_STRICT` in `GfxhostUtilRules.flags` requires that comment | §1.11 "Notes and strict mode", §1.5, §6 |
| G5 | Documented: one content id per instance, the port picks rules by its version table and logs an unknown build; create's INFO line names the id (or says there is none) | §2.5 "One content id per instance" |
| G6 | `GfxhostTargetRule.rule_flags` with `GFXHOST_TARGET_RULE_READBACK`: a matching target is created CPU-readable; requests still go through `gfxhost_readback_request`; `GFXHOST_PLUGIN_ABI` 2 | §1.7 "Readback surfaces in target rules" |
| G7 | `GfxhostConfig.usage_manifest` (a path; written at destroy, names and counts only, `GFXHOST_USAGE_FORMAT` 1); the validated-record format per (port, device class, driver); the `nvn` and `xlat` rows are B3 | §3 "Usage manifest", §5.8, §1.2 |
| G8 | FIXED ignores the game's interval and never holds; plus `GfxhostPacing.display_ticks` (present every n-th refresh, `GFXHOST_MAX_DISPLAY_TICKS` 8) | §1.6 "What `GFXHOST_PACE_FIXED` means", §6 |

**First example:** a minimal LAS Recomp profile needs nothing beyond the config: `game_id`, a
`GFXHOST_RULES_FMT_V1` rule list, `GFXHOST_PACE_HOLD`, the private variant seed, and port-owned settings. Its data
lives in LAS Recomp's tree and in the private `gfx-host-la` checkout, never in this repository (N6.8). The one test it
asks for, that the shader key distinguishes a normalized vertex format feeding a bit-moving vertex loop, is in
`make test-capture` (§7): `tests/capture/keytest.c` translates one hand-encoded loop shader with a UNORM and a UINT
input (the kinds from `src/nvn/vulkan/vtx_kind.h`, the executor's format table) and checks that translations and
keys differ, and that two normalized formats give one translation.

### 1.25 The NVN API version the device reports

- There is no call that passes the game's SDK in (deleted, NXGLUE_ABI 3, owner 12-10). The device answers
  `nvnDeviceGetInteger` 0 / 1 from two typed port values in the profile: `GFXHOST_API_MAJOR` (55, else 53) and
  `GFXHOST_API_MINOR` (default 207; a game built with a newer SDK says its own, e.g. 313 for an A32 title on SDK 16.2.4,
  15 with major 55). Both are read once, through the host's setting callback (`GfxhostHost.setting`), never from the
  process environment by the library. A major of 55 also switches `nvnDeviceGetInteger` to NVN 55's numbering of the
  device info names.
- Log: `[nvn] API version M.m: major profile|default, minor profile|default`.
- Body: `src/nvn/apiver.c` (pure; `objects.c` passes the two strings in). The B2 library has no NVN front end and no
  API version.


### 1.26 Named post-pass rules (`gfxhost_passes.h`: effect classes, Native, particles)

Built into the core. The calls:
`gfxhost_pass_set_rules(inst, text)` (the port's hand-written rule table; returns the rules taken),
`gfxhost_pass_set_effects(inst, effects)` (the player's saved choices; `NXGLUE_DEBUG_TUNE=pass_effects` wins; returns the labels
set), `gfxhost_pass_rows(inst, rows, cap)` (one live `GFXHOST_MENU_TOGGLE` row per rule label; strings live for the
process; 0 = no rules) and `gfxhost_pass_effects(inst)` (the saved form `label=off,...`, valid until the next call).

- A rule line: label, menu text, match (`name:<program glob>` in the game's shader archives, `sig:<draw signature>`, or
  `hash:<16 hex>` in local files only), `drop` | `copy`, `on` | `off` (the default). Resolved on the player's machine
  at the first draw, cached in `cache/pass_rules.map`. `NXGLUE_DEBUG_TEST=pass_skip_file` still works and wins for a hash it lists.
- With no rules nothing changes (no draw is altered). Not a hot path: the action is re-asked only when the fragment
  shader changes or a row toggles. Details: `src/nvn/pass_rules.c`; test `tests/core/t_core_passrules.c`.

**Effect classes.** Standard effect classes. A rule line may carry a sixth column, `class[,info]`, one of the fixed keys `bloom`, `dof`,
`motion_blur`, `vignette`, `film_grain`, `chromatic_aberration`, `lens_flare`, `lens_dirt`, `ssao`, `god_rays`,
`screen_reflections`, `heat_haze`, `game_sharpen`, `game_aa`, `screen_flash`, `color_grading`, `other`
(`GFXHOST_PASS_CLASS_*`, menu texts in `src/nvn/pass_classes.c`, translated through `strings/*.tsv`). The fourth
column also takes `auto` (drop a draw that blends onto its target, else copy its input on), `zero` and `one`
(instead of the draw its colour target 0 gets 0 or 1 over the draw's scissor: a source a later combined pass adds, such as a
bloom bright pass or a lens-flare buffer, or a factor it multiplies by, such as ambient occlusion).
- Rows: when any rule has a class, `gfxhost_pass_rows` gives first one `GFXHOST_MENU_CHOICE` row "Effects"
  (Game / Custom / Off), then one live `GFXHOST_MENU_TOGGLE` per class present (in the menu order of `src/nvn/pass_classes.c`), then the rows of the
  rules without a class (unchanged). Classified rules have no row of their own. Without classes there is one row per label.
- Game (the default) draws every effect as the rule's default says: a port that adds classes changes nothing until
  the player picks. Custom: the class rows decide. Off: every classified effect off, except rules marked `info`
  (gameplay information: low-health vignette, damage flash, a DOF that marks the target) and the class
  `color_grading`, which follow their class row. A class row changed under Game or Off switches the master to Custom,
  seeded from what the rows showed.
- Saved form: `fx=custom|off` (absent = game) and `fx_<class>=on|off` for class values that differ from the class
  default (on when any of its labels is on by default); kept under Game / Off so Custom comes back as left. Labels
  `fx` and `fx_*` are reserved. A saved `<label>=on|off` whose rule now has a class sets that class (Custom).
- New calls: `gfxhost_pass_fx(inst, mode)` (mode < 0 reads; `GFXHOST_PASS_FX_GAME` / `_CUSTOM` / `_OFF` sets, live;
  returns the mode; no classes: Game, no change) and `gfxhost_pass_class_mask(inst)` (bit per class present).
- Not a hot path: the action is still asked once per fragment shader and again after any row change (generation).

**Native.** A class may have a Native value. The class column may add `,native` (`game_upscale,native`, `ssao,native`; with
`info` in any order) on a rule whose action is `up`, `up:noaa`, `upin`, `upin:noaa` or `ao`; any other action, an unknown
or repeated flag skips the line. A native rule is the library's replacement for the class's game pass and acts only while
its class is Native. New class `game_upscale` (`GFXHOST_PASS_CLASS_GAME_UPSCALE` = 17, menu text "Game upscaling", listed
after Game anti-aliasing; `GFXHOST_PASS_CLASS_COUNT` 18). Values `GFXHOST_PASS_CLASS_VALUE_OFF` 0, `_GAME` 1 (= a class
on), `_NATIVE` 2.
- Offered values per class: Off when a rule of the class removes the game's pass (any non-native rule) or the class has
  no game pass (all its native rules are `ao`); Game when a rule matches the game's pass (any rule but a native `ao`);
  Native when a native rule exists. A class with a native rule gets a `GFXHOST_MENU_CHOICE` row of its offered values in
  the order Off, Game, Native (3 or 2 choices; get / set use the index in that list); a class without one keeps its
  toggle.
- Actions: Native = the native rules act and so do the class's removing rules (the game's pass is replaced, not
  doubled); Game = none; Off = the removing rules. Master Game = each class's default: Native when a native rule's
  fifth column is `off`, else the rule defaults. Master Off turns a class Off only where Off is offered; a class that cannot be
  removed keeps its value (an upscale row left on Native stays Native).
- Saved: `fx_<class>=native` (on = Game, off = Off); a value the class does not offer reads as the nearest one (a saved
  native where the port has none: Game). The [video] `ambient_occlusion` item drives a class's native `ao` rule too
  (native = the class Native, off = Game, or Off where the class has no game pass; under master Game or Off this switches
  the master to Custom like a row change).
- The upscaler Native uses is the player's Upscaler row (`up` / `upin`, §1.38).
- Tests: `tests/core/t_core_passrules.c` "native"; menu goldens `tests/core/golden/menu_effects_native*.txt`.

**Particles and weather.** Two draw classes, `particles` (sparks, dust motes, embers, smoke
sprites; `GFXHOST_PASS_CLASS_PARTICLES` = 18, menu text "Particles") and `weather` (snow, rain, ambient drifting motes;
`GFXHOST_PASS_CLASS_WEATHER` = 19, "Weather effects"), listed after Heat haze; `GFXHOST_PASS_CLASS_COUNT` 20. They join
the Effects master like any class (Off turns them off unless a rule is `info`; default Game changes nothing).
- They match scene draws, not full-screen passes: the match `vfx:<glob>` maps every fragment shader of the game's
  particle effect archives (VFXB: `*.ptcl` files, and VFXB members of an `.szs`) to the rule; the glob is the effect
  file's name without extension, or `<szs>/<member>` with a `/`. The first vfx rule whose glob matches a file takes its
  shaders; a shader already mapped by a name rule or an earlier vfx rule keeps that rule. The usual action is `drop`
  (particles are composited onto the scene: nothing to clear). Cached in `cache/pass_rules.map` as `vfx`; the cache key
  is `pass-rules 6`.
- Not a hot path (the action is asked once per fragment shader). Native: no open-source particle pass, so
  both classes are Off / On (Game) toggles.
- Tests: `tests/core/t_core_passrules.c` "particles" (synthetic VFXB file, loose and inside a SARC; rule order; rows).

### 1.31 The catch-up clock helper (`gfxhost_catchup.h`)

A header-only port helper (static inline, plain C types, no `Gfxhost*` struct, no instance, no library symbol), outside
`tests/abi/layout_*.h`; nothing in the library calls it. For a game that runs one fixed tick
per loop: the port runs the game's own per-loop update `gfxhost_catchup_steps()` times and draws once. Test:
`tests/core/t_core_catchup.c` (no GPU). Not a hot path of the library; one call per game loop in the port.

| Call | Pre | Results | Notes |
|---|---|---|---|
| `gfxhost_catchup_steps(c, now_ns, period_ns, max_steps, active)` | `c` non-NULL, zero-initialised `GfxhostCatchup` on first use; `now_ns` from a monotonic clock | the ticks to run this loop, `1..max_steps` (`max_steps` 0 counts as 1; `GFXHOST_CATCHUP_MAX_STEPS` = 3 is the usual limit) | The debt (ns of owed game time) gains the wall time since the last call and pays one period per tick returned; after paying it is clamped to [-1, +2] periods. Returns 1 and clears the debt when `active` is 0, on the first call, when `period_ns` is 0, when time goes back, and after a gap of `GFXHOST_CATCHUP_STALL_NS` (100 ms). |

Do not combine it with render skip (`NXGLUE_RENDER_SKIP` / `NXGLUE_DEBUG_TEST=frameskip`): use one or the other.

### 1.32 HUD layers for ports (`gfxhost_hud.h`)

Built into the core (`libgfxhost.a` / `libgfxhost.so.0`); the B2 library does not have them.

- **What it is.** A port's own overlay images (button prompts, icons, a gauge): RGBA8 images uploaded once (an atlas is
  enough) and up to `GFXHOST_HUD_LAYERS` (8) layers of up to `GFXHOST_HUD_SPRITES` (16) sprites each. The library draws
  them in the present path after the game image, lowest layer first and each layer's sprites in order, and before the
  debug HUD, the notices (§1.23), the in-game menu (§1.17) and the port's overlay callback, also on interpolated
  in-between frames. Text on a layer is the port's (drawn into an image) for now.
- **Images** (`gfxhost_hud_image`): `w` and `h` 1..`GFXHOST_HUD_IMAGE_MAX` (1024), rows of `w * 4` bytes, straight
  alpha, copied before the call returns. `*image` 0 makes one (ids are never 0; at most `GFXHOST_HUD_IMAGES` (32) live,
  else `GFXHOST_E_LIMIT`); a live id replaces its pixels and size (same id; a smaller image cuts the sprites' source
  rects to it). `gfxhost_hud_image_free` frees one: sprites that name it draw nothing; its GPU copy goes once the
  submissions that used it are done. A freed id is never live again (ids carry a generation).
- **Sprites** (`GfxhostHudSprite`, `size` = sizeof, every element): the anchor (`GFXHOST_HUD_ANCHOR_TOP_LEFT` 0,
  `_TOP_RIGHT` 1, `_BOTTOM_LEFT` 2, `_BOTTOM_RIGHT` 3, `_CENTRE` 4) puts the sprite's same corner (or centre) on that
  corner (or centre) of the game's viewport (the window rectangle the game image is drawn in, letterbox excluded), moved
  by `(x, y)` window pixels (+x right, +y down); the origin is rounded to whole pixels. `scale` (> 0, at most 64) is
  window pixels per image pixel; `| GFXHOST_HUD_ANCHOR_SCALED` multiplies `x`, `y` and `scale` by the viewport height
  / 720. `src_*` is the part of the image shown (`src_w` or `src_h` 0: all of it). Filtering is bilinear inside the
  source rect (an atlas cell never bleeds; scale 1 at whole pixels is exact). Colour: `alpha` (0..1) times the layer's,
  premultiplied over the frame (ONE / ONE_MINUS_SRC_ALPHA). On an sRGB window the image is read as sRGB (bytes in =
  bytes out at alpha 1).
- **Layers**: `gfxhost_hud_layer_set` replaces a layer's sprites (n 0 empties it); every sprite is checked at the call
  (size, anchor, scale, alpha, a live image, the source rect inside it) and the whole call is refused on the first bad
  one. `gfxhost_hud_layer_fade(layer, to_alpha, ms)`: the layer's alpha (1 at the start) goes linearly from its value
  now to `to_alpha` (0..1) over `ms` of the host's monotonic clock (`GfxhostHost.now_ns`; ms 0: at once); a new fade
  starts from the value at its call. A layer at alpha 0 is not drawn; its sprites stay for a later fade-in.
- **Threads and cost.** Every call: any thread, any time, inst may be NULL (the layers are the process's); callers take
  one lock for a few hundred bytes (pixels are copied before it); the render thread takes it once a present for its
  copy. While nothing is live (no image, no sprite, no free to finish) a present costs one relaxed load and branch; no
  pipeline, image, sampler or descriptor pool exists until the first image is uploaded. New pixels are copied in the
  present's command buffer with the window image's rendering suspended (only in a frame that has new pixels).
- **Results**: `GFXHOST_OK`; `GFXHOST_E_INVALID` (0x100: NULL where not allowed, a wrong `size`, a layer >= 8, an
  anchor, scale, alpha or source rect out of range, an id that is not live); `GFXHOST_E_NO_MEMORY` (0x103);
  `GFXHOST_E_LIMIT` (0x113: n > 16, a side > 1024, 32 images live).
- **Tests**: `tests/core/t_core_hudlayers.c` (no GPU; `make test-core`: arguments and limits, ids, replace and free,
  placement for every anchor and SCALED, the fade, the render thread's copy) and `tests/b2lib/t_lib_hudlayers.c`
  (lavapipe; `make test-b2-lib`: no layer -> the frame unchanged byte for byte; an 8x8 red sprite bottom-right at alpha
  1 and 0.5 and a fade to 0, golden pixels with tolerance 2; an atlas cell at scale 2 with no bleed; layer order; a
  freed image draws nothing).

### 1.33 Adaptive performance (the `[video]` row `adaptive`)


- **The row.** `adaptive` (player, Display page, first row; live; env `NXGLUE_ADAPTIVE`; port default allowed;
  `SETDESC_F_BENCH_FIXED`): `off` 0, `resolution` 1 (Favor resolution), `framerate` 2 (Favor frame rate, the
  default). It decides what gives first when frames do not fit; the Resolution and Frame rate rows are ceilings.
- **Two levers, one owner.** The render scale lever (a factor on the Resolution row's scale, 0.1 grid, floor 1/3 of
  the row's lines and never under 540 lines; the targets keep their allocation, the frame is drawn into a part) and
  the frame-rate lever (Frame rate = Auto's ladder, §1.22). Each keeps its own measure and step rules; neither moves
  without the arbiter. Off: neither moves (Auto at its top rung, the scale at 1).
- **Order.** GPU over its budget (G + W over 0.87 of the paced period; 60 Hz when the port paces itself): Favor
  frame rate lowers the scale to its floor, then, after the floor has been over budget for 1.5 s, the rate one rung;
  the longer period lets the scale climb back as far as it fits. Favor resolution lowers the rate down to its comfort
  floor (30 fps, or native when lower) first, then the scale (also when the GPU stays over budget for 4 s with no
  rung move), then rungs under the comfort floor once the scale floor has been over for 1.5 s. Frames late with the
  GPU inside its budget, or no GPU times: the rate only (both modes); the first such step posts the notice
  `video.adaptive_cpu` ("CPU-limited: frame rate lowered to N", once a session, §1.23); the lowest rung still late
  posts `video.adaptive_spent` once.
- **Raises** run the other way round. A rung raise needs the ladder's stable spell (§1.22) and the predicted G + W
  under 0.8 of the faster period: at the scale floor (Favor frame rate; G = a + b x factor^2 fitted from the last two
  factors measured) or at the full scale (Favor resolution, which raises the scale back to 1 first). No raise of one
  lever within 5 s of a move of the other; no lever judged within 1 s of any move.
- **Pump guard.** More than 4 reversals (a lever lowered then raised, or raised then lowered) within 5 minutes
  freeze both levers where they are for 5 minutes (`[adaptive] unstable`).
- **When each lever is there.** Scale: a Favor mode, `scale` in `GFXHOST_ADAPTIVE_LEVERS` (a port default, read
  once; library default `fps`: a port adds `scale` after its shots at factors 0.5 and 0.7 are checked; a stored
  `resolution = dynamic` or a port option() answering 9 adds it), the game's own dynamic resolution off
  (`NXGLUE_GAME_DYNAMIC_RESOLUTION`). Rate: a Favor mode, `fps` in the levers, render skip off, the library pacing the port
  (`GFXHOST_FR_LIBRARY_PACES`) with Frame rate = Auto and a ladder of more than one rung (time-based / mixed, or
  `GFXHOST_FR_CATCHUP`). A port whose rate cannot move gets the scale only in both modes (Q4).
- **Menu text.** The value shows the reason when limited: `Favor frame rate (scale only)`, `(frame rate only)`,
  `(frame rate only: game scaler on)`, `(inactive here)`, `(inactive: Unlocked)`.
- **Log.** One `[adaptive] <scale|fps> <down|up> A -> B (why; mode M)` line per move (bench scripts grep it), the
  levers once (`[adaptive] levers: ...`); `NXGLUE_DEBUG_LOG=log_adaptive` (or `NXGLUE_DEBUG_LOG=log_dynres`) adds every scale decision.
- **Benches** pin `NXGLUE_ADAPTIVE=off` so fixed-size results stay comparable.
- **Tests:** `tests/core/t_core_adaptive.c` (no GPU, simulated plant: both orders, the hand-over at the floor,
  CPU-bound to the rate only, Off moves nothing, lever enablement, spikes, a threshold load for 5 minutes without
  pumping, recovery), `t_core_fpstarget.c` (Off holds the top rung), `t_core_settings.c` (`dynamic` alias).

### 1.34 HUD text lines (`gfxhost_hud.h` `gfxhost_hud_text`)

Built into the core with §1.32 (the B2 library does not have it). First user: the modding API's mod HUD
lines (framework docs/MODDING.md, core/rt CONTRACTS 12); any port may use it for its own text.

- **The call.** `gfxhost_hud_text(inst, layer, line, text, anchor)`: line `line` (0..`GFXHOST_HUD_TEXT_LINES` - 1 = 7)
  of HUD layer `layer` (§1.32) shows `text` (at most `GFXHOST_HUD_TEXT_MAX` 255 bytes; ASCII 32..126, other bytes
  draw as `?`); `text` NULL or `""` removes the line. `anchor`: `GFXHOST_HUD_ANCHOR_*` 0..4 without `SCALED`.
- **The picture.** The overlay pixel face (§1.16 font ladder, Tiny5) baked at 1x on the CPU: white ink (coverage
  >= 128) on a box of RGBA (0, 0, 0, 160), 2 image pixels of padding; the image is the text's width (cut at
  `GFXHOST_HUD_IMAGE_MAX`) by a row + 4. Drawn with `GFXHOST_HUD_ANCHOR_SCALED` at scale 2, 8 units in from the
  viewport edges (centre: on the centre); a layer's lines with the same anchor stack away from it in line order
  with 1 image pixel between them (top anchors down, bottom anchors up, centre down).
- **Layers.** Each line is one HUD image (counts against `GFXHOST_HUD_IMAGES`); replacing a line's text keeps its
  image id (one upload, no new id). The call rebuilds the layer's sprite list from its lines (`gfxhost_hud_layer_set`):
  a layer holds either text lines or the port's own sprites; a `gfxhost_hud_layer_set` on a text layer replaces the
  lines' sprites until the next `gfxhost_hud_text` there. The layer's fade (§1.32) applies.
- **Threads, cost, results.** As §1.32 (any thread; inst may be NULL; one more lock around the line table; the CPU
  render runs only on a call, a few microseconds a line). Results: `GFXHOST_OK`; `GFXHOST_E_INVALID` (layer, line or
  anchor out of range); `GFXHOST_E_LIMIT` (text over 255 bytes, or 32 images live); `GFXHOST_E_NO_MEMORY` (also when
  the overlay face cannot be read). A refused call changes nothing.
- **Tests**: `tests/core/t_core_hudlayers.c` `t_text` (no GPU: arguments and limits, the box and ink pixels, the
  stacking for top-right and bottom-left at 720 lines, replace keeps the id, removal).

### 1.35 Decoded video as DMA-BUFs (`renderer_upload_dmabuf`, `renderer_render_node`, optional)

Two optional core functions for sys-host's movie zero-copy (sys-host CONTRACTS 4.14): an NV12 frame a hardware decoder
exported as DMA-BUFs (VA-API / DRM PRIME) goes into the game's movie texture without a CPU download. They are plain
core functions next to `renderer_upload_rgba` / `renderer_upload_nv12` (`src/nvn/renderer.h`, defined in
`src/nvn/vulkan/textures.c`); the core/rt movie binder declares both weak, so a port on an older gfx-host links and
keeps the download path.

- **`int renderer_upload_dmabuf(NvnTexture *t, w, h, fd[2], offset[2], pitch[2], modifier[2], key, sync_fd, release, arg)`.**
  Any thread (the game's). Plane 0 = Y (w x h, sampled as R8_UNORM), plane 1 = UV (w/2 x h/2, R8G8_UNORM: U then V);
  fd / offset / pitch / DRM format modifier per plane, `fd[0]` may equal `fd[1]`. The fds and `sync_fd` stay the
  caller's and are valid only during the call (the core dups what it keeps). `key`: the decoder surface's identity
  for the import cache (same key + same dma-buf inode = same memory). `sync_fd`: -1 = decode complete; else a
  sync_file the GPU waits on before reading.
  - **0: taken.** `release(arg)` then runs EXACTLY once, on any thread, once the GPU no longer reads the planes: after
    the submission that drew the frame has completed, or at once when the frame is dropped (replaced by a newer
    pending frame of the same texture, the texture destroyed, an import or pass failure on the render thread).
  - **1: not now** (no device yet, the texture has no backend yet, a texture format the NV12 pass does not draw:
    not RGBA8 / BGRA8 UNORM / sRGB). `release` is not called.
  - **-1: never for this stream** (`NXGLUE_DEBUG_FEATURE=video_import=0`; the device lacks the extensions below; the modifier is
    not listed for R8 / R8G8 with one memory plane and sampling, or a DMA-BUF image of it is not importable at the
    plane's size; invalid arguments; an earlier import or pass failure, which turns the import off for the run).
    `release` is not called. Each reason is logged once.
- **What it does.** Like `renderer_upload_nv12` the frame becomes the texture's pending frame and is applied on the
  render thread at the texture's next use (through the render queue as `RQ_UPLOAD_DMABUF` when the render thread
  is on; only metadata is queued). There each plane is imported (VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, the
  explicit plane layout, a dedicated import of a dup of the fd; an LRU of 16 imports keyed by key, inode, size,
  modifiers, offsets and pitches; an evicted import is destroyed once the submissions that may read it are done),
  acquired from VK_QUEUE_FAMILY_FOREIGN_EXT (VK_QUEUE_FAMILY_EXTERNAL without VK_EXT_queue_family_foreign) in
  GENERAL layout, drawn by the same NV12 pass as `renderer_upload_nv12` (`exec.c` `nv12_draw`: the same pipeline,
  sampler and draw, so the texels are the same for the same bytes), and released back to the foreign family.
  - **Sync.** With `VK_KHR_external_semaphore_fd` and SYNC_FD importable, the sync_file is imported (temporary) into
    a binary semaphore the next submission waits on (up to 3 per submission; the recorder carries 4 waits with the
    present's); else, or when that fails or is full, the render thread polls it (at most 100 ms). Logged once.
- **`int renderer_render_node(char *out, size_t n)`.** The Vulkan device's DRM render node path
  (`/dev/dri/renderD<minor>`, from VK_EXT_physical_device_drm and checked against the device file's numbers), so the
  decoder opens the same GPU (two-GPU machines). 0, or -1 (unknown: no extension, no render node, lavapipe).
- **Device extensions** (all optional, Linux, enabled when listed): VK_EXT_image_drm_format_modifier (with
  VK_KHR_image_format_list below Vulkan 1.2; needs the dma-buf memory extensions the guest heap already enables),
  VK_KHR_external_semaphore_fd, VK_EXT_queue_family_foreign, VK_EXT_physical_device_drm. One line at device
  creation: `[vk] video import: on|off (dma-buf memory yes|no, drm format modifiers yes|no, sync_file semaphores
  yes|no, foreign queue yes|no (external), render node <major>:<minor>|unknown)`. `NXGLUE_DEBUG_FACT=vk_hide` (§1.15) also takes
  these extension names (tests).
- **Settings.** `NXGLUE_DEBUG_FEATURE=video_import` (int, default 1; port default allowed): 0 = always -1 (A/B against the
  download path).
- **Hot path:** yes (once per movie frame).
- **Tests:** `tests/capture/movie.c` / `movie.sh` (`make test-movie`, step 10 of `make test-capture`, lavapipe): 1 for
  a texture with no backend; a memfd NV12 frame made a DMA-BUF by `/dev/udmabuf` (LINEAR) gives the same texels as
  `renderer_upload_nv12` of the same bytes; release once after the submission, once for a replaced pending frame,
  once for a destroyed texture's pending frame; a decode fence (the dma-buf's exported sync_file, kernel 6.0+);
  `renderer_render_node` 0 with a `/dev/dri/renderD` path or -1; -1 and no release with `NXGLUE_DEBUG_FEATURE=video_import=0` and
  with `NXGLUE_DEBUG_FACT=vk_hide=VK_EXT_image_drm_format_modifier`. SKIP (with the reason) without `/dev/udmabuf` or when the
  device declines LINEAR R8 / R8G8 imports.

### 1.36 The on-screen keyboard (`gfxhost_text.h`)

Built into the core (the B2 library does not have it). First user: the software
keyboard's SDK rows (core/rt `binders/nxglue_rt_swkbd.h`: a game's name entry); any port may open it for its own text.

- **Calls.** `gfxhost_text_open(inst, &entry)` shows one keyboard (`GfxhostTextEntry`: title, initial text, min / max
  characters (code points; max 0 = 255, capped at 255 bytes of UTF-8), flags `GFXHOST_TEXT_UPPER_FIRST` 1 (a capital
  first letter), `_ASCII` 2, `_DIGITS` 4 (the digit page only), `_SECRET` 8 (shown as `*`)). `gfxhost_text_poll(inst,
  &out)` answers `GFXHOST_TEXT_OPEN` 0 / `_OK` 1 / `_CANCELLED` 2 and, with out, the text (UTF-8, NUL-terminated;
  the last answer stays until the next open). `gfxhost_text_feed(inst, utf8)` types text from a physical keyboard or
  IME: "\b" Backspace, "\x7f" Delete, "\r" / "\n" OK, "\x1b" cancel, other control bytes and invalid UTF-8 dropped.
  `gfxhost_text_cancel(inst)` closes it as cancelled. `gfxhost_text_run(inst, &entry, &out)` is open + wait: it calls
  `entry.pump(pump_ctx)` (the port's input feed) each turn, sleeps up to 16 ms, and re-presents the last game image
  when the game has presented nothing for 100 ms (the game thread is the one waiting); it returns OK or CANCELLED.
- **Input.** While a keyboard is up, `gfxhost_menu_pad` gives the pad to it first (before the menu combo): the game's
  buttons are masked, and stay masked after it closes until every button is up. D-pad / left stick move the cursor
  (repeat after 400 ms, every 110 ms; vertical moves pick the nearest key, horizontal ones wrap), EAST types the key,
  SOUTH deletes (on an empty field a new press cancels), NORTH shift (twice: caps lock), WEST space, L / R move the text
  cursor, START OK. Buttons held when it opens count only after release. OK below `min_chars` keeps it open with a note
  (2 s). The close raises `GFXHOST_MENU_EV_TEXT_DONE` (16) in `GfxhostMenuOut.events`. Pages: lower, upper, symbols
  (ASCII; the font has no other glyphs), digits.
- **The picture.** The menu's text box (§1.16 / §1.17 faces and scale), centred over everything the library draws:
  the title, the field (a darker strip, scrolled to the cursor, the text cursor a bar), the count `n / max`, the key
  rows with the selected key in the menu's highlight, a help line.
- **Threads, results.** open / poll / feed / cancel: any thread; inst may be NULL (one keyboard per process). run: a
  game thread; `GFXHOST_E_WRONG_LANE` (0x10D) inside `gfxhost_menu_pad` or a menu row callback, or on the render thread.
  open: `GFXHOST_E_INVALID` (entry NULL, size too small, min above max), `GFXHOST_E_BUSY` (one is up); after
  `gfxhost_quit` every open closes at once as cancelled. poll / feed / cancel: `GFXHOST_E_NOT_FOUND` when none was
  opened (feed / cancel also when none is up).
- **Settings** (dev / scripted runs only): `NXGLUE_DEBUG_SCRIPT=text_auto=<text>` types the text through the keyboard after
  `NXGLUE_DEBUG_SCRIPT=text_auto_ms` (500) and presses OK after twice that; `NXGLUE_DEBUG_SHOT=text_shot=<ms>` saves one window shot
  (`build/window_text.png`) that long after the keyboard opens.
- **Tests**: `tests/core/t_core_text.c` (no GPU: arguments, pad, held buttons, cancel, min / max, UTF-8 (invalid bytes,
  4-byte code points, the byte cap), ASCII / DIGITS / SECRET, pages, repeat, AUTO, run's pump and re-present, quit,
  the wrong lane from a menu row); the picture: `tests/capture/synth.c` with `SYNTH_OSK=1`.

### 1.37 HDR output, stage 1
- **Rows** (`[video]`, §1.20; Display page, live; shown only while the window surface lists an HDR colour space):
  `hdr` off / auto / on (default **off**), `hdr_peak_nits` auto / 400 .. 4000,
  `hdr_black_mnits` auto / 0 .. 1000 (thousandths of a nit), `hdr_paper_white` auto / 80 .. 500. Environment:
  `NXGLUE_HDR`, `NXGLUE_HDR_PEAK_NITS`, `NXGLUE_HDR_BLACK_MNITS`, `NXGLUE_HDR_PAPER_WHITE` (the choice texts).
  Diagnostics, no row: `NXGLUE_DEBUG_TEST=hdr_output` (hdr10 / scrgb preference), `NXGLUE_DEBUG_TEST=hdr_sdr_eotf` (gamma22 default /
  srgb), `NXGLUE_DEBUG_FACT=hdr_display` (the monitor name used for displays.ini), `NXGLUE_DEBUG_FACT=hdr_displays_file` (its path).
- **Off is today's path.** With `hdr` off, or a surface that lists no HDR colour space, the swapchain format and
  colour space are exactly the pre-HDR pick (the first `B8G8R8A8_UNORM` + `SRGB_NONLINEAR`, else the first entry;
  G0 `t_core_hdr` asserts it over fixture lists), no image or pass is added, and the only per-frame cost is one
  relaxed atomic load. `VK_EXT_swapchain_colorspace` (instance) and `VK_EXT_hdr_metadata` (device) are enabled
  whenever they are offered (both optional).
- **The pick** (`src/nvn/vulkan/hdr_vk.c` `gfxhost__sc_pick`): `on` = HDR wherever the surface lists it; `auto` = the
  surface lists it and the OS says the output is in HDR mode. Stage 1 has no OS query (the window table's `hdr_info`
  comes with the core proposal L1), so `auto` stays SDR except under gamescope (`GAMESCOPE_WAYLAND_DISPLAY` set),
  where the surface list alone counts. HDR10 first (`A2B10G10R10_UNORM_PACK32`, else `A2R10G10B10`, with
  `HDR10_ST2084_EXT`), else scRGB (`R16G16B16A16_SFLOAT` + `EXTENDED_SRGB_LINEAR_EXT`). A change of `hdr` that
  changes the pick makes a new swapchain at the next frame (like the Vsync row); peak / black / paper changes
  update the encode constants and the metadata on the same swapchain.
- **The encode pass.** On a HDR swapchain the present chain (game image, post passes, HUD layers, HUD, notices,
  menu, the port's overlay) draws unchanged into window-sized `B8G8R8A8_UNORM` images (R16G16B16A16_SFLOAT once an outside renderer handed an HDR frame, §1.40 Colour space) that take the swapchain images'
  place (`g_vk.sc_images` / `sc_format`); `vk_frame_end` then draws one fullscreen pass into the swapchain image:
  decode (gamma 2.2 or sRGB, 1.0 = SDR white), x paper white, HDR10: BT.709 -> BT.2020 (BT.2087), BT.2390 EETF
  (roll-off to peak, black lift), ST 2084 PQ, a 4x4 ordered dither of +-0.5 of a 10-bit code; scRGB: the EETF, then
  nits / 80. SDR content at or below paper white passes the EETF unchanged when peak >= paper white. Screenshots
  are taken from the SDR image, so they are unchanged.
- **Metadata** (`vkSetHdrMetadataEXT`, after each HDR swapchain and each value change): BT.2020 primaries, D65,
  maxLuminance = peak, minLuminance = black, maxContentLightLevel = maxFrameAverageLightLevel = min(paper white,
  peak) (SDR content never goes above paper white; the tone-map hook stage raises maxCLL to peak).
- **Values in effect**: environment > the port's ini (the rows, non-auto) > this monitor's `displays.ini` section
  (root CONTRACTS §5) > the OS (none in stage 1) > 1000 / 0 / 203 nits. The monitor is the KMS model and connector
  where the library reads them, else `default`.
- **Log** (one line a HDR swapchain or value change; an SDR line when it changes): `[hdr] out=hdr10|scrgb format=<n>
  colorspace=<n> reason=<..> peak=<n> black=<n> paper=<n> src=set|cal|os|default display="<..>" metadata=sent ...`,
  `[hdr] out=sdr reason=off|not offered|auto: ... (surface HDR colour spaces: listed|none; VK_EXT_swapchain_colorspace
  on|absent; VK_EXT_hdr_metadata on|absent)`.
- **Not in stage 1**: the calibration screen (stage 2 writes displays.ini), the port tone-map hook (stage 3), the OS HDR query (core L1), the B2 instance path (`src/api/surface.c` keeps its SDR pick).
- **Tests**: `tests/core/t_core_hdr.c` (no GPU): ST 2084 reference values (100 / 203 / 1000 / 10000 nits) and round
  trip, SDR decodes, the matrix keeps white, the EETF (monotonic, unchanged at or under paper white, black lift ends
  at black, top at peak), whole-pixel HDR10 / scRGB values, the pick over five fixture lists x mode x OS x preference
  (SDR = the old pick), value precedence, metadata, displays.ini (parse, save by rename, other sections kept, unknown
  monitor, odd names, path).

### 1.38 The temporal upscaler (ASR first for Mali, vendored with its MIT licence; an opt-in port hook, default off with a menu row; ANV left out)
- **The hook** (`gfxhost_entry.h`): `int gfxhost_temporal_enable(struct GfxhostInstance *, const GfxhostTemporal *)`,
  once, main thread, before `gfxhost_window_open` (the device's features follow it). `GfxhostTemporal`: `size`,
  `flags` (`GFXHOST_TEMPORAL_OPT_IN` 1, `_DEPTH_INVERTED` 2, `_DEPTH_INFINITE` 4, `_UI_AFTER_SCENE` 8), `camera_near`,
  `camera_far`, `fov_y` (radians), `reactive_max`, `jitter_phases`; 0 in a float or the phase count takes the library's
  default (0.1, 1000, 1.0, 0.9, 16). Copied. Returns 1 when taken, 0 when refused (NULL, `size` below the struct's,
  or after the device was made; then nothing changes). A port that never calls it behaves as before.
- **The row** (`[video]`, §1.20; Display page, apply **restart**): `upscaler_temporal` off / quality / balanced /
  performance / ultra (values 0..4: Arm ASR's shader quality presets; 5..8 SGSR2, below; 9..12 FSR 3.1, below; 13 auto, below), default **auto** (was off). Shown only when the port
  opted in (or `NXGLUE_DEBUG_TEST=upscaler_temporal_force=1`, a debug setting for tests on any port) and the device can run it.
  Environment: `NXGLUE_UPSCALER_TEMPORAL` (the choice texts). `NXGLUE_UPSCALER` (bilinear / FSR 1) is unchanged.
- **The render ratio** (`[video]` row `upscaler_temporal_ratio`, Display page,
  apply restart, shown with the row above): `auto` (2, **default**, below: preset on Mali / Adreno, resolution elsewhere) /
  `resolution` (0, the default before auto: the Resolution row sets the render size, as
  before) / `preset` (1: the preset's ratio of the window's lines to the scene's, Quality 1.5, Balanced 1.7,
  Performance 2.0, Ultra performance 3.0). With `preset` and the upscaler on, the render-scale model (§1.29,
  res_model.c `ResIn.ratio`) sets the host scale to window lines / ratio / the game size's lines; the game size stays
  the one the Resolution row picks, the memory budget and the 16384 limit still cap it, and there is no second scale
  path (every scalable target, the game image included, follows the host scale). The jitter then has 8 x ratio^2
  phases unless the port gives a count (Quality 18, Balanced 23, Performance 32, Ultra 72). ASR's render size, jitter
  (render pixels) and motion-vector scale already follow the game image's texture size. Native = the upscaler off,
  host scale as the Resolution row sets it. Environment: `NXGLUE_UPSCALER_TEMPORAL_RATIO`. ASR runs only where the
  game image follows the scene's size (scalable game image); a port whose game image stays at its guest size while
  the scene shrinks gets the plain path at any host scale other than 1 (logged), until a pre-UI split.
- **FSR 3.1, the third backend**: the same row also offers
  `fsr3_quality` / `fsr3_balanced` / `fsr3_performance` / `fsr3_ultra` (values 9..12): AMD FSR 3.1.4, the upscaler of the
  FidelityFX SDK v1.1.4 (MIT, third_party/fidelityfx-fsr3, one marked patch), its Vulkan backend unchanged; its compute
  passes come from permutation headers generated offline by tools/ffxperm (only the keys gfx-host makes: low-res vectors, no
  jitter cancellation, LDR, depth inverted or not, Lanczos LUT or reference, sharpening or not; `make ffxperm-check`). The
  same inputs, opt-in, plain-path rules, render ratios and context decisions as ASR; the context is made with auto exposure
  and the port's depth mode. Offered only where the device fact **fsr3_desktop** holds (temporal.h: PCI vendor AMD / NVIDIA /
  Intel with VK_EXT_mesh_shader meshShader, i.e. RDNA2+ / Turing+ / Xe-HPG+; Vulkan 1.2; every SPIR-V capability the blobs
  declare is a feature the device has; shaderSubgroupExtendedTypes). Without it the menu skips the values and a saved one
  shows "Unavailable on this GPU" and runs off (one `[temporal]` log line); FORCE does not lift it. Logs `[temporal] FSR 3.1
  offered|unavailable on this GPU: ...`, `[fsr3] ...`, `[post] ... fsr3 -> ...`. Default unchanged (off).
- **SGSR2, the second backend**: the
  same row also offers `sgsr2_quality` / `sgsr2_balanced` / `sgsr2_performance` / `sgsr2_ultra` (values 5..8): Snapdragon
  Game Super Resolution 2, its 2-pass fragment variant (third_party/sgsr2, BSD-3-Clause, a small marked patch; compiled
  at run time by the library's GLSL compiler). One shader for all four; the preset names only the render ratio of
  `upscaler_temporal_ratio` (Quality 1.5 .. Ultra 3.0, as for ASR). The same inputs, device fact, opt-in, plain-path
  rules and context decisions as ASR (exec_present.c up_prepare / up_run; the backend is the only difference): convert
  (render size: depth + vectors -> motion and depth clip, RGBA16F) then upscale (output size: last frame's RGBA16F
  history + the game image -> this frame's history and the RGBA8 output); one image barrier between them; no reactive
  mask, no sharpening pass, no exposure. Its images (one at the render size, two histories at the output size) are made
  with the context; no heap allocation per frame. Logs `[temporal] SGSR2 on, preset ...`, `[sgsr2] context ...`,
  `[post] ... sgsr2 -> ...`.
- **The device fact.** It runs where the device has Vulkan 1.2, `shaderFloat16`, `shaderInt16`,
  `shaderStorageImageExtendedFormats`, subgroup quad operations in compute, and the S2 motion vectors' varyings and
  two colour attachments; never on Intel ANV (left out by the owner's call). Only with the row on at start are the
  three features enabled on the device; otherwise the device is created exactly as before. The log says
  `[temporal] Arm ASR on, preset ...`, `usable, off` or `not usable on this device: <what is missing>`.
- **Availability table** (the ASR menu gate). Each row value (backend x preset) has one cell per device
  class (`GfxhostDevInfo.temporal_class`, src/device/device.h `gfxhost__dev_temporal_class`, src/nvn/temporal_class.h;
  device facts only, never port names): **desktop** (discrete on any host, integrated on an x86 host), **Mali** (Arm
  vendor id, libmali, PanVK), **Adreno** (Qualcomm vendor id, Turnip, Qualcomm's driver), **other** (another integrated
  GPU on a host that is not x86, or a CPU driver). A cell is *offered* (the menu shows it), *hidden* (the menu skips it;
  a value set from the ini, the environment or a port default is used, with one line `[upscaler] upscaler_temporal=<v>
  set from the ini: ... is hidden in the menu on this GPU (<kind>), the value is used`) or *unavailable* (the menu shows
  `Unavailable on this GPU` with the reason while it is saved and skips it; the run is off with one `[temporal] ...
  falls back to off` line; no device feature enabled). `temporal.c gfxhost__temporal_cell` is the table:

  | value | desktop | Mali, Adreno | other |
  |---|---|---|---|
  | off | offered | offered | offered |
  | Arm ASR Quality, Balanced | offered | unavailable | unavailable |
  | Arm ASR Performance, Ultra | offered | hidden (ini only) | unavailable |
  | SGSR2 (all four) | offered | offered | offered |
  | FSR 3.1 (all four) | offered where `fsr3_desktop` holds, else unavailable (its reason) | same | same |

  Arm ASR costs ~2 ms flat on desktop-class GPUs; on the boards its pass alone costs more than the game's whole frame
  (one port, 1600x900 -> 1920x1080, ASR Quality: Mali-G610 libmali 15.5 ms against a 21.9 ms frame, Adreno 643 Turnip
  21.6 ms against 21.0 ms), so Quality / Balanced stay unavailable there and Performance / Ultra are reachable from the
  ini only. Before the GPU is picked every cell is offered. `NXGLUE_DEBUG_TEST=upscaler_temporal_force=1` makes every Arm ASR
  cell offered (tests); it does not lift FSR 3.1's fact. The spatial upscaler row (`upscaler`, FSR 1) is not in the
  table and stays the default.
- **The mobile default** (SGSR2 Quality is the default upscaler on mobile GPUs: one port's gameplay at 1920x1080
  out, uncapped: frame ms -41% on a Mali-G610, -25% on an Adreno 643). Both rows default to `auto`, which the library resolves
  at the start once the GPU is picked, from the device class above (a device fact: vendor id / driver id, never a port
  name; `temporal.c gfxhost__temporal_resolve`): `upscaler_temporal` auto = `sgsr2_quality` on Mali and Adreno, `off`
  on every other class (desktop-class, other, unknown: unchanged); `upscaler_temporal_ratio` auto = `preset` on Mali and
  Adreno (Quality renders at window lines / 1.5), `resolution` elsewhere (unchanged). A value from the ini, the
  environment, a port default or the menu is not auto and wins (a port that sets its own default keeps it). The menu
  shows `Auto (SGSR2 Quality)` / `Auto (Off)` and `Auto (Preset ratio)` / `Auto (Resolution row)`; one log line
  `[upscaler] upscaler_temporal=auto: <value> on this GPU (<kind>), render size: <rule>`. It applies only where the row
  does (the port opted in, or FORCE=1): without the hook nothing changes. One-time ini migration: an ini that holds the
  former default's text (`off`, `resolution`); on Mali
  and Adreno only, at the first start (once the class is known, before the device is made), an ini `upscaler_temporal =
  off` becomes `auto` and an ini `upscaler_temporal_ratio = resolution` becomes `auto`, logged once (`[settings]
  upscaler_temporal: one-time migration on <kind>: ...`). The marker key `upscaler_temporal_migrated` (bool, default 0,
  never in the menu: always unavailable; the ini's own state, a `state` row of `src/settings/settings.tsv` with no
  environment name and no `docs/SETTINGS.md` row, S2L F1e) is set to 1 on that start and saved with the ini at its next save, so the check
  runs once per ini: an Off the player picks afterwards stays. Only ini values move (the environment and a port default
  win as before); desktop-class, other and unknown GPUs leave the ini alone (the marker stays 0).
- **Off is today's path.** Without the hook, with the row off, or on a device that cannot run it, no feature,
  image, context, pass or jitter is added; the present path tests one int (`gfxhost__temporal_on`). G2: frames
  identical to main with the row off (every port that has not opted in).
- **On.** The generated motion vectors (S2, `NXGLUE_DEBUG_FEATURE=temporal_mv`) and the scene pass's Halton jitter turn on; at the
  present, when the game image is smaller than its place in the window, Arm ASR (FSR 2.2 derivative,
  third_party/arm-asr, MIT, its prebuilt SPIR-V, unmodified) upscales it in place of SMAA and FSR 1 (its own RCAS at
  sharpness 0.2): colour (the game image), the scene depth copied to R32F, the vectors (RGBA16F, UV delta to last
  frame, y down, jitter-free), the vectors' B (blended draws' alpha) x `reactive_max` as the reactive mask, the
  frame's jitter in render pixels. The context, its scratch memory and the three library images are made at the first
  upscaled frame and again only on a change of render size, output size, preset or depth mode (the device is idled
  first); no heap allocation per frame (ASR makes per-frame image views of its inputs, driver objects it frees
  itself). The plain path (FSR 1 / bilinear) draws a frame with no velocity pass, a scene size other than the game
  image's (dynamic resolution, a UI pass at another size), or a colour format ASR does not read (BGRA8); the reason is
  logged on a change.
- **Limits today.** The upscale runs at the present, after the game's UI (the UI is upscaled too);
  `GFXHOST_TEMPORAL_UI_AFTER_SCENE` is recorded for a later pre-UI split. Dynamic resolution is not upscaled
  temporally. The legacy (pre-v2) menu does not list the row.
- **Tests.** G0 `t_core_upscaler`: no hook = off whatever the device; the row off = off; a device that cannot =
  hidden and off; the force setting; the GPU class (the fact per vendor / driver / host; Arm ASR unavailable = shown and off, a saved Arm ASR value falls back to off, SGSR2 offered, the force turns Arm ASR on there); the context decisions across resizes (create once, keep, recreate on a change);
  the render ratio table (none while off). `t_core_resmodel`: the ratio's host scale (no ladder, a ladder, the
  memory cap; the choice's E ignored). SGSR2: the values 5..8 map to backend 2 and presets 1..4, a backend change recreates, the push constants (scale ratio, its cap of 20, the horizontal fov term, reset, reversed depth).


### 1.39 The screen's video background (`gfxhost_screen.h` `gfxhost_screen_bg_stream`)
A per-frame background for the screen view (§1.27), first used by the AAA theme's setup / loading loop (core binder
`nxglue_setup.h` with sys-host's `syshost_movie_loop_*`, sys-host CONTRACTS 4.14.1). A minor step: two new calls.
- `gfxhost_screen_theme(inst)`: the user's theme for the library's screens, GFXHOST_SCREEN_THEME_PIXEL 0 (default) or
  _AAA 1: the [video] `menu_theme` value the in-game menu draws with (the stored value once the port's aggregator set the
  list, else NXGLUE_MENU_THEME, else Pixel). Any thread; inst may be NULL. The setup binder chooses its theme from this
  alone (no port list).
- `gfxhost_screen_bg_stream(inst, rgba, w, h, stride, seq)`: main thread, between begin and end (else E_BUSY). RGBA8
  sRGB-encoded top-down, 1..GFXHOST_SCREEN_BG_MAX_SIDE a side, stride >= w * 4 (else E_INVALID). The pixels are copied
  (tightly packed) before the call returns into a buffer the screen keeps; it is made at the first call and re-made only
  when w x h grows (E_NO_MEMORY if that fails): no allocation per frame. The same seq as the last call (same size)
  copies nothing. rgba NULL: back to the GfxhostScreenBg art. A new begin and end drop the stream (end frees the buffer).
- Drawing: from the next gfxhost_screen_frame the stream replaces the art: one RGBA8 image and one mapped staging buffer
  of the stream's size (made at the first frame, re-made on a size change), the staging buffer written once per new seq
  after the GPU finished the previous copy, the image blitted cover-scaled to the whole window (the scale that fills
  both sides, centred, the overflow cut), bilinear where RGBA8 optimal tiling has SAMPLED_IMAGE_FILTER_LINEAR, else
  nearest. The layout is unchanged: the art's safe rect and placement still place PANEL text, FULL pages keep the scrim.
  A window format that cannot be a blit target draws neither art nor stream (one log line, as for the art).
- Log: `[screen] video background: WxH` at the first frame of a size, `[screen] video background image WxH, bilinear|nearest blit`,
  `[screen] video background off: the art`.
- Tests: `tests/core/t_core_screen.c` t_calls (the theme follows the menu_theme value; busy, invalid sizes / stride, a padded stride packed, same seq = no copy,
  one buffer over frames, the layout stays the art's, NULL = the art, a new begin drops it). The draw itself: the x86 AAA
  setup shots (gate run).

### 1.40 An outside renderer's frames (`gfxhost_vk_external.h`; Screens, Render size, HUD widgets, HUD widget sets, Temporal inputs, Screen actions)

Built into the core (`libgfxhost.a` / `libgfxhost.so.0`); the B2 library does not have them.

- **What it is.** A port whose game is not NVN draws with its own Vulkan code on the library's device and queue and
  hands each finished frame's image to `gfxhost_vk_external_present`. The frame then takes the NVN game's present path:
  window and swapchain (HDR, rotation, vsync), the frame-rate pacer (§1.22, `gfxhost_frame_rate_declare`), SMAA and FSR 1
  / bilinear to the window (the `[video]` rows), the port's HUD layers (§1.32), the debug HUD, the notices (§1.23), the
  in-game menu (§1.17), the keyboard (§1.36) and the window's overlay callback. The temporal upscalers (§1.38) take an
  outside frame only when it hands its own depth, motion vectors and jitter (Temporal inputs below). Not for an outside frame: frame generation (it writes into the game image), the
  library's own render scale (the port picks its render size; `gfxhost_vk_external_place` gives the frame's place in
  window pixels, and `gfxhost_vk_external_hint` the size the Internal resolution row and adaptive
  performance ask for: Render size below).
- **Order.** `gfxhost_vk_external_enable` once before `gfxhost_window_open` (else `GFXHOST_E_BUSY`: the device exists);
  then `gfxhost_vk_external_device` (`GFXHOST_E_UNSUPPORTED` without enable, `GFXHOST_E_DEVICE` before the window) gives
  the instance, physical device, device, queue and family, the API versions and the KHR-name flags (as
  `GfxhostVkHandles` §1.15), the window's format and the loader entry. The port asks for no device feature of its own.
- **Handles in the header.** The header includes no Vulkan header (backend-neutral like `gfxhost.h`, and the
  vk-include guard): VkInstance / VkPhysicalDevice / VkDevice / VkQueue are `void *`, a VkImage is `uint64_t` (the
  handle's bits), VkFormat / VkImageLayout `uint32_t`, the loader entry a plain function pointer type.
- **The queue.** The library's one queue. With enable, the library takes `gfxhost_vk_queue_lock` around each of its
  own `vkQueueSubmit2` (the submission hook every core submission goes through, chained to an owner's), each
  `vkQueuePresentKHR` (the recorder) and the present path's `vkDeviceWaitIdle` calls (swapchain recreation, quit, reset,
  the screen view); the port makes each of its queue calls and device-wide waits under the same lock and holds it for
  nothing else. Without enable a submission and a present pay one relaxed load (the record path) and nothing else changes.
- **A frame** (`GfxhostVkExternalFrame`, `size` = sizeof, `flags` and `reserved0` 0): a 2D image, 1 level, 1 layer,
  1 sample, made on the library's device with SAMPLED usage (TRANSFER_SRC for the test shots); R8G8B8A8_UNORM,
  B8G8R8A8_UNORM, A2B10G10R10_UNORM_PACK32, R16G16B16A16_SFLOAT, or the two 8-bit sRGB formats when made with
  MUTABLE_FORMAT (read through a UNORM view: colour values as encoded, like an NVN frame). `layout` is the one it is in
  when the port's commands are done (GENERAL, SHADER_READ_ONLY, COLOR_ATTACHMENT, TRANSFER_SRC or TRANSFER_DST
  optimal); `width` x `height` 1..`GFXHOST_VK_EXTERNAL_MAX_SIDE` (16384); `aspect` its display aspect (0: width /
  height). Rows top-down (no flip, unlike an NVN window with a lower-left origin). The frame is drawn with its aspect
  inside the game's place (letterbox or pillarbox black).
- **Dependency.** Every command that writes the image is submitted to the queue (under the lock) before the present
  call: queue order is the dependency. The library's first command over the image is an image barrier from all earlier
  commands (ALL_COMMANDS, MEMORY_WRITE) to its reads, `layout` to GENERAL; it leaves the image GENERAL. The call
  returns once the frame is queued (the render thread draws it).
- **Release.** The image is the library's until `gfxhost_vk_external_wait(image, timeout)` returns `GFXHOST_OK`: every
  present of it drawn and the submissions that read it finished on the GPU (`GFXHOST_E_TIMEOUT` otherwise; an image never
  presented: OK at once). While the port presents nothing new the library may draw the last frame again (the menu, the
  keyboard, a paused game), so the last image presented is not written until another frame is presented.
  `gfxhost_vk_external_forget(image, timeout)` waits the same way and drops the library's views; then the port may
  destroy it; the last frame's image is refused (`GFXHOST_E_BUSY`). At most `GFXHOST_VK_EXTERNAL_IMAGES` (16) images live
  (presented, not forgotten; a frame's depth, vector and UI images count): one more is `GFXHOST_E_LIMIT`. A known handle with a new size or format is a new image
  (waited for first).
- **Cost.** Per outside frame: one image barrier and the library's usual present; no heap allocation (8 fixed slots);
  image views are made once per image. NVN ports: one compare per present (`gfxhost__ext_is`), the hot paths unchanged.
- **Results**: `GFXHOST_OK`; `GFXHOST_E_INVALID` (0x100: NULL, a size, format, layout, extent, aspect, flags or reserved
  field out of range); `GFXHOST_E_UNSUPPORTED` (0x102: no enable); `GFXHOST_E_DEVICE` (0x104: no device yet);
  `GFXHOST_E_BUSY` (0x10B); `GFXHOST_E_TIMEOUT` (0x10C); `GFXHOST_E_LIMIT` (0x113). The header defines these values too,
  so a core-entry port can name them.
- **Tests**: `tests/capture/extpresent.c` (lavapipe; `make test-extpresent`, part of `make test-capture`): the refusals,
  ten generated 64x32 frames in two images, the window image of frame 6 by pixel (the top half colour at the top, the
  bottom half below, the 2:1 frame letterboxed in a 320x180 window, place 320x160), forget of the last frame refused,
  the image limit, a forgotten image presented again; with the render thread on and off, SMAA and bilinear.

#### Screens

A port whose game shows several screens a frame (a handheld's two) hands them to the library together, and the library
lays them out: `gfxhost_vk_external_present_screens`, `gfxhost_vk_external_layouts` / `_layout`,
`gfxhost_vk_external_map_point` / `_screen_rects`, `GfxhostVkExternalScreen(s)`, `GfxhostVkExternalLayouts`,
`GfxhostScreenPoint`, `GfxhostScreenRect`, `GFXHOST_SCREEN_*`, `GFXHOST_VK_EXTERNAL_SCREENS` (4).
 - **A frame of screens.** 1..4 images, exactly one `GFXHOST_SCREEN_MAIN`, at most one `touch`; each image follows the
   frame rules above (formats, layouts, wait / forget, the 8-image limit counts every image; all or none of a frame's
   images are taken, `GFXHOST_E_LIMIT` presents nothing). The main screen takes the present path (post passes, the
   Upscaler and Scale filter rows; its filter must be `DEFAULT`); the others are drawn by the screen pass after it
   (no post passes; `DEFAULT` / `BILINEAR` bilinear, `NEAREST` nearest, `INTEGER` nearest at the largest whole
   multiple that fits, else the plain fit). Forget of any image of the last frame presented: `GFXHOST_E_BUSY`.
 - **Layouts** (`src/nvn/screen_layout.h`, pure): AUTO (MAIN_LARGE in a landscape window, STACKED in a portrait one,
   after the rotation), STACKED (a column, one height), SIDE (a row, one height), MAIN_ONLY, MAIN_LARGE (the main
   large, the others at `sub_scale` of its height at its right, bottom-aligned), SUB_OVERLAY (the main fitted, the
   first sub at `sub_scale` of its height over its bottom centre at `overlay_opacity`), SUB_ONLY. Swap puts the subs
   first (stacked, side) or makes the first sub the large one (large, overlay). Rotation turns the whole arrangement
   and every image by quarter turns clockwise; a turned main screen is drawn again by the screen pass over its present
   draw (no post passes then). The area is the whole window; rects are whole pixels; opaque screens never overlap.
   With one screen a frame (or a plain `gfxhost_vk_external_present` once screens were offered) the main screen is
   fitted (and turned).
 - **Rows** (Display page, Screens section; live): `screen_layout` (`NXGLUE_SCREEN_LAYOUT`, auto / stacked / side /
   main / large / overlay / sub / hud), `screen_swap` (`NXGLUE_SCREEN_SWAP`), `screen_rotate` (`NXGLUE_SCREEN_ROTATE`,
   0 / 90 / 180 / 270). Shown only once the port called `gfxhost_vk_external_layouts` or presented screens. The port's
   per-game default is the typed field `GfxhostVkExternalLayouts.dflt` (never a setenv), the row's value until the
   ini, the menu, a hotkey or the environment set it.
 - **Hotkeys** (`gfxhost_menu_pad`, menu closed, unless `GFXHOST_SCREEN_HOTKEYS_OFF`; L3 and R3 then never reach the
   game): tap R3 (released within 400 ms, L3 not pressed meanwhile) toggles MAIN_ONLY <-> the last layout that showed
   the subs; R3 held 400 ms shows that layout until released (a peek, not stored); tap L3 steps to the next layout in
   `mask`; L3 + R3 together stays the menu chord and changes nothing. Each change posts the notice
   `video.screen_layout`; a toggle or cycle is stored as a menu change (the ini takes it at its next save).
 - **Actions** (r99, no HOST_ABI step: one call and constants): `gfxhost_vk_external_screen_actions(inst, pressed, held)` does the hotkeys' work
   from the port's own bindable controls (input-host's `INPUTHOST_SCREEN_ACTIONS` rows, bit i = row i from the
   rows' first action index: the port hands over `inputhost_action_poll`'s bits shifted down). A pressed
   `GFXHOST_SCREEN_ACT_TOGGLE` is an R3 tap, `_CYCLE` an L3 tap (toggle first when both), `_SWAP` (0x8, proposal gfx-host/20261214-screen-act-swap, input-host `INPUTHOST_SCREEN_SWAP_ACTION`) flips the `screen_swap` row (stored as a menu change, notice "Screens swapped"; locked by `NXGLUE_SCREEN_SWAP`; after toggle and cycle); a held `_PEEK` peeks until a
   call without it. Same notices and storing as the hotkeys; works with `GFXHOST_SCREEN_HOTKEYS_OFF` too (then L3 / R3
   reach the game). Nothing while the in-game menu is open (as `gfxhost_menu_pad` saw it last; a peek ends) or before
   the screens are offered. Any thread, once a frame; toggle and cycle are serialised with the hotkeys. Refusals:
   `GFXHOST_E_INVALID` (a bit beyond `GFXHOST_SCREEN_ACT_ALL`), `GFXHOST_E_UNSUPPORTED` (no enable).
 - **Map.** `map_point` maps a window point by the rects of the last frame drawn: the screen drawn on top there
   (`inside` 1), else the touch screen (else the main) clamped (`inside` 0), in that image's pixels, quarter turns
   inverted. While the touch screen is not drawn, every point maps to it through the last frame that drew it
   (`hidden` 1). `GFXHOST_E_BUSY` before the first frame. `screen_rects` gives that frame's rects; `_layout` the
   layout drawn last (a peek included) | `GFXHOST_SCREEN_LAYOUT_SWAP` | quarter turns << 16.
 - **Threads.** present_screens: the game thread (as present); layouts: main thread after enable, before the window
   (`GFXHOST_E_BUSY` after); layout / map_point / screen_rects: any thread.
 - **Cost.** NVN ports: none (the screen pass and the layout run only for an outside renderer's frames). Outside
   frames: one layout and a mutex-guarded copy of the rects per present, one fullscreen triangle per extra screen.
 - **Tests**: `tests/core/t_core_screens.c` (every layout, 1..4 screens, landscape / portrait / square / ultrawide
   windows, the four rotations, swap, integer: inside the window, shapes kept, no opaque overlap, the map round trip;
   the exact 3DS rects in 320x180) and `tests/capture/extpresent.c -screens` (lavapipe, `make test-extpresent`: the
   refusals, each layout and a quarter turn by the rows with the rects, the window shot by pixel and the map; the
   port's default with the hotkeys: R3 tap hides the sub and its old place still maps to it, L3 cycles, R3 hold
   peeks, L3 + R3 changes nothing; then the actions: refusals, nothing while the menu is open, toggle, cycle, toggle,
   held peek and its release).

#### Render size

What the library's resolution rows ask of an outside renderer's main screen, and dynamic resolution without new
images: `gfxhost_vk_external_hint`, `GfxhostVkExternalHint`, `GFXHOST_VK_EXTERNAL_F_SCALES`,
`GfxhostVkExternalFrame.content_w` / `content_h`.
 - **The hint.** render_h = the scene lines output_scale chose for the frame (the Internal resolution row x adaptive's
   factor, §1.29 / §1.33) x the main screen's place height / the game's place (16:9 box) height; render_w = render_h x
   the place's shape; max at factor 1, min at the factor's floor (§1.33: at least 540 lines and a third of the row's;
   1 at or under 540 lines); each side 1..`GFXHOST_VK_EXTERNAL_MAX_SIDE`. From the last frame drawn (a change shows a
   frame or two later); 0 x 0 before the first. `present_hz` / `refresh_hz`: the pacer's rate and the display's (0
   while the pacer does not run). `frame`: frames presented so far + 1. `scaling` 1: the scale lever moves it.
 - **F_SCALES.** In `GfxhostVkExternalConfig.flags`: the port renders at the hint's size, so adaptive's scale lever
   may move (`scaling` 1 when the lever is also enabled: `GFXHOST_ADAPTIVE_LEVERS` / Favor resolution). Without it the
   scale lever is held for the whole run once `gfxhost_vk_external_enable` is called (min = max = render; it used to
   move with nothing following it); the frame-rate lever is the same for both. For an outside renderer's frames
   output_scale goes by frame times (the GPU timer does not see the port's submissions).
 - **The content part.** A frame whose size covers them may name `content_w` x `content_h` (both 0: the whole image;
   else 1..width x 1..height): only that top-left part is presented (the uv crop, before an aspect crop), and an
   `aspect` of 0 is its shape. A frame of the earlier size (`size` = offsetof content_w) is the whole image; its
   fields past `reserved0` are not read. Screens frames (present_screens) are whole images.
 - **Refusals.** hint: `GFXHOST_E_INVALID` (out NULL, size, a screen other than `GFXHOST_SCREEN_MAIN`),
   `GFXHOST_E_UNSUPPORTED` (no enable). present: `GFXHOST_E_INVALID` for one content side 0 or a side beyond the
   image. config: `GFXHOST_E_INVALID` for a flag other than F_SCALES.
 - **Threads.** hint: the game thread, once a frame before it renders (any thread is safe: a mutex-guarded copy).
 - **Cost.** NVN ports: two `ext ?` selects at output_scale's call, one `if (ext)` at the crop; adaptive's lever check
   reads one more relaxed atomic. Outside frames: one mutex-guarded hint copy per present.
 - **Tests**: `tests/core/t_core_adaptive.c` case 9 (held: the factor stays 1, the rate moves; released: case 1) and
   `tests/capture/extpresent.c -scale [-held]` (lavapipe, `make test-extpresent`: the refusals, a 48 x 12 part of a
   64 x 32 frame by pixel (the part fills the 4:1 place, bars above and below), the hint at 1080p: 1920 x 480,
   floor 960 x 240, scaling 1 with F_SCALES, held without; 50%: under the place, 4:1; an old-size frame is the whole
   image again).

#### HUD widgets

The layout `GFXHOST_SCREEN_LAYOUT_SINGLE_HUD` (7, the `screen_layout` value `hud`, labelled "One screen" and listed
first in the row since r102): the main screen
fitted as MAIN_ONLY, and parts of the sub screens drawn over it (or in the window's bars) as widgets.
`gfxhost_vk_external_hud_widgets` / `_hud_visible`, `GfxhostHudWidget(s)`, `GFXHOST_HUD_*`.
 - **The table** (per-game data in the port's table, hand-written; never fully automatic): up to
   `GFXHOST_HUD_WIDGETS` (32; 16 before r102) widgets, each a crop `x, y, w, h` of the sub screen `screen` (its index in the frame),
   clipped to the image; a frame where `screen` is not a sub draws nothing for it. Copied; a new table replaces the old
   one at the next frame drawn (any thread after enable). Names: 1..23 bytes, unique.
 - **Placement** (`screen_hud`, `src/nvn/screen_layout.h`, pure). Size: the crop as large as it would be with its
   screen drawn at the main screen's height (its display aspect), times `scale` (0: 1); never larger than the window.
   `anchor` (0..8, top-left .. bottom-right) puts it at the same corner / edge centre of the main screen's rect, or of
   the window with `GFXHOST_HUD_IN_WINDOW`; `dx, dy` move it by main-screen heights; then it is kept inside the window.
   Whole pixels, turned with the layout's rotation. Widgets draw after every screen in table order (bilinear, or
   nearest when their screen's filter is NEAREST / INTEGER; texels outside the crop never bleed in; no post passes),
   at `opacity` (0: 1). They are drawn in the window image's own render pass, right after the screens (no extra pass,
   no copy of the sub image, no read-back).
 - **Placement flags** (r102, HOST_ABI 51). `GFXHOST_HUD_INTEGER`: the crop's pixels at the whole multiple nearest the
   asked height (at least 1x; lowered while it does not fit the window), drawn nearest. `GFXHOST_HUD_PREFER_BARS`:
   anchored to the window when the bar between the main screen and the window's edge on the anchor's side (either side
   of a corner; never for CENTRE) is at least the widget's size across it plus the safe margin, else to the main
   screen: one row serves every window shape; while such a widget with a bottom anchor (6..8) is shown, the main
   screen is drawn at the window's top so the free space is one strip below it. Window-anchored widgets (IN_WINDOW,
   or PREFER_BARS in a bar) keep `GfxhostHudSets.safe` window heights from the window's edges (0 without sets).
   `GFXHOST_HUD_NO_TOUCH`: drawn, but `map_point` and `hud_rects` skip it (a picture with nothing to press).
   The row `screen_hud_scale` (Inset size: 0.75 / 1 / 1.25 / 1.5, default 1) multiplies every widget's size, the
   fallback's too; offsets are not scaled; the clamp into the window stays.
 - **Fade** (`GFXHOST_HUD_FADE_STATIC`): a compute pass before the frame's rendering hashes the crop (8 x 8 cells) of
   each fading widget on the GPU; after `fade_after` frames presented with the crop unchanged (0: 120) its opacity goes
   to `fade_opacity` over `fade_frames` (0: 30); a change shows it at full opacity at once. A new table starts every
   count at 0. Frames drawn again (a pause, the menu) do not count.
 - **Shown state**: `GFXHOST_HUD_HIDDEN` widgets start hidden; `gfxhost_vk_external_hud_visible(name, 0 / 1)` (any
   thread) hides or shows one, for state-driven widgets (the port's game-state reads).
 - **No table**: the layout shows the touch screen (else the first sub) whole at the main screen's bottom-right corner,
   `sub_scale` of its height (0: 0.35) at `overlay_opacity` (0: 0.6).
 - **Hotkeys**: with SINGLE_HUD offered (in `mask`, or mask 0) and a table set (r102: or SINGLE_HUD the port's
   default), tap R3 toggles SINGLE_HUD <-> the last layout that showed the subs whole (else MAIN_ONLY as before); hold
   R3 from SINGLE_HUD peeks as from MAIN_ONLY; L3 cycles through it like any offered layout.
 - **AUTO** (r102): when the port's default (`GfxhostVkExternalLayouts.dflt`) is SINGLE_HUD, AUTO resolves to
   SINGLE_HUD in a landscape window (after rotation) and stays STACKED in an upright one (SINGLE_HUD there too with
   `GFXHOST_HUD_SETS_TALL_HUD`). A toggle or peek from it goes to MAIN_LARGE (landscape) / STACKED (upright) when the
   last two-screen layout is AUTO.
 - **Map.** A point on a shown widget maps first (the last drawn on top): to its source screen at the crop's pixel
   there (`inside` 1, `hidden` 0). Other points map as under MAIN_ONLY (the hidden touch screen through the last frame
   that drew it). `screen_rects` is unchanged (the screens only; the sub `visible` 0).
 - **Cost.** NVN ports: none. Outside frames in SINGLE_HUD: one fullscreen triangle per shown widget; per fading
   widget one 64-invocation dispatch over its crop and two buffer barriers a frame.
 - **Tests**: `tests/core/t_core_screens.c` t_hud (the exact 3DS rects in 320x180: corner, window bar, clip with scale
   and offset; every window, rotation, anchor and box: inside, shape, the map of the widget centre; the fallback and
   the shown state) and `tests/capture/extpresent.c -hud` (lavapipe: the refusals; the port's default SINGLE_HUD with
   a table: a changing widget shown, a still one faded out, a hidden one not drawn, by pixel; the map on a widget;
   hud_visible; R3 to both screens and back; a new table while running; `EXTPRESENT_HUD_TABLE=0`: the corner fallback
   by pixel and map).
 - **Later** (own proposals): the `hudscan` tool that proposes a table from a playthrough's per-draw texture hashes
   (needs the PICA front end's draw records); widgets in the side margins of a widened 3D view (ext-widescreen).

#### HUD widget sets

(r102, HOST_ABI 51, a minor step: new calls, structs and constants, `GFXHOST_HUD_WIDGETS` 16 -> 32, three widget flags,
two player rows; no existing struct changes; owner approval gfx-ext-abi-1130 and the owner's 12-14 delegation; design
research/screen-insets-design-20261215.md.) Per game state, which widgets are shown and, for the moments a game needs
its whole second screen, a two-screen layout. `gfxhost_vk_external_hud_sets` / `_hud_set` / `_hud_rects`,
`GfxhostHudSet(s)`, `GfxhostHudRect`, `GFXHOST_HUD_SETS` (32), `GFXHOST_HUD_SET_KEEP`, `GFXHOST_HUD_SETS_TALL_HUD`.
 - **The list.** Copied, after `hud_widgets` (a `widgets` bit beyond the table's `n` is refused); replaces the list
   before and puts no set in effect (the table's own shown states). A new widget table drops the list. Each set: a
   unique name (1..23 bytes), `layout` (`GFXHOST_HUD_SET_KEEP`, or AUTO .. SINGLE_HUD with `GFXHOST_SCREEN_LAYOUT_SWAP`),
   `widgets` (bit i: table widget i shown), `hold` (frames), `flags` 0. The list's `safe` (0..0.25 window heights) and
   `flags` (`TALL_HUD`) are the placement's (HUD widgets above).
 - **A set in effect** (`hud_set(name)`, any thread; NULL: none): every table widget's shown state from the mask at
   the next frame drawn (`hud_visible` still changes one inside the set). Asking for the set in effect changes nothing.
   While the set in effect has been drawn fewer than its `hold` frames, a later `hud_set` waits and takes effect when
   the hold ends (only the last asked is kept; asking again for the set in effect drops it).
 - **A set's layout** applies only while the player's `screen_layout` is `hud` (or AUTO resolved to it) and the row
   `screen_hud_expand` (Both screens when needed, default 1) is on, with two or more screens: the frame is laid out in
   the set's layout, its SWAP bit in place of `screen_swap`. A player who picked a two-screen layout keeps it in every
   set; with the row off, one screen in every set. The first time a set changes the layout in a run a notice names it
   (`video.screen_layout`). The toggle and the cycle change the row as before; `layout()` reports the layout drawn.
 - **hud_rects** (any thread): one `GfxhostHudRect` per table widget in table order, `NO_TOUCH` ones left out (with no
   table: the corner fallback as index 0, when drawn), by the last frame drawn: the window rect, rot, source screen,
   the clipped crop, `index`, `shown` (0: not drawn that frame; rect and crop 0), the widget's flags. `*n` 0 before the
   first frame; `GFXHOST_E_LIMIT` when `cap < *n` (the first `cap` written).
 - **Refusals.** hud_sets: `GFXHOST_E_INVALID` (NULL, size, flags, reserved, `n` over 32, `s` NULL with `n`, `safe` out
   of range, a name empty / unterminated / twice, a layout, a widget bit with no widget, a set's flags); hud_set:
   `GFXHOST_E_INVALID` (no such set); hud_rects: `GFXHOST_E_INVALID` (`n` NULL, `out` NULL with `cap`); all three
   `GFXHOST_E_UNSUPPORTED` without enable.
 - **Cost.** NVN ports: none. Outside frames: the placement reads the sets under the table's mutex once a frame; no
   GPU work beyond the widgets drawn (a set's two-screen layout draws the landed screen pass).
 - **Tests**: `tests/core/t_core_screens.c` t_hud_sets (masks, hold, set layout with the rows; bars at 16:9 / 16:10 /
   4:3 / 21:9 / upright x 4 rotations, safe margin, integer snap, top-align, AUTO -> SINGLE_HUD, the scale row) and
   `tests/capture/extpresent.c -hud` (lavapipe: the refusals; a set switch by pixel; a set's layout with the row on and
   off; `hud_rects` against `map_point`).
#### Temporal inputs

What an outside renderer hands so the temporal upscalers, the scene / UI split and dynamic resolution by GPU time work
for its frames: `GfxhostVkExternalFrame` fields after `content_h` (read only when `size` covers them: a frame of the
size `offsetof(colorspace)` is accepted), `GfxhostVkExternalHint.jitter_x` / `_y` / `temporal` (written
only when `size` covers them; the size `offsetof(jitter_x)` is accepted), `GFXHOST_VK_EXTERNAL_CS_*`.
 - **Temporal upscaling.** The port calls `gfxhost_temporal_enable` (§1.38, before the window: the device's features
   follow it); the `[video]` row `upscaler_temporal` then applies as for an NVN game. The hint's `temporal` is the row
   value in effect (0: off, no opt-in, or the device cannot run it) and `jitter_x` / `_y` the library's sequence for
   the frame it is for (Halton 2,3 over the declared phases, render pixels, y down; 0 while `temporal` is 0). A frame
   with `depth` and `mv` (both or neither) is upscaled temporally (ASR, SGSR2 or FSR 3.1, the row's backend) when
   `temporal` is not 0, its colour format is R8G8B8A8_UNORM / _SRGB or R16G16B16A16_SFLOAT and it is smaller than its
   place; else (and every frame without them) the plain path draws it as before. The render size is the content part
   (§ Render size) of an image whose size the context is made at; the depth and vectors are that image's size.
   `jitter_x` / `_y` the offset it was drawn at; `camera_near` / `_far` / `fov_y` (0: the `gfxhost_temporal_enable`
   values, their defaults 0.1 / 1000 / 1.0); `reset` 1 drops the history (also the first frame of a new context);
   `mv_scale_x` / `_y` (0: 1) turn the vectors' R, G into the UV move to the pixel's place in the frame before, y
   down. The library's input pass copies the depth (DEPTH aspect, or R32_SFLOAT) to R32F and the scaled vectors to
   RGBA16F at the render size; no reactive mask. While `temporal` is 0 the frame's depth and vectors are not read and
   not held (no slot, no barrier). With the ratio row at preset the hint's render size is the place / the preset's
   ratio (the resolution model, §1.38). Frame generation stays off for outside frames.
 - **The UI layer.** `ui` (+ format, layout, width, height; the colour formats and layouts): premultiplied RGBA drawn
   over the main screen's place (scaled to it, bilinear; turned with a turned main screen) after the scene's upscale and
   before the port's HUD layers, the debug HUD, the notices and the menu; under the frame's other screens and the HUD widgets. Not over
   the bars.
 - **GPU time.** `gpu_ms` > 0: output_scale's dynamic resolution goes by it (plus the library's window step when its
   GPU timer runs) instead of frame times; 0: frame times as before.
 - **Colour space.** `colorspace` 0 (SRGB_NONLINEAR) is today's: the image's values as encoded, like an NVN game's
   frame. 1 (EXTENDED_SRGB_LINEAR: scRGB, R16G16B16A16_SFLOAT, linear BT.709, 1.0 = 80 nits) and 2 (HDR10_ST2084:
   A2B10G10R10_UNORM_PACK32, the PQ signal, BT.2020) are frames already HDR (the HDR frames step, r98;
   proposals/gfx-host/20261208-ext-hdr-frames.md); another format for them, or a value above 2, is `GFXHOST_E_INVALID`.
   Only a plain frame (`gfxhost_vk_external_present`) has one; a frame of screens is SDR. The render thread converts
   the frame (a fullscreen pass, `ext_present.c` `hx_fs`; its C reference `hdr_out.c` `gfxhost__hdr_ext_px`, G0
   `t_core_hdr`) into a library-owned R16G16B16A16_SFLOAT copy of the image's size, which then takes the frame's
   place on the present path (post passes, scale, temporal upscalers, the screen pass), in the window image's
   encoding: nits / paper white, SDR-encoded (the inverse of §1.37's SDR decode). Colours outside BT.709 are clipped
   to it.
   - **HDR output on** (§1.37): from the first HDR frame the chain's images become R16G16B16A16_SFLOAT (a new
     swapchain at the next frame; the frames before it are tone-mapped as below) and the copy keeps values above
     1.0; the encode pass decodes them back to nits over a 10000-nit source range (HdrPC `src`; SDR content keeps
     paper white as its range, unchanged), so the BT.2390 roll-off and black lift go to the display's peak, the
     paper-white scale is not applied twice, and the metadata's maxCLL is the peak. The UI layer, the HUD layers,
     the HUD, the notices and the menu stay SDR, drawn over it at paper white. Screenshots: the chain's image clamped
     to 0..1 (the SDR picture).
   - **HDR output off** (owner 12-09, ext-hdr-off-1209: tone-map, no refusal; a port needs no SDR path): the copy is
     tone-mapped to SDR: per channel the BT.2390 EETF from 1000 nits (the top of the source range: above it clips)
     to paper white (the `hdr_paper_white` row, auto 203 nits), then / paper white, 0..1, SDR-encoded
     (`NXGLUE_DEBUG_TEST=hdr_sdr_eotf`, gamma 2.2 by default). Light under the knee (about 88 nits at paper 203) is kept as is.
   - **Log** (on a change): `[ext] an HDR frame (colorspace <n>): ...` once, `[ext] HDR frame: colorspace <n>, <w>x<h>,
     paper <n> nits, kept above paper white (HDR output) | tone-mapped to SDR (BT.2390 from 1000 nits)`, `[hdr] the
     chain's images: R16G16B16A16_SFLOAT (an outside renderer's HDR frames)`.
   - **Post passes** (ext-hdr-post-float, proposals/gfx-host/20261209-ext-hdr-post-float.md): a present that draws
     the copy kept above paper white (HDR output on) runs its post passes and upscalers into R16G16B16A16_SFLOAT
     images (SMAA's output, FSR 1 EASU / RCAS, GSR 1, the bilinear / kernel upscale pass, the native-size RCAS; SMAA's
     edge and weight images stay RGBA8), so values above paper white reach the encode pass on every path. Passes that
     assume 0..1 run on the reversible tonemap c / (1 + max(rgb)) and its inverse c / (1 - max(rgb)) (as the input
     upscale, exec_present.c vk_inframe_upin): RCAS as a pass of its own (`rcas_w.frag`; never folded into the
     present for such a frame), GSR 1 (`gsr1_w.frag`), and the temporal upscalers (ASR, FSR 3.1, SGSR2): the frame tonemapped into an RGBA16F copy at
     its size (`hdr_tm.frag`), their output R16G16B16A16_SFLOAT, then the inverse into a float post image. SMAA's
     blend, EASU (clamped to its four nearest texels) and the scale kernels take the values as they are. Every other
     frame (SDR frames, the tone-mapped copy with HDR output off, NVN ports, the in-frame and input upscales): RGBA8
     as before. Log: `[post] ... (HDR frame above paper white: float images)`, `[asr|sgsr2|fsr3] output
     R16G16B16A16_SFLOAT (an HDR frame above paper white; its input tonemapped)` / `output RGBA8` on a change.
     `GFXHOST_HDR_WIDE_TEST=1` (diag, tests): the copy kept above paper white with HDR output off too (the 8-bit
     window image then clips it). `GfxhostVkExternalDevice.present_format` is the chain's format
     when it was asked: R16G16B16A16_SFLOAT from the first HDR frame while HDR output is on (a port drawing in the
     window's overlay hook with pipelines of its own makes them for that format too).
   - Not here: the port is not told which output is in effect (a hint field would be a HOST_ABI step; with the
     tone-map it can hand HDR frames either way); wide-gamut colours, per-frame mastering metadata.
 - **Ownership.** Each of depth / mv / ui follows the colour image's rules: SAMPLED usage, the queue order as the
   dependency (the library's barrier from all earlier writes moves it to GENERAL, the DEPTH | STENCIL aspects for a
   combined format, and leaves it there), the library's until `gfxhost_vk_external_wait` on it returns, a slot each in
   `GFXHOST_VK_EXTERNAL_IMAGES` (16), `forget` refused (`GFXHOST_E_BUSY`) while it belongs to the last frame. A frame
   takes slots for all its images or none (`GFXHOST_E_LIMIT`).
 - **Refusals.** present: `GFXHOST_E_INVALID` for colorspace > 2 or the wrong format for 1 / 2, reset > 1, depth
   without mv or the reverse, a depth or vector format / layout outside the lists in the header, an image named twice
   in a frame (colour, depth, mv, ui), a non-finite float, a negative camera_near / _far / fov_y / gpu_ms, a UI format,
   layout or size out of range (r98: colorspace 1 / 2 are taken; `GFXHOST_E_UNSUPPORTED` before it).
 - **Threads.** As present; the hint as before.
 - **Cost.** NVN ports: nothing on the present path (the outside frame's paths run only for a slot texture); the temporal
   path, when on, reads one more relaxed atomic a frame (whether an outside renderer is enabled) and the context
   change's device wait takes the queue lock helper (`gfxhost__vk_device_idle`, no lock without an outside renderer).
   Outside frames: up to three more slots and barriers a frame; the UI layer one draw. (r98) An HDR frame: one
   fullscreen convert pass at the frame image's size and its copy (8 bytes a pixel); with HDR output on, float chain
   images (8 bytes a window pixel, from the first HDR frame) and one relaxed load a frame while HDR output is on with
   8-bit chain images; SDR frames and NVN ports: none (one compare a present for a slot texture). (ext-hdr-post-float)
   Every present with post passes: one call and compare (whether the frame is the copy kept above paper white). Such a
   frame: float post images (8 bytes a pixel in place of 4), and with a temporal upscaler two more fullscreen passes
   (the tonemap at the frame's size, its inverse at the output's) and the RGBA16F tonemapped copy.
 - **Tests** (r98, HDR frames): `extpresent -hdr` / `-hdr10` (runs `hdr`, `hdr10`; HDR output off on lavapipe): an
   scRGB frame (20 / 1000 / 0 nits) and an HDR10 grey (20 nits) tone-mapped to SDR, exact by pixel (89, 255, 0 / 89
   grey), the other colour space's format refused; `t_core_hdr` the convert maths (both colour spaces, the round trip
   through the encode pass over 10000 nits, the SDR tone-map). HDR output on: the board walk (G3, an HDR display).
   (ext-hdr-post-float) `extpresent -hdrwide` with `GFXHOST_HDR_WIDE_TEST=1` (runs `hdrwide_fsr1`, `_smaa`, `_gsr1`,
   `_bilinear` (+ RCAS), `_asr`, `_sgsr2`): an scRGB frame of 20 / 120 / 400 nits with depth and vectors kept above
   paper white through each path: the two under paper white by pixel (the round trip of the float images and the
   tonemap), the one above it reaching the window image (255 there), the post / output log lines.
 - **Tests**: `tests/capture/extpresent.c -temporal` (lavapipe, `make test-extpresent`: runs `temporal` ASR Quality,
   `temporal_sg` SGSR2 Quality at the preset ratio (hint 213 x 107 for the 320 x 160 place), `temporal_off`): the
   refusals, the hint at both sizes, every frame with depth and vectors upscaled temporally (no plain frame), the
   window shot by pixel (the half-cover red UI over both halves, exact; none over the bars), forget of the last frame's
   UI / depth refused, the limit counting them (one new UI image over it refuses the frame whole), a frame of the
   the shorter size not read past content_h. G3: the libmali ASR / SGSR2 board smoke of the same test.

### 1.41 Ray-tracing hooks (`gfxhost_rt.h`)

Six calls, three structs, constants. Built into the core; the B2 library has the calls (level NONE, no rows).
Design: research/rt-hooks-design-20261201.md (T1 infrastructure, P1). The method follows an MIT recomp's ray tracer
(Revivedx/SavageWindRecomp, main 8b473e85), re-written; nothing copied.

- **Off is the default, and off costs nothing.** `NXGLUE_RT` unset (or off): the device is made as before (no
  ray-query extensions, no buffer device address), no shader variant, no buffer, no per-draw work beyond one load of a
  zero global. The ShaderKey field `rt_cap` is 0 and is mixed into the program hashes only when set, so every program,
  pipeline cache key and shader text is the one of before.
- **Levels** (`GfxhostRtCaps.level`): NONE (no `VK_KHR_ray_query` + `VK_KHR_acceleration_structure` +
  `VK_KHR_deferred_host_operations`, no `bufferDeviceAddress`, or no `vertexPipelineStoresAndAtomics`), SLOW (listed but
  the speed probe measured fewer than `GFXHOST_RT_PROBE_OK_MRAYS`, 400 M rays a second; a driver that traverses in
  shader code without RT hardware), OK, UNTESTED (listed, no cached probe for this vendor / device /
  driver). The probe: on the first run with the setting on and no cached figure, a synthetic 8192-triangle grid, one
  bottom-level and one top-level structure, 1 M rays in a compute pass, timed by timestamps; the figure goes to
  `cache/rt-probe.txt` ("vendor device driver mrays", hex ids) and decides the level from then on. Capture starts only
  at OK, or with `NXGLUE_RT=force` (skips the gate; tests).
- **The menu.** One row in the Display page's image section, `ray_tracing` (Off / On, applies on restart; Off by default), offered only at OK or UNTESTED; hidden (not emitted) at NONE and SLOW.
  `gfxhost_rt_rows` gives the same row to a port that builds its own block. P2 adds the AO / reflection "Ray traced"
  values to the class rows.
- **Capture.** A depth-tested, unblended triangle-list draw (not indirect) into the frame's scene depth target (the
  depth target with the most such draws in the previous frame) whose vertex program's capture variant is built runs
  the variant: after the game's code and the library's clip-space edits, it stores `gl_Position.xywz` at the vertex's
  slot (`binding 26`, set 0, std430 `vec4[]`; slot block `binding 27`, std140 `ivec4`: slot offset, instance stride,
  first instance, last slot). (x, y, w) is a linear image of view space with the camera at the origin, so P1 needs no
  camera data; z serves the depth check. Until a variant is built the plain program draws it and it is not captured.
  Draws left out are counted by reason (target, topology, depth, blend, size, full, restart).
- **Structures.** Indices are copied (rebased, instances laid out in sequence) into a host-visible ring, one third a
  frame in flight. Meshes are keyed by the draw (index address, base vertex, count, instances, vertex program, n-th
  such draw in the frame) plus an index sample hash; a known mesh is refitted (`ALLOW_UPDATE`, update in place), a new
  or changed one built (`PREFER_FAST_BUILD`; at most 600 000 triangles from nothing a frame, the rest next frame); kept
  240 frames after last use; one arena, first fit, freed after the GPU is past the frame. One top-level structure
  rebuilt each frame (identity transforms, at most 8192 instances, culling off, opaque). All buffers are made once at
  the first frame from `NXGLUE_DEBUG_TEST=rt_mem` (MB, default 256: capture 1/4, indices 3/16, structures 3/8, scratch 1/8);
  no allocation per frame or per draw. The commands go to the recorder as one packet a frame (`rec_call`), before the
  frame's present submission, between full memory barriers.
- **Debug view and check** (`NXGLUE_DEBUG_TEST=rt_view`: off, distance (hit distance), check (check classes), or 0 / 1 / 2; `NXGLUE_DEBUG_LOG=rt_log` frames
  between `[rt]` lines, default 60): one ray a pixel from the camera through the traced frame's scene depth; the hit's
  depth (z / w interpolated from the captured vertices) against the depth buffer: exact, close (1e-2), off, miss where
  the game drew, sky. View 1 or 2 replaces the presented image. Figures in `gfxhost_rt_stats`.
- **Scene table** (`gfxhost_rt_set_scene`): text lines `unit <m>`, `camera <vs|fs> <slot> <view off> <proj off>
  <row|col>`, `gbuffer ...`, `light ...`; P1 checks and keeps them; P2 uses unit and camera (world-space rays, sun).
- **Calls** return 0 or `GFXHOST_E_INVALID` (NULL, or a size below the first two fields); structs are read and written
  by `size`. `gfxhost_rt_set`: `enabled` applies at the next start, `view` live; the environment wins over it.
- **Tests**: `t_core_rt` (the variant's text and its absence without the key, glslang compile, the probe line, the
  scene lines, the calls and hidden rows); RT off: gates G0-G2 on three ports (no change); on: one port,
  x86 RADV, the debug view.

### 1.42 VR: reserved names and fields (RESERVED: no code, no behaviour)

**Status: RESERVED. No header, no symbol, no struct and no setting exists (not before v0.4.0).** This entry only
keeps the names below free, so other work does not take them. Design: research/vr-design-20261202.md (steps L1-L9, Q1-Q2,
section 4). Implementation waits until after v0.4.0; nothing here changes a default, a shader key or a draw.

- **Reserved header and symbol prefixes.** `gfxhost_xr.h` and the call prefix `gfxhost_xr_` (OpenXR backend, L1);
  `gfxhost_camera.h` and the prefix `gfxhost_camera_` (camera contract, L4); `gfxhost_eye_` (per-eye execution and
  per-eye post, L3 / L8). No other module claims them.
- **Reserved settings (prefix `GFXHOST_VR_`).** `GFXHOST_VR` (mode: off / theatre / diorama / head-tracked; off is the
  default and stays the default), `GFXHOST_VR_IPD`, `GFXHOST_VR_SCALE` (world scale), `GFXHOST_VR_HUD` (quad / in-eye).
  Reserved menu page id `vr` (shown only when a runtime is found; hidden otherwise).
- **Reserved camera-contract fields (L4, additive minor step at the end of the structs that exist then).** A port-declared
  camera source: constant-buffer slot and byte offsets of the view / projection rows (or a game-memory camera address),
  the matrix layout (row / column), the depth convention flags, and the previous-frame copies; the library-written
  results: the eye's view and projection (`P' = Pe * Ve * Vg^-1`) and their inverses. A reserved `GfxhostCameraDesc`
  struct name and a reserved flag word (`GFXHOST_CAMERA_*`). Fields are read by `size`, ignored when 0, as every minor
  step (section 0). The existing `GfxhostTemporalDesc` camera planes / fov are not touched.
- **Reserved shader-key bits.** One bit for the per-eye variant (camera block doubled / `gl_ViewIndex`, L5) is held
  back in `ShaderKey`; while unused it is 0 and not mixed into any hash, so every cache key is the one of before.
- **Reserved input-host names** (channel input, listed here so the two lists agree): `inputhost_xr_` calls, the role
  names `xr_left` / `xr_right`, a controller pose through the six-axis path, and the menu-pointer call the Android
  contract already reserves.
- **Rules.** A reserved name is not API: a test may not rely on it, a port may not use it, and a call to it does not
  exist. An implementation entry would replace this one; its ABI is a maintainer approval of its own.

### 1.43 Sense aid (`gfxhost_sense.h`)
A port that can find hidden things in its game (collectibles, puzzle spots) reports them; the library shows them by the
player's level. Owner 12-02 (sense view, "geared for re-use by other ports"; default off). Design and per-port target
sources: research/sense-view-20261202.md.
- Calls (any thread, inst may be NULL): `gfxhost_sense_level` returns the level now (`GFXHOST_SENSE_OFF` 0, `_CHIME` 1,
  `_MARKERS` 2, `_VIEW` 3); a port may skip its object scan at OFF. `gfxhost_sense_frame(inst, view, t, n, cue)` copies
  this frame's targets (`GfxhostSenseTarget`: size, kind, world pos, radius) and camera (`GfxhostSenseView`: size, flags,
  column-major world-to-clip `view_proj` with NDC y up, or y down with `GFXHOST_SENSE_VIEW_Y_DOWN`; eye, forward and the
  world's up) and returns 0, or `GFXHOST_E_INVALID` (NULL view, a size under the struct's, t NULL with n > 0, a
  non-finite view value). Targets with a non-finite value are skipped; those beyond the range are left out; the nearest
  `GFXHOST_SENSE_TARGETS` (64) are kept. `*cue` gets `GFXHOST_SENSE_CUE_CHIME` when the nearest target's warmth band
  rises (first in range included), at most once per 1.5 s; always 0 at OFF.
- Level (the `[video]` row `sense_aid`, Accessibility page, live; `NXGLUE_SENSE`; default off): off draws nothing and
  frees the atlas; chime draws the compass (a ring at the top centre and one glow at the nearest target's bearing,
  +-90 degrees across 140 lines at 720, behind = pinned to the end at 0.6 alpha; warmth bands at 15 / 35 / 65 / 100 % of
  the range, pulse 0.5 / 0.9 / 1.6 / 2.6 Hz); markers adds, for each target in view (up to 24), a glow and a ring at its
  projected point, sized by nearness and by the target's own projected radius (at most 160 lines), and a 12-line pip on
  the viewport edge for each target out of view (behind included, in the direction of its clip x / y); view = markers
  until the level 3 post-pass exists (a later step of the same proposal).
- Drawing: the library's own atlas (320 x 64, four warmth glows and a ring in `NXGLUE_DEBUG_TEST=sense_color`, made at run time,
  no game art) is one HUD image (it counts against `GFXHOST_HUD_IMAGES` while the level is not off); the sprites are
  drawn in the HUD layers' pass before layer 0 (under the port's layers, the debug HUD, the notices and the menu), in
  the game's viewport. A list older than 0.5 s is not drawn. Profile values, read when the level leaves off:
  `NXGLUE_DEBUG_TUNE=sense_range` (world units, default 60), `NXGLUE_DEBUG_TUNE=sense_alpha` (default 0.85), `NXGLUE_DEBUG_TEST=sense_color`
  (RRGGBB, default 7ff0d0).
- Cost: OFF = one branch in the HUD layers' frame (nothing made on the GPU); on = up to 40 textured quads in the HUD
  pass. Tests: tests/core/t_core_sense.c.


### 1.44 The quick picker (`gfxhost_picker.h`)

Built into the core (the B2 library does not have it). First user: a port-side quick-select
of a game list; meant for any long game list the player picks from often (weapons, a bag).
Default: nothing happens until a port registers a picker; a port keeps it behind its own setting (default off).

- **Calls.** `gfxhost_picker_register(inst, &spec)` sets the process's one picker (`GfxhostPickerSpec`: title, hotkey
  chord of `GFXHOST_PAD_*` bits (0: none), the face a hold opens (`GFXHOST_PICKER_RING` 0 / `_LIST` 1), ring slots 4..8,
  the callbacks `items` / `select` / `saved` and their ctx, the saved favourites and recent ids to start from);
  again replaces it (an open picker closes). `gfxhost_picker_unregister` removes it. `gfxhost_picker_open(inst, face)`
  asks for it to open at the next `gfxhost_menu_pad` (a keyboard key, a test). `gfxhost_picker_search(inst, utf8)`
  types into the list's search ("\b", "\x1b" clears, "\r" / "\n" pick the cursor's item at the next feed).
- **Items.** `items(ctx, out, 512)` fills `GfxhostPickerItem`s (id, flags `GFXHOST_PICKER_ITEM_OFF` 1 = shown greyed and
  not pickable, the game's order, a cost (< 0 none), a label of 39 bytes, printable ASCII shown) each time it opens; 0
  items: it does not open. Favourites (at most the slot count) and the recent list (8, newest first) are kept by id in
  the library; each change calls `saved(ctx, favs, nfav, recent, nrecent)` so the port persists them (its ini; never a
  game file). A pick closes the picker, puts the id at the front of recent, calls `saved`, then `select(ctx, id)`, and
  raises `GFXHOST_MENU_EV_PICKED` (32) in `GfxhostMenuOut.events`.
- **Input.** `gfxhost_menu_pad` gives the pad to the on-screen keyboard first, then the picker, then the menu. The
  hotkey (the whole chord, a new press, menu closed) opens the ring with the hotkey held: the stick pushed further than
  half way points at a slot (slot 0 at the top, clockwise; the pointed slot stays when the stick comes back), the d-pad
  steps round; letting go of the hotkey picks the pointed slot, or with none pointed closes, or within 250 ms opens the
  list instead (a tap). Ring: A (EAST) picks, B (SOUTH) closes, Y (WEST) the list. List: d-pad / left stick (repeat after
  400 ms, every 110 ms; up / down wrap, left / right a page), A picks, X (NORTH) adds / removes a favourite ("full" note
  at the slot count), L / R the sort (Game, Favourites first, Recent, Name, Cost (only when an item has a cost)), ZL / ZR
  the first-letter filter (letters some item starts with), Y the ring, B clears the search, then the letter, then
  closes. While it is up (and after it closes until every button is up) the game gets nothing. With the menu up the
  hotkey does nothing and an open request is dropped; the menu opening closes the picker.
- **Ring slots.** The favourites in their order, then recent, then the items in the game's order, up to the slot count;
  ids with no item this time are skipped (kept in the lists).
- **The picture.** The menu's text box (§1.16 / §1.17 faces and scale), centred over the menu, under the keyboard:
  ring = labels round the centre (`*` favourite, `-` not usable), the pointed one in the highlight and in full in the
  centre with its cost; list = title, sort and letter, the search line, 11 rows (`*` / `-` marks, cost at the right),
  the cursor row highlighted, a note line (2 s), the button line.
- **Threads, results.** Calls: any thread but a picker callback; inst may be NULL. The callbacks run on the thread of
  `gfxhost_menu_pad` under the menu's and the picker's locks: they must not call `gfxhost_menu_*` / `gfxhost_picker_*`.
  register: `GFXHOST_E_INVALID` (spec NULL, size too small, items or select NULL, face unknown, slots 1..3 or > 8).
  unregister: `GFXHOST_E_NOT_FOUND` when none. open: `_INVALID` (face), `_NOT_FOUND` (none registered), `_BUSY` (up or
  pending). search: `_INVALID` (NULL), `_NOT_FOUND` (the list is not up).
- **Tests**: `tests/core/t_core_picker.c` (no GPU: arguments, hotkey hold / tap / release, stick and d-pad pointing, the
  ring's slot order, list moves and repeats, sorts, favourites and the cap, letter filter, typed search, items not
  usable, saved and select callbacks, open from the port, the menu first, masked pad, no items, unregister).

### 1.45 Pool import window (`NXGLUE_DEBUG_TUNE=region_window`, device fact `region_window_mb_default`)
- **What**: a memory pool bigger than the window is read in place through host imports of window-aligned pieces (each piece around the bindings that fall in it), not one import of the whole pool. amdgpu checks every page of each import a submission references, on every submission (about 10 us per MB on RADV), so a 300 MB pool costs 2.6 ms of CPU per submission; the pieces bound that cost by what the frame binds. 0 or unset: one import per pool (the behaviour before this entry).
- **Value**: `NXGLUE_DEBUG_TUNE=region_window` (MB, a power of two, rounded down; a library constant since S2L F1c, the developer list id is for A/Bs, no profile key). The library default is 0 for every port, so nothing changes unless a developer list sets it.
- **Device fact**: the value acts only where the quirk field `region_window_mb_default` is non-zero (src/device/quirks.tsv row `region_window_radv`: RADV 4). On any other driver (Arm's driver pins an import once, PanVK has none, the rest are unmeasured) the window stays 0 whatever the value, and the `[vk] pool regions:` line says so. The value is not a default for the device.
- **Measured**: of windows 0 / 1 / 2 / 4 / 8 / 16 MB on x86 RADV, 4 MB was best for the two measured ports (the RADV quirk value). The row is read at the first pool import.

### 1.46 The game DRS lever (`gfxhost_drs.h`)

Built into the core (the B2 library does not have it).
Owner rule 11-11: a recomp keeps the game's own dynamic resolution (DRS) off by default. The library owns that setting;
the port owns the lever that holds the game's scaler; the GPU timing counters report real GPU time unless the lever is
the timer itself.

- **Setting.** `NXGLUE_GAME_DYNAMIC_RESOLUTION` (bool, default 0 = the game's DRS off; a port forwards its menu / ini
  row as a port setting, the environment wins). Read through the instance's settings at the settle (below) and cached; before the
  settle `gfxhost_game_drs_off` reads it on each call. Restart-class. On: the game's scaler runs, and the
  library's Dynamic resolution choice and Adaptive scale step aside (`rt_game_dynres`, §3.4 one controller only).
- **Calls.** `gfxhost_game_drs_lever(&lever)` registers the process's one lever (`GfxhostGameDrsLever`: size, flags,
  name (copied, 47 bytes kept), `apply(ctx, off)`, ctx). Any thread, no instance. `GFXHOST_E_INVALID`: NULL, size below
  the ctx field's end, name NULL or empty, a flag other than `GFXHOST_GAME_DRS_LEVER_GPU_TIMER` / `_GPU_FROZEN`, both of them, apply NULL without one of them.
  `GFXHOST_E_BUSY`: one is registered (the first stays). `gfxhost_game_drs_off()`: the setting (true = off); any
  thread.
- **The settle.** The library's first use after the instance exists: the game's first GPU timing counter (the
  executor) or its first present (the present thread), whichever comes first, once. It caches the setting and calls a
  registered lever's `apply(ctx, off)` once, on that thread. A lever registered after the settle is applied from
  `gfxhost_game_drs_lever` on its caller's thread. `apply` must not call `gfxhost_game_drs_lever`. A changed setting
  reaches the lever at the next start.
- **GPU timing counters** (`vulkan/exec.c` fast_gpu_div, read once at the settle): a lever without flags = real GPU time
  (`GFXHOST_FAST_GPU_TIME` ignored). A lever flagged `GFXHOST_GAME_DRS_LEVER_GPU_TIMER` (the port's game is known to
  scale on GPU time only and its scale pin is not found yet) = the counters divided by `GFXHOST_FAST_GPU_TIME` (when 2
  or more, else 256) while the setting is off, real time while it is on. No lever = the DEPRECATED fallback: divided
  by `GFXHOST_FAST_GPU_TIME` when 2 or more (a port default today), else real time; the log line says DEPRECATED. The
  fallback, the core/port default 256 and the setting row are removed at the proposal's step R (kinds.tsv
  `removed-in=v0.4.0`: settings-kinds fails once VERSION reaches it), after every port registers a lever.
  A lever flagged `GFXHOST_GAME_DRS_LEVER_GPU_FROZEN` (rebuild gap drs-lever-frozen: the game's scaler still moves on
  divided counters) = no division; while the setting is off the counters read one value per presented frame
  (`vulkan/exec.c` vk_counter_mode, as `GFXHOST_COUNTER=frozen`, which still wins when set), real time while it is on.
- **Log** (the scene size watch, drs_watch.c, at the first present): `[drs] game DRS: <off|on>, lever <L> (<why>)` with
  L = `port_hook` (why: the lever's name; `<name>: gpu_timer <n>` for the GPU_TIMER flag, `<name>: gpu_frozen` for GPU_FROZEN; `, released:
  game_dynamic_resolution=1` when on), `gpu_timer` / `gpu_frozen` (why: `deprecated: no port hook; GFXHOST_FAST_GPU_TIME=<n>`
  / `GFXHOST_COUNTER=frozen`), or `none` (state on: nothing holds the game's scaler, whatever the setting says). The
  scene size lines carry the same L. At the lever's apply: `[drs] lever <name> (port hook | the GPU timer, this
  port's): game DRS <off, the game's scale pinned | on, the game's scaler runs>`. Counters: `[nvn] fast GPU time: ...
  run <n> times slow (<why>)` or `[nvn] GPU timing counters: real GPU time (<why>)`.
- **Tests**: `tests/core/t_core_drswatch.c` (no GPU: arguments, busy, the settle applies once, hook = real time, the
  GPU_TIMER lever on / off and its factor, the GPU_FROZEN lever on / off, the alias, a late registration applied at once, the start lines).

### 1.47 An outside renderer's device wants and services (`gfxhost_vk_external_want`; Services)

- **Device wants** (a minor step: a new call, two structs and a field pair at the end of
  `GfxhostVkExternalDevice`). An outside renderer often needs device extensions or features the library does not use
  itself (first case: a 3DS front end's push descriptors, logic op, depth clamp and extended dynamic state 3 blend bits).
  `gfxhost_vk_external_want(inst, const GfxhostVkExternalWants *)`, after enable and before the window (else
  `GFXHOST_E_UNSUPPORTED` / `GFXHOST_E_BUSY`), copies up to 32 extension names, a `VkPhysicalDeviceFeatures` and up to 8
  feature structs (`GfxhostVkExternalFeature`: the struct, its size and the extension it comes with, NULL for a core
  VulkanNN struct; one per sType). Every want is "where the device has it", never a reason for the device to fail: an
  extension is enabled when the device lists it (`GfxhostVkExternalDevice.wants_granted` bit i); a feature bit when the
  device reports it and its struct can go in the chain: a core struct only where the library's chain has it (the
  effective API version), an extension's only when that extension is enabled. Bits of an sType the library already
  chains are ORed into the library's struct; other structs are appended. The library's own extensions and features are
  unchanged; a port that does not call it gets the library's own device. Dependencies of a wanted extension, and the rule
  that a promoted struct must not sit beside its VulkanNN struct, are the port's (use the core struct). Log lines
  `[ext] the outside renderer wants ...`, `[ext] wanted extension X: not on this device`, `[ext] wanted features (sType
  N): k enabled`. Tests: `tests/capture/extpresent.c` (refusals: before enable, NULL, size, reserved, count, an sType
  twice, a struct size; then push descriptors granted exactly when listed, a made-up extension not, and
  `vkCmdPushDescriptorSetKHR` on the device).
- **Services** (a minor step: new calls, two structs and constants; owner approved 11-30
  gfx-ext-abi-1130; design research/gfx-ext-gaps-20261130.md §2 P3). What an NVN port gets from the library around its
  frames, for an outside renderer:
  - `gfxhost_vk_external_config(inst, const GfxhostVkExternalConfig *)` after enable, before the window (else
    `GFXHOST_E_UNSUPPORTED` / `GFXHOST_E_BUSY`; copied): `cache_id` (1..63 of `[A-Za-z0-9._-]`, not `.` / `..`; NULL:
    `default`), `pipeline_key` (the renderer's version, 1..127 printable ASCII), `mem_reserve_bytes`.
  - `gfxhost_vk_external_facts(inst, GfxhostVkExternalFacts *)` (any thread, after the window): `driver_class`
    (`GFXHOST_VK_DRIVER_*` from the VkDriverId: LIBMALI, PANVK, TURNIP, QCOM, RADV, AMD, ANV, INTEL, NVK, NVIDIA,
    SOFTWARE, APPLE, OTHER), the ids and raw driver version (for logs), `quirks` (`GFXHOST_VK_QUIRK_*`, from the §1.2
    quirk rows' fields: DYN_VERTEX_INPUT_OFF = dyn_vertex_off, ASTC_5X5_CPU = astc_5x5_decode, SRGB8_NO_CCS_E =
    intel_srgb_no_ccs_e, PIPELINE_CACHE_EMPTY = pipeline_binary_default), `integrated`, the largest device-local heap,
    and live from VMA (VK_EXT_memory_budget where present): every heap's budget, the process's use, the library's own
    blocks, and the port's budget (its reserve, else 85% of the budget less the library's memory). A port decides by
    class and quirk bits, never by vendor ids (rule "profile flags, not port names").
  - Memory: while the port uses less than its reserve, the difference counts as used in the library's texture
    residency bound (pool.c: 85% of the budget, 90% of `NXGLUE_DEBUG_TUNE=mem_cap_mb`), so the library's optional allocations
    leave the port its room. `NXGLUE_DEBUG_TUNE=mem_cap_mb` still counts the whole process.
  - `gfxhost_vk_external_pipeline_cache(inst, uint64_t *)`: one VkPipelineCache for the port (not the library's),
    made at the first call from `cache/ext_pipelines.bin` when its tag (`cache/ext_pipelines.bin.tag`: the
    pcache_tag.h driver identity + `| ext <cache_id> | key <pipeline_key>`) matches and it is under
    `NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb` (`NXGLUE_DEBUG_FEATURE=pipeline_cache=0`: starts empty), saved atomically with the library's
    (the saver thread every 3 minutes while it grows, and at quit). The port uses it in vkCreate*Pipelines from any
    thread and never destroys or merges into it. Log `[ext] pipeline cache for the outside renderer: loaded N bytes /
    new, 0 bytes`, `[ext] pipeline cache: saved N bytes`.
  - `gfxhost_vk_external_cache_dir(inst, buf, n, &budget)` (after enable): the absolute `cache/ext/<cache_id>` (made),
    and its budget `GFXHOST_EXT_CACHE_MAX_MB` (default 2048; 0: none). The files under `cache/ext` over the budget are
    removed least recently modified first to three quarters of it (the unit is a file), at the first call and at
    quit; a port bumps the mtime of a file it uses. `GFXHOST_E_LIMIT`: n too small (buf "").
  - `gfxhost_vk_queue_submit2(inst, n, const VkSubmitInfo2 *, fence)` returns the VkResult: the library's
    `vkQueueSubmit2` (or its KHR name) under `gfxhost_vk_queue_lock` (the caller does not hold it); a
    VK_ERROR_DEVICE_LOST enters the device-loss path; after a loss every call returns VK_ERROR_DEVICE_LOST without
    submitting; VK_ERROR_INITIALIZATION_FAILED without enable or device. `gfxhost_vk_external_lost(inst, vk_result,
    where)`: a VK_ERROR_DEVICE_LOST from any other port call enters the same path (other results: nothing). The path,
    once: `[ext] the outside renderer's <where>: VK_ERROR_DEVICE_LOST`, the last GPU operations and the driver's
    fault report (VK_EXT_device_fault), then the library's outcome for a lost device: an owner's LOST state (C4), or
    the core's fatal stop. `GFXHOST_EXT_FAULT_LOST=<k>` (test): the k-th submit2 reports a loss without submitting.
  - Not ABI: the `[video]` rows that do nothing for outside frames are not shown in the menu once enabled
    (resolution, render_skip, scene_drop, shadow_scale, aniso, lod_bias, bc_decode, the three upscaler_temporal rows,
    and the legacy Resolution row); their ini values stay. (A settings.tsv column was the design's form; a key list
    next to the menu's other hide rules needs no generator change.)
  - Cost: NVN ports pay nothing per frame (pool.c reads the reserve, one relaxed load per 16 texture creations; the
    saver and quit call two functions that return at once without enable).
  - Tests: `tests/capture/extpresent.c` / `.sh` (lavapipe): config refusals and order, facts (SOFTWARE, llvmpipe id,
    the reserve as the port's budget, budget / use / library bytes), the pipeline cache (one handle; new in the first
    run, loaded in the second, a changed tag starts a new one; the file and its tag after quit), the cache folder
    (path, E_LIMIT, the prune of two old files over a 1 MB budget), frames through submit2 in every run, and `-lost`
    (the third submit2 a fault: the loss line, then the fatal stop).

### 1.48 The PICA200 front end, core, shaders, raster and screens (`gfxhost_pica.h`)

- **What it is.** A 3DS port's GPU inside the library: the gsp GX operations and the LCD registers, C, design after
  UprisingRecompiled's zakuro-gpu (MIT, (c) 2026 fearkov; `THIRD_PARTY.md`, `LICENSES/zakuro-gpu-MIT.txt`). It is
  versioned by `NXGLUE_ABI` like the rest of the library: NVN ports never call it
  and see no change. A port selects it by its profile value `guest_gpu=pica200` (sys-host personality `ctr`), never by
  name. Public names `gfxhost_pica_*` (exported from `libgfxhost.so.0` too); everything else in `src/pica/` is hidden.
- **Calls** (one instance, one thread at a time). `gfxhost_pica_create(desc)` takes the port's guest memory
  (`gfxhost_pica_mem`: `read`, `write` required, `span` optional: a host pointer to a whole range or NULL); NULL on a
  short `size`, a missing callback or no memory. `gfxhost_pica_run_list(paddr, size)` (ProcessCommandList),
  `gfxhost_pica_memory_fill`, `gfxhost_pica_display_transfer`, `gfxhost_pica_texture_copy`,
  `gfxhost_pica_write_ext` / `read_ext` (GSP register offsets, the GPU block at 0x400000), `gfxhost_pica_set_framebuffer`
  (SetBufferSwap) and `gfxhost_pica_framebuffer` (the scanned-out buffer of screen 0 top / 1 bottom),
  `gfxhost_pica_sync(paddr, len, write)` (the CPU is about to read / write memory the GPU may have drawn: a no-op until a
  renderer draws on the host GPU), `gfxhost_pica_get_stats` (lists, draws, vertices, fills, transfers, copies; written up
  to the caller's `size`).
- **Command lists.** Each command is a data word and a header (register, byte mask, extra words, consecutive bit);
  the byte mask merges into the register; consecutive bursts walk the registers, others repeat one; a command with an
  odd count of extra words is padded by one. A register past the file (0x300 words) ends the list. A write to
  GPUREG_CMDBUF_JUMP0/1 continues at the buffer its ADDR/SIZE registers name once the command ends; more than 0x10000
  jumps end the list. A list cut short runs the words it has. A burst behaves exactly as the same words sent one by one.
- **State kept.** The register file; both shader units (program 4096 words, operand descriptors 128, 96 float uniforms
  in float24 (three words, w first) or float32 (index bit 31, four words, w first) form, int and bool uniforms, entry);
  the vertex unit's program and descriptor uploads also reach the geometry unit while GPUREG_VSH_COM_MODE bit 0 is clear
  (uniforms never do); the lighting (24 x 256), procedural texture (8 x 256) and fog (128) lookup tables as raw words,
  their index registers stepping per word; fixed attributes (index 0-14, the index steps per attribute) and immediate
  mode (index 15: attributes in order up to GPUREG_VSH_NUM_ATTR, the last one finishing a vertex; the vertices draw at
  the next write to any other register, and at the list's end). Generation counters go up when program / descriptor
  words, uniforms or table words actually change.
- **Draws.** GPUREG_DRAW_ARRAYS / DRAW_ELEMENTS count a draw (vertex counts 1..0x10000; others count a call and draw
  nothing). Vertex input: twelve attribute loaders (components 0-11 or 4/8/12/16 bytes of word-aligned padding, each
  attribute aligned to its component size; s8 / u8 / s16 / f32, 1-4 components over (0, 0, 0, 1)), the vertex unit's
  input map (a later attribute over an earlier one), fixed attributes for flagged attributes no array feeds, (0, 0, 0,
  1) for the rest; indices u8 / u16 from the attribute base, arrays from GPUREG_VERTEX_OFFSET. Assembly: list, strip
  (every other triangle swaps its first two vertices), fan; topology 3 (geometry shader primitives) assembles as a list.
  Clipping planes w >= 1e-5, z <= 0, z >= -w, a z within rounding of 0 or -w held on the plane.
- **GX engines on the CPU** (until a renderer takes them on the GPU). Fill: 2, 3 or 4-byte patterns. Display transfer:
  flip (bit 0), linear input (bit 1, else 8x8 Morton tiled; bit 5 keeps the layout), crop (bit 2: flipped and cropped,
  the output starts the cropped-off line parts later), formats RGBA8 / RGB8 / RGB565 / RGB5A1 / RGBA4 (bits 8-10 in,
  12-14 out), downscale 2x1 / 2x2 (bits 24-25, rounded averages); pixels outside the copied rectangle stay. Texture
  copy: input and output each in lines of width bytes with a gap after each (16-byte units; width 0 = one run), with
  separate input and output cursors.
- **Texture formats** (for the renderer): RGBA8, RGB8, RGBA5551, RGB565, RGBA4, LA8, HILO8, L8, A8, LA4, L4, A4 (lower
  nibble first), ETC1 and ETC1A4 (8x8 tiles of four 4x4 blocks, little-endian 64-bit blocks, ETC1A4's alpha block
  first), all 8x8 Morton tiled.
- **Shaders** (no public call; GPU SPIR-V shading everywhere). `src/pica/sh_dec.c` decodes a unit's program and descriptors (every opcode; CMP / MADI / MAD's
  multi-value encodings folded; the inverted forms' wide second source; MAD / MADI's wide second / third source).
  `src/pica/sh_ref.c` is the reference interpreter, the test oracle and the geometry-shader path on devices without
  `geometryShader`: temporaries start (0, 0, 0, 1); a product of 0 and infinity is 0; MAX / MIN keep the hardware's NaN
  order (max(NaN, 0) = 0, max(0, NaN) = NaN); DPH takes the first source's w as 1; LITP clamps y to +-127.9961 and sets
  the conditions from x and w; MOVA truncates (NaN 0, clamped to the int range); a uniform read through a0.x / a0.y /
  aL outside 0..95 reads 0; LOOP sets aL to its int's y, repeats x more times, adds (signed) z each time round; JMPU
  tests for a clear bool when its count's bit 0 is set; BREAK leaves the innermost loop and whatever is open in it;
  the block stack holds 16 (a push past it is dropped); a run stops after 0x10000 instructions; SETEMIT / EMIT fill
  three vertex slots and a completing EMIT hands the triangle on. `src/pica/sh_glsl.c` translates a program from its
  entry to Vulkan GLSL that computes exactly what the interpreter does: straight code without flow, otherwise the
  reachable runs (followed with their open blocks; a stack-free walk over every start when that has more than 65536
  states) on a pc switch with the interpreter's block stack and budget. A program over 1024 reachable instructions is
  not translated (the caller shades it on the CPU). Forms: vertex (input register r at location r; the 24 output
  semantics in six vec4 varyings at locations 0-5, a missing colour component or texcoord0.w 1, any other 0;
  gl_Position from semantics 0-3 placed on the 1/16-pixel grid of the PICA viewport (window x / y rounded half to
  even), z on an end of the clip range when it misses it only by rounding, z negated: the PICA clips z to -w..0,
  Vulkan to 0..w; the mapped depth z/w * scale + offset, noperspective, at location 6) and compute (the test
  form). Uniforms: one std140 block (`vec4 floats[96]`, `ivec4 integers[4]` (x, y as stored, z sign-extended),
  `uvec4 flags` (x the bools), `vec4` viewport (left, bottom, width, height) and `vec4` depth map (scale,
  offset) at `PICA_SH_UBO_VP`; `pica_sh_ubo`). The text goes to
  SPIR-V through `gfxhost__xlat_glsl` (src/api/xlat.c): the Maxwell path's compile settings with NoContraction on every
  stage (a fused multiply-add would be 1-2 ULP off the PICA's separate multiply and add),
  stored in the shared SPIR-V store under XXH3-128 of its own record ("NHXG1", stage, the text's hash and length,
  `GFXHOST_GLSL_ABI`, the SPIR-V target, the translator id). Geometry shaders run on the interpreter in this step.
- **Raster** (no public call; the reference's fragment shader carried as GLSL
  source). `src/pica/vulkan/` is the renderer behind the core's renderer slot, on a
  device the caller gives (`pica_vk_cfg`: device, queue, render scale 1-4, pipeline cache, the GLSL -> SPIR-V hook,
  queue lock hooks, the spec-constant device fact; or the library's own device, below). Surfaces: colour (RGBA8 for every PICA colour format) and
  depth buffers keyed (address, format, width, height) at the render scale; image row r = memory row r, the PICA's
  bottom-up window by a flipped viewport; uploaded on first use and after a CPU write (`sync` write / `wrote`),
  downloaded only when the CPU, a fill or a transfer reads memory a draw changed (each scale x scale block's first
  pixel); a memory fill that covers a whole cached surface clears it on the GPU. D16 = D16_UNORM; D24 / D24S8 =
  D24_UNORM_S8_UINT, or D32_SFLOAT_S8_UINT where the device lacks D24S8 as a copyable attachment (format query; the
  bytes that come back are the same, D24 rounded half up). Textures: by content (a hash of their bytes) at their
  address / size / format, sampled through RGBA8; a texture over a cached colour surface of the same layout samples
  its image. Pipelines by key: the vertex module (sh_glsl; a program it refuses is shaded on the CPU by sh_ref through
  a pass-through vertex form), the fragment form (generic: the TEV / lighting shape from the uniforms; specialised
  per shape where the device fact says so), blend (factor 15 = one, ops past 4 = add, one / zero = off), logic op
  (devices with logicOp), write mask, depth (the PICA writes depth with the test off: test always), stencil, cull
  (the reference's clockwise front face, counter-clockwise under the flipped viewport); viewport, scissor (the whole
  buffer), blend constants and stencil masks / reference per draw. The viewport carries the depth map where both ends
  fit 0..1, otherwise (and for a w-buffer) the fragment shader writes depth. `src/pica/fs_gen.c` (no Vulkan): the
  fragment shader's uniform words, specialization constants, lookup tables decoded from the raw words (lighting 0.12
  + signed 11-bit step; proctex maps 0.12 + 12-bit step, colours and halved signed-byte steps; fog 0.11 + 13-bit
  step) and the shader texts. `src/pica/shaders/raster.frag`: the reference's fragment stages (TEV x6 + combiner
  buffer, fragment lighting with its LUTs, bump / shadow terms, fog, proctex, alpha test) with our input block,
  carried as source (`raster_frag.h` by tools/gen_pica_frag.sh, settings-check) and compiled at run time.
  Not built: geometry-shader draws (counted as skipped; sh_ref's emit callback next), the scissor registers,
  display transfer / texture copy on the GPU (the CPU path after sync), mipmaps, cube / shadow / projection texture
  types, two-screen present (G4).
- **Screens and the library's device** (three calls, a struct, two constants and two
  stats fields read by size; NVN ports never call them).
  `gfxhost_pica_setup(inst, info)` once before `gfxhost_window_open`: `gfxhost_vk_external_enable`, the device want
  (`logicOp` where the device has it) and `gfxhost_vk_external_config` (the port's cache id, the renderer's pipeline
  key `gfxhost-pica 1`, a memory reserve, 256 MB when 0); GFXHOST_E_INVALID (NULL, size, flags, a cache id the config
  refuses), GFXHOST_E_BUSY after the window. The port states its layout default itself (`gfxhost_vk_external_layouts`,
  a port table value), as any outside renderer. `gfxhost_pica_renderer(p, inst)` after the window, on p's thread:
  the renderer on the library's device (`gfxhost_vk_external_device`, Vulkan 1.3 effective, else
  GFXHOST_E_UNSUPPORTED), its submissions through `gfxhost_vk_queue_submit2` (the queue lock, the device-loss path;
  a failed fence wait goes to `gfxhost_vk_external_lost`), every `vkDeviceWaitIdle` under `gfxhost_vk_queue_lock`, its
  pipelines in `gfxhost_vk_external_pipeline_cache`, its GLSL through the core's compiler at the guest-GPU rule
  (`vk_glsl_to_spirv_precise`: optimisation level zero, NoContraction on every stage, cached in cache/spirv; the core
  cannot reach the B2 library's `gfxhost__xlat_glsl`, which keeps the same rule); GFXHOST_E_BUSY when p has a
  renderer, GFXHOST_E_UNSUPPORTED without `gfxhost_pica_setup`, GFXHOST_E_DEVICE when it cannot be made.
  `gfxhost_pica_destroy` frees it (images the library still holds for its last frame stay until the process ends).
  `gfxhost_pica_frame(p)` (the port's VBlank, the presenting thread): both screens' scanned-out buffers
  (`gfxhost_pica_framebuffer`, the left eye) as one `gfxhost_vk_external_present_screens` frame: screen 0 the top
  screen (role main, filter default = the Upscaler rows), screen 1 the bottom screen (role sub, bilinear, the touch
  flag), R8G8B8A8_UNORM images of 400s x 240s and 320s x 240s at render scale s, three per screen, each written again
  only after `gfxhost_vk_external_wait`; returns that call's code (GFXHOST_E_UNSUPPORTED without a renderer). A screen
  pixel (x, y) is buffer row x, column 239 - y (the panel scans column-major, bottom to top), at the buffer format's
  precision, alpha 1; a buffer at address 0 (or a stride that is not a whole number of pixels of at least 240) is
  black. Layouts, the L3 / R3 hotkeys and the touch map (`gfxhost_vk_external_map_point`: screen 1 in image pixels
  at the render scale) are the screens path's (§1.40).
  Display transfer on the GPU: a transfer from a cached colour surface (tiled, its exact address / format / size)
  into linear rows (the LCD case), ends not overlapping, is a blit at the render scale (nearest; a downscale linear)
  into a linear surface: memory gets it when the CPU reads (the bytes equal the CPU path's; a downscale's rounding
  may differ by one step of the output format). Other transfers and texture copy stay on the CPU path. A screen's
  buffer is a linear surface: the GPU's when a transfer drew it, else uploaded from memory.
  Render scale: the render size hint (`gfxhost_vk_external_hint`: the main screen's place x the Internal
  resolution row x adaptive's factor; the scale lever stays held, the renderer sets no F_SCALES) over the top screen's
  400 x 240 (426 x 240 with Widescreen on), rounded, 1..4 (a quarter turn swaps the sides), changed between frames once
  the hint has asked for it three frames in a row (none before the first frame is drawn): drawn pixels go to memory,
  the surfaces are made again at the new scale, the screens' images change size. `gfxhost_pica_stats.frames` counts
  frames presented, `.scale` is the scale in effect (0: no renderer).
  Not built: GPU texture copy, a buffer stride the screen pass cannot read as whole pixels, the right eye (stereo is
  reserved in the screens path), the pop-up of the bottom screen on touch (ext-screens follow-up).
- **Widescreen** (inside `GFXHOST_PICA_ABI 1`: one flag and one stats word read by
  size; the [video] row `widescreen`; no HOST_ABI step, NVN ports never see the row). The row (bool, live, Display
  page, Screens section) shows only after `gfxhost_pica_setup`; its default is the port's
  `GFXHOST_PICA_SETUP_WIDESCREEN` in `gfxhost_pica_setup_info.flags` (a port table value) until the ini, the menu or
  `NXGLUE_WIDESCREEN` set it; other flag bits are GFXHOST_E_INVALID. On, the top screen is 426 x 240 at 1x (16:9;
  240 x 16 / 9 rounded down to even, the same 13 columns at each side), changed between frames like a scale change
  (drawn pixels to memory, surfaces made again). The top screen's columns are the colour buffer's rows: a tiled
  colour or depth surface of 240k x 400k (k 1 or 2) carries 13k extra rows at each end with no guest memory behind
  them (memory row r is image row r + 13k at the render scale); uploads and downloads move memory's rows only, a new
  surface starts cleared (zero), a memory fill over the whole surface clears the margins too, a texture over such a
  surface reads memory (not the image). A draw into it whose viewport covers all the buffer's rows (y 0, height the
  buffer's) gets a viewport over all the image's rows and the vertex form scales clip y by 400k / (400k + 26k) after
  the 1/16-pixel grid (`pica_dm.z` of the vertex uniforms, 0 = off): every vertex keeps its pixel, so orthographic
  2D keeps its place in the centre and a perspective scene goes on past the guest's frustum into the sides (what the
  game culls itself stays missing: a per-game camera aspect patch is the port's data); any other viewport only moves
  by the margin. A display transfer on the GPU out of such a surface into linear rows of the same shape keeps the
  margins (a 2x downscale too when the margins halve evenly), otherwise takes memory's rows; the screen pass reads the
  top screen across the 426 columns: a buffer with margins whole, one without (the CPU wrote it) in the centre 400
  with black sides (a CPU write to a buffer with margins blacks them). What the game reads back is unchanged.
  `gfxhost_pica_stats.wide` is 426 while on, else 0.
- **Later steps of the same line** (separate proposals, each its own CONTRACTS revision): the geometry shader in GLSL,
  a per-draw port hook (pica-drawhook, `GFXHOST_PICA_ABI 2`).
- Tests: `tests/core/t_core_pica.c` (synthetic only: float24, formats incl. ETC1 / ETC1A4, lists with masks, bursts,
  padding, jumps and random words, unit uploads and mirroring, tables, fixed and immediate attributes, loaders with
  padding and every component type, u8 / u16 indices, assembly, clipping, the three GX engines with and without
  `span`, LCD registers; decode, the interpreter on hand-assembled programs of every opcode family and flow kind,
  geometry emits, the budget, the block stack, the GLSL text and its reachability), `tests/core/pica_sh_gpu.c` (
  in test-core on lavapipe: seeded random programs in the compute form, every output component equal to the
  interpreter's; RCP / RSQ / EX2 / LG2 within Vulkan's precision), `tests/b2lib/t_lib_xlat.c` (the GLSL through
  `gfxhost__xlat_glsl`), `tests/core/pica_vk_gpu.c` (in test-core on lavapipe: synthetic fixtures through the
  renderer into guest memory against a C model: fill, TEV ops / sources / scales / buffer, texture orientation and
  render to texture, alpha test, blend, logic op, depth / stencil bytes on D24S8 and the D32F_S8 fallback, fog,
  lighting with and without a LUT, strip / fan, the CPU vertex path, generic and specialised fragment forms, scale 2x
  giving the same bytes as 1x)).
  transfer's bytes the same as off (an orthographic quad, a perspective one crossing the window's edge, a viewport over half the buffer), the screen 426 columns with the panel's read in the centre, the perspective quad's off-window rows in the margin and the fill elsewhere, a CPU-written buffer centred with black sides, off again 400 columns; `tests/capture/picascreens.c` runs wide (2x, main only), widestacked (1x) and wideoff (the port's default on, `NXGLUE_WIDESCREEN=0`): 16:9 vs 5:3, the quadrants in the centre, black sides, `stats.wide`. It also covers the display transfer on the GPU (flipped, and a 2x2
  downscale into RGB565) against the CPU path's bytes, both screens through the screen pass (a GPU-drawn top buffer, a
  CPU-written RGB565 bottom buffer, no buffer = black) against the panel's read of memory at 1x and 2x, a scale change
  keeping what was drawn; `tests/capture/picascreens.c` (test-capture, lavapipe): setup / renderer refusals, frames
  through the library, the window shot by pixel per top quadrant and the bottom colour, two rects, the touch map,
  render scale 1x stacked at 320 x 180 and 2x main-only at 960 x 540, the pipeline cache tag with the renderer's key. A replay test on recorded command lists (local recordings, never committed) joins when the
  port's recorder exists.
