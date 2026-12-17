// SPDX-License-Identifier: MIT
// flan: dev warps for Luigi's Mansion 3 1.4.0 on sys-host's warp front end (syshost_warp.h: FLAN_WARP / FLAN_ROUTE,
// arming, retry, the arrival hold and the log lines are the library's). FLAN_WARP=<level entry key>, e.g.
// Hotel_Case_02_1__Guest_Rooms: start a run at one of the game's own level entries (its checkpoint list), with no
// input and no save file. The steps are the game's own: once the title runs (the game's state stack holds only its
// gameplay state), the backend looks the entry up with the game's level lookup, makes it the current level and asks the
// game state machine for its "shut down gameplay" state, which restarts gameplay in that level - the path the game
// takes itself when it changes level. Arrival: the gameplay state alone on the stack and the player-control byte
// (syshost_warp_controllable from the game tick). Hand-written offsets for the one build (owner 11-15).
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "nxglue_port.h"
#include "rt.h"
#include "nxglue_rt.h"
#include "nxglue_rt_hooks.h"
#include "syshost_warp.h"

// main-relative offsets, Luigi's Mansion 3 1.4.0 (main build 79e5950ffa85acf6)
#define O_FIND_LEVEL  0x8a080ull     // the game's level lookup by display name: x0 = name -> x0 = level entry
#define O_LEVEL_SLOT  0x1c70610ull   // -> the level manager; +0x80 = the current level entry
#define O_STATE_STACK 0x1cea920ull   // -> {u32 count; ...; +8 -> state array}
#define O_ST_SHUTDOWN 0x1c68c40ull   // -> the "shut down gameplay" state
#define O_ST_GAMEPLAY 0x1c69280ull   // -> the gameplay state
#define O_LEVEL_TABLE 0x19c7638ull   // the level list: 0x88-byte entries, +8 key, +0x28 display name
#define O_PLAYER_CTRL 0x19d08e8ull   // pointer path [+0xf0] [+0x771] -> nonzero byte = the player controls Luigi
#define LEVEL_COUNT 110
static const uint64_t k_ctrl_path[] = {0xf0, 0x771};
static const uint8_t k_builds[][8] = {{0x79, 0xe5, 0x95, 0x0f, 0xfa, 0x85, 0xac, 0xf6}};

static uint64_t g_main;
static const SyshostWarpPoint *g_pt;
static char g_target[96];
static int g_phase;  // 0 nothing due, 1 wait for the title, 2 requested, 3 in the level
static uint64_t g_f0;
static bool g_left;

#define U64(a) (*(volatile uint64_t *)(uintptr_t)(a))
#define U32(a) (*(volatile uint32_t *)(uintptr_t)(a))

static uint64_t state_top(uint32_t *n) {
    uint64_t s = U64(g_main + O_STATE_STACK);
    *n = s ? U32(s) : 0;
    return *n ? U64(U64(s + 8) + 8ull * (*n - 1)) : 0;
}
static uint32_t prio(uint64_t q, uint32_t i) {
    uint64_t st = U64(q + 24ull * i + 8);
    return st ? U32(st + 56) : 0;
}
static void request_state(uint64_t top, uint64_t st) {  // the game's own request: append {1, state, 0}, sift up by priority
    uint64_t q = U64(top + 8);
    uint32_t i = U32(top + 20);
    U32(q + 24ull * i) = 1, U64(q + 24ull * i + 8) = st, U64(q + 24ull * i + 16) = 0;
    while (i) {
        uint32_t p = (i - 1) / 2;
        if (prio(q, p) > prio(q, i)) break;
        uint8_t t[24];
        memcpy(t, (void *)(uintptr_t)(q + 24ull * p), 24);
        memcpy((void *)(uintptr_t)(q + 24ull * p), (void *)(uintptr_t)(q + 24ull * i), 24);
        memcpy((void *)(uintptr_t)(q + 24ull * i), t, 24);
        i = p;
    }
    U32(top + 20) = U32(top + 20) + 1;
}
static bool player_controls(void) {  // an unreadable or null step = no control (the title has no level object)
    uint64_t a = g_main + O_PLAYER_CTRL;
    for (size_t i = 0; i < sizeof k_ctrl_path / sizeof k_ctrl_path[0] && a; i++) {
        uint64_t p = 0;
        a = nxrt_guest_peek(a, &p, 8) && p ? p + k_ctrl_path[i] : 0;
    }
    uint8_t b = 0;
    return a && nxrt_guest_peek(a, &b, 1) && b;
}

