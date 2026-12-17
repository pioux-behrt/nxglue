# nxglue framework contracts

This file holds the rules that span parts, as they stand today. Each part keeps its own contracts, with its own
section numbers: `core/CONTRACTS.md`, `core/port/CONTRACTS.md`, `core/rt/CONTRACTS.md`, `modules/gfx-host/docs/CONTRACTS.md`,
`modules/sys-host/CONTRACTS.md`, `modules/audio-host/CONTRACTS.md`, `modules/input-host/CONTRACTS.md`,
`modules/guest-lifter/CONTRACTS.md`. Every CONTRACTS file describes the present only: what each API, struct, setting and
file format guarantees now. How a contract got there is in git (`git log -p -- <file>`) and the part's CHANGELOG. Section
numbers are stable because code comments cite them ("gfx-host CONTRACTS §1.22"); an older comment that cites a
revision ("CONTRACTS r57") points into that history.

## 1. Parts

| Part | Path | What it is |
|---|---|---|
| core | `core/` | `libnxglue.a`: the port glue (window, event loop, quit sequence). Links no module. |
| binders | `core/binders/` | header-only glue between core and one or two modules, compiled in the port |
| port entry | `core/port/` | `nxglue_port_run`: the one entry a port calls, its port table and library defaults (core/port/CONTRACTS.md) |
| runtime core | `core/rt/` | the loader + kernel/IPC runtime (`libnxglue_rt.a`) and its bridge to the modules (core/rt/CONTRACTS.md) |
| modules | `modules/gfx-host`, `modules/sys-host`, `modules/audio-host`, `modules/input-host` | the libraries; each builds and tests alone (sys-host with audio-host beside it: it forwards the audio services, one way) |
| net-host | `modules/net-host/` | RESERVED (design only, no code) |
| shared formats | `shared/settings/` | the settings-descriptor format, one source, byte-identical copies in modules |
| port tools | `modules/guest-lifter/` | build-time generator; never linked into a port or module binary |
| framework tools | `tools/`, `mk/` | checks, the port include file `mk/nxglue.mk` |

## 2. Layering (tools/layers.tsv, `make check`)

1. Core is link-independent: `core/src`, `core/include`, `core/tests` include no module header and `libnxglue.a`
   references no module symbol.
2. A binder names the modules it binds (layers.tsv row) and nothing else. Binders are outside every archive and
   every ABI: a port compiles them against the module headers it builds with.
3. A module includes only system headers, SDL3, Vulkan, its own headers, its own `third_party/` and its copies of
   `shared/`. Modules never include each other or core.
4. Nothing in `core/` or `modules/` includes `tools/` (guest-lifter included). The one exception is
   `core/rt/binders` (header-only, compiled in the port, outside every archive), which may name guest-lifter's
   runtime headers.
5. Only the `core/rt` layers may link modules: `rt` links core; `rt-bridge` also sys-host and input-host
   (their layers.tsv rows).
   The audio staging window (audio-host AH2 to the cut): sys-host includes audio-host's public headers and forwards to
   it; audio-host never names sys-host (its seam-check). Since AH3 no archive carries another module's objects: sys-host's
   objects are `libsyshost_objs.a`; on ELF targets `libsyshost.a` is a linker script (GROUP of it and audio-host's two
   archives) so unmigrated ports still link it alone; it goes at the cut.
   tools/nm_check.py skips the defined-symbol overlap of that pair only.
6. Archives (tools/nm_check.py, table-driven from layers.tsv): `nm -u` of an archive shows no undefined symbol
   with another part's prefix (`gfxhost_`, `syshost_`, `audiohost_`, `inputhost_`, `nxglue_`, `nxrt_`) beyond its row's `undef`
   prefixes; the global defined symbols of the archives do not intersect.
7. A reserved layer holds no code until its row says active.

## 3. Versions and ABIs

- The framework version is `VERSION` (0.3.0-dev until the v0.3.0 tag; pre-release tags `v0.3.0-pre.N`; Windows is
  v0.4.0, core/rt fibers on Windows included). `NXGLUE_VERSION_STRING` in `core/include/nxglue.h` equals it (`make check`).
