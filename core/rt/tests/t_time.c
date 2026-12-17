// Ticks and wait deadlines. SPDX-License-Identifier: MIT
#include "tk.h"

static void t_ticks(void) {
    tk_boot(0);
    W->clock_fixed = 10000000000ull;               // 10 s
    CHECK_EQ(nxrt_ticks(), 192000000ull);          // 19.2 MHz
    CHECK_EQ(svc(0x1E, 0, 0, 0, 0), 192000000ull); // GetSystemTick
    W->clock_fixed = 0xFFFFFFFFFFFFull;            // no overflow in the scaling
    CHECK_EQ(nxrt_ticks(), (uint64_t)((__uint128_t)0xFFFFFFFFFFFFull * 192 / 10000));
}

static void t_tick_scale_knob(void) {
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:tick_scale", "0.5");
    tk_init();
    W->clock_fixed = 10000000000ull;
    CHECK_EQ(nxrt_ticks(), 96000000ull);
}

// H3: a timed wait lasts its timeout in real monotonic time, whatever the steppable clocks do meanwhile. The host
// clock (the only clock the test can step) jumps an hour ahead in the middle of a 120 ms wait.
static uint32_t ev_r;
static void waiter(TkThread *t) {
    uint64_t t0 = nxrt_test_real_ns();
    t->result = svc(0x18, 0, (uint64_t)(uintptr_t)&ev_r, 1, 120000000);
    t->n = (nxrt_test_real_ns() - t0) / 1000000;
}
static void t_deadline_monotonic(void) {
    tk_boot(0);
    uint32_t w;
    CHECK_EQ(svc(0x45, 0, 0, 0, 0), 0);
    w = (uint32_t)tk_x[1]; ev_r = (uint32_t)tk_x[2];
    (void)w;
    TkThread a = {0};
    tk_start(&a, waiter, 44, -1);
    tk_sleep_ms(30);
    __atomic_store_n(&W->clock_skew, 3600ull * 1000000000ull, __ATOMIC_RELAXED);
    CHECK(tk_wait_done(&a, 5000));
    CHECK_EQ(a.result, NXRT_R_TIMEOUT);
    CHECKF(a.n >= 115 && a.n < 2000, "a 120 ms wait took %llu ms", (unsigned long long)a.n);
    tk_stop_all();
}

// The time a thread spends blocked in the kernel is accounted to it (frame pacing reads it), on the host's clock.
static void blocked(TkThread *t) {
    uint64_t b0 = nxrt_blocked_ns();
    svc(0x0B, 30000000, 0, 0, 0);   // SleepThread 30 ms
    t->n = nxrt_blocked_ns() - b0;
    nxrt_blocked_add(5);
    t->result = nxrt_blocked_ns() - b0 - t->n;
}
static void t_blocked_time(void) {
    tk_boot(0);
    TkThread a = {0};
    tk_start(&a, blocked, 44, -1);
    CHECK(tk_wait_done(&a, 5000));
    CHECKF(a.n >= 29000000 && a.n < 1000000000, "blocked %llu ns over a 30 ms sleep", (unsigned long long)a.n);
    CHECK_EQ(a.result, 5);
    CHECK_EQ(nxrt_blocked_ns(), 0);   // per thread
    tk_stop_all();
}

static const th_case cases[] = {
    TH_CASE(t_ticks, "CONTRACTS 5 time"),
    TH_CASE(t_tick_scale_knob, "CONTRACTS 0 knobs"),
    TH_CASE(t_deadline_monotonic, "H3"),
    TH_CASE(t_blocked_time, "H13 accounting"),
};
TH_MAIN(cases)
