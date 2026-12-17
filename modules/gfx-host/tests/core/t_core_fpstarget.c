// fps_target (src/nvn/fps_target.c, CONTRACTS §1.22): auto's ladder, the step down / up controller on made-up
// frame times, native from the game's interval, the class locks and the menu labels. No GPU, no clock (time is simulated).
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "fps_target.h"
#include "adaptive.h"
#include "host.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static int same(const double *a, int n, const double *b, int m) {
    if (n != m) return 0;
    for (int i = 0; i < n; i++) if (fabs(a[i] - b[i]) > 0.01) return 0;
    return 1;
}
static void decl(uint32_t cls, uint32_t flags) {
    gfxhost__fr_reset();
    GfxhostFrameRate d = {sizeof d, cls, flags | GFXHOST_FR_LIBRARY_PACES, 0};
    gfxhost__fr_declare(&d);
}
static uint64_t T;   // simulated time
// n frames whose own time is work_ns; returns the frames presented per second over them
static double run(int n, uint64_t work_ns, double hz, uint32_t iv, int32_t setting) {
    uint64_t t0 = T;
    for (int i = 0; i < n; i++) {
        uint64_t until = gfxhost__fr_frame(T, hz, false, iv, setting);
        if (until > T) T = until;
        gfxhost__fr_waited(T);
        T += work_ns;
    }
    return n / ((T - t0) / 1e9);
}

static const char *f_unc_setting(void *ctx, const char *k) { (void)ctx; return !strcmp(k, "NXGLUE_BENCH") ? "unlocked" : NULL; }
static const char *f_unc0_setting(void *ctx, const char *k) { (void)ctx; return !strcmp(k, "NXGLUE_BENCH") ? "off" : NULL; }
static const char *f_floor_setting(void *ctx, const char *k) { (void)ctx; return !strcmp(k, "GFXHOST_FPS_NATIVE_FLOOR") ? "1" : NULL; }

// NXGLUE_BENCH=uncap (bench_unlock.h caches the value on first use, so a child process sets the lookup before any call):
// every class, every setting: no wait and no 2 ms floor (1 ms frames run at 1000 fps, a fixed-step 30 fps game too)
static const char *f_bu_setting(void *ctx, const char *k) { (void)ctx; return !strcmp(k, "NXGLUE_BENCH") ? "uncap" : NULL; }
static int bench_unlock_child(void) {
    gfxhost__host.setting = f_bu_setting;   // (the host setting lookup: the port runtime answers from the environment)
    static const uint32_t cls[] = {GFXHOST_TIMING_FIXED, GFXHOST_TIMING_UNKNOWN, GFXHOST_TIMING_TIME, GFXHOST_TIMING_MIXED};
    static const int32_t set[] = {GFXHOST_FPS_NATIVE, GFXHOST_FPS_AUTO, GFXHOST_FPS_UNLOCKED, 30};
    for (int c = 0; c < 4; c++)
        for (int s = 0; s < 4; s++) {
            decl(cls[c], 0);
            double f = run(500, 1000000, 60, 2, set[s]);
            if (fabs(f - 1000) > 1) { printf("FAIL bench unlock class %u setting %d: %.1f fps\n", cls[c], set[s], f); return 1; }
        }
    gfxhost__fr_reset();
    return 0;
}

