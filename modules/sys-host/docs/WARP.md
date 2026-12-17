# Warp points, debug unlocks and the route arrival line (`syshost_warp.h`)

Dev-only test tool (proposal `prop/main/warp`, 2026-11-18). A test run names a **route** (the harness's `play`,
`stress`, ...) or a **warp point**; the port's backend makes the game load that level with the game's own code; the
library prints one fixed **arrival line** that the test harness waits for. Nothing is armed unless an env name below is
set; then the backend installs no hooks and the cost is one env read at boot. Not in the menu, not in the ini.
Use scratch saves only: a warp or an unlock changes the playing game and the game may save it.

Own version `SYSHOST_WARP_VERSION` 2 (version 1: 11-18; version 2, 12-06: the arrival hold and the port's unlocks as
Cheats rows, fields appended to `SyshostWarpPort` and `SyshostWarpBackend`, size-gated: a version-1 port works as before).
Not part of `SYSHOST_ABI`. Exception to "nothing armed": a port that declares unlocks gets its unlock hooks installed in
every run on the backend's build, so the player's Cheats rows have something to run on.

## Env (port prefix, e.g. `FOO_`)

| name | meaning |
|---|---|
| `<PREFIX>_WARP=<point>[@frame][;...]` | arm points in order; `<point>` = a table id, the backend's raw form (`parse`), or `<a>:<b>` |
| `<PREFIX>_ROUTE=<name>` | the route of this run (set by the harness). Names the arrival line. With no `_WARP`, arms the table row whose id is `<name>` |
| `<PREFIX>_ROUTE_SCENE=<scene>` | for routes that arrive without a warp (save + input): the first start of that scene is the arrival |
| `<PREFIX>_WARP_LIST=1`, `<PREFIX>_UNLOCK=<id\|all>[@frame]`, `<PREFIX>_UNLOCK_LIST=1` | list points; set progression flags; list unlocks (the declared Cheats rows, then table rows of kind unlock) |
| `<PREFIX>_WARP_TABLE=<file>` | the table; default `<data_root>/warp/warp-table.tsv` |

## Warp table (local, never committed)

Tab separated, `#` comments: `id kind a b scene status [at] [key] [needs]`. `scene` = the name the backend reports when the
game arrives ("" = the next scene start matches). `at` = default first frame (an `@frame` in the env wins). `key` =
backend text (e.g. an entrance name). `needs` (column 9, or column 8 written `needs=<ids>`) = the unlocks the point
needs, comma separated, each a declared `SyshostWarpPort.unlocks` id (an unknown id refuses the row with one line): when
the point is due the library queues them and hands the point out only after they ran (at most 1800 frames; then it logs
`[warp] needs: ...: requesting anyway`). Rows come from the user's own dump (warp discovery) or are written by hand on
the test machine; the file stays out of every repo.

## Lines

```
[warp] table <path>: <n> points
[warp] armed: <id> (<kind> <a>:<b> "<scene>") from frame <f>
[warp] requested: <id> (<a>:<b>) at frame <f>: <how>
[warp] scene start: <scene> at frame <f>
[warp] retry <k>: <id> (no scene change 900 frames after the request)       (up to 6 tries)
[warp] scene changed: <id> -> <scene> at frame <f> (requested at <f0>): ok
[warp] failed: <id> at frame <f>: <reason>
[warp] off: backend <name> was written for main build <id>, loaded main is <id>: warps, unlocks and cheats off
[route] <name>: by warp | waits for its scene | no way in
[route] arrived <name> scene=<scene> frame=<f>
[route] failed <name>: <reason>
[warp] arrived <name> controllable frame=<f> (play since frame <f0>)      (version 2: the bench rows' arrival)
[warp] failed: <name> at frame <f>: not controllable <n> frames after the request
[unlock] cheat rows on|off... (<n> rows, backend <name>)
[unlock] queued: <id> source=menu|warp ...
[unlock] requested: <id> at frame <f> [source=menu|warp]
[unlock] done|failed: <id> [source=menu|warp]: <backend note>
```

`[route] arrived` is printed once: when the last armed point's scene change is ok (name = `_ROUTE`, else the point
id), or, with `_ROUTE_SCENE` and nothing armed, at the first start of that scene. A manifest route uses it as
`arrive = log:^\[route\] arrived <name> scene=` (the frame comes from `frame=`).

## Port side

```c
static uint64_t frames(void) { return renderer_present_count(); }
static void logline(const char *s) { LOG("%s", s); }
static const SyshostWarpUnlock k_unlocks[] = {  // only where a warp point needs locked progress (owner 12-06)
    {.id = "courses", .label = "Unlock all courses", .help = "Opens every course", .player_help = "Takes effect when ..."},
};
SyshostWarpPort p = {.size = sizeof p, .version = SYSHOST_WARP_VERSION, .prefix = "FOO", .data_root = data_root,
                     .frame = frames, .log = logline, .unlocks = k_unlocks, .nunlocks = 1};
memcpy(p.main_build, main_module->build_id, 8); p.has_main_build = 1;
syshost_warp_init(&p, &foo_backend);      // after the game is loaded, before guest code
```

