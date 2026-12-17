// bateau: dev stage warps for Kirby's Return to Dream Land Deluxe on sys-host's warp front end (syshost_warp.h: env,
// arming, arrival hold and lines are the library's). Off unless BATEAU_WARP / BATEAU_ROUTE is set.
// BATEAU_WARP=<Level>/Stage<N>/Step01 (a name from the game's own step table, e.g. Level1/Stage1/Step01, the bench warp):
// start a run at that stage's start with no input and no save file. Each step is a request the game's own sequence
// code makes:
//  1. the title sequence's scene-end handler gets the title menu's own "chosen" result (kind 1, the menu entry) in place
//     of the attract loop's result, so the game leaves the title for that entry (opening, then the world map);
//  2. the world-map sequence gets the state its own scene-end handler writes for "level chosen" (level, state 1) before
//     the framework asks it for its next action, so it makes that level's sequence instead of the map scene;
//  3. the level sequence likewise gets "stage chosen" (stage, state 1), so it builds that stage's first step with the
//     game's own stage recipe; the step it builds is checked against the target's step-table index.
// Arrival (the library's "[warp] arrived <name> controllable frame=N"): the game's player-control byte, held the
// library's 120 frames. Hand-written offsets of main build fa24ea3c3a512c07 (1.0.0, our own analysis; were the old port's
// local table file); another main: no warps. Cold path: four hooked sequence calls; one byte read per pad poll while an
// arrival is pending. SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "nxglue_port.h"
#include "hle.h"
#include "syshost_warp.h"
#include "gfxhost_camera.h"
#include "nxglue_rt_hooks.h"

enum : uint64_t {   // main-relative offsets (build fa24ea3c3a512c07)
    K_TITLE_END = 0x10f58fc,   // the title root's OnSceneEnd(scene): x0 = the title root, x1 = its scene
    K_STEP_SCENE = 0x10f07a4,  // the step sequence's CreateScene(): x0 = the step sequence
    K_WMAP_NEXT = 0x10f6408,   // the world-map sequence's next-action slot: x0 = the sequence
    K_LVMAP_NEXT = 0x10e23d0,  // the level sequence's next-action slot: x0 = the sequence
    K_STEP_TABLE = 0x16052f0,  // the step table: 32-byte entries {u32 level, u32, level*, stage*, step*}
    K_STEP_COUNT = 0x18c,
    K_NODE_LEVEL = 0x132ee3c,  // the world map's node -> level table (s32 x 16)
    K_CONTROL = 0x162e1bc,     // the player-control byte (non-zero: the player is in control)
    K_TITLE_CHOICE = 0,        // the title menu entry "chosen"
    K_RESULT = 0xd24,          // the title scene's menu result: u32 kind, +8 u32 entry, +12 u8 flag
    K_STEP_IDX = 0x69c,        // the step sequence's step-table index
};

static int peek(uint64_t a, void *out, size_t n) { return nxrt_guest_peek(a, out, n) ? 0 : -1; }   // (cannot fault)
#define U32(a) (*(volatile uint32_t *)(uintptr_t)(a))

static const SyshostWarpPoint *g_p;   // the point being requested
static int g_phase;      // 0 idle, 2 title left, 5 level requested, 6 stage requested, 3 step built (arrival pending)
static int32_t g_idx = -1;
static uint32_t g_level, g_stage;
static int g_off_n;
static GuestFn g_orig_tend, g_orig_scene, g_orig_wmap, g_orig_lvmap;
RT_ON_RESET(bateau_warp_reset) { g_p = NULL, g_phase = 0, g_idx = -1, g_off_n = 0; }

static int32_t step_lookup(const char *name) {   // (the table's pointers are relocated by the game's own start-up)
    for (uint64_t i = 0; i < K_STEP_COUNT; i++) {
        uint64_t e = MAIN_BASE + K_STEP_TABLE + 32 * i, p[3];
        char s[3][40], full[128];
        if (peek(e + 8, p, sizeof p)) return -1;
        for (int k = 0; k < 3; k++) {
            s[k][0] = 0;
            if (p[k] && peek(p[k], s[k], sizeof s[k] - 1)) s[k][0] = 0;
            s[k][sizeof s[k] - 1] = 0;
        }
        snprintf(full, sizeof full, "%s/%s/%s", s[0], s[1], s[2]);
        if (!strcasecmp(full, name)) return (int32_t)i;
    }
    return -1;
}

static void title_scene_end(Cpu *c) {
    const SyshostWarpPoint *p = g_phase == 0 ? syshost_warp_due() : NULL;
    if (p) {
        g_idx = step_lookup(p->key);
        if (g_idx < 0) { syshost_warp_failed(p, "not in the game's step table"); goto out; }
        peek(MAIN_BASE + K_STEP_TABLE + 32ull * (uint32_t)g_idx, &g_level, 4);
        const char *st = strcasestr(p->key, "/Stage");
        g_stage = (uint32_t)atoi(st + 6) - 1;
        uint64_t obj = 0;
        if (!peek(c->x[1] + 8, &obj, 8) && obj) {
            uint64_t r = obj + K_RESULT;
            syshost_warp_log("[warp] title scene end frame=%llu: result kind %u entry %u -> kind 1 entry %u\n",
                             (unsigned long long)gfxhost_present_count(), U32(r), U32(r + 8), (unsigned)K_TITLE_CHOICE);
            U32(r) = 1, U32(r + 8) = (uint32_t)K_TITLE_CHOICE, *(volatile uint8_t *)(uintptr_t)(r + 12) = 0;
            g_p = p, g_phase = 2;
        }
    }
out:
    g_orig_tend(c);
}

