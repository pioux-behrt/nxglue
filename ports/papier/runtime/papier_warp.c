// papier: dev warps for Paper Mario: The Thousand-Year Door on sys-host's warp front end (syshost_warp.h: env, arming,
// arrival hold and lines are the library's). Off unless PAPIER_WARP / PAPIER_ROUTE is set.
// PAPIER_WARP=<map id>[:<link id>] (e.g. gor_00, the bench warp): start a run in one of the game's own maps with no input
// and no save file, through the game's own title -> file select -> new file path:
// 1. The title: once its sequence object idles in state 5 (its title script running) for 300 frames, the game's own
//    event stop ends that script; the title then runs its own "to the file select" steps.
// 2. The file select (C_Load): once its menu idles 120 frames, the menu's own result for "slot chosen" (state 8). It then
//    runs its own slot animation, fade and new-file steps (13..17). Its state 17 map change uses constants (the opening
//    demo); the step is moved to 18, the load path's map change, which reads the game data's map / link strings.
// 3. From the fade step (state 10) until the map change the game data's map and link strings are set to the target.
// Arrival (the library's "[warp] arrived <map> controllable frame=N"): the gameplay sequence runs, the current map is the
// target and the player object ("mario", by the game's own name lookup) is out of its stop state.
// Hand-written offsets of main build 0effe4af1dec3a79 (1.0.1, our own analysis; were the old port's local table file,
// research/warps-chpa-20261130.md); another main: no warps. Cold path: a few pointer reads per pad poll while a warp is
// pending, nothing otherwise.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nxglue_port.h"
#include "hle.h"
#include "nxglue_rt.h"
#include "nxglue_rt_hooks.h"   // nxrt_guest_peek / nxrt_guest_call
#include "syshost_warp.h"
#include "papier.h"

enum : uint64_t {
    K_SCENE_MGR = 0x2525020,  // the main slot holding scene::Manager
    K_TITLE_VT = 0xecbbe0,    // the title sequence object's vtable (B_Title; state word +0x64, script handle +0x70)
    K_FSEL_VT = 0xefb758,     // the file select sequence object's vtable (C_Load; state word +0x21284)
    K_PLAY_VT = 0xedaf10,     // the gameplay sequence object's vtable
    K_STATE_PRE = 0xcc215d,   // the title table's state name for its step to the file select ("*ロードへ")
    K_EVT_MGR = 0xf0c400,     // pointer slot to the game's script event manager
    K_EVT_STOP = 0x2fc3e0,    // its event stop (manager, &handle, 1)
    K_GAME_DATA = 0xf0c0f0,   // pointer slot to the game data (+0x4830 map, +0x4848 link: libc++ strings)
    K_OBJ_MGR = 0x2578e60,    // the object manager
    K_OBJ_FIND = 0x522a44,    // its lookup by name
    K_PLAYER_NAME = 0xc4e903, // "mario"
    K_MAP_PP = 0xf0c078,      // pointer slot to the scene whose map object (+0x5a88) holds the map id (+0x2548)
    FS_STATE = 0x21284,
};
#define A(k) (MAIN_BASE + (k))

// guest reads that cannot fault (game data, may be gone mid-change): 0 = read, -1 = unmapped / null
static int peek(uint64_t a, void *out, size_t n) { return a && nxrt_guest_peek(a, out, n) ? 0 : -1; }
static uint64_t p64(uint64_t a) { uint64_t v = 0; return peek(a, &v, 8) ? 0 : v; }
static uint64_t call(Cpu *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2) {   // (the tick keeps its registers)
    const uint64_t args[3] = {a0, a1, a2};
    return nxrt_guest_call(c, fn, 3, args);
}