// the game tick (NxgluePort.on_game_tick, runtime/port.c): once per presented frame on the game's pad-poll thread
void flan_warp_tick(Cpu *c, uint64_t f) {
    if (!g_main) return;
    uint32_t n;
    uint64_t top = state_top(&n), gp = U64(g_main + O_ST_GAMEPLAY);
    const SyshostWarpPoint *due = syshost_warp_due();
    if (due && (due != g_pt || g_phase != 1)) {  // a point is due (first time, or again after a retry)
        g_pt = due, g_phase = 1, g_f0 = 0, g_left = false;
        snprintf(g_target, sizeof g_target, "%s", due->key[0] ? due->key : due->id);  // (the entry key; a level row renames the id)
    }
    if (g_phase == 1) {
        if (n != 1 || top != gp || !gp) { g_f0 = 0; return; }
        if (!g_f0) g_f0 = f;
        if (f < g_f0 + 300) return;  // (the title settled: its gameplay state ran 300 frames)
        // The game's lookup matches an entry's display name (entry +0x28), not its key (+8): find the key in the game's
        // level list, then ask the game's lookup for that entry by its display name; the answer must be the same entry.
        uint64_t want = 0, tab = g_main + O_LEVEL_TABLE;
        for (uint64_t i = 0; i < LEVEL_COUNT && !want; i++) {
            uint64_t ent = tab + 0x88 * i, k = U64(ent + 8);
            if (k && !strcasecmp((const char *)(uintptr_t)k, g_target)) want = ent;
        }
        if (!want || !U64(want + 0x28)) { syshost_warp_failed(g_pt, "not in the game's level list"); g_phase = 0; return; }
        uint64_t arg = U64(want + 0x28), e = nxrt_guest_call(c, g_main + O_FIND_LEVEL, 1, &arg);
        if (e != want) { syshost_warp_failed(g_pt, "the game's level lookup gave another entry"); g_phase = 0; return; }
        U64(U64(g_main + O_LEVEL_SLOT) + 0x80) = e;
        request_state(top, U64(g_main + O_ST_SHUTDOWN));
        syshost_warp_requested(g_pt, "level lookup + gameplay restart");
        syshost_warp_arrival_name(g_target);
        g_phase = 2;
        return;
    }
    if (g_phase == 2) {
        if (top != gp) g_left = true;
        if (g_left && n == 1 && top == gp) { syshost_warp_scene_started(g_target); g_phase = 3; }
        return;
    }
    if (g_phase == 3 && syshost_warp_arrival_pending()) syshost_warp_controllable(n == 1 && top == gp && player_controls());
}

static bool install(void) {  // no game hooks: the steps run on the game tick
    const NxrtModule *m = nxrt_module("main");
    if (!m) { syshost_warp_log("[warp] no main module\n"); return false; }
    g_main = m->base;
    return true;
}
static bool parse(const char *spec, SyshostWarpPoint *out) {  // <level entry key>: the game's own checkpoint list
    if (!*spec || strlen(spec) >= sizeof out->id) return false;
    snprintf(out->id, sizeof out->id, "%s", spec);
    snprintf(out->kind, sizeof out->kind, "entry");
    snprintf(out->name, sizeof out->name, "%s", spec), snprintf(out->key, sizeof out->key, "%s", spec);  // (key: kept when a level row renames the id)
    return true;
}
const SyshostWarpBackend flan_warp_backend = {.name = "lm3-level-restart", .install = install, .parse = parse,
                                              .builds = k_builds, .nbuilds = 1};