static void wmap_next(Cpu *c) {   // (the world map's own "level chosen": level +0x620, cursor node +0x624, state 1 +0x634)
    if (g_phase == 2 && U32(c->x[0] + 0x634) == 0) {
        syshost_warp_log("[warp] world map frame=%llu: level %u chosen\n", (unsigned long long)gfxhost_present_count(), g_level);
        uint32_t node = g_level;
        for (uint32_t n = 0; n < 16; n++) {
            int32_t l = -1;
            if (peek(MAIN_BASE + K_NODE_LEVEL + 4 * n, &l, 4)) break;
            if (l == (int32_t)g_level) { node = n; break; }
        }
        U32(c->x[0] + 0x620) = g_level, U32(c->x[0] + 0x624) = node, U32(c->x[0] + 0x634) = 1;
        g_phase = 5;
    }
    g_orig_wmap(c);
}

static void lvmap_next(Cpu *c) {   // (the level's own "enter stage N": stage +0x608, state 1 +0x604)
    if (g_phase == 5 && U32(c->x[0] + 0x604) == 0) {
        syshost_warp_log("[warp] level %u frame=%llu: stage %u chosen\n", U32(c->x[0] + 8),
                         (unsigned long long)gfxhost_present_count(), g_stage);
        U32(c->x[0] + 0x608) = g_stage, U32(c->x[0] + 0x604) = 1;
        g_phase = 6;
    }
    g_orig_lvmap(c);
}

static void step_create_scene(Cpu *c) {
    if (g_phase == 6 && g_p) {
        int32_t got = (int32_t)U32(c->x[0] + K_STEP_IDX);
        if (got != g_idx) {
            char why[96];
            snprintf(why, sizeof why, "the game built step %d, not %d", got, g_idx);
            syshost_warp_failed(g_p, why);
            g_phase = 0, g_p = NULL;
        } else {
            syshost_warp_requested(g_p, "the game's title, world-map and level sequence requests");
            syshost_warp_scene_started(g_p->id);
            g_phase = 3;
        }
    }
    g_orig_scene(c);
}

void bateau_warp_tick(Cpu *c, uint64_t frame) {   // (port.c .on_game_tick: the game thread, once per presented frame)
    (void)c, (void)frame;
    if (g_phase != 3 || !syshost_warp_arrival_pending()) return;
    uint8_t b = 0;
    bool ctrl = !peek(MAIN_BASE + K_CONTROL, &b, 1) && b != 0;
    // (the signal drops for single frames during play: control counts as lost after 3 ticks off)
    if (ctrl) g_off_n = 0;
    else if (++g_off_n < 3) ctrl = true;
    syshost_warp_controllable(ctrl);
}

// a point is a step-table name <Level>/Stage<N>/Step01 (no table needed): id = key = the name
static bool parse(const char *spec, SyshostWarpPoint *out) {
    const char *st = spec ? strcasestr(spec, "/Stage") : NULL, *sp = spec ? strcasestr(spec, "/Step") : NULL;
    if (!st || !sp || atoi(st + 6) < 1 || atoi(sp + 5) != 1 || strlen(spec) >= 48) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", spec);
    snprintf(out->kind, sizeof out->kind, "stage");
    snprintf(out->key, sizeof out->key, "%s", spec);
    return true;
}
// the four sequence calls (main build fa24ea3c3a512c07 only: the entry inits the backend only for .rt.builds)
static const NxrtHookSite k_sites[] = {
    {.build_tag = GAME_BATEAU, .offset = K_TITLE_END, .fn = title_scene_end, .orig = &g_orig_tend, .name = "title scene end"},
    {.build_tag = GAME_BATEAU, .offset = K_STEP_SCENE, .fn = step_create_scene, .orig = &g_orig_scene, .name = "step create scene"},
    {.build_tag = GAME_BATEAU, .offset = K_WMAP_NEXT, .fn = wmap_next, .orig = &g_orig_wmap, .name = "world map next"},
    {.build_tag = GAME_BATEAU, .offset = K_LVMAP_NEXT, .fn = lvmap_next, .orig = &g_orig_lvmap, .name = "level next"},
};
static bool install(void) {   // (kernel ready: the main is loaded and relocated, no guest code ran yet)
    return nxrt_hook_sites(k_sites, sizeof k_sites / sizeof k_sites[0], "bateau warp") > 0;
}
static const uint8_t k_main_build[8] = {0xfa, 0x24, 0xea, 0x3c, 0x3a, 0x51, 0x2c, 0x07};
const SyshostWarpBackend bateau_warp_backend = {.name = "bateau-step", .install = install, .parse = parse,
                                                .builds = &k_main_build, .nbuilds = 1};