static uint64_t scene_manager(void) { return p64(A(K_SCENE_MGR)); }
// the current map id (libc++ string: short = bit 0 of byte 0 clear, bytes from +1; long = data pointer at +16)
static void map_now(char *out, size_t n) {
    out[0] = 0;
    uint64_t sc = p64(p64(A(K_MAP_PP))), m = sc ? p64(sc + 0x5a88) : 0;
    uint8_t b0 = 0;
    if (!m || peek(m + 0x2548, &b0, 1)) return;
    if (peek(b0 & 1 ? p64(m + 0x2548 + 16) : m + 0x2548 + 1, out, n - 1)) { out[0] = 0; return; }
    out[n - 1] = 0;
    for (size_t i = 0; i < n && out[i]; i++)
        if (out[i] < 32 || out[i] > 126) { out[i] = 0; break; }
}
// the player's stop block (+0x1028): +0x3c stop requested, +0x3d stopped, +0x3e restart pending
static bool player_free(Cpu *c) {
    uint64_t mgr = p64(A(K_OBJ_MGR));
    uint64_t pl = mgr ? call(c, A(K_OBJ_FIND), mgr, A(K_PLAYER_NAME), 0) : 0;
    uint64_t st = pl ? p64(pl + 0x1028) : 0;
    uint8_t b[3];
    return st && !peek(st + 0x3c, b, 3) && !b[0] && !b[1];
}
// a libc++ std::string set in place to a short string (byte 0 = size << 1, bytes from +1, at most 22)
static int str_set(uint64_t s, const char *v) {
    size_t n = strlen(v);
    if (n > 22) return -1;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)s;
    p[0] = (uint8_t)(n << 1);
    for (size_t i = 0; i <= n; i++) p[1 + i] = (uint8_t)v[i];
    return 0;
}
// the manager's current state table ([mgr+0x70]: +0x10 {state name, next} pairs, +0x18 their count) holds this state
static void gstr(uint64_t a, char *out, size_t n) { memset(out, 0, n); if (!a || peek(a, out, n - 1)) out[0] = 0; }
static bool tbl_has(uint64_t mgr, uint64_t label) {
    char want[48], nm[48];
    gstr(label, want, sizeof want);
    uint64_t t = p64(mgr + 0x70), arr = t ? p64(t + 0x10) : 0;
    uint32_t cnt = 0;
    if (!arr || !want[0] || peek(t + 0x18, &cnt, 4) || cnt > 32) return false;
    for (uint32_t i = 0; i < cnt; i++) {
        gstr(p64(arr + 16 * i), nm, sizeof nm);
        if (!strcmp(nm, want)) return true;
    }
    return false;
}

enum { P_TITLE, P_FSEL, P_SLOT, P_REQ, P_DONE };
static int g_phase;
static const SyshostWarpPoint *g_p;
static char g_map[24], g_link[24], g_seen[64];
static uint64_t g_f0, g_freq;
static uint32_t g_last = ~0u;
static bool g_set;
RT_ON_RESET(papier_warp_reset) { g_phase = P_TITLE, g_p = NULL, g_f0 = g_freq = 0, g_last = ~0u, g_set = false, g_seen[0] = 0; }

static void fail(const char *why) { syshost_warp_failed(g_p, why); g_phase = P_DONE; }

