// enchaine: dev warps on sys-host's warp front end (syshost_warp.h: env, arming, retry and the arrival lines are the
// library's; the port entry fills the warp port from NxgluePort.warp). ENCHAINE_WARP=<point> starts a run in one of the
// game's phases (its map sections) with no input and no save file; a point is a name of the table below or
// p<phase hex>[:<sub-phase start>] (e.g. p500:backyard_04).
// The step is the game's own: its game-main object carries a "boot phase" field that the startup reads once, after the
// logos (-1 = none: the title, or new game on a fresh save). Before the startup runs, the warp writes the point's phase
// number (and optionally a sub-phase start name) into that field; the game loads the phase through its normal loader.
// Arrival: the game's current-phase record names the phase and its startup is done (= the scene start), then the
// game's player-control signal holds (library hold): `[warp] arrived <point> controllable frame=N`. The signal is the
// game's global flag word: gameplay running, no load in progress, and the "pad input blocked" bit (set for menus,
// events, movies) clear.
// Hand-written offsets of main build 4b159f0f7a360669 (Astral Chain 1.0.1, our own analysis, research/warps-enchaine-
// 20261130.md); the entry arms warps only on that build (.rt.builds). Cold path: one hooked call at the game's main
// thread start, a few guest reads per frame while a warp is pending.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

#include "nxglue_port.h"
#include "rt.h"
#include "nxglue_rt.h"
#include "nxglue_rt_hooks.h"
#include "syshost_warp.h"

enum : uint64_t {
    K_MAIN = 0x3e29a0,     // the game's main thread function (reached through a function pointer)
    K_BOOT = 0xdcbed0,     // u32 boot phase (-1: none), read once by the startup
    K_NAME = 0xdcbf18,     // const char * sub-phase start name the startup reads with it (NULL: the phase's default)
    K_DONE = 0xdcbf20,     // u32 startup done
    K_CUR = 0x9cac2a0,     // u32 the current phase
    K_GF = 0xdcba30,       // the game flag word
};
// the player-control signal: every row byte & mask == want (gameplay running; not loading; pad input not blocked)
static const struct { uint32_t off; uint8_t mask, want; } k_ctl[] = {{0x00, 0x20, 0x20}, {0x12, 0x20, 0x00}, {0x25, 0x80, 0x00}};
// the points (phase numbers of the game's own phase list; names are ours)
static const struct { const char *id; uint32_t phase; const char *start; } k_points[] = {
    {"hq", 0x900, ""},  {"ark_intersection", 0x200, ""}, {"highway", 0x100, ""},          {"p300", 0x300, ""},
    {"p400", 0x400, ""}, {"p500", 0x500, "backyard_04"},  {"p600", 0x600, ""},
};
#define U32(off) (*(volatile uint32_t *)(uintptr_t)(MAIN_BASE + (off)))
#define U64(off) (*(volatile uint64_t *)(uintptr_t)(MAIN_BASE + (off)))

static GuestFn g_main_orig;
static const SyshostWarpPoint *g_req;   // the requested point (the startup reads the field once: one request per boot)
static char g_start[sizeof ((SyshostWarpPoint *)0)->key];   // the start name the game reads: host memory = guest memory
static bool g_in_phase;

static void request(const char *where) {   // the game's init has written "no boot phase" (-1); its startup has not run
    const SyshostWarpPoint *p;
    if (g_req || U32(K_BOOT) != 0xffffffffu || U32(K_DONE) != 0 || !(p = syshost_warp_due())) return;
    snprintf(g_start, sizeof g_start, "%s", p->key);
    U32(K_BOOT) = (uint32_t)p->a;
    U64(K_NAME) = g_start[0] ? (uint64_t)(uintptr_t)g_start : 0;
    g_req = p, g_in_phase = false;
    char how[96];
    snprintf(how, sizeof how, "the game's boot phase p%03x%s%s via %s", (unsigned)p->a, g_start[0] ? " start " : "", g_start, where);
    syshost_warp_requested(p, how);
}
static void h_main(Cpu *c) {
    request("game main");
    g_main_orig(c);
}

// the game tick (NxgluePort.on_game_tick, runtime/port.c): once per presented frame on the game's pad-poll thread
void enchaine_warp_tick(Cpu *c, uint64_t frame) {
    (void)c, (void)frame;
    if (!g_main_orig) return;
    if (!g_req) { request("pad poll"); return; }
    if (!syshost_warp_arrival_pending()) return;
    if (!g_in_phase) {
        uint32_t cur = 0;
        if (!nxrt_guest_peek(MAIN_BASE + K_CUR, &cur, 4) || cur != (uint32_t)g_req->a || !U32(K_DONE)) return;
        g_in_phase = true;
        syshost_warp_scene_started(g_req->name);
    }
    bool ok = true;
    for (size_t i = 0; i < sizeof k_ctl / sizeof k_ctl[0] && ok; i++) {
        uint8_t b = 0;
        ok = nxrt_guest_peek(MAIN_BASE + K_GF + k_ctl[i].off, &b, 1) && (b & k_ctl[i].mask) == k_ctl[i].want;
    }
    syshost_warp_controllable(ok);
}

static bool parse(const char *spec, SyshostWarpPoint *out) {
    if (!spec || !*spec) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->kind, sizeof out->kind, "phase");
    for (size_t i = 0; i < sizeof k_points / sizeof k_points[0]; i++)
        if (!strcasecmp(spec, k_points[i].id)) {
            snprintf(out->id, sizeof out->id, "%s", k_points[i].id);
            snprintf(out->key, sizeof out->key, "%s", k_points[i].start);
            out->a = (int32_t)k_points[i].phase;
            snprintf(out->name, sizeof out->name, "%s", out->id);
            return true;
        }
    char *end;   // p<hex>[:<start>]
    if ((spec[0] != 'p' && spec[0] != 'P') || strlen(spec) >= sizeof out->id) return false;
    unsigned long ph = strtoul(spec + 1, &end, 16);
    if (end == spec + 1 || (*end && *end != ':') || ph > 0xfff) return false;
    snprintf(out->id, sizeof out->id, "%s", spec);
    if (*end == ':') snprintf(out->key, sizeof out->key, "%s", end + 1);
    out->a = (int32_t)ph;
    snprintf(out->name, sizeof out->name, "%s", spec);
    return true;
}
static const NxrtHookSite k_sites[] = {
    {.build_tag = GAME_ENCHAINE, .offset = K_MAIN, .fn = h_main, .orig = &g_main_orig, .name = "game main (warp)"},
};
static bool install(void) {
    return nxrt_hook_sites(k_sites, sizeof k_sites / sizeof k_sites[0], "warp") == sizeof k_sites / sizeof k_sites[0];
}
const SyshostWarpBackend enchaine_warp_backend = {.name = "astral-boot-phase", .install = install, .parse = parse};
