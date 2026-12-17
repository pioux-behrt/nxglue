// tests: include/gfxhost_catchup.h, the bounded catch-up clock (no GPU, no library code)
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>

#include "gfxhost_catchup.h"

#define P 16666667ull   // 60 Hz
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ticks over 10 s of loops at `fps`, jitter j (ns, alternating +/-)
static unsigned run(unsigned fps, uint64_t j) {
    GfxhostCatchup c = {0};
    unsigned ticks = 0;
    const uint64_t t0 = 1000000000ull;
    gfxhost_catchup_steps(&c, t0, P, 3, 1);   // (first call: 1, starts the clock; not counted)
    for (unsigned f = 1; f <= fps * 10; f++) {
        uint64_t t = t0 + (uint64_t)f * 1000000000ull / fps;
        t = f & 1 ? t + j : t - j;
        unsigned n = gfxhost_catchup_steps(&c, t, P, 3, 1);
        CHECK(n >= 1 && n <= 3);
        ticks += n;
    }
    return ticks;
}

int main(void) {
    // real time at every loop rate down to 20 fps: 600 ticks in 10 s (one tick of rounding)
    const unsigned rates[] = {20, 24, 30, 35, 40, 45, 50, 55, 59, 60};
    for (unsigned k = 0; k < sizeof rates / sizeof rates[0]; k++) {
        unsigned t = run(rates[k], 0);
        if (t < 599 || t > 600) fprintf(stderr, "rate %u: %u ticks\n", rates[k], t);
        CHECK(t >= 599 && t <= 600);
        t = run(rates[k], 2000000);   // (2 ms jitter)
        CHECK(t >= 598 && t <= 601);
    }
    // a steady 60: never an extra tick, even with 3 ms jitter
    {
        GfxhostCatchup c = {0};
        gfxhost_catchup_steps(&c, 1, P, 3, 1);
        int extra = 0;
        for (unsigned f = 1; f <= 600; f++) extra += gfxhost_catchup_steps(&c, 1 + f * P + (f & 1 ? 3000000 : 0), P, 3, 1) != 1;
        CHECK(extra == 0);
    }
    // 15 fps is below the limit: 3 ticks per loop, 45 per second (bounded, no runaway debt)
    CHECK(run(15, 0) == 450);
    // limits: max_steps 1 = off; 0 counts as 1
    {
        GfxhostCatchup c = {0};
        gfxhost_catchup_steps(&c, 1, P, 1, 1);
        CHECK(gfxhost_catchup_steps(&c, 1 + 3 * P, P, 1, 1) == 1);
        CHECK(gfxhost_catchup_steps(&c, 1 + 6 * P, P, 0, 1) == 1);
    }
    // resets: a stall (>= 100 ms), inactive, time going back, period 0
    {
        GfxhostCatchup c = {.last_ns = 1};
        CHECK(gfxhost_catchup_steps(&c, 500000001, P, 3, 1) == 1 && c.debt_ns == 0);   // stall
        CHECK(gfxhost_catchup_steps(&c, 550000001, P, 3, 0) == 1 && c.debt_ns == 0);   // inactive
        CHECK(gfxhost_catchup_steps(&c, 583333335, P, 3, 1) == 2);                     // 33.3 ms: two
        CHECK(gfxhost_catchup_steps(&c, 1, P, 3, 1) == 1 && c.debt_ns == 0);           // back in time
        CHECK(gfxhost_catchup_steps(&c, 1 + 3 * P, 0, 3, 1) == 1);                     // no period
    }
    // the debt never banks more than +2 or less than -1 period
    {
        GfxhostCatchup c = {0};
        uint64_t t = 1;
        gfxhost_catchup_steps(&c, t, P, 3, 1);
        for (int i = 0; i < 50; i++) { t += 90000000ull; gfxhost_catchup_steps(&c, t, P, 3, 1); CHECK(c.debt_ns <= 2 * (int64_t)P); }
        for (int i = 0; i < 50; i++) { t += 1000000ull; gfxhost_catchup_steps(&c, t, P, 3, 1); CHECK(c.debt_ns >= -(int64_t)P); }
    }
    if (fails) { fprintf(stderr, "t_core_catchup: %d failure(s)\n", fails); return 1; }
    puts("t_core_catchup: ok (real time at 20-60 fps loops, bounded debt, stall/inactive/backwards resets)");
    return 0;
}
