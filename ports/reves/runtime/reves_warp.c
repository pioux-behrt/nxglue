// reves: dev warps for Link's Awakening on sys-host's warp front end (syshost_warp.h: env, arming, retry, arrival lines
// are the library's). Off unless REVES_WARP / REVES_ROUTE is set. Hand-written offsets of main ae16f71e002af8cb only.
//
// How the game changes level (LAS Recomp's runtime/hle/warp.c, Peiikai, MIT, re-implemented): the event action
// GameControl.RequestLevelJump only fills a level-jump request (level name at +0xa8, its length at +0xe8, the spawn
// point "locator" at +0xf0, its length at +0x130); main+0x81ba80 performs a pending request. We build one on the HLE
// heap and hand it over from the game's main thread (the library game tick, port.c .on_game_tick), once a file is in play (the
// game manager's player slot is null on the title / file screens and while a level loads).
// With no file in play the warp first starts a fresh file through the game's own new-file path (no save on disk, no
// input): Title update -> the Title's own request for the file screen; the file screen's key wait -> LoadEnd (state
// 13), skipping Load (12, the disk read). The game then loads the new file's start (Marin and Tarin's house) and the
// tick jumps from there (reves-loadfile 12-01, found by disassembly).
// Points: `Level/Locator` (Field/Field_11C), a local warp table id (key column = Level/Locator), or `bench`
// (Mabe Village, outside Marin and Tarin's house: the A/B field spot). A jump into the level Link is already in goes
// via an interior first (the game keeps the level and nothing proves the arrival otherwise).
// Arrival (the library's line "[warp] arrived <level> controllable frame=N"): Link's own state reads "free to act"
// (standing / walking) in the target level, held the library's 120 frames.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "hle.h"
#include "syshost_warp.h"
#include "gfxhost_camera.h"
#include "nxglue_rt.h"
#include "reves.h"

#define GAME_MANAGER    (MAIN_BASE + 0x1c97188)   // game manager*: player slot at +0x4b8 (null outside play)
#define PLAYER_STATUS   (MAIN_BASE + 0x1cc1368)   // PlayerStatus*: the current level name at +0
#define PROCESS_REQUEST (MAIN_BASE + 0x81ba80)    // performs a pending level-jump request (x0 = request)
#define SAVE_KEY_ITEMS  (MAIN_BASE + 0x1cbb220 + 0x556c)  // live save, key items (bit 0 = Flippers)
#define TITLE_UPDATE    (MAIN_BASE + 0x87bde0)    // Title scene update (vtable slot 4, once a frame)
#define ROOT_REQUEST    (MAIN_BASE + 0x87b780)    // Root scene request (x0 = Root, w1 = scene: 2 FileSelector, w2)
#define DS_KEYWAIT_EXEC (MAIN_BASE + 0xe61040)    // data select: state 2 DataSelectKeyWait exec (x0 = data select)
#define DS_LOADEND_EXEC (MAIN_BASE + 0xe63c80)    // data select: state 13 LoadEnd exec
#define DS_SET_STATE    (MAIN_BASE + 0xe60b90)    // state machine change (x0 = data select + 0x80, w1 = state)
#define DS_LOADEND      13
#define START_POS_OWNER (MAIN_BASE + 0x1cc1828)   // object*: the start position buffer* at +0x6168
#define SETTLE_IN       300   // frames in play before a request (one ~60 frames after a save came up was dropped)
#define VIA_SETTLE      120   // frames in the via interior before the second jump
#define BENCH_LEVEL     "Field"
#define BENCH_LOCATOR   "Field_11C"



static bool g_play;
static uint64_t g_player, g_play_since, g_req, g_title_obj;
static char g_hop_lvl[64], g_hop_loc[64];   // the second jump of a via-hop, pending
static char g_level[64];                    // the level PlayerStatus named at the last scene start
static char g_target[64];                   // the requested level (the arrival probe's)
static GuestFn g_title_orig, g_keywait_orig, g_loadend_orig;
static int g_nf;                            // new-file steps: 1 file screen asked, 2 LoadEnd asked, 3 start seen
RT_ON_RESET(reves_warp_reset) { g_nf = 0, g_play = false, g_player = 0, g_req = 0, g_hop_lvl[0] = 0, g_level[0] = 0, g_target[0] = 0; }