The backend (game-unique, stays in the port) hooks the game's scene/stage start and calls
`syshost_warp_scene_started(name)` there; where a request is safe it calls `syshost_warp_due()`, makes the game load
the point and calls `syshost_warp_requested(p, how)` (or `syshost_warp_failed`). `builds[]` lists the main build ids its
fixed offsets were written for (`nbuilds` 0: no fixed offset, any build).

Arrival (version 2): the backend's per-frame gameplay hook calls `syshost_warp_controllable(ok)` with the game's own
"player controllable" signal (play state, no demo, ...); the library holds it `arrive_hold` frames (default 120) after
each request and prints the arrived line (or the failed line after `arrive_timeout`, default 3600). `syshost_warp_arrival_pending()` says when the
probe is wanted (skip the game calls otherwise). Optional `syshost_warp_arrival_name(name)` right after `syshost_warp_requested` names it with the game's own place name.

Unlocks as Cheats rows (version 2, owner 12-06: "any unlocks needed for warps should also be explicitly listed on the
port's cheats menu"): declare them once, one static array, given as `SyshostWarpPort.unlocks` and to
`syshost_warp_unlock_settings(k_unlocks, n)`, whose list goes to the menu (`gfxhost_menu_add_settings`; it files page
`cheats` under Gameplay > Cheats). The menu may be built before `syshost_warp_init` (the rows stay hidden until the
hooks are in) and a reboot's second init with the same array keeps the list. The backend's unlock hook does
`const char *id = syshost_warp_unlock_due(); if (id && <game ready>) syshost_warp_unlock_run(id);` (the env unlock and
the queued rows alike). `SyshostWarpBackend.install_unlocks` (optional) installs only the hooks the unlocks need, for a
normal run; NULL = `install`. Link: `libsyshost.a` (only `warp.o` is pulled
in when the port uses nothing else) and `-I<sys-host>/include`.

## Level select (12-15, play-tables)

A port may ship a hand-written destinations table, `ports/<code>/runtime/warps.tsv` (committed; the SDK make rule embeds
it as `nxglue_warps_tsv_<code>`, core/port hands it over as `SyshostWarpPort.levels` and to
`syshost_warp_level_settings`). It is the player's **Gameplay > Level select** page and the one source of the point ids
the env and the bench routes name (`<PREFIX>_WARP=<id>`, `<PREFIX>_ROUTE=<id>`); ids resolve there before the local
warp table. A warp is a cheat (owner 12-06): the rows say so in their description panel.

```
#build_id	8f75c9b8b7ff69d9                       1-8 lines, 16+ hex digits: the main builds the points were written for
#id	label	point	scene	needs	help            other '#' lines and empty lines are comments
raft_ravine	Raft ravine	35:0	RaftRavineStage	-	Course 35 (the standard bench course)
```

6 tab-separated columns, at most 64 rows and 16 KiB: `id` (`[a-z0-9_]`, 1-31, unique; menu key `warp_<id>`) | `label`
(our own words, printable ASCII, 1-26; no bulk extracted names) | `point` (the backend's own spec, as `<PREFIX>_WARP`
takes it: `<a>:<b>` or its `parse` form; no `;` or `@`) | `scene` (the name the backend reports on arrival, `-` = the
next scene start) | `needs` (declared unlock ids split by `,`, or `-`) | `help` (one line, `-` = the label). A bad
table is refused whole with one line `[warp] level table refused: line L column C: ...`.

- **Gate.** A row is available when the running main is one of the table's `#build_id` lines AND one of the backend's
  `builds[]`, and init installed the backend's hooks. With the table on its build, init installs the backend's whole
  `install` in every run (a normal run too), so a menu pick has its hooks: `[warp] level select on (<n> destinations,
  backend <name>)`; else `[warp] level select off: ...` and the rows show locked. A row whose `needs` names an unlock
  the port did not declare stays off (`[warp] level <id> off: ...`).
- **A pick.** set(row, 1) (menu thread) queues it: `[warp] level select: <id> queued source=menu`; a second pick
  before it is armed replaces it. On the game thread the next `syshost_warp_due()` with nothing in flight arms it
  (`[warp] armed: <id> (level a:b "<scene>") source=menu [needs ...]`); its needs run first, then the backend requests
  it at its own safe point (primary method only: the backend's level jump, never input), the usual retry / scene-changed
  / control-probe arrival lines follow. A menu pick never prints `[route]` lines. The row shows pending from the pick to
  its scene change (or failure).
- `<PREFIX>_WARP_LIST=1` lists the level rows first (`[warp] list: <n> levels ...`).

## Arrival check

`tools/route_check.py -m <tree>/test/nxtest.ini -r play <run log>` prints `ARRIVED` [0], `NO-ROUTE` [0] or
`FAIL-ROUTE` [10] (status words of the test harness). Self-test: `make route-check-test` (synthetic logs).
