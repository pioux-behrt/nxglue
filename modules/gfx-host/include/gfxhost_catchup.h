// gfx-host helper for ports: a bounded fixed-rate catch-up clock (header only, no library symbol, no ABI).
// SPDX-License-Identifier: MIT
//
// Many games run one fixed logic tick per loop (one per present): below the display rate they run in slow motion.
// A port hooks the game's own per-loop update (for sead games, sead::GameFrameworkNx::procCalc_) and runs it
// gfxhost_catchup_steps() times per loop, while the loop still draws once. Whole fixed ticks only, never a bigger
// physics step: one 33 ms loop gives two ticks and one draw, so game time follows the wall clock.
//
// The debt is kept in nanoseconds of owed game time: each call adds the wall time since the last one and pays one
// period per tick it returns. It returns at least 1 (the loop's own tick) and at most max_steps. After paying, the
// debt is clamped to [-1, +2] periods, so a run of fast loops never banks ticks and a run of slow ones never owes
// more than two. It is reset (1 step, no debt) when the caller says the clock is not active (a loading screen, a
// non-gameplay scene, a host menu that leaves the game running), on the first call, when time went backwards and
// after a gap of GFXHOST_CATCHUP_STALL_NS or more (a hitch, a debugger, a suspended window: no burst afterwards).
//
// period_ns is the game's tick period: the port's vsync period (16666667 for 60 Hz). Measuring loops against the
// port's vsync counter instead of wall time is equivalent while that counter is a free wall-clock timer.
// Pacing notes (11-15 catch-up study): at a steady display-rate loop the debt stays near 0 and no
// extra tick runs. Under a frame-rate cap (fps_target 30, the library not pacing) every loop runs 2 ticks: a full-speed 30 fps mode. Do not
// combine it with render skip (NXGLUE_RENDER_SKIP): that keeps the loop at 60 ticks itself and presents 1 in n.
//
// Design and constants from Super Odyssey PC Recomp (MIT, Copyright (c) 2026 Super Odyssey PC Recomp contributors),
// runtime/gameplay_clock.h, commits 6734b81 and d55a693; generalised to any period and step limit.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GFXHOST_CATCHUP_STALL_NS 100000000ull   // a gap this long resets the debt (100 ms)
#define GFXHOST_CATCHUP_MAX_STEPS 3u            // the default per-loop limit (1 own tick + 2 caught up)

typedef struct GfxhostCatchup {
    uint64_t last_ns;   // the previous call's time; 0 = none yet
    int64_t debt_ns;    // owed game time, clamped to [-period, +2 * period]
} GfxhostCatchup;

// Ticks to run this loop (1..max_steps; max_steps 0 counts as 1). now_ns: a monotonic clock. active: 0 = run one
// tick and forget the debt.
static inline uint32_t gfxhost_catchup_steps(GfxhostCatchup *c, uint64_t now_ns, uint64_t period_ns,
                                             uint32_t max_steps, int active) {
    const uint64_t last = c->last_ns;
    c->last_ns = now_ns;
    if (!active || !last || !period_ns || now_ns < last || now_ns - last >= GFXHOST_CATCHUP_STALL_NS) {
        c->debt_ns = 0;
        return 1;
    }
    const int64_t p = (int64_t)period_ns;
    int64_t d = c->debt_ns + (int64_t)(now_ns - last);
    uint64_t steps = d >= p ? (uint64_t)(d / p) : 1;
    if (max_steps < 1) max_steps = 1;
    if (steps > max_steps) steps = max_steps;
    d -= (int64_t)steps * p;
    if (d > 2 * p) d = 2 * p;
    if (d < -p) d = -p;
    c->debt_ns = d;
    return (uint32_t)steps;
}

#ifdef __cplusplus
}
#endif
