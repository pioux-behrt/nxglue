// gfx-host: the bench unlock (NXGLUE_BENCH=uncap[:<hz>|:immediate], CONTRACTS §1.22 "Bench unlock", docs/SETTINGS.md;
// a scripted bench needs no real-time game speed). Environment only: never the ini, the port's saved
// settings or a menu row (host setting lookup). uncap: every frame-interval wait the library owns returns at
// once for EVERY timing class, so a fixed-step game simulates faster than real time:
//   - the fps_target pacer (fps_target.c gfxhost__fr_frame): no wait, no 2 ms floor, whatever the class / setting;
//   - the fps_cap wait (settings_video.c gfxhost__fps_cap_wait);
//   - the instance API's FIXED pacer and its display-clock wait (src/api/frames.c gfxhost__frame_pace);
//   - the present mode: IMMEDIATE (vulkan/device.c present_wish; the surface's fallback as for any wish).
// The game's own clock queries (wall-clock time) are not touched; sys-host's vsync timer thread reads the same value (its
// tick rate: <hz>, default 1000). NXGLUE_BENCH=unlocked: real-time pacing, but fps_target unlocked also lets a fixed-step
// port go (fps_target.c). Off (unset or any other word): one predicted branch on a cached int per call site.
// SPDX-License-Identifier: MIT
#pragma once
#include <string.h>
#include "host.h"

// The NXGLUE_BENCH word: 2 any uncap form, 1 unlocked, 0 off
static inline int gfxhost__bench_word(const char *e) {
    return !e ? 0 : !strncmp(e, "uncap", 5) && (!e[5] || e[5] == ':') ? 2 : !strcmp(e, "unlocked") ? 1 : 0;
}
// (read through the host setting lookup: F5.4 allows the process environment only in driver_env.c;
//  asked once the host is set up, an unset host lookup is not cached)
static inline int gfxhost__bench_mode(void) {
    static int v = -1;   // (per translation unit; a benign race: every reader computes the same value)
    if (__builtin_expect(v < 0, 0)) {
        if (!gfxhost__host.setting) return 0;
        v = gfxhost__bench_word(gfxhost__getenv("NXGLUE_BENCH"));
    }
    return v;
}
static inline int gfxhost__bench_unlock(void) { return gfxhost__bench_mode() == 2; }