- One library version number, `NXGLUE_ABI` (`shared/abi/nxglue_abi.h`, copied byte-identical into every public header
  directory: `shared/abi/COPIES.tsv`, `tools/sync_shared.sh`). Every
  `abi` field a port fills carries it; the port entry (core/port) checks it once, the older entries (`nxrt_init`, the
  module `*_create` / `*_init` calls) accept only it. It moves only on a real break; additive changes (appended,
  size-gated fields; new calls) never bump it, and a new field is told apart by the struct's size. There is no
  "oldest" number. The SDK bundle's SDK.json names it once.
- Versions of real boundaries stay apart: `NXRT_GAMELIB_ABI(_A32)` and `NXRT_SDK_PLAN_ABI` (game code built
  separately), `GUESTLIFTER_ABI`, `NXMOD_API`, the plug-in ABIs (`NXGLUE_GAMEDATA_ABI_*`, `GFXHOST_PLUGIN_ABI`,
  `GFXHOST_GLSL_ABI`) and the file and log formats. `tools/version_sync.sh --check` fails when a public header
  defines another version number. Module release versions (`*_VERSION_MAJOR/MINOR/PATCH`) are release names only.
- There are no per-part numbers (`GFXHOST_HOST_ABI`, `SYSHOST_ABI`, `INPUTHOST_ABI`, `AUDIOHOST_ABI`, `NXGLUE_CORE_ABI`,
  `NXGLUE_RT_ABI`, `NXGLUE_PORT_ABI`, `NXRT_BRIDGE_ABI`, the sub-ABIs and per-header `*_VERSION` macros, the `*_abi()`
  getters) and no alias names for them; ports spell `NXGLUE_ABI`.
- A step of `NXGLUE_ABI`, or a change that takes back something a CONTRACTS file guarantees, needs a maintainer's approval.

## 4. Pins

A port pins one monorepo commit (a pushed sha or a tag). A pin is current when
`git diff --quiet <pin> main -- $(NXGLUE_PIN_DIRS)` is empty, `NXGLUE_PIN_DIRS` being the dirs of the parts in the
port's `NXGLUE_USE` plus `shared/` (mk/nxglue.mk). A change to a part the port does not use never forces a re-pin.

## 5. Shared formats

`shared/settings/` holds `settings_desc.h` and `setdesc_conformance.h`: one file each, no copies. No module, port or
SDK part carries a second file of either name, nor an alias or forwarding header (`make check` row settings-one counts
the tracked files). Every module, core part and port reads the one directory: in the tree each Makefile's
`SETDESC_INC` (default `../../shared/settings`; a module built outside the monorepo sets it), in `mk/nxglue.mk` the
part variable `NXGLUE_INC_settings`, carried by every part whose headers include it; the SDK bundle ships both once in
`include/settings/` and the same part lists carry `-I<bundle>/include/settings`. So a port and the library always see
one `SetdescItem`. The format version is `NXGLUE_ABI` (major) and `SETDESC_F_KNOWN_V1` (the minor
flag set); items are size-prefixed, and a reader walks a producer's array by its own stride (`SETDESC_ITEM_AT`). A
format change edits the one file.

