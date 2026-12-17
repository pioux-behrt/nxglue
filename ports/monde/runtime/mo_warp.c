// monde: the bench warp for Breath of the Wild 1.9.0 on sys-host's warp front end (syshost_warp.h: env, arming, the
// arrival hold and the lines are the library's). Off unless MONDE_WARP / MONDE_ROUTE is set.
// MONDE_WARP=shrine (the bench point): with an EMPTY save the game itself leaves the title for a new game and loads the
// Shrine of Resurrection with no input; the backend reports Link's placing in the stage as the request, then the
// arrival. No hook, no write.
// Arrival (the library's "[warp] arrived shrine controllable frame=N"): Link is in a stage (PlayerInfo's position is
// set: PlayerInfo exists from the title on with position 0,0,0, and no event runs there: x86 probe 12-10), no event runs
// (the wake-up cutscene is one: the event manager's active event is set) and the game is not paused, held the library's
// 120 frames. Hand-written main-relative offsets of build cd57b23fa4bbad65 (1.9.0), the facts of SavageWind's site
// table (MIT, tools/game_sites.py: player_info +0x88 position, event_mgr +0x1d2b8, pause_state); another main: no warp.
// Cold path: a few reads per presented frame while a warp is armed. SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "nxglue_port.h"
#include "hle.h"
#include "syshost_warp.h"
#include "nxglue_rt_hooks.h"

enum : uint64_t {   // main-relative offsets (build cd57b23fa4bbad65)
    K_PLAYER_INFO = 0x1e13ed0,   // uking::act::PlayerInfo *: +0x88 Link's position (0,0,0 until a stage is loaded)
    K_POS = 0x88,
    K_EVENT_MGR = 0x1e3a638,     // ksys::evt::Manager *: its active event at +0x1d2b8 (0: no event)
    K_EVENT_ACTIVE = 0x1d2b8,
    K_PAUSE = 0x1e1611c,         // u32: 0 playing, 2 the pause menu or the map
};

static uint64_t rd64(uint64_t a) { uint64_t v = 0; return a && nxrt_guest_peek(a, &v, 8) ? v : 0; }
static bool in_stage(void) {
    uint64_t pinfo = rd64(MAIN_BASE + K_PLAYER_INFO);
    float p[3] = {0, 0, 0};
    return pinfo && nxrt_guest_peek(pinfo + K_POS, p, sizeof p) && (p[0] != 0.0f || p[1] != 0.0f || p[2] != 0.0f);
}
static int g_phase;   // 0 waiting for Link in the stage, 1 requested (arrival pending)
RT_ON_RESET(mo_warp_reset) { g_phase = 0; }

void mo_warp_tick(void *cpu, uint64_t frame) {   // (port.c .on_game_tick: once per presented frame)
    (void)cpu, (void)frame;
    if (!syshost_warp_active()) return;
    bool stage = in_stage();
    if (g_phase == 0) {
        const SyshostWarpPoint *p = syshost_warp_due();
        if (!p || !stage) return;
        syshost_warp_requested(p, "the game's own new-game start (empty save, no input): Link placed in the stage");
        syshost_warp_scene_started(p->id);
        g_phase = 1;
    }
    if (!syshost_warp_arrival_pending()) return;
    uint64_t mgr = rd64(MAIN_BASE + K_EVENT_MGR);
    uint32_t pause = 1;
    bool ev = !mgr || rd64(mgr + K_EVENT_ACTIVE), ok = nxrt_guest_peek(MAIN_BASE + K_PAUSE, &pause, 4);
    syshost_warp_controllable(stage && !ev && ok && pause == 0);
}

static bool parse(const char *spec, SyshostWarpPoint *out) {   // the one point: "shrine"
    if (!spec || strcasecmp(spec, "shrine")) return false;
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "shrine");
    snprintf(out->kind, sizeof out->kind, "entry");
    snprintf(out->key, sizeof out->key, "shrine");
    return true;
}
static bool install(void) { return true; }   // (no hooks: the probe reads on the game tick)
static const uint8_t k_main_build[8] = {0xcd, 0x57, 0xb2, 0x3f, 0xa4, 0xbb, 0xad, 0x65};
const SyshostWarpBackend mo_warp_backend = {.name = "monde-newgame", .install = install, .parse = parse,
                                            .builds = &k_main_build, .nbuilds = 1};
