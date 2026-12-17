// bloc: dev warps and test routes for Mario vs. Donkey Kong on sys-host's warp front end (syshost_warp.h: env, arming,
// retry, arrival lines are the library's; the entry inits it from the port table's .warp). Off unless BLOC_WARP /
// BLOC_ROUTE / BLOC_ROUTE_SCENE is set.
// BLOC_WARP=<scene id> (e.g. World01-01c, the bench warp): start a run in one of the game's own scenes (a level, a world
// intro) with no input and no save file. The step is the game's own: 300 frames into the title menu the warp asks the
// game's scene manager for the scene by its scene file, the request the game's own sequence node for a scene change
// makes. Arrival (the library's "[warp] arrived <id> controllable frame=N"): the game's level state leaves its value at
// the request (the level loads: 0 -> 7, the level intro), then reads "play" (1), held the library's 120 frames.
// Scene starts: every scene (title menu, movies, world intros, levels) reads its own
// Scene/<id>.engine__scene__SceneParam.bgyml once as it starts: "[scene] start: <id> at frame <f>" (always: the bench
// gameplay marker and the routes' input waits) and the front end's scene start (routes, warp retries).
// Hand-written offsets of main build 37ce685a99f0bc0f (1.0.0, our own analysis; were the old port's local table file);
// the entry runs the warps only for the port table's builds. Cold path: one prefix compare per RomFS open; one
// pointer-path read per frame while a warp is pending.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nxglue_port.h"
#include "hle.h"
#include "nxglue_rt_hooks.h"
#include "syshost_warp.h"
#include "gfxhost_camera.h"
#include "bloc.h"

enum : uint64_t {
    K_MGR = 0x176b5a8,      // the global that holds the game's scene manager
    K_CHANGE = 0xeedd24,    // its scene change request (this, const fixed-string *path, bool)
    K_STATE = 0x174e6a0,    // the root of the pointer path to the game's level state (u32) ...
    K_STATE_O1 = 0x38, K_STATE_O2 = 0xa8,   // ... [[root] + 0x38] + 0xa8
    K_PLAY = 1,             // the level state value that means the player plays (controllable)
    K_SETTLE = 300,         // frames in the title menu before the request
};
#define SCENE_DIR "Scene/"
#define SCENE_SUFFIX ".engine__scene__SceneParam.bgyml"

static bool level_state(uint32_t *v) {   // (game data, may be gone mid-change: reads that cannot fault)
    uint64_t p = 0, q = 0;
    if (!nxrt_guest_peek(MAIN_BASE + K_STATE, &p, 8) || !p || !nxrt_guest_peek(p + K_STATE_O1, &q, 8) || !q) return false;
    return nxrt_guest_peek(q + K_STATE_O2, v, 4);
}

static bool g_title, g_left;
static uint64_t g_ftitle;
static uint32_t g_last = 0xffffffffu, g_req_state = 0xffffffffu;
static struct { uint64_t ptr; int32_t cap; char buf[116]; } g_path;   // (the game's fixed string: {char *, int cap, inline})
RT_ON_RESET(bloc_warp_reset) { g_title = g_left = false, g_ftitle = 0, g_last = g_req_state = 0xffffffffu; }

void bloc_scene_file(const char *path) {   // (gamedata.romfs_file: each RomFS file the game opens)
    if (!path || strncmp(path, SCENE_DIR, sizeof SCENE_DIR - 1)) return;
    const char *id = path + sizeof SCENE_DIR - 1, *end = strstr(id, SCENE_SUFFIX);
    if (!end || end == id || strchr(id, '/') || end - id >= 96) return;
    char scene[96];
    memcpy(scene, id, (size_t)(end - id)), scene[end - id] = 0;
    LOG("[scene] start: %s at frame %llu\n", scene, (unsigned long long)gfxhost_present_count());
    if (!strcmp(scene, "GameMenu")) g_title = true;
    if (syshost_warp_active()) syshost_warp_scene_started(scene);
}

void bloc_warp_tick(void *cpu, uint64_t f) {   // (.on_game_tick: the game thread, once per presented frame)
    if (!syshost_warp_active()) return;
    uint32_t st = 0xffffffffu;
    bool have = level_state(&st);
    if (syshost_warp_arrival_pending()) {
        if (have && st != g_last) syshost_warp_log("[warp] level state %u -> %u frame=%llu\n", g_last, st, (unsigned long long)f);
        g_last = have ? st : 0xffffffffu;
        if (have && st != g_req_state) g_left = true;
        syshost_warp_controllable(g_left && have && st == (uint32_t)K_PLAY);
        return;
    }
    if (!g_title) return;
    if (!g_ftitle) g_ftitle = f;
    if (f < g_ftitle + K_SETTLE) return;   // (the title menu settled)
    uint64_t mgr = 0;
    if (!nxrt_guest_peek(MAIN_BASE + K_MGR, &mgr, 8) || !mgr) return;
    const SyshostWarpPoint *p = syshost_warp_due();
    if (!p) return;
    snprintf(g_path.buf, sizeof g_path.buf, SCENE_DIR "%s" SCENE_SUFFIX, p->key[0] ? p->key : p->id);
    g_path.ptr = (uint64_t)(uintptr_t)g_path.buf, g_path.cap = (int32_t)sizeof g_path.buf;
    const uint64_t args[3] = {mgr, (uint64_t)(uintptr_t)&g_path, 1};
    nxrt_guest_call(cpu, MAIN_BASE + K_CHANGE, 3, args);
    g_req_state = have ? st : 0xffffffffu, g_left = false, g_last = g_req_state;
    syshost_warp_requested(p, "the game's scene change from the title menu");
}

// a point is a scene id of the game's own scene files (no table needed): id = scene = key
static bool parse(const char *spec, SyshostWarpPoint *out) {
    if (!spec || !*spec || strchr(spec, ':') || strchr(spec, '/') || strlen(spec) >= 96) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", spec);
    snprintf(out->kind, sizeof out->kind, "scene");
    snprintf(out->name, sizeof out->name, "%s", spec);
    snprintf(out->key, sizeof out->key, "%s", spec);
    return true;
}
static bool install(void) { return true; }   // (no game hook: the request is made from the game tick)
const SyshostWarpBackend bloc_warp_backend = {.name = "bloc-scene", .install = install, .parse = parse};
