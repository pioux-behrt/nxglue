// merveilles: dev warps on sys-host's warp front end (syshost_warp.h; env, arming, retry, arrival lines are the
// library's). FLOWER_WARP=<stage> (a stage name of the game's own stage list, e.g. Course001_Course): start a run in
// that stage with no input and no save file; FLOWER_ROUTE=<name> names the "[route] arrived" line.
// The step is the game's own: Wonder plays every stage (title, world map, course) inside one scene, and a stage starts
// when the game's logic graph runs its "create game stage" node with a stage hash (the game's hash of the stage path).
// When a point is due, the next of those requests gets the warp stage's hash (the game's own hash function over
// Work/Stage/StageParam/<stage>.game__stage__StageParam.gyml) and the node body runs with it.
// Arrival (version 2 probe, each game frame): the stage that request made is in the game's "play" state AND the game
// accepts player operation (its own "is not accept player operation event" test reads false), held 120 frames:
// "[warp] arrived <stage> controllable frame=N".
// Hand-written offsets of main build ff773e90972d544e (Wonder 1.2.1, our own analysis); another main: no warps.
// Cold path: one hooked call per stage request; a few guest reads per frame while an arrival is pending.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nxglue_port.h"
#include "hle.h"
#include "rt.h"
#include "syshost_warp.h"
#include "nxglue_rt_hooks.h"
#include "flower.h"

enum : uint64_t {
    K_CREATE = 0x463150,    // the "create game stage" node body (x0: the node; [node+0x20]: its stage hash property)
    K_HASH = 0xddbc,        // the game's stage-path hash (const char *) -> u32
    K_GAME = 0x37b4e00,     // the global that holds the game object
    K_STAGE_OFF = 0x30, K_STATE_OFF = 0x2a70, K_HASH_OFF = 0x2a98, K_PLAY = 3,   // current stage, its state and hash; play
    K_OPM = 0x37b2128, K_OPM_OFF = 0x98, K_OPF = 0xe8, K_OPBIT = 0xd, K_OPB = 0x192,   // player operation (event) object
};
#define STAGE_PATH "Work/Stage/StageParam/%s.game__stage__StageParam.gyml"

static int peek(uint64_t a, void *out, size_t n) { return nxrt_guest_peek(a, out, n) ? 0 : -1; }   // (a guest read that cannot fault: the stage may go mid-change)
static uint64_t cur_stage(void) {
    uint64_t g = 0, s = 0;
    if (peek(MAIN_BASE + K_GAME, &g, 8) || !g || peek(g + K_STAGE_OFF, &s, 8)) return 0;
    return s;
}
static int op_accepted(void) {   // 1: the game accepts player operation, 0: held (event), -1: no event object yet
    uint64_t g = 0, o = 0, f = 0;
    uint8_t b = 0;
    if (peek(MAIN_BASE + K_OPM, &g, 8) || !g || peek(g + K_OPM_OFF, &o, 8) || !o || peek(o + K_OPF, &f, 8) || peek(o + K_OPB, &b, 1))
        return -1;
    return !((f >> K_OPBIT) & 1) && !b;
}

static GuestFn g_orig;
static uint64_t g_stage;
static uint32_t g_want;
static char g_path[192];

static void create_stage(Cpu *c) {   // (the game's node body, a vtable call: hle_override)
    uint64_t prop = 0;
    uint32_t *hash = NULL;
    if (!peek(c->x[0] + 0x20, &prop, 8) && (prop & ~3ull)) hash = (uint32_t *)(uintptr_t)(prop & ~3ull);
    const SyshostWarpPoint *p = hash ? syshost_warp_due() : NULL;
    if (!p) { g_orig(c); return; }
    snprintf(g_path, sizeof g_path, STAGE_PATH, p->key[0] ? p->key : p->id);
    uint64_t arg[1] = {(uint64_t)(uintptr_t)g_path};   // (the caller-visible registers are kept by nxrt_guest_call)
    uint32_t want = (uint32_t)nxrt_guest_call(c, MAIN_BASE + K_HASH, 1, arg), had = *hash;
    *hash = want;
    g_orig(c);
    *hash = had;   // (the graph's own value again: the request is the game's from here on)
    g_stage = cur_stage(), g_want = want;
    char how[96];
    snprintf(how, sizeof how, "the game's stage request with hash %08x (was %08x)", want, had);
    syshost_warp_requested(p, how);
    syshost_warp_scene_started(p->name);   // (the stage request is the scene start: one scene, every stage)
}

void flower_warp_tick(void *cpu, uint64_t frame) {   // (NxgluePort.on_game_tick: once per game frame)
    (void)cpu, (void)frame;
    if (!g_orig || !syshost_warp_arrival_pending()) return;
    uint64_t s = cur_stage();
    uint32_t st = 0xffffffffu, h = 0;
    if (s) peek(s + K_STATE_OFF, &st, 4), peek(s + K_HASH_OFF, &h, 4);
    syshost_warp_controllable(s && s == g_stage && h == g_want && st == (uint32_t)K_PLAY && op_accepted() == 1);
}

// a point is a stage name of the game's own list (no table needed): id = scene = key = the stage
static bool parse(const char *spec, SyshostWarpPoint *out) {
    if (!spec || !*spec || strchr(spec, ':') || strlen(spec) >= sizeof out->key) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", spec);
    snprintf(out->kind, sizeof out->kind, "stage");
    snprintf(out->name, sizeof out->name, "%s", spec);
    snprintf(out->key, sizeof out->key, "%s", spec);
    return true;
}
static bool install(void) {
    NxrtHookSite r = {.build_tag = GAME_WONDER, .offset = K_CREATE, .fn = create_stage, .orig = &g_orig, .name = "CreateGameStage node (warp)"};
    if (nxrt_hook_sites(&r, 1, "warp") != 1) { LOG("[warp] the stage request body is not in this build's game code\n"); return false; }
    return true;
}
// Written for the Wonder 1.2.1 main only (all the offsets above).
static const uint8_t k_builds[][8] = {{0xff, 0x77, 0x3e, 0x90, 0x97, 0x2d, 0x54, 0x4e}};
const SyshostWarpBackend flower_warp_backend = {.name = "wonder-stage", .install = install, .parse = parse, .builds = k_builds, .nbuilds = 1};