static uint64_t player_slot(void) {
    uint64_t gm = LD64(GAME_MANAGER);
    return gm ? LD64(gm + 0x4b8) : 0;
}
// Link's player component (entity [gm+0x4a8], object [entity+0x88], component [object+0x618]): the request processor
// uses it unchecked (null+0x3f8 crash during the game's own area change, LAS finding): no request without it
static bool player_component_missing(void) {
    uint64_t gm = LD64(GAME_MANAGER), e = gm ? LD64(gm + 0x4a8) : 0, o = e ? LD64(e + 0x88) : 0;
    return !o || !LD64(o + 0x618);
}
// Link's state (the actor in the player slot, +0x4ed; LAS Recomp weather.c, Peiikai, MIT): 0 = standing / walking;
// -1: no live Link (his own weak pointer at +8 must point back at him)
static int link_state(void) {
    uint64_t l = player_slot();
    return l && LD64(l + 8) == l ? LD8(l + 0x4ed) : -1;
}
static const char *level_now(void) {
    uint64_t ps = LD64(PLAYER_STATUS);
    return ps ? (const char *)(uintptr_t)ps : "";
}

// Manbo's Mambo arrival points throw when jumped to directly: a plain start of the same screen instead. Spawn points
// that come up out of deep water throw without the Flippers. (Both found by LAS Recomp, 2026-10-09.)
static const char *const k_manbo[][3] = {
    {"Field", "Warp_TalTalMtWest", "Field_02D"},       {"Field", "Warp_TalTalMtEastEast", "Field_02P_a"},
    {"Field", "Warp_MambogaPond", "Field_05F"},        {"Field", "Warp_MarthasBayWest", "Field_15H"},
    {"Lv01TailCave", "OcarinaWarpPoint", "Lv01TailCave_08D"},     {"Lv02BottleGrotto", "OcarinaWarpPoint", "Lv02BottleGrotto_08C"},
    {"Lv03KeyCavern", "OcarinaWarpPoint", "Lv03KeyCavern_08B"},   {"Lv04AnglersTunnel", "OcarinaWarpPoint", "Lv04AnglersTunnel_08D"},
    {"Lv05CatfishsMaw", "OcarinaWarpPoint", "Lv05CatfishsMaw_08H"}, {"Lv06FaceShrine", "OcarinaWarpPoint", "Lv06FaceShrine_08D"},
    {"Lv07EagleTower", "OcarinaWarpPoint", "Lv07EagleTower_08B_a"}, {"Lv08TurtleRock", "OcarinaWarpPoint", "Lv08TurtleRock_08D_b"},
    {"Lv09WindFishsEgg", "OcarinaWarpPoint", "Lv09WindFishsEgg_08D"}, {"Lv10ClothesDungeon", "OcarinaWarpPoint", "Lv10ClothesDungeon_08C"},
};
static const char *blocked(const char *locator) {
    if (!strcmp(locator, "Warp_DanpeiHouse") || !strcmp(locator, "Warp_ShellHouseEast")) return "a Manbo point with no plain start";
    static const char *const swim[] = {"Field_03O", "Field_15K", "Field_03K", "EagleTowerExit_01A_b", "FishingBoat_01A", "MamboCave_01A"};
    for (size_t i = 0; i < sizeof swim / sizeof swim[0]; i++)
        if (!strcmp(locator, swim[i]) && !(LD32(SAVE_KEY_ITEMS) & 1)) return "Link comes up out of deep water: needs the Flippers";
    return NULL;
}

