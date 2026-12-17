// ombres: dev warps for Echoes of Wisdom 1.1.0 on sys-host's warp front end (syshost_warp.h: env, arming, retry and the
// arrival lines are the library's; the port entry fills the warp port from NxgluePort.warp and arms warps only on
// .rt.builds). Off unless OMBRES_WARP / OMBRES_ROUTE is set. No input route, no save file.
// Hand-written offsets of main 9f221e1afa65ba54 only.
//
// The jump (static read of main 1.1.0; the Grezzo request as in Link's Awakening): event actions fill a level-jump
// request inside the level-manager object: level name at +0x218 (length +0x258), entry "locator" at +0x260 (length
// +0x2a0), 16 bytes at +0x2b0. The game then posts a level-jump command whose handler main+0x1642640 performs it
// (a vtable call: hooked here). A fresh boot queues one by itself, with no input: the opening jump from the title scene
// to OP_Dungeon/OPD_R001_Start. The warp rewrites the destination of that command's request when the handler first
// runs while a point is due, and the game performs the jump to the warp point.
// Arrival (the library's "[warp] arrived <level> controllable"): in the target level, the scene running ([[main+
// 0x347f0f0]+0x1d0] == 1) and no pending sequence step in the game's wait-task scheduler (main+0x34bd4e8: a std::map
// of tasks; a wait task's vtable +0x20 is the shared poll main+0x5e7938). research/warps-grezzo-20261130.md.
// Points: OMBRES_WARP=<Level>/<Locator> (names as the level files use them) or `bench` (Suthorn Village, outside
// Link's house). OMBRES_WARP_LOG=1 also logs the game's own requests and the two state values on change.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "hle.h"
#include "hooks.h"      // (ct_env: the OMBRES_<knob> dev knobs)
#include "nxglue_rt.h"
#include "nxglue_rt_hooks.h"
#include "syshost_warp.h"
#include "gfxhost_camera.h"
#include "ombres.h"

#define GC_UPDATE    0x1642640                // (main offset) the level-jump command's handler: x0 = this, request object = [this+0x10]
#define LEVEL_ROOT   (MAIN_BASE + 0x34bd718)  // -> [+0x80] -> [+0x90] = the level object: name ptr +0x140, length +0x148
#define SCENE_ROOT   (MAIN_BASE + 0x347f0f0)  // -> +0x1d0: scene running (byte)
#define SCHED        (MAIN_BASE + 0x34bd4e8)  // the task scheduler: a std::map of tasks (begin +0, end node +8)
#define WAIT_POLL    (MAIN_BASE + 0x5e7938)   // the wait-task classes' shared poll (vtable slot +0x20)
#define REQ_LEVEL    0x218
#define REQ_LEVEL_N  0x258
#define REQ_LOC      0x260
#define REQ_LOC_N    0x2a0
#define REQ_EXTRA    0x2b0
#define BENCH_LEVEL   "Field"
#define BENCH_LOCATOR "F_SouthernVillage001_008"  // Suthorn Village, outside Link's house

static bool g_log;
static NxrtHookGuestFn g_orig;   // set once the hook is in (a warp armed, or OMBRES_WARP_LOG)
static char g_now[64], g_target[64];
RT_ON_RESET(ombres_warp_reset) { g_now[0] = 0, g_target[0] = 0; }

// pointer paths are game data: a read below the guest modules is refused, the rest cannot fault (nxrt_guest_peek)
static int peek(uint64_t a, void *out, size_t n) { return a >= MAIN_BASE && nxrt_guest_peek(a, out, n) ? 0 : -1; }
static uint64_t p64(uint64_t a) { uint64_t v = 0; return peek(a, &v, 8) ? 0 : v; }

static int scene_running(void) {
    uint64_t r = p64(SCENE_ROOT);
    uint8_t a = 0;
    return r && !peek(r + 0x1d0, &a, 1) && a == 1;
}
// the scheduler's wait tasks (libc++ tree: node left +0, right +8, parent +0x10; task pointer +0x48): their count;
// with all, the count of all tasks
static uint64_t seq_pending(uint64_t *all) {
    uint64_t end = SCHED + 8, n = 0, waits = 0, x = p64(SCHED);
    while (x && x != end && n < 256) {
        uint64_t task = p64(x + 0x48), vt = task ? p64(task) : 0;
        n++;
        if (vt && p64(vt + 0x20) == WAIT_POLL) waits++;
        uint64_t r = p64(x + 8);
        if (r) { for (x = r; p64(x); x = p64(x)) {} }
        else { uint64_t p = p64(x + 0x10); while (p && p64(p) != x) x = p, p = p64(x + 0x10); x = p; }
    }
    if (all) *all = n;
    return waits;
}
// the game's current level name: "" when none
static const char *level_now(char *buf, size_t n) {
    uint64_t r = p64(LEVEL_ROOT), o = r ? p64(r + 0x80) : 0, lv = o ? p64(o + 0x90) : 0;
    uint64_t s = lv ? p64(lv + 0x140) : 0, len = lv ? p64(lv + 0x148) : 0;
    buf[0] = 0;
    if (!s || !len || len >= n || peek(s, buf, len)) return buf[0] = 0, buf;
    buf[len] = 0;
    for (size_t i = 0; i < len; i++)
        if (buf[i] < 0x20 || buf[i] > 0x7e) return buf[0] = 0, buf;
    return buf;
}