// gfxhost_catchup_allowed (shape catchup): off under the bench uncap, render skip (the row) and NXGLUE_DEBUG_TEST=frameskip; each
// setting is read once per process (bench_unlock.h, the settings rows, the debug override), so each case is a child
static const char *g_cu_key, *g_cu_val;
static const char *f_cu_setting(void *ctx, const char *k) { (void)ctx; return g_cu_key && !strcmp(k, g_cu_key) ? g_cu_val : NULL; }
static int catchup_child(const char *key, const char *val, bool want) {
    g_cu_key = key, g_cu_val = val;
    gfxhost__host.setting = f_cu_setting;
    decl(GFXHOST_TIMING_FIXED, 0);
    bool a = gfxhost__catchup_allowed(), b = gfxhost__catchup_allowed();
    if (a != want || b != want) { printf("FAIL catchup_allowed with %s=%s: %d %d, want %d\n", key, val, a, b, want); return 1; }
    if (!strcmp(key, "NXGLUE_BENCH")) return 0;   // (no pacing under the bench uncap)
    run(30 * 10, 50000000, 60, 1, GFXHOST_FPS_AUTO);      // auto below native only while the extra ticks are allowed
    double r = gfxhost__fr_rate_now();
    if (want ? !(r < 30) : fabs(r - 60) > 0.01) { printf("FAIL catchup auto with %s=%s: %.1f Hz\n", key, val, r); return 1; }
    return 0;
}
static void in_child(const char *key, const char *val, bool want) {
    pid_t pid = fork();
    if (pid == 0) _exit(catchup_child(key, val, want));
    int st = 0;
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main(void) {
    {
        pid_t pid = fork();
        if (pid == 0) _exit(bench_unlock_child());
        int st = 0;
        CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    in_child("GFXHOST_TEST_NONE", "1", true);          // (nothing set: allowed)
    in_child("NXGLUE_BENCH", "uncap:500", false);
    in_child("NXGLUE_BENCH", "unlocked", true);         // (real-time pacing: catch-up allowed)
    in_child("NXGLUE_RENDER_SKIP", "safe", false);
    in_child("NXGLUE_RENDER_SKIP", "off", true);
    in_child("NXGLUE_DEBUG_TEST:frameskip", "2", false);
    in_child("NXGLUE_DEBUG_TEST:frameskip", "0", true);
    double r[GFXHOST_FR_RUNGS];
    int n = gfxhost__fr_ladder(144, false, 30, true, true, 0, r, GFXHOST_FR_RUNGS);
    CHECK(same(r, n, (double[]){144, 72, 48, 36, 30, 28.8, 24, 144.0 / 7}, 8));     // (native 30 inserted on the way)
    n = gfxhost__fr_ladder(120, false, 30, true, true, 0, r, GFXHOST_FR_RUNGS);
    CHECK(same(r, n, (double[]){120, 60, 40, 30, 24, 20}, 6));
    n = gfxhost__fr_ladder(60, false, 30, true, true, 0, r, GFXHOST_FR_RUNGS);
    CHECK(same(r, n, (double[]){60, 30, 20}, 3));
    n = gfxhost__fr_ladder(144, false, 30, false, false, 0, r, GFXHOST_FR_RUNGS);   // (fixed-step, no catch-up: native only)
    CHECK(same(r, n, (double[]){30}, 1));
    n = gfxhost__fr_ladder(144, false, 60, false, true, 0, r, GFXHOST_FR_RUNGS);    // (fixed-step 60 + catch-up: down only)
    CHECK(same(r, n, (double[]){60, 48, 36, 28.8, 24, 144.0 / 7}, 6));
    n = gfxhost__fr_ladder(144, false, 30, true, true, 60, r, GFXHOST_FR_RUNGS);    // (fps_max 60 between divisors)
    CHECK(same(r, n, (double[]){60, 48, 36, 30, 28.8, 24, 144.0 / 7}, 7));
    n = gfxhost__fr_ladder(120, true, 30, true, true, 0, r, GFXHOST_FR_RUNGS);      // (VRR: 0.8x steps from 117)
    CHECK(same(r, n, (double[]){117, 94, 75, 60, 48, 38, 30, 24}, 8));

    // time-based port on a 144 Hz display: auto holds 144 with 4 ms frames; 12 ms frames step it down to 72 within
    // about 3 s and it stays there; 4 ms frames again step it back up only after the 10 s stable spell
    decl(GFXHOST_TIMING_TIME, 0);
    CHECK(!gfxhost__fr_locked() && gfxhost__fr_active());
    double f = run(144 * 5, 4000000, 144, 2, GFXHOST_FPS_AUTO);
    CHECK(fabs(f - 144) < 2 && fabs(gfxhost__fr_rate_now() - 144) < 0.01);
    char lab[64];
    gfxhost__fr_label(GFXHOST_FPS_AUTO, "Auto", lab, sizeof lab);
    CHECK(!strcmp(lab, "Auto (144 Hz)"));
    gfxhost__fr_label(GFXHOST_FPS_NATIVE, "Native", lab, sizeof lab);
    CHECK(!strcmp(lab, "Native (30)"));
    run(300, 12000000, 144, 2, GFXHOST_FPS_AUTO);                                 // (3.6 s of 12 ms frames)
    CHECK(fabs(gfxhost__fr_rate_now() - 72) < 0.01);
    gfxhost__fr_label(GFXHOST_FPS_AUTO, "Auto", lab, sizeof lab);
    CHECK(!strcmp(lab, "Auto (72 of 144 Hz)"));
    run(72 * 8, 4000000, 144, 2, GFXHOST_FPS_AUTO);                               // (8 s: not yet)
    CHECK(fabs(gfxhost__fr_rate_now() - 72) < 0.01);
    run(72 * 4, 4000000, 144, 2, GFXHOST_FPS_AUTO);                               // (past 10 s: up)
    CHECK(fabs(gfxhost__fr_rate_now() - 144) < 0.01);
    run(300, 12000000, 144, 2, GFXHOST_FPS_AUTO);                                 // (down again soon: the try failed)
    CHECK(fabs(gfxhost__fr_rate_now() - 72) < 0.01);
    run(72 * 12, 4000000, 144, 2, GFXHOST_FPS_AUTO);                              // (12 s: the spell is now 20 s)
    CHECK(fabs(gfxhost__fr_rate_now() - 72) < 0.01);
    run(72 * 10, 4000000, 144, 2, GFXHOST_FPS_AUTO);
    CHECK(fabs(gfxhost__fr_rate_now() - 144) < 0.01);
    // 40 ms frames: down rung by rung, through native 30, to 24 (time-based: below native is allowed), where they fit
    run(25 * 30, 40000000, 144, 2, GFXHOST_FPS_AUTO);
    CHECK(fabs(gfxhost__fr_rate_now() - 24) < 0.01);
    // fast up (12-10), fresh ladder: frames under half the rung above's period climb a rung about every 2 s, not one spell
    // per rung; the step that holds 30 s puts the spell back to its base, so the next step up waits 10 s, not 20
    {
        adaptive_test_reset();
        decl(GFXHOST_TIMING_TIME, 0);
        run(144 * 3, 4000000, 144, 2, GFXHOST_FPS_AUTO);
        run(300, 12000000, 144, 2, GFXHOST_FPS_AUTO);                               // (down to 72)
        run(72 * 11, 4000000, 144, 2, GFXHOST_FPS_AUTO);                            // (up after 10 s)
        run(300, 12000000, 144, 2, GFXHOST_FPS_AUTO);                               // (down at once: the spell is 20 s now)
        CHECK(fabs(gfxhost__fr_rate_now() - 72) < 0.01);
        uint64_t t0 = T;
        while (gfxhost__fr_rate_now() < 143 && T - t0 < 60000000000ull) run(10, 2000000, 144, 2, GFXHOST_FPS_AUTO);
        CHECK(fabs(gfxhost__fr_rate_now() - 144) < 0.01 && T - t0 < 4000000000ull);   // (2 ms: wide room, about 2 s)
        run(144 * 31, 2000000, 144, 2, GFXHOST_FPS_AUTO);                           // (held 31 s: the spell is 10 s again)
        run(300, 12000000, 144, 2, GFXHOST_FPS_AUTO);
        CHECK(fabs(gfxhost__fr_rate_now() - 72) < 0.01);
        run(72 * 8, 4000000, 144, 2, GFXHOST_FPS_AUTO);                             // (4 ms: room, not wide room)
        CHECK(fabs(gfxhost__fr_rate_now() - 72) < 0.01);
        run(72 * 4, 4000000, 144, 2, GFXHOST_FPS_AUTO);                             // (past 10 s: up)
        CHECK(fabs(gfxhost__fr_rate_now() - 144) < 0.01);
        adaptive_test_reset();
        decl(GFXHOST_TIMING_TIME, 0);
        run(25 * 30, 40000000, 144, 2, GFXHOST_FPS_AUTO);                           // (back to 24 for the checks below)
        CHECK(fabs(gfxhost__fr_rate_now() - 24) < 0.01);
    }
    // Adaptive performance Off: auto holds its top rung (CONTRACTS §1.33: Off moves nothing), also under 40 ms frames
    adaptive_test_mode(ADAPTIVE_OFF);
    run(25 * 10, 40000000, 144, 2, GFXHOST_FPS_AUTO);
    CHECK(fabs(gfxhost__fr_rate_now() - 144) < 0.01);
    adaptive_test_mode(-1);
    adaptive_test_reset();
    // native = the game's interval: 30 at interval 2, 60 at interval 1
    f = run(30 * 4, 4000000, 144, 2, GFXHOST_FPS_NATIVE);
    CHECK(fabs(f - 30) < 1);
    f = run(60 * 4, 4000000, 144, 1, GFXHOST_FPS_NATIVE);
    CHECK(fabs(f - 60) < 1);
    f = run(60 * 4, 4000000, 144, 2, GFXHOST_FPS_60);
    CHECK(fabs(f - 60) < 1);
    f = run(500, 1000000, 144, 2, GFXHOST_FPS_UNLOCKED);                          // (unlocked: the 2 ms floor)
    CHECK(f > 480 && f < 520);
    // the fixed rates (30 .. 120): 45 and 40 on a 144 Hz display; 120 on a 60 Hz display
    // runs at 60 (an ini value; the menu does not offer it there); offered only up to the refresh once it is known
    f = run(45 * 4, 4000000, 144, 2, 45);
    CHECK(fabs(f - 45) < 1);
    f = run(40 * 4, 4000000, 144, 2, 40);
    CHECK(fabs(f - 40) < 1);
    CHECK(gfxhost__fr_offered(120) && gfxhost__fr_merged());
    f = run(60 * 4, 4000000, 60, 2, GFXHOST_FPS_120);
    CHECK(fabs(f - 60) < 1);
    CHECK(!gfxhost__fr_offered(120) && gfxhost__fr_offered(60) && gfxhost__fr_offered(45));
    CHECK(!gfxhost__fr_offered(30));                                              // (30 = the native rate here: Native (30) is that choice)
    CHECK(gfxhost__fr_offered(GFXHOST_FPS_AUTO) && gfxhost__fr_offered(GFXHOST_FPS_NATIVE) && gfxhost__fr_offered(GFXHOST_FPS_UNLOCKED));
    run(10, 4000000, 0, 2, GFXHOST_FPS_AUTO);                                     // (refresh not known: paced as 60, all offered)
    CHECK(gfxhost__fr_offered(120) && fabs(gfxhost__fr_rate_now() - 60) < 0.01);

    // fixed-step, no catch-up: locked, every setting is native, auto never steps below it
    decl(GFXHOST_TIMING_FIXED, 0);
    CHECK(gfxhost__fr_locked() && !gfxhost__fr_merged());
    f = run(30 * 4, 4000000, 144, 2, GFXHOST_FPS_120);
    CHECK(fabs(f - 30) < 1);
    run(30 * 10, 50000000, 144, 2, GFXHOST_FPS_AUTO);
    CHECK(fabs(gfxhost__fr_rate_now() - 30) < 0.01);
    // fixed-step with a catch-up clock: auto may go below native
    decl(GFXHOST_TIMING_FIXED, GFXHOST_FR_CATCHUP);
    run(30 * 10, 50000000, 60, 1, GFXHOST_FPS_AUTO);
    CHECK(gfxhost__fr_rate_now() < 30);
    // fixed-step with a catch-up clock and the port value GFXHOST_FPS_NATIVE_FLOOR=1: auto stays at native
    {
        const char *(*was)(void *, const char *) = gfxhost__host.setting;
        gfxhost__fr_reset();
        gfxhost__host.setting = f_floor_setting;
        decl(GFXHOST_TIMING_FIXED, GFXHOST_FR_CATCHUP);
        run(30 * 10, 50000000, 60, 1, GFXHOST_FPS_AUTO);
        CHECK(fabs(gfxhost__fr_rate_now() - 60) < 0.01);
        gfxhost__fr_reset();
        gfxhost__host.setting = was;
    }
    // NXGLUE_BENCH=unlocked lets a fixed-step port go too, but only when it is on: off keeps native
    decl(GFXHOST_TIMING_FIXED, 0);
    const char *(*old_setting)(void *, const char *) = gfxhost__host.setting;
    gfxhost__host.setting = f_unc0_setting;
    f = run(30 * 4, 4000000, 144, 2, GFXHOST_FPS_UNLOCKED);
    CHECK(fabs(f - 30) < 1);
    gfxhost__host.setting = f_unc_setting;
    f = run(500, 1000000, 144, 2, GFXHOST_FPS_UNLOCKED);
    CHECK(f > 300);
    gfxhost__host.setting = old_setting;
    // the catch-up driver's first gfxhost_catchup_allowed adds GFXHOST_FR_CATCHUP to the declaration, at once (auto goes
    // below native, as with the port's own flag) and at every later declare
    decl(GFXHOST_TIMING_FIXED, 0);
    run(30 * 10, 50000000, 60, 1, GFXHOST_FPS_AUTO);
    CHECK(fabs(gfxhost__fr_rate_now() - 60) < 0.01);
    gfxhost__host.setting = f_unc0_setting;   // (a lookup that answers nothing the catch-up check reads)
    gfxhost__catchup_allowed();
    run(30 * 10, 50000000, 60, 1, GFXHOST_FPS_AUTO);
    CHECK(gfxhost__fr_rate_now() < 30);
    GfxhostFrameRate again = {sizeof again, GFXHOST_TIMING_FIXED, GFXHOST_FR_LIBRARY_PACES, 0};
    gfxhost__fr_declare(&again);
    run(30 * 10, 50000000, 60, 1, GFXHOST_FPS_AUTO);
    CHECK(gfxhost__fr_rate_now() < 30);
    gfxhost__host.setting = old_setting;
    // undeclared: not active
    gfxhost__fr_reset();
    CHECK(!gfxhost__fr_active());
    if (!fails) printf("PASS: fps_target - ladders (divisors, native stop, caps, VRR), auto down / up with hysteresis (Adaptive on), none with Adaptive Off, native by interval, bench unlock (every class, no floor), fixed rates up to the refresh, locks, labels\n");
    return fails != 0;
}
