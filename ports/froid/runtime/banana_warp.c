// froid dev warp points: the backend of sys-host's warp front end (syshost_warp.h, docs/WARP.md there). Off unless
// BANANA_WARP / BANANA_ROUTE / BANANA_ROUTE_SCENE / BANANA_WARP_LIST / BANANA_LOG_LEVELS is set.
//   BANANA_WARP=<level>: a NEW game starts in that level instead of 1-1 (A/B benches go straight to gameplay). <level> =
//   a level name of the game's own level list (the universe info, UINF resources of MiscData.pak, read from the player's
//   own RomFS), whole or a unique part ("l02_mangrove_dixie"), or its 32-hex id; or an id of the local warp table
//   (<data root>/warp/warp-table.tsv, BANANA_WARP_TABLE; never committed). BANANA_WARP_LIST=1 lists the levels.
// Level swap: every game mode that plays a level starts in NGameModeSetup::setup_primary_gamemode(CGameState&,
// CObjectId const&) (direct calls only): its body is kept (runtime/hle_symbols.txt + runtime/hle_keep.txt) and a hook
// row fills the slot; when a warp is due the level id the game passes (x1) is overwritten.
// Entry, no input (owner 11-29): CProductionFrontEnd::EnteredTitleScreen marks the title; 300 frames later, from the
// front end's own per-frame TimerTick, the warp calls the title menu's own CProductionFrontEnd::NewSaveGame(slot 1,
// original mode) and, once the save manager is back in its state (or 600 frames), InitGameTransition (the menu's
// "start the game"). A scratch save only: slot 1 is written as a new game.
// Arrival = the player in control, game-sourced: CPlayerController::PreOwnerThink (once per frame per controller) asks
// the game's own const predicate CPlayerController::AllowInput(CStateManager const&); the library's controllable hold
// (syshost_warp_controllable, 120 frames) prints "[warp] arrived <level> controllable frame=N".
// Scene start = CPlayerActorGOC::AreaLoaded, named by the game state's current world (CGameState +0x4).
// Fixed offsets (game state +0x4, front end +2456): the entry's build gate (port.c port_builds: warps only on 1.0.2).
// The entry runs syshost_warp_init (NxgluePort.warp); WARP_LIST / LOG_LEVELS are this backend's own extras. Cold path.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nxglue_port.h"
#include "nxglue_rt_bridge.h"
#include "syshost_warp.h"
#include "gfxhost_camera.h"
#include "hle.h"
#include "nxglue_rt_hooks.h"
#include "banana.h"

uint64_t loader_find_symbol(const char *name);
extern const char *g_romfs_dir;          // (core/port: <game folder>/romfs)

#define SYM_AREA_LOADED "_ZN15CPlayerActorGOC10AreaLoadedER13CStateManager"
#define FE_FLASH_ARGS "EPK19IFlashMovieInstanceRN4rstl6vectorI11CFlashValueNS3_17rmemory_allocatorEEE"
#define SYM_TITLE "_ZN19CProductionFrontEnd18EnteredTitleScreen" FE_FLASH_ARGS
#define SYM_NEW_SAVE "_ZN19CProductionFrontEnd11NewSaveGame" FE_FLASH_ARGS
#define SYM_INIT_GAME "_ZN19CProductionFrontEnd18InitGameTransition" FE_FLASH_ARGS
#define SYM_TIMER_TICK "_ZN19CProductionFrontEnd9TimerTickEf"
#define SYM_PRE_THINK "_ZN17CPlayerController13PreOwnerThinkER13CStateManagerf"
#define SYM_ALLOW_INPUT "_ZNK17CPlayerController10AllowInputERK13CStateManager"
#define FE_SAVE_MGR 2456    // CProductionFrontEnd: the save game manager (pointer; its state, u32, at +0)
#define ENTRY_FRAMES 300    // title entered -> new game
#define ENTRY_SAVE_WAIT 600 // new game -> start, at most (the save manager's state back to where it was)
#define GS_WORLD 0x4        // CGameState: the current world (level) id, CObjectId (16 bytes): GetCurrentWorldId()

