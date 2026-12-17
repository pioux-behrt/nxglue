# Mods (modding API, NXMOD_API 1) — M1 (2026-11-20; M0 design 2026-11-19)

Decided 2026-11-20: all of section 11 is accepted (the additive ABI / CONTRACTS series: sys-host ABI 9 + romfs v3, HOST_ABI 29, NXMOD_API 1 + bridge ABI 4, profile keys, M4 hook table); the bridge and later ABI rows are in; load order TOP of the Mods list wins a file (first-wins); N64ModernRuntime is GPL-3.0 and only N64Recomp mod tool key names are used (acknowledged). The numbers step with the implementation series (M1), not with this header-only commit.
Status (M1, 2026-11-20): sections 2-4 and 6 are implemented in sys-host (`include/syshost_mods.h`,
`include/syshost_romfs.h` version 3; sys-host CONTRACTS r15 4.12, SYSHOST_ABI 9) and the HUD text call in gfx-host
(`gfxhost_hud_text`, CONTRACTS r65 §1.34, HOST_ABI 29). Section 5 (`core/rt/bridge/nxmod.h`) is declared; its
implementation is M2 (core/rt CONTRACTS r4 12, NXRT_BRIDGE_ABI 4 and NXMOD_API 1 step there); hooks and section 7 are
M4; the Mods page (section 8) is M3. Framework CONTRACTS r3 section 5 carries the profile keys and these formats.

Design references: Ryujinx ModLoader and Power Moon Recomp mods.c (MIT) for the folder layouts and first-wins order;
the N64Recomp mod tool (MIT) for manifest key names. Atmosphere's LayeredFS folder convention is followed as a
public convention only. No code from any of them.

## 1. What a mod can do in v0.3.0
- Replace or add RomFS files, and serve one base file's bytes at another path (aliases).
- Have options of its own (shown on the Mods page, stored as `mod.<id>.<key>`).
- Watch guest memory and show values on a HUD line or in a toast (read only).
- With the player's grant: write guest data (never code), and run actions when the game calls a listed function.
Not in v0.3.0: native code (`.so`/`.dll`), exefs / IPS code patches, cheat files, texture and shader replacement
(reserved for 0.3.x).

