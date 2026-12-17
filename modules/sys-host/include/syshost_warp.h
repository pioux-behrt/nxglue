// sys-host: warp points, debug unlocks and the route arrival line (proposal prop/main/warp, 2026-11-18). A dev-only test
// tool: a test run names a route or a warp point, the port's backend makes the game load that level, and the library
// prints one fixed arrival line the test harness waits for. Off unless one of the env names below is set (nothing armed:
// the backend installs no hooks), except the unlock hooks when the port declares unlocks (version 2 Cheats rows). Use scratch saves only: a warp or an unlock changes the playing game, and the game may
// save it. File and env work only: no instance, no Horizon calls. Not part of SYSHOST_ABI (its own version below).
// Spec: docs/WARP.md. The port side is small: one SyshostWarpPort (frame counter, log, build id), one backend (the game's
// hooks), and calls from those hooks on the game thread.
//
// Env (the port's own prefix, e.g. FOO_):
//   <PREFIX>_WARP=<point>[@frame][;<point>[@frame]...]   <point> = an id of the local warp table, or a raw key: <a>:<b>,
//                                                        or the backend's own form (SyshostWarpBackend.parse)
//   <PREFIX>_ROUTE=<name>              the test route of this run (harness): names the arrival line; with no _WARP, the
//                                      table row whose id is <name> is armed (route name -> level)
//   <PREFIX>_ROUTE_SCENE=<scene>       routes that arrive without a warp (save + input): the first start of that scene
//                                      is the arrival
//   <PREFIX>_WARP_LIST=1  <PREFIX>_UNLOCK=<id|all>[@frame]  <PREFIX>_UNLOCK_LIST=1
//   <PREFIX>_WARP_TABLE=<file>         default <data_root>/warp/warp-table.tsv (made from the user's dump; never committed)
// Lines (one per event, grep "[warp]" / "[unlock]" / "[route]"):
//   [warp] armed: <id> (<kind> <a>:<b> "<scene>") from frame <f>
//   [warp] requested: <id> (<a>:<b>) at frame <f>: <how>
//   [warp] scene start: <scene> at frame <f>
//   [warp] retry <k>: <id> (no scene change <n> frames after the request)
//   [warp] scene changed: <id> -> <scene> at frame <f> (requested at <f0>): ok
//   [warp] failed: <id> at frame <f>: <reason>
//   [route] arrived <name> scene=<scene> frame=<f>          (the harness arrival signal: log:^\[route\] arrived <name> )
//   [route] failed <name>: <reason>                         (a warp of the route failed: the run cannot arrive)
//   [warp] arrived <name> controllable frame=<f> (play since frame <f0>)   (version 2: the port's control probe held
//                                                        arrive_hold frames after the request; bench rows wait for it)
//   [warp] failed: <name> at frame <f>: not controllable <n> frames after the request
//   [unlock] queued: <id> source=menu, then [unlock] requested|done|failed: <id> ... source=menu   (version 2 rows)
// Version 2 (12-06, proposals sys-host/20261206-warp-arrival-helper + -cheat-unlock-rows): the arrival hold
// (syshost_warp_controllable) and the port's unlock list (SyshostWarpPort.unlocks: one declaration -> the Cheats rows of
// syshost_warp_unlock_settings and the warp table's needs= prerequisites). Version 1 ports keep working (size-gated).
// Level select (12-15, proposal sys-host/20261215-play-tables; SyshostWarpPort.levels appended, size-gated): the port's
// hand-written destinations table (ports/<code>/runtime/warps.tsv, committed: our own labels, the backend's point specs,
// build lines) is the player's Gameplay > Level select page (one action row per destination; a warp is a cheat) and the
// one source of the point ids the env and the bench routes name (<PREFIX>_WARP=<id>). Spec: docs/WARP.md "Level select".
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#if defined(_WIN32)
#  define SYSHOST_WARP_API
#else
#  define SYSHOST_WARP_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