// ---- the game's level list (universe info, UINF resources of MiscData.pak), read from the player's RomFS
typedef struct { char name[48]; uint8_t id[16]; } Level;  // id: the file's bytes (canonical GUID order)
static Level g_lv[160];
static int g_nlv = -1;

static uint32_t be32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static bool lvname_ok(const uint8_t *s, uint32_t n) {  // l01_mangrove_diddy, b00_alps_owl
    if (n < 5 || n >= sizeof g_lv[0].name || (s[0] != 'l' && s[0] != 'b') || s[3] != '_') return false;
    for (uint32_t i = 0; i < n; i++)
        if (!(s[i] == '_' || (s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z'))) return false;
    return true;
}
static void levels_load(void) {
    if (g_nlv >= 0) return;
    g_nlv = 0;
    // the game folder's RomFS through the library (extracted romfs/ or a gamedata.src image), base layer only
    char game[1024], note[256] = "", why[256] = "";
    snprintf(game, sizeof game, "%s", g_romfs_dir ? g_romfs_dir : "romfs");
    char *sl = strrchr(game, '/');
    if (sl) *sl = 0; else snprintf(game, sizeof game, ".");
    SyshostRomfs *r = nxrt_bridge_gamedata_open(game, "BANANA", 0, note, sizeof note, why, sizeof why);
    SyshostRomfsFile f;
    int64_t i = r ? syshost_romfs_find(r, "MiscData.pak") : -1;
    if (i < 0 || syshost_romfs_file(r, (uint32_t)i, &f)) {
        syshost_warp_log("[warp] froid: no MiscData.pak in %s (%s): no level list\n", game, r ? "not in the RomFS" : why);
        if (r) syshost_romfs_close(r);
        return;
    }
    static uint8_t hdr[65536];
    int64_t n = syshost_romfs_read(r, hdr, sizeof hdr < f.size ? sizeof hdr : f.size, f.start);
    const uint8_t *adir = NULL;
    for (int64_t k = 0; k + 0x1c < n && !adir; k++) if (!memcmp(hdr + k, "ADIR", 4)) adir = hdr + k;
    uint32_t cnt = adir ? be32(adir + 0x18) : 0;
    for (uint32_t k = 0; k < cnt && (adir - hdr) + 0x1c + (int64_t)(k + 1) * 36 <= n; k++) {
        const uint8_t *e = adir + 0x1c + k * 36;
        if (memcmp(e, "UINF", 4)) continue;
        uint64_t off = be64(e + 20), sz = be64(e + 28);
        if (sz < 32 || sz > (1u << 20) || off + sz > f.size) continue;
        uint8_t *u = malloc(sz);
        if (!u || syshost_romfs_read(r, u, sz, f.start + off) != (int64_t)sz) { free(u); continue; }
        // an entry: <GUID 16 bytes> <u32 BE length> <name>; the names are the levels' (and bosses') pak names
        for (uint64_t j = 20; j + 4 < sz && g_nlv < (int)(sizeof g_lv / sizeof g_lv[0]); j++) {
            uint32_t len = be32(u + j);
            if (len < 5 || len > 47 || j + 4 + len > sz || !lvname_ok(u + j + 4, len)) continue;
            bool dup = false;
            for (int m = 0; m < g_nlv; m++) dup |= strlen(g_lv[m].name) == len && !memcmp(g_lv[m].name, u + j + 4, len);
            if (!dup) {
                memcpy(g_lv[g_nlv].name, u + j + 4, len), g_lv[g_nlv].name[len] = 0;
                memcpy(g_lv[g_nlv].id, u + j - 16, 16);
                g_nlv++;
            }
            j += 3 + len;
        }
        free(u);
    }
    syshost_romfs_close(r);
    syshost_warp_log("[warp] froid: %d levels in the universe info\n", g_nlv);
}
// CGuid in memory (CGuid::CGuid(CInputStream&) reads Data1/2/3 big-endian into native ints, Data4 as bytes)
static void id_to_mem(const uint8_t f[16], uint8_t m[16]) {
    m[0] = f[3], m[1] = f[2], m[2] = f[1], m[3] = f[0], m[4] = f[5], m[5] = f[4], m[6] = f[7], m[7] = f[6];
    memcpy(m + 8, f + 8, 8);
}
static const Level *level_by_mem(const uint8_t m[16]) {
    uint8_t x[16];
    for (int i = 0; i < g_nlv; i++) { id_to_mem(g_lv[i].id, x); if (!memcmp(x, m, 16)) return &g_lv[i]; }
    return NULL;
}
static void hex16(const uint8_t b[16], char out[33]) {
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", b[i]);
}
static bool unhex16(const char *s, uint8_t b[16]) {
    if (strlen(s) != 32) return false;
    for (int i = 0; i < 16; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return false; b[i] = (uint8_t)v; }
    return true;
}
static const Level *level_find(const char *spec, char *why, size_t nwhy) {
    levels_load();
    uint8_t id[16];
    if (unhex16(spec, id)) { for (int i = 0; i < g_nlv; i++) if (!memcmp(g_lv[i].id, id, 16)) return &g_lv[i]; }
    const Level *hit = NULL;
    int nhit = 0;
    for (int i = 0; i < g_nlv; i++) {
        if (!strcmp(g_lv[i].name, spec)) return &g_lv[i];
        if (strstr(g_lv[i].name, spec)) hit = &g_lv[i], nhit++;
    }
    if (nhit == 1) return hit;
    snprintf(why, nwhy, nhit ? "\"%s\" names %d levels" : "no level \"%s\" in the universe info", spec, nhit);
    return NULL;
}
static void level_name(const uint8_t m[16], char *out, size_t n) {
    const Level *l = level_by_mem(m);
    char hx[33];
    hex16(m, hx);
    snprintf(out, n, "%s", l ? l->name : hx);
}

// ---- hooks
static GuestFn g_area_loaded, g_title, g_timer_tick, g_pre_think;
static uint64_t a_new_save, a_init_game, a_allow_input;
static bool g_on, g_log_levels;
static uint64_t g_gs;          // the game state the last game mode was set up with
static const Level *g_target;  // the level the last warp asked for (arrival: the player in control there)

// NGameModeSetup::setup_primary_gamemode(CGameState& x0, CObjectId const& x1): the kept body's slot
static void game_mode(Cpu *c, GuestFn body, void *ctx) {
    (void)ctx;
    uint64_t gs = c->x[0];
    uint8_t *id = (uint8_t *)(uintptr_t)c->x[1];
    if (!g_on || !gs || !id) { body(c); return; }
    g_gs = gs;
    char was[48];
    level_name(id, was, sizeof was);
    const SyshostWarpPoint *p = syshost_warp_due();
    if (p) {
        char why[96] = "";
        const Level *to = level_find(p->key[0] ? p->key : p->name[0] ? p->name : p->id, why, sizeof why);
        if (!to) syshost_warp_failed(p, why);
        else {
            id_to_mem(to->id, id);  // (x1 points into the game's own state: the id the body reads)
            g_target = to;
            char how[160];
            snprintf(how, sizeof how, "game mode: level %s instead of %s", to->name, was);
            syshost_warp_requested(p, how);
            syshost_warp_arrival_name(to->name);
        }
    }
    body(c);
    if (g_log_levels || p) {
        char now[48];
        level_name((const uint8_t *)(uintptr_t)(gs + GS_WORLD), now, sizeof now);
        syshost_warp_log("[warp] game mode: level %s asked by the game, current world %s at frame %llu\n", was, now,
                         (unsigned long long)gfxhost_present_count());
    }
}

static void area_loaded(Cpu *c) {   // CPlayerActorGOC::AreaLoaded (vtable only): the player actor entering a level
    static uint8_t last[16];
    static uint64_t last_f;
    uint64_t f = gfxhost_present_count();
    if (g_gs) {
        const uint8_t *cur = (const uint8_t *)(uintptr_t)(g_gs + GS_WORLD);  // the game's own current level
        if (memcmp(cur, last, 16) || f > last_f + 120) {  // (several actors per level start: one line)
            memcpy(last, cur, 16);
            const Level *l = level_by_mem(cur);
            char hx[33];
            hex16(cur, hx);
            syshost_warp_log("[warp] level start: %s (game state current world %s) at frame %llu\n", l ? l->name : "?", hx,
                             (unsigned long long)f);
            syshost_warp_scene_started(l ? l->name : NULL);
        }
        last_f = f;
    } else syshost_warp_scene_started(NULL);
    __attribute__((musttail)) return g_area_loaded(c);
}

// ---- entry: the title menu's own "new game" + "start" calls, no input
static int g_entry;            // 0 wait for the title, 1 title seen, 2 new game asked, 3 start asked
static uint64_t g_fe, g_movie, g_f_title, g_f_new;
static uint32_t g_save_state0;
typedef struct { uint32_t type, pad; uint64_t v; } FlashValue;     // CFlashValue: type in the low 4 bits, value at +8
typedef struct { uint32_t count, cap; uint64_t data; } FlashArgs;  // rstl::vector<CFlashValue>
static FlashValue g_args_v[2] __attribute__((aligned(16)));
static FlashArgs g_args __attribute__((aligned(16)));
static uint8_t g_ret[32] __attribute__((aligned(16)));             // (the callbacks' CFlashValue result, x8)

static uint32_t save_state(uint64_t fe) {
    uint64_t m = *(volatile uint64_t *)(uintptr_t)(fe + FE_SAVE_MGR);
    return m ? *(volatile uint32_t *)(uintptr_t)m : 0xffffffffu;
}
// a Flash callback of the front end (fe, movie, args; the CFlashValue result through x8). Called after the hooked
// function returned (TimerTick is void): x0-x18 + lr come back from nxrt_guest_call, x8 is put back here.
static void fe_call(Cpu *c, uint64_t fn, uint64_t fe, const FlashArgs *a) {
    uint64_t x8 = c->x[8];
    c->x[8] = (uint64_t)(uintptr_t)g_ret;
    nxrt_guest_call(c, fn, 3, (const uint64_t[]){fe, g_movie, (uint64_t)(uintptr_t)a});
    c->x[8] = x8;
}

static void entered_title(Cpu *c) {  // CProductionFrontEnd::EnteredTitleScreen(movie, args): a Flash callback
    if (g_entry == 0 && syshost_warp_due()) {
        g_fe = c->x[0], g_movie = c->x[1], g_f_title = gfxhost_present_count(), g_entry = 1;
        syshost_warp_log("[warp] froid: title entered at frame %llu: new game in %d frames (no input)\n",
                         (unsigned long long)g_f_title, ENTRY_FRAMES);
    }
    __attribute__((musttail)) return g_title(c);
}

static void timer_tick(Cpu *c) {  // CProductionFrontEnd::TimerTick(float): the front end's own per-frame step
    uint64_t fe = c->x[0];
    g_timer_tick(c);
    if (g_entry < 1 || g_entry > 2 || fe != g_fe) return;
    uint64_t f = gfxhost_present_count();
    if (g_entry == 1 && f >= g_f_title + ENTRY_FRAMES) {
        // NewSaveGame(movie, [slot index + 1 (int), Funky mode (bool)]): what the title menu passes for a new game
        g_args_v[0] = (FlashValue){.type = 3, .v = 1};  // slot 1 (index 0)
        g_args_v[1] = (FlashValue){.type = 2, .v = 0};  // original mode
        g_args = (FlashArgs){.count = 2, .cap = 2, .data = (uint64_t)(uintptr_t)g_args_v};
        g_save_state0 = save_state(fe);
        fe_call(c, a_new_save, fe, &g_args);
        g_f_new = f, g_entry = 2;
        syshost_warp_log("[warp] froid: new game (slot 1, original mode) at frame %llu, save manager state %u -> %u\n",
                         (unsigned long long)f, g_save_state0, save_state(fe));
        return;
    }
    if (g_entry == 2) {
        uint32_t s = save_state(fe);
        if (s != g_save_state0 && f < g_f_new + ENTRY_SAVE_WAIT) return;  // (the new save is written first)
        static const FlashArgs none = {0, 0, 0};
        fe_call(c, a_init_game, fe, &none);  // (it reads no argument)
        g_entry = 3;
        syshost_warp_log("[warp] froid: game start at frame %llu (save manager state %u)\n", (unsigned long long)f, s);
    }
}

// ---- arrival: the game's own "player may act" predicate, asked each frame the player controller thinks (after its
// think: PreOwnerThink is void, so its float argument is no longer needed when the predicate runs)
static void pre_think(Cpu *c) {  // CPlayerController::PreOwnerThink(CStateManager&, float)
    uint64_t self = c->x[0], sm = c->x[1];
    g_pre_think(c);
    if (g_target && g_gs && syshost_warp_arrival_pending()) {
        bool ok = nxrt_guest_call(c, a_allow_input, 2, (const uint64_t[]){self, sm}) & 1;
        uint8_t want[16];
        id_to_mem(g_target->id, want);
        syshost_warp_controllable(ok && !memcmp((const void *)(uintptr_t)(g_gs + GS_WORLD), want, 16));
    }
}

static const NxrtHookSite k_sites[] = {
    {.symbol = "_ZN14NGameModeSetup22setup_primary_gamemodeER10CGameStateRK9CObjectId", .hook = game_mode,
     .name = "NGameModeSetup::setup_primary_gamemode (warp)"},   // (the kept body: runtime/hle_keep.txt)
    {.symbol = SYM_AREA_LOADED, .fn = area_loaded, .orig = &g_area_loaded, .name = "CPlayerActorGOC::AreaLoaded (warp)"},
    {.symbol = SYM_TITLE, .fn = entered_title, .orig = &g_title, .name = "CProductionFrontEnd::EnteredTitleScreen (warp entry)"},
    {.symbol = SYM_TIMER_TICK, .fn = timer_tick, .orig = &g_timer_tick, .name = "CProductionFrontEnd::TimerTick (warp entry)"},
    {.symbol = SYM_PRE_THINK, .fn = pre_think, .orig = &g_pre_think, .name = "CPlayerController::PreOwnerThink (warp arrival)"},
};

static bool install(void) {
    if (g_on) return true;
    a_new_save = loader_find_symbol(SYM_NEW_SAVE), a_init_game = loader_find_symbol(SYM_INIT_GAME);
    a_allow_input = loader_find_symbol(SYM_ALLOW_INPUT);
    if (!a_new_save || !a_init_game || !a_allow_input ||
        nxrt_hook_sites(k_sites, sizeof k_sites / sizeof k_sites[0], "warp") != sizeof k_sites / sizeof k_sites[0]) {
        syshost_warp_log("[warp] froid: warp hooks not found on this build\n");
        return false;
    }
    levels_load();
    g_on = true;
    return true;
}

static bool parse(const char *spec, SyshostWarpPoint *out) {
    char why[96];
    const Level *l = level_find(spec, why, sizeof why);
    if (!l) return false;
    snprintf(out->id, sizeof out->id, "%s", spec);
    snprintf(out->kind, sizeof out->kind, "level");
    snprintf(out->name, sizeof out->name, "%s", l->name);
    hex16(l->id, out->key);
    out->a = (int)(l - g_lv), out->b = 0;
    return true;
}

// the main build the fixed offsets (game state +0x4, front end +2456) were written for: 1.0.2 (= port.c port_builds)
static const uint8_t k_main_build[8] = {0xf4, 0x8b, 0xd4, 0x0d, 0x89, 0xb5, 0x29, 0xc1};
const SyshostWarpBackend banana_warp_backend = {.name = "froid", .install = install, .parse = parse,
                                                .builds = &k_main_build, .nbuilds = 1};

static bool knob_on(const char *s) { const char *v = nxglue_port_env(s); return v && *v && strcmp(v, "0"); }

// (port.c on_boot, kernel ready, before the entry's syshost_warp_init): the backend's own extras on 1.0.2, the game's
// level list (BANANA_WARP_LIST) and the level-start log (BANANA_LOG_LEVELS: the hooks with nothing armed)
void banana_warp_boot(void) {
    g_log_levels = knob_on("LOG_LEVELS");
    if (!nxrt_build()) return;
    if (knob_on("WARP_LIST")) {
        levels_load();
        for (int i = 0; i < g_nlv; i++) { char hx[33]; hex16(g_lv[i].id, hx); syshost_warp_log("[warp] level %s %s\n", g_lv[i].name, hx); }
    }
    if (g_log_levels) install();
}
