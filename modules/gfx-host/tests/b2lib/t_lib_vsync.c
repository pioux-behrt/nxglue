// White-box tests of the display clock and the swapchain's present mode (src/api/vsync.c): the
// VSYNC thread (GFXHOST_ROLE_VSYNC) starts with the RENDER thread, ticks at the refresh period, and FIXED pacing
// with display_ticks waits for its ticks; the GFXHOST_VK_PRESENT knob picks the mode among the surface's.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static void t_lib_vsync_present_mode_pick(void) {   // D24: mailbox by default, fifo / immediate on request, FIFO fallback
    const uint32_t all[3] = { VK_PRESENT_MODE_FIFO_KHR, VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR };
    const uint32_t fifo[1] = { VK_PRESENT_MODE_FIFO_KHR };
    int known = -1;
    EXPECT_EQ(gfxhost__present_mode_pick(NULL, all, 3, &known), VK_PRESENT_MODE_MAILBOX_KHR);
    EXPECT_EQ(known, 1);
    EXPECT_EQ(gfxhost__present_mode_pick("mailbox", all, 3, &known), VK_PRESENT_MODE_MAILBOX_KHR);
    EXPECT_EQ(gfxhost__present_mode_pick("fifo", all, 3, &known), VK_PRESENT_MODE_FIFO_KHR);
    EXPECT_EQ(gfxhost__present_mode_pick("immediate", all, 3, &known), VK_PRESENT_MODE_IMMEDIATE_KHR);
    EXPECT_EQ(gfxhost__present_mode_pick("mailbox", fifo, 1, &known), VK_PRESENT_MODE_FIFO_KHR);   // not offered
    EXPECT_EQ(gfxhost__present_mode_pick("immediate", fifo, 1, &known), VK_PRESENT_MODE_FIFO_KHR);
    EXPECT_EQ(gfxhost__present_mode_pick("vsync", all, 3, &known), VK_PRESENT_MODE_MAILBOX_KHR);   // unknown: default
    EXPECT_EQ(known, 0);
    EXPECT_EQ(gfxhost__present_mode_pick(NULL, NULL, 0, &known), VK_PRESENT_MODE_FIFO_KHR);       // (no list: FIFO)
}

static void t_lib_vsync_knob(void) {   // D24: GFXHOST_VK_PRESENT is a library knob with the default "mailbox"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    char v[32];
    uint32_t src = 0;
    CHECK_RES(gfxhost_setting_get(inst, "GFXHOST_VK_PRESENT", v, sizeof v, &src), GFXHOST_OK);
    EXPECT_STR(v, "mailbox");
    EXPECT_EQ(src, GFXHOST_SETTING_FROM_DEFAULT);
    b2_destroy(&e);
}

static void t_lib_vsync_refresh_range(void) {   // D24: a refresh outside 2..100 ms is not believed: nominal
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(gfxhost__refresh_ns(inst), GFXHOST__NOMINAL_REFRESH_NS);
    EXPECT_EQ(gfxhost__refresh_set(inst, 8333333), 1);              // 120 Hz
    EXPECT_EQ(gfxhost__refresh_ns(inst), 8333333);
    EXPECT_EQ(gfxhost__refresh_set(inst, 1000000), 0);              // 1,000 Hz
    EXPECT_EQ(gfxhost__refresh_ns(inst), GFXHOST__NOMINAL_REFRESH_NS);
    EXPECT_EQ(gfxhost__refresh_set(inst, 0), 0);
    EXPECT_EQ(gfxhost__refresh_ns(inst), GFXHOST__NOMINAL_REFRESH_NS);
    b2_destroy(&e);
}

static void t_lib_vsync_no_clock_manual(void) {   // §4: SYNC + MANUAL_RENDER has no thread, so no clock
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint64_t tick = 7;
    EXPECT_EQ(gfxhost__vsync_tick(inst, &tick), 0);
    EXPECT_EQ(gfxhost__vsync_wait(inst, 1, 1000000), 0);           // nothing ticks: returns, not reached
    b2_destroy(&e);
}