#define SYSHOST_WARP_ARRIVE_HOLD 120      // default SyshostWarpPort.arrive_hold (frames the control probe must hold)
#define SYSHOST_WARP_ARRIVE_TIMEOUT 3600  // default SyshostWarpPort.arrive_timeout (frames after the request)
#define SYSHOST_WARP_MAX_UNLOCKS 32
#define SYSHOST_WARP_MAX_QUEUE 16         // queued unlocks (Cheats rows, needs=) not yet run
#define SYSHOST_WARP_NEEDS_WAIT 1800      // a point's needs= unlocks not run after this many frames: requested anyway
#define SYSHOST_WARP_RETRY_FRAMES 900  // a request with no matching scene start after this many frames is made again
#define SYSHOST_WARP_MAX_TRIES 6
#define SYSHOST_WARP_MAX_ARMED 16
#define SYSHOST_WARP_MAX_LEVELS 64        // rows of a level table (SyshostWarpPort.levels)
#define SYSHOST_WARP_LEVELS_MAX_BYTES 16384
#define SYSHOST_WARP_LEVEL_BUILDS 8       // #build_id lines of a level table

typedef struct SyshostWarpPoint {
    char id[48], kind[24];     // table columns 1-2 (kind: entry, boss, castle, hub, course, stage, world, unlock, raw, ...)
    char name[96];             // the scene the game shows when it arrives ("" = the next scene start matches)
    char status[16];
    char key[128];             // backend text (its parse fills it; table column 8, optional)
    int32_t a, b;              // the backend's own numeric key (table columns 3-4)
    uint64_t at;               // first frame it may fire (@frame, else table column 7, else 0)
} SyshostWarpPoint;

// What the library needs from the port (copied at init).
typedef struct SyshostWarpPort {
    uint32_t size;             // sizeof(SyshostWarpPort)
    uint32_t version;          // NXGLUE_ABI (the fields after has_main_build go by size)
    const char *prefix;        // env prefix without '_' (required, under 32 bytes)
    const char *data_root;     // default table <data_root>/warp/warp-table.tsv; NULL = only <PREFIX>_WARP_TABLE
    uint64_t (*frame)(void);   // frames presented so far (required)
    void (*log)(const char *line);  // one whole line, '\n' included; NULL = stderr
    uint8_t main_build[8];     // the loaded main module's build id (NSO header +0x40, first 8 bytes)
    uint32_t has_main_build;   // 0: unknown (a backend with builds[] then stays off)
    // ---- version 2 (appended; read only when size covers them)
    const struct SyshostWarpUnlock *unlocks;  // the port's unlocks, declared once (static storage): Cheats rows + needs=
    uint32_t nunlocks;         // at most SYSHOST_WARP_MAX_UNLOCKS
    uint32_t arrive_hold;      // frames the control probe must hold before the arrived line; 0 = SYSHOST_WARP_ARRIVE_HOLD
    uint32_t arrive_timeout;   // frames after a request with no arrival -> failed line; 0 = SYSHOST_WARP_ARRIVE_TIMEOUT
    uint32_t reserved;         // 0
    // ---- level select (appended 12-15; read only when size covers it)
    const char *levels;        // the port's level table text (runtime/warps.tsv, NUL-ended; docs/WARP.md); NULL: none
} SyshostWarpPort;

// One unlock of the backend (an id its unlock() takes), shown to the player as a Gameplay > Cheats action row.
typedef struct SyshostWarpUnlock {
    const char *id;            // the backend's unlock id (also <PREFIX>_UNLOCK=<id>, and a warp table needs= value)
    const char *label;         // the row label: at most 26 printable ASCII characters (SETDESC_LABEL_MAX)
    const char *help;          // one line: what it opens (--list-settings, the menu's description panel)
    const char *player_help;   // optional: when it takes effect (NULL: a library line: it changes the playing save)
} SyshostWarpUnlock;

typedef struct SyshostWarpBackend {
    const char *name;
    bool (*install)(void);     // the game hooks; false = no warps on this build (it logs why)
    // optional: set the progression flags for id ("all" or a table unlock id); false + why on failure. Game thread,
    // called through syshost_warp_unlock_run from the backend's own hook when syshost_warp_unlock_due says so.
    bool (*unlock)(const char *id, char *why, size_t n);
    // optional: the backend's own raw form of a point (when spec is not a table id); fill out, return true. NULL or
    // false: the library tries <a>:<b>.
    bool (*parse)(const char *spec, SyshostWarpPoint *out);
    // the main build ids the backend's hand-written constants were written for. nbuilds 0 = any build (a backend that
    // finds everything by name and has no fixed offset). Another main: warps, unlocks and cheats stay off.
    const uint8_t (*builds)[8];
    int nbuilds;
    // version 2 (read only for a version-2 port): optional, the hooks the unlocks need in a normal run (no env armed,
    // the port declares unlocks); NULL = install. The library calls it at init when the Cheats rows are on.
    bool (*install_unlocks)(void);
} SyshostWarpBackend;

