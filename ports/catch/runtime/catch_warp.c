// catch: the level select of Let's Go, Eevee! 1.0.0 on sys-host's warp front end (syshost_warp.h: env, arming, the arrival
// hold and the lines are the library's; the table is runtime/warps.tsv). Off unless CATCH_WARP / CATCH_ROUTE is set or a
// player picks a Level select row.
// A point is "<area>:<zone>:<x>:<y>:<z>": the game's own area (a field model set, e.g. area02 = the outdoor maps around
// the home town) and zone (e.g. town001) names and the arrival point. The request is the game's own map change: the core every scripted door and warp of the
// game goes through (the script command MapChangeCore_ calls it; the new-game start calls it with the bedroom), given the
// area (a name reference), the zone (the FNV-1a 64 hash of its name, as the game keys zones) and the arrival position.
// The arrival points are the game's own, written by hand in warps.tsv: the destination list the game ships in its RomFS
// (bin/field/param/debug/area_zone_name_table.bin: per area, each zone's hash and arrival point; the game's own calls use
// the same points, e.g. the bedroom's in the new-game start).
// When: once the field runs (the first RomFS read under bin/field/model/) and the player has been free to move for 20
// frames in a row (the game's player-control byte); from the menu that is the next free moment in play.
// Arrival: the game's current zone (the getter behind the script command PlayerGetZoneID, read as its pointer path)
// equals the point's zone after the change began (the player locked, or the zone left), then the library's controllable hold on the
// player-control byte. The scene name is the zone name.
// Probes (x86 12-14, research/baseline38-catch-20261214.md; request and zone path 12-15, research/play-tables-g7-20261215.md):
//  - field: the first RomFS read under bin/field/model/ (seen by NxgluePort.gamedata.romfs_file).
//  - control: a main global points to the player-control object; its byte +0x350 is non-zero while the player is free.
// Hand-written main-relative offsets of build 0a3f0d21e67dad80 (1.0.0, our own analysis); another main: no warp.
// Cold path: a few reads per presented frame while a warp is armed; one guest call per request. SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nxglue_port.h"
#include "hle.h"
#include "syshost_warp.h"
#include "nxglue_rt_hooks.h"

enum : uint64_t {
    K_CTRL_OBJ = 0x160dbe8,   // the player-control object pointer (null before the game makes it)
    K_CTRL_FREE = 0x350,      // u8 in it: non-zero while the player is free to move
    K_MAP_CHANGE = 0x28fb70,  // the map change core (field, bool, const AreaRef *, u64 zone, const float pos[4], int mode,
                              // bool, bool; x8: a handle the caller releases)
    K_FIELD_G = 0x15faab8,    // GOT slot: the global whose object +0x68 is the field the change runs on
    K_FIELD_O = 0x68,
    K_ZONE_G = 0x15fad08,     // GOT slot: the global of the zone path: [[[[*slot] + 0x98] + 0xb8] (count u32 +0x378,
    K_ZONE_O1 = 0x98, K_ZONE_O2 = 0xb8, K_ZONE_N = 0x378, K_ZONE_A = 0x328, K_ZONE_H = 0x3c0,   // array +0x328)[0] + 0x3c0
    K_MODE = 2,               // the mode the game's own direct calls with an explicit position use
};
enum { K_FREE_SPELL = 20 };

static bool peek64(uint64_t a, uint64_t *v) { return a && nxrt_guest_peek(a, v, 8); }
static bool player_free(void) {
    uint64_t o = 0;
    uint8_t b = 0;
    return peek64(MAIN_BASE + K_CTRL_OBJ, &o) && o && nxrt_guest_peek(o + K_CTRL_FREE, &b, 1) && b;
}
static uint64_t cur_zone(void) {   // 0 = none (no field yet, or mid-change)
    uint64_t a = 0, b = 0, c = 0, d = 0, e = 0, z = 0;
    uint32_t n = 0;
    if (!peek64(MAIN_BASE + K_ZONE_G, &a) || !peek64(a, &b) || !peek64(b + K_ZONE_O1, &c) || !peek64(c + K_ZONE_O2, &d))
        return 0;
    if (!nxrt_guest_peek(d + K_ZONE_N, &n, 4) || !n || !peek64(d + K_ZONE_A, &e) || !peek64(e + K_ZONE_H, &z)) return 0;
    return z;
}
static uint64_t fnv1a64(const char *s) {
    uint64_t h = 0xcbf29ce484222645ull;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}

// ---- the request and the arrival
static atomic_bool g_field;   // (set on a guest thread, read on the game tick)
static int g_spell;
static uint64_t g_target, g_last_zone, g_from;
static bool g_locked, g_started;
static char g_area[32], g_zone[32];
static struct { uint64_t hash, name, len, obj; } g_ref __attribute__((aligned(16)));   // the game's area reference
static float g_pos[4] __attribute__((aligned(16)));
static uint64_t g_ret[4] __attribute__((aligned(16)));                                // (the core's handle, x8)
RT_ON_RESET(catch_warp_reset) { atomic_store(&g_field, false), g_spell = 0, g_target = g_last_zone = g_from = 0, g_locked = g_started = false; }

void catch_warp_romfs(const char *path) {   // (port.c .gamedata.romfs_file: any guest thread)
    if (path && !strncmp(path, "bin/field/model/", 16)) atomic_store(&g_field, true);
}