**The port profile**. Per-port behaviour is configuration the port owns: a library has
generic keys with defaults and names no port (`make check` row port-names, below). One file per port,
`nxglue.profile`, sections `[port]` `[nvn]` `[hos]` `[input]` `[lifter]` `[rt]`, `key = value` lines (format:
`shared/profile/nxglue_profile.h`, `shared/profile/README.md`). Precedence: environment > player (menu, ini) > port
profile > library default; a profile value is a port default (ORIGIN_PORT) and wins over one compiled into the port.
`[port] prefix` is the port's environment prefix, overlaid on each library's own (`<P>_<X>` read for `<LIB>_<X>`);
a prefix passed in code wins. Found through `NXGLUE_PROFILE` (a path; empty or `none`: none), else the file the
embedder names before the first lookup (core/port `nxglue_port_profile_file`, handed to each
library by `syshost_profile_use`, `syshost_movie_profile_use`, `gfxhost_util_profile_use`, `inputhost_profile_use`;
an app of many port units names the selected unit's file), else next to the executable. The reader is shared source (`shared/profile/`, copies in `COPIES.tsv`), static in each library.
`[launcher]`: the port's typed launcher table. The template's generator (`tools/launcher/gen-launcher.sh` + `port-launcher.sh.in`, shipped in the SDK bundle with the `--check` probe `tools/launcher/nxlprobe`; nxglue-ops `launch/launcher-gen.sh`, the app's `nxglue --write-launchers`, and `make app-stage` through mk/nxglue.mk `nxglue-unit-stage`) reads `[port] prefix` and this section and writes every launcher of the port: the package's AppRun (with `--check`), .desktop file and icon, and test / board / bench launchers. Keys (in the generator's header): binary (required), title, comment, icon, gamedir, bindir, data, arg, ini, game_log, caches, core_dumps, keep_logs. No key sets an environment variable (owner 12-06; the old prefixed_env / env / turnip_autotune / gptokeyb / log / tag keys are refused). No library reads the section at run time. The CPU and GPU governors are the game's own (sys-host `syshost_plat_governors_start`, setting `NXGLUE_GOVERNOR`, owner 12-12); the removed key `cpu_governor` is refused. A port with this section keeps no launcher, AppRun or .desktop file of its own (tools/dup_check.py LAUNCHER_DENY, run by the gate's PRE).

**displays.ini** (gfx-host CONTRACTS §1.37, stage 1). The HDR calibration is a
fact about a monitor, kept once for every port: `$XDG_CONFIG_HOME/nxglue/displays.ini` (else
`$HOME/.config/nxglue/displays.ini`; Windows `%APPDATA%\nxglue\displays.ini`). One section per monitor, named by the
display name with `[ ] = ; #` and control characters replaced by `_`; keys `peak_nits` (80..10000), `black_mnits`
(0..5000, thousandths of a nit), `paper_white` (40..1000), `state` (calibrated / skipped); other keys and sections are
kept on a write. Written whole to a temporary file and renamed into place. A value the player sets in a port's menu
is saved in that port's ini and wins over the file (precedence: environment > port ini > displays.ini > OS > default).

**Settings kinds**. Every row of a
module's `src/settings/settings.tsv` has one kind in `src/settings/kinds.tsv`: `player` (a menu / ini row), `profile`
(a game fact a port sets), `device` (a driver default), `switch` (an off switch of a landed behaviour), `tune` (a size
or budget), `diag` (log, test, measurement). A port profile or compiled port default is meant for `player`, `profile`
and `tune` rows; release 1 only warns about others (`tools/settings_kinds.py --ports`). `docs/PROFILE.md` lists the
`profile` rows (generated). New `profile` / `device` / `player` / `tune` rows and new `<LIB>_NO_*` names raise
`tools/settings-budget.tsv` in the same commit (make check row `settings-kinds`).
New rows: a `kinds.tsv` row may carry tab-separated fields
after the kind: `since=YYYY-MM-DD`, `ref=<queue note or owner item>`, `until=vX.Y.Z`, `not-enum=<reason>`,
`alias=<row>`, `removed-in=vX.Y.Z`. A row not in `tools/settings-legacy.tsv` (the rows that predate the rule; the
list only shrinks) needs `since` and `ref`; a `switch` needs `until`; an alias needs `removed-in`; a 0/1 row whose
family (first name token) has other rows needs `not-enum`; and it may not be a `NO_*` name, a "set to any value" flag or
bare number levels without enum choices. A legacy `switch` without `until` ends at v0.4.0. make check fails once
VERSION reaches a row's `until` / `removed-in`: the row is removed, renewed (a later date with a ref) or promoted to
`profile` / `device`.

**Mods**. The mod folder layout, `mod.toml` format 1, the load order (the top of the
Mods page list wins a file) and the state file `mods-state.ini` are shared formats: `docs/MODDING.md` is their
text, sys-host CONTRACTS 4.12 the reader's contract, core/rt CONTRACTS 12 the runtime's. Profile keys (a port
default each; env and the player win): the tier `off | data | full` (default `data`; a library constant, `NXGLUE_DEBUG_TEST=mods_tier=<tier>`; `off` reads nothing and changes nothing), `[hos] mods_dir` (default the port's
`<data root>/mods`), `[lifter] mod_hooks` (path or `none`; default `<mods_dir>/hooks.local.tsv` when present; read
at setup regen; the file holds the player's own game addresses and is never committed). A mod never
ships game data: aliases serve the player's own files at other paths; tests use hand-written fixtures. The
rt-bridge row of `tools/layers.tsv` (section 2) defines the prefix `nxmod_` as well (`nm_check`).
Runtime switches (read by sys-host at the scan, `syshost_mods_features`; OFF by default, nothing to do for a
port that does not want them): `mod_mem_watch` (a library constant, off; `NXGLUE_DEBUG_TEST=+mod_mem_watch`:
mods' `[[watch]]` and `[[hud]]` parts and `nxmod_mem_watch`, polled once a frame; off = skipped, nothing polled) and
`NXGLUE_DEBUG_TEST=mod_hooks` (a library constant, off; the debug-list id is for tests: the hook registry; while the registry is not built hooks answer
unsupported either way). Guest memory writes by a mod need tier `full` and the player's `mem_write` grant (default
denied) whatever these say.

**Game-data sources** (sys-host CONTRACTS 4.15). Where a game's files come from: the extracted
`romfs/` folder (default, and what every gate runs), a plain RomFS image file, later a compressed image or an
optional plug-in (its ABI header `nxglue_gamedata.h` is a shared format, below). `<data root>/gamedata.src` is an
ini file written by setup, never holding secrets: `source = folder | image | plugin:<name>`, `base = <path>`
(relative to the data root), `fingerprint = <size>:<mtime>` (optional; checked before an image is used), keys before
any section or in `[gamedata]`; `[options]` and other sections are passed to a plug-in as they are. Run time order:
`NXGLUE_GAMEDATA` (`folder`, an image file or another description file) > `gamedata.src` > `romfs/`; a source
that can't be used falls back to `romfs/` with one log line when it exists, else stops with the reason. The
profile keys `[hos] gamedata = auto | folder` and `[hos] gamedata_cache_mb` are reserved (not read).
`gamedata.src` also takes `update = <path>` and `plugin = <file>` (both relative to
the data root), and each `[options]` line goes to the plug-in as one `key=value` string (64 at most). **The plug-in
ABI** is `modules/sys-host/include/nxglue_gamedata.h` (in the SDK; self-contained, MIT, may be copied into a plug-in's
own repo with its SHA-256): `NXGLUE_GAMEDATA_ABI_MAJOR 1`, `_MINOR 0`; one exported entry
`nxglue_gamedata_plugin_v1(host_major, host_minor)`; size-gated structs; a break is a new entry symbol, a minor step
only adds fields at a struct's end. The plug-in file is `plugin =` when given, else
`<exe dir>/plugins/nxglue-gamedata-<name>.<so|dll|dylib>`, else the same name beside the executable; never a system
search path; `<name>` is `[a-z0-9_-]{1,32}` and must equal the table's `name`. A plug-in writes no file; its local
index (any bytes that save a scan at the next open) is stored by the host through `NxgdOpen.index` in
`<data root>/.gamedata-index/<name>.idx`, keyed by the plug-in name + version, its index format, the game files'
paths + sizes + mtimes, the fingerprint and the options; written to a temporary file and renamed into place.
The plug-in ABI is at **1.1**: `NxgdInfo.need_option` / `need_label` (a probe that returns -1
because a file the player provides is missing names the option that would point at it, e.g. `keys`, and its label);
the optional call `NxgdPlugin.variants(base, updates, options, cb, ctx, why, n)` lists what one game file (plus
update files) can run as: kind, title id, version, build id, display version, the update file it needs and the
options that select it (`variant=<id>`, `keys=<path>`), newest first (`NXGD_PLUGIN_SIZE_V1_1`); a 1.0 plug-in loads
and works as before (no variants: setup takes what the plug-in opens by default). The host passes `data_root=<path>`
first in the options of probe and open. Search order for the plug-in file, after `plugin =`: `$APPIMAGE`'s
folder `/plugins/`, `<exe dir>/plugins/`, beside the executable, `<data root>/plugins/`, `<data root>/../plugins/`.

**Cheats table** (core/rt CONTRACTS 13 is the reader's contract).
`cheats.tsv` is port data in the port repo, hand-written by us for one game, keyed by build ID and never taken from
a dump. UTF-8 text, at most 64 KiB, lines end in LF (a CR before it is dropped). `#build_id<TAB><hex>` lines (at
least 16 hex digits, at most 8 lines) name the builds the address rows were made for; other `#` lines and empty lines
are comments, except one optional `#section <name>` line (space or tab; `[a-z0-9_]`, 1-31
characters; before the first row) that names the ini section of every row (default `cheats`; e.g. `game` for option
rows). A row has 9 tab-separated columns and an optional 10th, at most 64 rows:
`id` (`[a-z0-9_]`, 1-31, unique: the ini key in `[cheats]`) | `page` (a menu page id, e.g. `cheats`, `gameplay`) |
`type` (`toggle`, `enum`, `range`, `action`) | `label` (printable ASCII, 1-26) | `choices` (`-`; enum
`value=Label,...`, 2-16 choices, labels 1-16 printable without a comma; range `min..max`) | `default` (`-` for an
action) | `persist` (`yes` / `no`; an action is `no`) | `apply` (`hook`: the port's lifted-code hook reads the value;
`call`: the port's callback; `preset:<choice>=<row>:<value>+...|<choice>=...` (enum rows: the choice sets other rows, core/rt CONTRACTS 13.2); `write:<module.main|anchor.<name>>+<off>:<u8|u16|u32|u64|f32>:<number|=name>[:<number|=name>[:expect]]` (up to 4 targets split by `;`; `expect`: core/rt CONTRACTS 13.1),
toggles only, written every frame while on and in play; the optional last field is the off value, written once
when the row goes from on to off: the game's own value back) | `help` (one line, `-` = none) | `addr` (optional: a hook row whose
hook site is a fixed address, gated by build like a write row; `-` = not). Profile key `[rt] cheats` (path or `none`;
default `<data>/cheats.tsv`). A port that names its table in `NxgluePort.values` (core/port CONTRACTS 6.6, the file
`runtime/values.tsv`) has it parsed, listed and ticked by the entry instead.

**No port names**. A private check, run by the project's gate on every proposed commit (not part of `make check`),
fails when a tracked file outside the provenance files (changelogs, UPSTREAM/PROVENANCE/THIRD_PARTY/LICENSE files,
third_party/) names a port. Its word list and its ratchet (the files that still name a port, each with the hits it may
keep; counts only go down, and a file at 0 leaves the list) are kept outside the repository.

## 6. Licences

The whole tree is MIT ("nxglue contributors" plus the upstream holder lines, LICENSE). Each module, core and
guest-lifter keep their own LICENSE and THIRD_PARTY file. Every vendored directory is named in its part's
THIRD_PARTY file; texts that must travel with binaries are in `LICENSES/`. No GPL, leaked, or unlicensed material.

## 7. Content

No game or console data, captures, dumps, generated address or name tables, or shaders taken from games are ever
tracked, in the tree or the history (`tools/deny-patterns/`, `make check`; the history scan runs at import and
before a push). Individual names a library needs to find the user's own files may be written by hand in code; bulk
name tables never.

## 8. History and commits

The repo brings together the v0.2.3 releases of the separate library repositories (docs/import.md). New commits use
the one project identity; only unpushed commits are ever rewritten; ports pin pushed shas only.