// After the game is loaded, before guest code runs. Returns true when something is armed and the backend installed.
// Calling it again resets the state (tests).
SYSHOST_WARP_API bool syshost_warp_init(const SyshostWarpPort *port, const SyshostWarpBackend *b);
SYSHOST_WARP_API bool syshost_warp_active(void);
SYSHOST_WARP_API bool syshost_warp_build_ok(void);   // the loaded main is one the backend was written for

// ---- for the backend's hooks (game thread)
SYSHOST_WARP_API const SyshostWarpPoint *syshost_warp_due(void);  // the next armed point once its frame has come (again after a retry)
SYSHOST_WARP_API void syshost_warp_requested(const SyshostWarpPoint *p, const char *how);
SYSHOST_WARP_API void syshost_warp_scene_started(const char *scene);  // every scene start the backend sees; NULL = name unknown
SYSHOST_WARP_API void syshost_warp_failed(const SyshostWarpPoint *p, const char *reason);  // gives up on p, moves to the next
// the next unlock to run on the game thread: the env one (<PREFIX>_UNLOCK, once its frame has come), then the queued
// ones (Cheats rows, a due point's needs=) in order; NULL: none. The backend's unlock hook calls _run with it.
SYSHOST_WARP_API const char *syshost_warp_unlock_due(void);
SYSHOST_WARP_API void syshost_warp_unlock_run(const char *id);
// version 2: arrival. The backend's per-frame hook in gameplay (the game's own "player controllable" signal: play
// state, no demo, ...) reports it here every frame. After each syshost_warp_requested, the library waits for ok held
// arrive_hold frames in a row (a gap of more than 2 frames between calls restarts the hold) and prints
// "[warp] arrived <name> controllable frame=<f> (play since frame <f0>)"; no arrival arrive_timeout frames after the
// request prints a failed line (and [route] failed). Cheap: a few compares while an arrival is pending, else nothing.
SYSHOST_WARP_API void syshost_warp_controllable(bool ok);
// optional: the name of the pending arrival (default: the requested point's scene name, else its id); call after
// syshost_warp_requested when the backend knows the game's own name of the place
SYSHOST_WARP_API void syshost_warp_arrival_name(const char *name);
SYSHOST_WARP_API bool syshost_warp_arrival_pending(void);  // a request waits for its arrival: only then probe the game
// version 2: the port's unlocks as Gameplay > Cheats rows (owner syshost, section and page "cheats", one ACTION row per
// SyshostWarpPort.unlocks entry, key unlock_<id>, NO_PERSIST, player audience). A row is available when the build is
// the backend's and its unlock hooks are in; set(id, 1) queues it (syshost_warp_unlock_due). The port hands it to its
// menu (gfxhost_menu_add_settings). Pass the same static array as SyshostWarpPort.unlocks (the one declaration): the
// call may come before or after syshost_warp_init (menus are often built first; the rows stay hidden until init installs
// the hooks), and a later init with the same array (a reboot) keeps the list. NULL when n is 0.
struct SetdescList;
SYSHOST_WARP_API const struct SetdescList *syshost_warp_unlock_settings(const SyshostWarpUnlock *unlocks, uint32_t n);
// Level select (docs/WARP.md "Level select"): the port's level table as Gameplay > Level select rows (owner syshost,
// section and page "level_select", one SETDESC_ACTION row per destination, key warp_<id>, NO_PERSIST, player audience).
// Parses the text once (the same text again keeps the list: call it at settings time and give the same pointer as
// SyshostWarpPort.levels); a bad table: one line naming the line and column, NULL. A row is available when the running
// main is one of the table's #build_id lines and the backend's, and init installed the backend's hooks (a port that ships
// the table gets them in every run on its build); set(id, 1) asks for the destination: the game thread arms it at the
// backend's next syshost_warp_due (after any point in flight); its needs= unlocks run first, its arrival is the usual
// control probe. Any thread.
SYSHOST_WARP_API const struct SetdescList *syshost_warp_level_settings(const char *levels);
// printf-style line through the port's log (backends use it for their own "[warp] ..." notes)
SYSHOST_WARP_API void syshost_warp_log(const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

#ifdef __cplusplus
}
#endif