static void t_lib_vsync_thread_ticks(void) {   // D24: the VSYNC thread is listed, placed, and ticks at the refresh
    B2Env e;
    b2_env_init(&e, 0);
    e.cfg.flags = GFXHOST_CFG_SYNC_WORKERS;                          // (only the RENDER and VSYNC threads)
    GfxhostInstance *inst = b2_create(&e);
    GfxhostThreadInfo ti[8];
    uint32_t n = gfxhost_threads(inst, ti, 8), vs = 0;
    for (uint32_t i = 0; i < n && i < 8; i++)
        if (ti[i].role == GFXHOST_ROLE_VSYNC) {
            vs++;
            EXPECT_STR(ti[i].name, "nvnh-vsync");
            EXPECT_EQ(ti[i].placement, 0);
        }
    EXPECT_EQ(n, 2);
    EXPECT_EQ(vs, 1);
    uint64_t t0 = 0, t1 = 0;
    for (int i = 0; i < 200 && !gfxhost__vsync_tick(inst, &t0); i++) {   // (running once its thread has begun)
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(gfxhost__vsync_tick(inst, &t0), 1);
    uint64_t a = gfxhost__now_ns(inst);
    EXPECT_EQ(gfxhost__vsync_wait(inst, t0 + 3, 2000000000ull), 1);  // three refreshes
    uint64_t b = gfxhost__now_ns(inst);
    CHECK_EQ(gfxhost__vsync_tick(inst, &t1), 1);
    EXPECT(t1 >= t0 + 3);
    EXPECT(b - a >= 2 * GFXHOST__NOMINAL_REFRESH_NS);                // at least two whole periods passed
    b2_destroy(&e);                                                  // (joins it within a refresh)
}

static GfxhostPacing pacing_ticks(uint32_t n) {
    GfxhostPacing p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    p.policy = GFXHOST_PACE_FIXED;
    p.display_ticks = n;
    return p;
}

static void t_lib_vsync_fixed_counts_ticks(void) {   // D24: FIXED display_ticks n waits for the n-th tick after the last
    B2Env e;
    b2_env_init(&e, 0);
    e.cfg.flags = GFXHOST_CFG_SYNC_WORKERS;
    GfxhostInstance *inst = b2_create(&e);
    uint64_t t;
    for (int i = 0; i < 200 && !gfxhost__vsync_tick(inst, &t); i++) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    GfxhostPacing p = pacing_ticks(2);
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    uint64_t tick[4] = {0};
    for (int i = 0; i < 4; i++) {   // (frames recorded and executed directly, as the bridge's hooks do)
        gfxhost__frame_recorded(inst);
        gfxhost__frame_executed(inst, 0);
        tick[i] = inst->fr_last_tick;
    }
    for (int i = 1; i < 4; i++) EXPECT(tick[i] >= tick[i - 1] + 2);  // every 2nd refresh, counted on the clock
    GfxhostFrameRecord r = { .size = sizeof r };
    CHECK_RES(gfxhost_stats(inst, 4, &r), GFXHOST_OK);
    EXPECT(r.present_interval_ns >= GFXHOST__NOMINAL_REFRESH_NS);   // (more than one refresh: two ticks apart)
    b2_destroy(&e);
}

// cancel_waits ends the waits for a refresh or an interval (C4, D28): a wait on the display clock, and FIXED
// pacing's interval wait (which a guest thread runs under MANUAL_RENDER), both return at once instead of in 10 s
typedef struct CancelArg { GfxhostInstance *inst; int mode; uint64_t t; atomic_int done; } CancelArg;
static void *cancel_target(void *p) {
    CancelArg *a = p;
    if (a->mode == 0) gfxhost__vsync_wait(a->inst, a->t, 10000000000ull);
    else gfxhost__frame_executed(a->inst, 0);
    atomic_store(&a->done, 1);
    return NULL;
}
static uint64_t cancel_after_start(CancelArg *a) {   // ns from the thread's start to its return
    struct timespec t0, t1, nap = { 0, 50000000 };
    pthread_t th;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(pthread_create(&th, NULL, cancel_target, a) == 0);
    nanosleep(&nap, NULL);
    EXPECT(!atomic_load(&a->done));   // (it was waiting when cancel_waits came)
    for (int i = 0; i < 200 && !atomic_load(&a->done); i++) {
        gfxhost_cancel_waits(a->inst);
        struct timespec n = { 0, 10000000 };
        nanosleep(&n, NULL);
    }
    pthread_join(th, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000u + (uint64_t)(t1.tv_nsec - t0.tv_nsec);
}
static void t_lib_vsync_cancel_ends_waits(void) {
    B2Env e;
    b2_env_init(&e, 0);
    e.cfg.flags = GFXHOST_CFG_SYNC_WORKERS;
    GfxhostInstance *inst = b2_create(&e);
    uint64_t t = 0;
    for (int i = 0; i < 200 && !gfxhost__vsync_tick(inst, &t); i++) {
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, NULL);
    }
    CHECK_EQ(gfxhost__vsync_tick(inst, &t), 1);
    CancelArg a = { .inst = inst, .mode = 0, .t = t + 600 };   // (ten seconds of refreshes away)
    EXPECT(cancel_after_start(&a) < 2000000000ull);
    EXPECT_EQ(gfxhost__vsync_wait(inst, t + 1, 1000000000ull), 1);   // a later wait waits as usual
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);   // (no clock: FIXED with an interval waits by time)
    inst = b2_create(&e);
    GfxhostPacing p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p, p.policy = GFXHOST_PACE_FIXED, p.target_interval_ns = 10000000000ull;
    CHECK_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);
    gfxhost__frame_recorded(inst);
    gfxhost__frame_executed(inst, 0);   // (the first frame: nothing to wait for)
    gfxhost__frame_recorded(inst);
    CancelArg b = { .inst = inst, .mode = 1 };
    EXPECT(cancel_after_start(&b) < 2000000000ull);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_vsync_cancel_ends_waits, "CONTRACTS §1.2 cancel_waits (vsync); "),
    TH_CASE(t_lib_vsync_present_mode_pick, " (GFXHOST_VK_PRESENT)"),
    TH_CASE(t_lib_vsync_knob, "; CONTRACTS §1.2 setting_get"),
    TH_CASE(t_lib_vsync_refresh_range, ""),
    TH_CASE(t_lib_vsync_no_clock_manual, "CONTRACTS §4 SYNC + MANUAL_RENDER; D24"),
    TH_CASE(t_lib_vsync_thread_ticks, "CONTRACTS §1.4 threads; F5.15 (vsync role); D24"),
    TH_CASE(t_lib_vsync_fixed_counts_ticks, "CONTRACTS §1.6 r12 FIXED display_ticks; D20, D24"),
};
TH_MAIN(cases)