void papier_warp_tick(Cpu *c, uint64_t f) {   // (port.c: the game tick, f = presented frames)
    if (!syshost_warp_active() || g_phase == P_DONE) return;
    if (g_phase == P_REQ) {
        char map[64];
        map_now(map, sizeof map);
        if (map[0] && strcmp(map, g_seen)) {   // a map start: the library's scene start (matches the point's name)
            snprintf(g_seen, sizeof g_seen, "%s", map);
            LOG("[scene] start: %s at frame %llu\n", map, (unsigned long long)f);
            syshost_warp_scene_started(map);
        }
        if (!syshost_warp_arrival_pending()) { g_phase = P_DONE; return; }
        uint64_t so = p64(scene_manager() + 0x80);
        bool play = so && p64(so) == A(K_PLAY_VT);
        syshost_warp_controllable(play && !strcmp(map, g_map) && player_free(c));
        return;
    }
    uint64_t mgr = scene_manager(), so = mgr ? p64(mgr + 0x80) : 0;
    uint32_t st = 0;
    if (g_phase == P_TITLE) {   // the title: its own steps to the file select, from its idle state 5
        if (!so || p64(so) != A(K_TITLE_VT) || peek(so + 0x64, &st, 4) || st != 5 || !tbl_has(mgr, A(K_STATE_PRE))) { g_f0 = 0; return; }
        if (!g_f0) g_f0 = f;
        if (f < g_f0 + 300) return;   // (the title settled)
        if (!(g_p = syshost_warp_due())) return;
        const char *colon = strchr(g_p->key, ':');
        snprintf(g_map, sizeof g_map, "%.*s", colon ? (int)(colon - g_p->key) : (int)strlen(g_p->key), g_p->key);
        snprintf(g_link, sizeof g_link, "%s", colon ? colon + 1 : "");
        uint64_t em = p64(p64(A(K_EVT_MGR)));
        if (!em) { fail("no event manager"); return; }
        call(c, A(K_EVT_STOP), em, so + 0x70, 1);
        syshost_warp_log("[warp] title start (the title's own steps to the file select) frame=%llu\n", (unsigned long long)f);
        g_f0 = 0, g_freq = f, g_phase = P_FSEL;
        return;
    }
    // the file select (C_Load sequence object [mgr+0x80]: state word, next state)
    if (!so || p64(so) != A(K_FSEL_VT) || peek(so + FS_STATE, &st, 4)) {
        if (g_phase == P_SLOT) fail("the file select ended before its map-change step");
        else if (f > g_freq + 1800) fail("no file select 1800 frames after the title step");
        return;
    }
    if (g_phase == P_FSEL) {   // its menu idles in one state (the slot choice): then the menu's own "slot chosen" result
        if (st != g_last) { g_last = st, g_f0 = f; return; }
        if (f < g_f0 + 120) return;
        *(volatile uint32_t *)(uintptr_t)(so + FS_STATE) = 8;
        g_freq = f, g_phase = P_SLOT;
        syshost_warp_log("[warp] new game (the file select's own slot choice, from its idle state %u) frame=%llu\n", st, (unsigned long long)f);
        return;
    }
    if (st != g_last) {   // the file select's own steps after the slot choice (one line per state: the warp's trace)
        syshost_warp_log("[warp] file select state %u frame=%llu\n", st, (unsigned long long)f);
        g_last = st;
    }
    if (st >= 10) g_set = true;   // past its fade checks: the map / link strings every tick until the map change
    if (!g_set) { if (f > g_freq + 1800) fail("no fade step 1800 frames after the slot choice"); return; }
    uint64_t gd = p64(p64(A(K_GAME_DATA)));
    if (!gd || str_set(gd + 0x4830, g_map) || str_set(gd + 0x4848, g_link)) { fail("no game data"); return; }
    // a new file's map change to the opening demo (17): take the load path's map change (18) instead. The game runs 18 in
    // this same frame and the tick runs once per frame (the old pad-poll hook ran per npad, so it saw 18 first): request now
    if (st == 17) *(volatile uint32_t *)(uintptr_t)(so + FS_STATE) = st = 18;
    if (st != 18) { if (f > g_freq + 3600) fail("no map-change step 3600 frames after the slot choice"); return; }
    syshost_warp_requested(g_p, "the file select's own map change with the game data's map and link");
    syshost_warp_arrival_name(g_map);
    g_phase = P_REQ;
}

// a point is <map id>[:<link id>] of the game's own maps (no table needed): id = name = the map, key = the whole spec
static bool parse(const char *spec, SyshostWarpPoint *out) {
    if (!spec || !*spec || strchr(spec, '/') || strchr(spec, ';')) return false;
    const char *colon = strchr(spec, ':');
    size_t nm = colon ? (size_t)(colon - spec) : strlen(spec);
    if (!nm || nm > 22 || (colon && strlen(colon + 1) > 22)) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%.*s", (int)nm, spec);
    snprintf(out->kind, sizeof out->kind, "map");
    snprintf(out->name, sizeof out->name, "%.*s", (int)nm, spec);
    snprintf(out->key, sizeof out->key, "%s", spec);
    return true;
}
static bool install(void) { g_phase = P_TITLE; return true; }   // (no game hook: the steps run on the game tick)
// the port table's .warp.backend (runtime/port.c): the entry fills SyshostWarpPort and calls syshost_warp_init
const SyshostWarpBackend papier_warp_backend = {.name = "papier-map", .install = install, .parse = parse,
                                                .builds = papier_main_build, .nbuilds = 1};