static bool request(Cpu *c, const SyshostWarpPoint *p) {
    const char *zone = g_zone;
    if (sscanf(p->key, "%31[a-z0-9_]:%31[a-z0-9_]:%f:%f:%f", g_area, g_zone, &g_pos[0], &g_pos[1], &g_pos[2]) != 5) return false;
    uint64_t a = 0, b = 0, field = 0;
    if (!peek64(MAIN_BASE + K_FIELD_G, &a) || !peek64(a, &b) || !peek64(b + K_FIELD_O, &field) || !field) return false;
    g_pos[3] = 0.0f;
    g_ref.hash = fnv1a64(g_area), g_ref.name = (uint64_t)(uintptr_t)g_area, g_ref.len = strlen(g_area), g_ref.obj = 0;
    memset(g_ret, 0, sizeof g_ret);
    g_target = fnv1a64(zone), g_locked = g_started = false, g_from = g_last_zone = cur_zone();
    uint64_t x8 = c->x[8];
    c->x[8] = (uint64_t)(uintptr_t)g_ret;
    nxrt_guest_call(c, MAIN_BASE + K_MAP_CHANGE, 8,
                    (const uint64_t[]){field, 0, (uint64_t)(uintptr_t)&g_ref, g_target, (uint64_t)(uintptr_t)g_pos, K_MODE, 1, 0});
    c->x[8] = x8;
    uint64_t h = g_ret[0], vt = 0, rel = 0;
    if (h && peek64(h + 72, &vt) && peek64(vt + 24, &rel) && rel)   // (drop the handle the way the game's callers do)
        nxrt_guest_call(c, rel, 1, (const uint64_t[]){h + 72});
    syshost_warp_log("[warp] catch: map change %s:%s at (%.0f, %.0f, %.0f) from zone %016llx\n", g_area, zone, g_pos[0],
                     g_pos[1], g_pos[2], (unsigned long long)g_last_zone);
    syshost_warp_requested(p, "the game's map change (the core of the script command MapChangeCore_)");
    return true;
}

void catch_warp_tick(void *cpu, uint64_t frame) {   // (port.c .on_game_tick: the game thread, once per presented frame)
    if (!syshost_warp_active() || !atomic_load(&g_field)) return;
    bool free_now = player_free();
    if (syshost_warp_arrival_pending()) {
        uint64_t z = cur_zone();
        if (z != g_last_zone)
            syshost_warp_log("[warp] catch: zone %016llx -> %016llx frame=%llu\n", (unsigned long long)g_last_zone,
                             (unsigned long long)z, (unsigned long long)frame);
        g_last_zone = z, g_locked |= !free_now || z != g_from;   // (the change has begun: the player locked or the zone left)
        if (!g_started && g_locked && z == g_target) g_started = true, syshost_warp_scene_started(g_zone);
        if (g_started) syshost_warp_controllable(free_now);
        return;
    }
    g_spell = free_now ? g_spell + 1 : 0;
    if (g_spell < K_FREE_SPELL) return;
    const SyshostWarpPoint *p = syshost_warp_due();
    if (p && request((Cpu *)cpu, p)) g_spell = 0;
}

// a point is "<area>:<zone>:<x>:<y>:<z>" (the game's own area and zone names and the arrival point its destination list
// gives for that zone; the table's point column): id = the spec, scene = the zone
static bool parse(const char *spec, SyshostWarpPoint *out) {
    char area[32], zone[32], end;
    float x, y, z;
    if (!spec || strlen(spec) >= sizeof out->key ||
        sscanf(spec, "%31[a-z0-9_]:%31[a-z0-9_]:%f:%f:%f%c", area, zone, &x, &y, &z, &end) != 5)
        return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s:%s", area, zone);
    snprintf(out->kind, sizeof out->kind, "zone");
    snprintf(out->name, sizeof out->name, "%s", zone);
    snprintf(out->key, sizeof out->key, "%s", spec);
    return true;
}
static bool install(void) { return true; }   // (no hooks: the request and the probes run on the game tick)
static const uint8_t k_main_build[8] = {0x0a, 0x3f, 0x0d, 0x21, 0xe6, 0x7d, 0xad, 0x80};
const SyshostWarpBackend catch_warp_backend = {.name = "catch-zone", .install = install, .parse = parse,
                                               .builds = &k_main_build, .nbuilds = 1};

// ---- the Cheats rows' anchor (runtime/values.tsv anchor.status): the player's status object, the one the game's script
// commands GetPocketMoney_ / AddPocketMoney_ use (money u32 at +0x58, the game caps it at 9999999):
// [[[[*slot] + 0x98] + 0x58] + 0x90] with the zone path's slot. 0 = not made yet (the row skips the frame).
uint64_t catch_values_anchor(void *ctx, const char *name) {
    (void)ctx;
    uint64_t a = 0, b = 0, c = 0, d = 0, e = 0;
    if (!name || strcmp(name, "status")) return 0;
    if (!peek64(MAIN_BASE + K_ZONE_G, &a) || !peek64(a, &b) || !peek64(b + K_ZONE_O1, &c) || !peek64(c + 0x58, &d) ||
        !peek64(d + 0x90, &e))
        return 0;
    return e;
}