static bool parse(const char *spec, SyshostWarpPoint *out) {
    bool bench = !strcmp(spec, "bench");
    if (bench) spec = BENCH_LEVEL "/" BENCH_LOCATOR;
    const char *slash = strchr(spec, '/');
    if (!slash || slash == spec || !slash[1] || (size_t)(slash - spec) >= sizeof out->name || strlen(slash + 1) >= 64) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", bench ? "bench" : spec);
    snprintf(out->kind, sizeof out->kind, "%s", bench ? "bench" : "raw");
    snprintf(out->name, sizeof out->name, "%.*s", (int)(slash - spec), spec);
    snprintf(out->key, sizeof out->key, "%s", spec);
    return true;
}
// the point's level and locator: key "Level/Locator" (parse, or the table's key column); no key = its name
static bool point_target(const SyshostWarpPoint *p, char *lvl, char *loc) {
    const char *k = p->key[0] ? p->key : p->name, *slash = strchr(k, '/');
    if (!slash || slash - k >= 64 || strlen(slash + 1) >= 64) return false;
    snprintf(lvl, 64, "%.*s", (int)(slash - k), k);
    snprintf(loc, 64, "%s", slash + 1);
    for (size_t i = 0; i < sizeof k_manbo / sizeof k_manbo[0]; i++)
        if (!strcmp(lvl, k_manbo[i][0]) && !strcmp(loc, k_manbo[i][1])) {
            syshost_warp_log("[warp] %s / %s is a Manbo arrival point: using %s\n", lvl, loc, k_manbo[i][2]);
            snprintf(loc, 64, "%s", k_manbo[i][2]);
            break;
        }
    return true;
}

static void call_saved(Cpu *c, uint64_t fn, uint64_t x0, uint64_t x1, uint64_t x2) {
    uint64_t saved[31], sp = c->sp, pc = c->pc;
    memcpy(saved, c->x, sizeof saved);
    c->x[0] = x0, c->x[1] = x1, c->x[2] = x2;
    guest_call(c, fn);
    memcpy(c->x, saved, sizeof saved);
    c->sp = sp, c->pc = pc;
}
static void jump(Cpu *c, const char *lvl, const char *loc) {
    if (!g_req) g_req = (uint64_t)(uintptr_t)hle_alloc(0x200);
    uint64_t r = g_req;
    size_t ll = strlen(lvl), lc = strlen(loc);
    memset((void *)(uintptr_t)r, 0, 0x200);
    memcpy((void *)(uintptr_t)(r + 0xa8), lvl, ll + 1), ST64(r + 0xe8, ll);
    memcpy((void *)(uintptr_t)(r + 0xf0), loc, lc + 1), ST64(r + 0x130, lc);
    call_saved(c, PROCESS_REQUEST, r, 0, 0);
}

static void request(Cpu *c, const SyshostWarpPoint *p) {
    char lvl[64], loc[64], how[200];
    if (!point_target(p, lvl, loc)) { syshost_warp_failed(p, "no Level/Locator key"); return; }
    const char *why = blocked(loc);
    if (why) { syshost_warp_failed(p, why); return; }
    const char *now = level_now();
    snprintf(g_target, sizeof g_target, "%s", lvl);
    if (!strcmp(lvl, now)) {  // same level: via an interior (the Mabe Village library; the dog house from the library)
        bool alt = !strcmp(lvl, "Library");
        const char *vl = alt ? "DogHouse" : "Library", *vc = alt ? "DogHouse_01A" : "Library_01A";
        snprintf(g_hop_lvl, sizeof g_hop_lvl, "%s", lvl), snprintf(g_hop_loc, sizeof g_hop_loc, "%s", loc);
        snprintf(how, sizeof how, "level jump to %s / %s from %s, via %s / %s (same level)", lvl, loc, now, vl, vc);
        syshost_warp_requested(p, how);
        syshost_warp_arrival_name(lvl);
        jump(c, vl, vc);
        return;
    }
    g_hop_lvl[0] = 0;
    snprintf(how, sizeof how, "level jump to %s / %s from %s", lvl, loc, now);
    syshost_warp_requested(p, how);
    syshost_warp_arrival_name(lvl);
    jump(c, lvl, loc);
}