## 2. Folder layout
`mods_dir` (profile `[hos] mods_dir`, default `<data root>/mods`). One mod = one folder:
```
mods/<Mod>/mod.toml        optional for data-only mods
mods/<Mod>/romfs/...       files layered over the game's RomFS
```
Also accepted (players' existing folders): `mods/<Mod>/contents/<titleid>/romfs/`,
`mods/<Mod>/atmosphere/contents/<titleid>/romfs/`, `mods/contents/<titleid>/<Mod>/romfs/`, and loose files in
`mods/romfs/` (id `loose`). Another game's title id: listed, not used. `exefs/`, `exefs_patches/`: listed as code
patches that cannot apply (the game code is rebuilt from the player's dump). `cheats/` and `romfs.bin`: ignored.
`mods/hooks.local.tsv` is generated (section 7) and never shipped with a mod.

## 3. `mod.toml`, format 1
A strict TOML subset: `key = value`, `#` comments, `[table]`, `[[array of tables]]`; basic strings, integers
(decimal, `0x`, `_`), booleans, one-line arrays of strings or integers. No floats, dates, inline tables, multi-line
strings or dotted keys. UTF-8, at most 64 KiB. Unknown keys warn; bad values and duplicate keys are errors.

| key | type | default | meaning |
|---|---|---|---|
| `api` | int | 1 | NXMOD_API written for; above the host's: `API_TOO_NEW` |
| `id` | string `[a-z0-9._-]{1,64}` | folder name, lower-cased | unique key (state file, options, logs) |
| `name`, `version`, `description` | string | folder name, "", "" | shown on the Mods page; `version` compares as dotted integers |
| `authors` | string array | [] | |
| `title` | string, 16 hex | any | the game's title id |
| `build` | string, hex >= 16 digits | none | main's build id prefix; required for any address; mismatch: `WRONG_BUILD` |
| `priority` | int | 0 | first placement in the load order only |
| `requires` | string array `id` or `id>=ver` | [] | missing or older: `MISSING_DEP` |
| `conflicts` | string array | [] | both on: the lower one is `MOD_CONFLICT` |
| `permissions` | string array of `mem_write`, `hooks`, `hook_override` | [] | section 6 |
| `saves` | `shared` / `own` | `shared` | `own`: saves under `<save root>/mods-<mod set hash>/` |

Tables: `[[romfs.alias]]` (`path`, `from`), `[[option]]` (`key`, `type` bool/choice/int, `choices`, `default`,
`live`), `[[watch]]` (`at`, `size`, `on_change` toast/log/count, `text`), `[[hud]]` (`text`, `anchor`), `[[hook]]`
(`at`, `when` before/after, `action` log/toast/count/set_option/write/return, action keys, `if_option`).
Text fields may use `{u8|u16|u32|u64|s32|f32 <expr>}`, and in hooks `{arg0}`..`{arg7}`, `{ret}`, `{count:<n>}`.

Address expressions: `<module>+0x<hex>` (module `main`, `rtld`, `subsdk0`..`subsdk9`, `sdk`; offset from its load
base), then at most 4 steps `->+0x<hex>` (read a guest pointer, 8 bytes on 64-bit guests and 4 on 32-bit ones, add).
No absolute addresses. Every step is range-checked.

Statuses (logged, never fatal): OK, OFF, OTHER_GAME, WRONG_BUILD, API_TOO_NEW, BAD_MANIFEST, MISSING_DEP,
MOD_CONFLICT, NEEDS_TIER, NEEDS_GRANT (data parts load), NEEDS_REGEN (hooks outside the lifted set; the rest loads),
CODE_ONLY, TOO_BIG, UNSAFE_PATH, FAILED (switched off at run time this session, one toast).

## 4. RomFS layering
Load order = the player's list (Mods page), top first; a new mod is placed by `priority`, then name. Base RomFS last.
1. The top mod providing a path wins; the others are shadowed and listed in the conflict report.
2. Exact byte match; else a single ASCII case-insensitive base match is replaced under the base spelling; two
   candidates: added as new, logged.
3. New files and folders are added; the tables are rebuilt in memory, sizes may differ.
4. No deletes in format 1; names ending `.nxmod-delete` are skipped (reserved).
5. Aliases serve a base file's bytes at `path` (both base paths); a missing one is skipped with a warning.
6. Skipped: `..`, a leading `/`, `\`, NUL, components over 255 bytes, symlinks whose target leaves the mod folder,
   anything but regular files.
7. No enabled layer: the image is byte-identical to the one without mods.
8. Mod files are served from their host files like base files: no extra cost per read.
Limits: 256 mods, 65536 files a mod, 262144 in all, paths 512 bytes, depth 32 (`TOO_BIG` for the mod over it).

## 5. Runtime (`nxmod.h`, core/rt bridge)
Guest memory calls check every range against the runtime's region list and never fault; code regions are never
written. Watches are polled once a frame (`nxmod_frame`; at most 64 watches, 64 KiB) and only when the profile value
`NXGLUE_DEBUG_TEST=mod_mem_watch` is on (off by default: `[[watch]]` and `[[hud]]` parts are skipped with one log line, the mod
still loads). A watch's address expression is evaluated at every poll, so a pointer chain that is not set up yet
(early in a boot) just waits; the first look sets the baseline, later changes fire `on_change`. Hooks reach only functions the
lifter gave a stub (section 7); callbacks run on the guest thread, must not block or call guest code, and register
nothing (deferred to the next frame). Before hooks run by priority then load order and the first skip (override
permission) stops the rest; after hooks always run. C callbacks come only from in-process code
(`nxmod_register_builtin`); a mod's hooks run the closed action set of section 3. Toasts go through the shared
`HostNoticeSink`; HUD lines through the port's binder (`NxmodHost.hud_text`). A failing mod is switched off for the
session; nothing a mod does aborts the game.

## 6. Tiers and permissions
| | needs | tier | grant |
|---|---|---|---|
| files, aliases, options, watches, HUD lines, toasts | nothing | data | no |
| guest data writes | `mem_write` | full | yes, default denied |
| hooks | `hooks` | full | yes, default denied |
| skipping a function / forcing its result | `hook_override` | full | yes, default denied |
`NXGLUE_DEBUG_TEST=mod_mem_watch` (a developer list id, default off) switches watches and HUD values on; `NXGLUE_DEBUG_TEST=mod_hooks` (default
off) is the hook registry's switch (M4). The tier `off | data | full` (default `data`, a library constant: `NXGLUE_DEBUG_TEST=mods_tier=<tier>`; the Mods
page's first row). `off`: no scan, no layers, behaviour as without this feature. A grant is tied to the mod's
version and manifest hash; a change asks again.

## 7. Hook manifest (lifter input)
`[lifter] mod_hooks` (default `<mods_dir>/hooks.local.tsv` when present): tab-separated `module build_id offset
flags source`, written at scan from the enabled mods' hooks and the port's built-in hook points. Per user, local,
never committed. The lifter keeps each listed function as a function (not inlined into callers), routes direct calls
through its entry and adds an entry/exit stub (one byte load when nothing is armed). Unlisted code is unchanged:
an empty or missing manifest gives byte-identical output. The generated library records the manifest hash; a hook
outside the lifted set gets `NEEDS_REGEN`.

## 8. Mods page and state file
Menu page (M2a: sys-host `syshost_mods_settings`, a settings_desc.h list the port hands to its menu like its other
lists; later: binder `core/binders/nxglue_mods.h` for the detail page): the tier row; one row per mod in
load order (name, version, state; toggle; move up/down); a detail page (author, description, file counts, conflicts,
permissions with grant toggles, options, counters); the conflict report; "Open mods folder" (desktop); mod HUD
on/off. Changes apply at the next start. State: `mods-state.ini` beside the player's settings file: `[order]`
`id = on|off` lines in load order, `[grant.<id>]` `perm = <version>:<manifest hash>`, `[option.<id>]` `key = value`.

## 9. Versions (one series; M1 = the first two rows)
- sys-host: SYSHOST_ABI 8 -> 9 (`syshost_mods.h`), SYSHOST_ROMFS_VERSION 2 -> 3 (layers), CONTRACTS r15 4.12 (M1).
- gfx-host: GFXHOST_HOST_ABI 28 -> 29 (`gfxhost_hud_text`), CONTRACTS r65 §1.34 (M1; §1.33 was taken by adaptive performance).
- core/rt bridge: NXMOD_API 1 (new), NXRT_BRIDGE_ABI 4 -> 5 (4 went to game-data sources); core/rt CONTRACTS r8 12 (M2b: bridge/nxmod.c).
- sys-host: `syshost_mods_features` + settings NXGLUE_DEBUG_TEST=mod_mem_watch / NXGLUE_DEBUG_TEST=mod_hooks (M2b; in the SYSHOST_ABI 11 step).
- framework CONTRACTS r3: profile keys (s5), manifest + state file formats (s5), `nxmod_` prefix on the rt-bridge row (s2, with M2).
- With the hook pilot: NXGLUE_RT_ABI +1 (hook slot table), guest-lifter CONTRACTS row for `mod_hooks`.
All additive; no `OLDEST` moves.