static bool parse(const char *spec, SyshostWarpPoint *out) {
    bool bench = !strcmp(spec, "bench");
    if (bench) spec = BENCH_LEVEL "/" BENCH_LOCATOR;
    const char *slash = strchr(spec, '/');
    if (!slash || slash == spec || !slash[1] || slash - spec >= 64 || strlen(slash + 1) >= 64) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", bench ? "bench" : spec);
    snprintf(out->kind, sizeof out->kind, "%s", bench ? "bench" : "raw");
    snprintf(out->name, sizeof out->name, "%.*s", (int)(slash - spec), spec);
    snprintf(out->key, sizeof out->key, "%s", spec);
    return true;
}

static void put_str(uint64_t req, uint64_t at, uint64_t at_n, const char *s) {
    size_t n = strlen(s);
    memcpy((void *)(uintptr_t)(req + at), s, n + 1);
    ST64(req + at_n, n);
}

// The level-jump command's handler (runs when the game queued a command, not every frame)
static void gc_update(Cpu *c) {
    uint64_t req = p64(c->x[0] + 0x10);
    uint64_t lvn = req ? p64(req + REQ_LEVEL_N) : 0, ln = req ? p64(req + REQ_LOC_N) : 0;
    if (req && g_log)
        syshost_warp_log("[warp] game request frame=%llu level '%.*s' locator '%.*s'\n", (unsigned long long)gfxhost_present_count(),
                         (int)(lvn < 0x40 ? lvn : 0), (const char *)(uintptr_t)(req + REQ_LEVEL), (int)(ln < 0x40 ? ln : 0),
                         (const char *)(uintptr_t)(req + REQ_LOC));
    const SyshostWarpPoint *p;
    // the game's own command carries the game's own request: its destination becomes the warp point. Special
    // locators ($RELOAD, $QUIT...) are left alone.
    if (req && lvn && lvn < 0x40 && ln && ln < 0x40 && *(const char *)(uintptr_t)(req + REQ_LOC) != '$' && (p = syshost_warp_due())) {
        const char *k = p->key[0] ? p->key : p->name, *slash = strchr(k, '/');
        if (!slash || slash - k >= 64 || strlen(slash + 1) >= 64) { syshost_warp_failed(p, "the point is <Level>/<Locator>"); g_orig(c); return; }
        char lvl[64], loc[64], how[200];
        snprintf(lvl, sizeof lvl, "%.*s", (int)(slash - k), k), snprintf(loc, sizeof loc, "%s", slash + 1);
        snprintf(how, sizeof how, "the game's level-jump command, its request was %.*s/%.*s", (int)lvn,
                 (const char *)(uintptr_t)(req + REQ_LEVEL), (int)ln, (const char *)(uintptr_t)(req + REQ_LOC));
        memset((void *)(uintptr_t)(req + REQ_EXTRA), 0, 16);
        put_str(req, REQ_LEVEL, REQ_LEVEL_N, lvl);
        put_str(req, REQ_LOC, REQ_LOC_N, loc);
        snprintf(g_target, sizeof g_target, "%s", lvl);
        syshost_warp_requested(p, how);
        syshost_warp_arrival_name(lvl);
    }
    g_orig(c);
}

void ombres_warp_tick(Cpu *c, uint64_t frame) {   // (the game tick, port.c: once per presented frame)
    (void)c;
    if (!g_orig) return;
    char now[64];
    level_now(now, sizeof now);
    if (g_log) {   // the two state values, on change
        static int a_last = -1;
        static uint64_t s_last = ~0ull;
        uint64_t all, n = seq_pending(&all);
        int a = scene_running();
        if (a != a_last || n != s_last)
            syshost_warp_log("[warp] state frame=%llu: scene running %d, pending sequence steps %llu of %llu tasks\n",
                             (unsigned long long)frame, a, (unsigned long long)n, (unsigned long long)all);
        a_last = a, s_last = n;
    }
    if (strcmp(now, g_now)) {   // a level came up (or went away): the game's name, read back
        snprintf(g_now, sizeof g_now, "%s", now);
        if (now[0]) syshost_warp_scene_started(now);
    }
    if (syshost_warp_arrival_pending())
        syshost_warp_controllable(now[0] && !strcmp(now, g_target) && scene_running() && !seq_pending(NULL));
}

static const NxrtHookSite k_sites[] = {
    {.build_tag = GAME_OMBRES, .offset = GC_UPDATE, .fn = gc_update, .orig = &g_orig, .name = "warp: level-jump command handler"},
};
static bool install(void) {   // (the backend's, and the log-only boot: once)
    return g_orig || nxrt_hook_sites(k_sites, sizeof k_sites / sizeof k_sites[0], "warp") == sizeof k_sites / sizeof k_sites[0];
}
const SyshostWarpBackend ombres_warp_backend = {.name = "eow-level-jump", .install = install, .parse = parse};

void ombres_warp_log_boot(void) {   // (port.c on_boot, kernel ready; before the entry's warp init)
    const char *l = ct_env("WARP_LOG");
    g_log = l && *l && *l != '0';
    if (g_log && install()) syshost_warp_log("[warp] game level requests logged (OMBRES_WARP_LOG)\n");
    else g_log = false;
}