void reves_warp_tick(void *cpu, uint64_t frame) {   // (.on_game_tick: game thread, once per presented frame)
    Cpu *c = cpu;
    if (!syshost_warp_active()) return;
    uint64_t pl = player_slot(), f = frame;
    bool play = pl != 0;
    const char *lvl = play ? level_now() : "";
    // a level came up (a save loaded, or a jump / door finished loading); the player slot may stay the same across a
    // level change, so the level PlayerStatus names counts too
    if (play && lvl[0] && (!g_play || pl != g_player || strcmp(lvl, g_level))) {
        if (g_level[0] && strcmp(lvl, g_level))
            LOG("[scene] level change: %s -> %s at frame %llu (game PlayerStatus)\n", g_level, lvl, (unsigned long long)f);
        snprintf(g_level, sizeof g_level, "%s", lvl);
        if (!g_hop_lvl[0] || !strcmp(lvl, g_hop_lvl)) syshost_warp_scene_started(lvl);   // (not the via interior)
        g_play_since = f;
    }
    g_play = play, g_player = pl;
    if (!play || player_component_missing()) return;
    if (syshost_warp_arrival_pending())
        syshost_warp_controllable(!g_hop_lvl[0] && !strcmp(lvl, g_target) && link_state() == 0);
    if (g_hop_lvl[0] && strcmp(lvl, g_hop_lvl) && f >= g_play_since + VIA_SETTLE) {  // in the interior: on to the target
        syshost_warp_log("[warp] via-hop: in %s, jumping on to %s / %s\n", lvl, g_hop_lvl, g_hop_loc);
        char tl[64], tc[64];
        snprintf(tl, sizeof tl, "%s", g_hop_lvl), snprintf(tc, sizeof tc, "%s", g_hop_loc);
        g_hop_lvl[0] = 0;
        jump(c, tl, tc);
        g_play_since = f;  // (no other request until the target came up)
        return;
    }
    if (f < g_play_since + SETTLE_IN) return;
    const SyshostWarpPoint *p = syshost_warp_due();
    if (p) request(c, p);
}

// ---- the new-file start (no file in play yet)
static void title_update(Cpu *c) {
    g_title_obj = c->x[0];
    g_title_orig(c);
    if (g_nf || player_slot() || !syshost_warp_due()) return;
    uint64_t gm = LD64(GAME_MANAGER), root = gm ? LD64(gm + 0x4a8) : 0;
    // the title screen itself, waiting for a button (Title +0x81 == 1, after the opening movie): a request during its
    // set-up crashed the game (svcBreak, frame 6, reves-loadfile d6)
    if (!root || LD8(g_title_obj + 0x81) != 1) return;
    syshost_warp_log("[warp] new file: title -> file screen (the title's own request) at frame %llu\n",
                     (unsigned long long)gfxhost_present_count());
    g_nf = 1;
    call_saved(c, ROOT_REQUEST, root, 2, 1);
}
static void keywait_exec(Cpu *c) {
    uint64_t ds = c->x[0];
    g_keywait_orig(c);
    if (g_nf != 1) return;
    syshost_warp_log("[warp] new file: file screen key wait -> LoadEnd (fresh file in memory, no disk read) at frame %llu\n",
                     (unsigned long long)gfxhost_present_count());
    g_nf = 2;
    call_saved(c, DS_SET_STATE, ds + 0x80, DS_LOADEND, 0);
}
static void loadend_exec(Cpu *c) {
    g_loadend_orig(c);
    uint64_t o = LD64(START_POS_OWNER), b = o ? LD64(o + 0x6168) : 0;
    if (g_nf != 2 || !b) return;
    g_nf = 3;
    syshost_warp_log("[warp] new file: start position %.63s / %.63s (the game's own) at frame %llu\n", (const char *)(uintptr_t)b,
                     (const char *)(uintptr_t)(b + 0x40), (unsigned long long)gfxhost_present_count());
}

static bool install(void) {
    g_title_orig = dispatch_lookup(TITLE_UPDATE), g_keywait_orig = dispatch_lookup(DS_KEYWAIT_EXEC), g_loadend_orig = dispatch_lookup(DS_LOADEND_EXEC);
    if (!g_title_orig || !g_keywait_orig || !g_loadend_orig) { syshost_warp_log("[warp] new-file hooks: guest functions not found\n"); return false; }
    hle_override(TITLE_UPDATE, title_update, "warp: title update (new file)");
    hle_override(DS_KEYWAIT_EXEC, keywait_exec, "warp: data select key wait (new file)");
    hle_override(DS_LOADEND_EXEC, loadend_exec, "warp: data select LoadEnd (new file start)");
    return true;
}
// the port table's .warp.backend: the library inits the front end at kernel ready (the main is loaded, no guest code ran
// yet) when the loaded main is one of .rt.builds
const SyshostWarpBackend reves_warp_backend = {.name = "la-level-jump", .install = install, .parse = parse};
