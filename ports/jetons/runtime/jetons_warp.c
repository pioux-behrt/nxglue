// The mission warp's arrival probe (the warp itself: runtime/route.c, the game's own skip-frontend boot). On the game tick
// (NxgluePort.on_game_tick: the game thread's pad poll, once per presented frame), while the library waits for the
// arrival (syshost_warp_arrival_pending), it reports whether the player controls Luigi in the warped mission: the game
// flow in its gameplay state with no state change requested (its cutscene "NIS", pause and start-up states take control
// away), and the game's mission record on the target level and mission. The library holds it 120 frames and prints
// "[warp] arrived <M>-<n> controllable frame=<f>". With the skip-frontend boot there is no title run in gameplay, so the
// flow state is a control signal here. SCARED_WARP_TRACE=1 also logs the game flow's state changes.
// Game addresses: hand-written for main 1.0.0 below (owner 11-15: individual offsets by build id in the C file); the
// entry opens the warp only on a main of .rt.builds. Reads only (nxrt_guest_peek: cannot fault).
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "hle.h"
#include "nxglue_rt_hooks.h"
#include "syshost_warp.h"

// ---- the game (main 1.0.0, build a71ec0b9ff4f54cb): guest addresses
enum {
    A_GAME_FLOW = 0x1b3c308,     // the game flow (slot); +8 its current state, +12 the requested state
    A_MISSION_INFO = 0x1b1d17c,  // the mission record (slot); +4 the mission, +12 the level's index in the level names
    A_LEVEL_NAMES = 0x1494a30,   // the level names (char * per level)
    N_LEVELS = 0xb,              // the level names' count
};
enum { ST_GAMEPLAY = 32 };  // (the game flow's state bits: 16 start-up gameplay, 32 gameplay, 64 shut down, 128 paused, 256 NIS)

static char g_level[16];
static int g_mission;
static int g_trace = -1;

static uint32_t rd32(uint32_t a) { uint32_t v = 0; return a && nxrt_guest_peek(a, &v, 4) ? v : 0; }

static bool in_target(void) {  // the game's mission record: the target level and mission
    uint32_t mi = rd32(A_MISSION_INFO);
    if (!mi) return false;
    uint32_t idx = rd32(mi + 12), mission = rd32(mi + 4);
    if (idx >= N_LEVELS || (int)mission != g_mission) return false;
    char nm[32] = {0};
    uint32_t p = rd32(A_LEVEL_NAMES + 4 * idx);
    return p && nxrt_guest_peek(p, nm, sizeof nm - 1) && !strcasecmp(nm, g_level);
}

void jetons_warp_arm(char mansion, int mission) {  // (runtime/route.c: the warp's boot file is served)
    snprintf(g_level, sizeof g_level, "Mansion%c", mansion);
    g_mission = mission;
}

void jetons_tick(void *cpu, uint64_t f) {  // NxgluePort.on_game_tick
    (void)cpu;
    if (g_trace < 0) { const char *t = ct_env("WARP_TRACE"); g_trace = t && *t && *t != '0'; }
    const bool probe = syshost_warp_active() && syshost_warp_arrival_pending();
    if (!probe && !g_trace) return;
    uint32_t fl = rd32(A_GAME_FLOW);
    if (!fl) return;
    uint32_t cur = rd32(fl + 8), req = rd32(fl + 12);
    if (g_trace) {
        static uint32_t last = ~0u;
        if (cur != last) LOG("[state] %#x -> %#x frame=%llu\n", last, cur, (unsigned long long)f), last = cur;
    }
    if (probe) syshost_warp_controllable(g_mission && cur == ST_GAMEPLAY && req == ST_GAMEPLAY && in_target());
}
