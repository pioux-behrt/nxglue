// Core gates: one running thread per guest core, in priority order. SPDX-License-Identifier: MIT
#include "tk.h"

static _Atomic int inside, max_inside, stop;
static _Atomic uint64_t turns;

// "Guest code" on a core: marks itself inside between SVCs. With gates, two threads of one core are never inside
// at once.
static void body_excl(TkThread *t) {
    for (int i = 0; i < 400; i++) {
        int n = atomic_fetch_add(&inside, 1) + 1;
        int m = atomic_load(&max_inside);
        while (n > m && !atomic_compare_exchange_weak(&max_inside, &m, n)) {}
        for (volatile int k = 0; k < 2000; k++) {}
        atomic_fetch_sub(&inside, 1);
        atomic_fetch_add(&turns, 1);
        svc(0x0B, 0, 0, 0, 0);   // yield: the core's other ready threads go first
    }
    (void)t;
}
static void t_one_per_core(void) {
    tk_boot(NXRT_F_CORE_GATES);
    CHECK_EQ(nxrt_gates_on, 1);
    TkThread th[3] = {{0}};
    for (int i = 0; i < 3; i++) tk_start(&th[i], body_excl, 44, 0);
    for (int i = 0; i < 3; i++) CHECK(tk_wait_done(&th[i], 20000));
    CHECK_EQ(atomic_load(&max_inside), 1);
    CHECK_EQ(atomic_load(&turns), 1200);
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    tk_stop_all();
}
// The same threads on "any core" (-1) or with the knob off run side by side.
static void t_gates_off(void) {
    tk_world(NXRT_F_CORE_GATES);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:core_gates", "0");
    tk_init();
    CHECK_EQ(nxrt_gates_on, 0);
    TkThread th[3] = {{0}};
    for (int i = 0; i < 3; i++) tk_start(&th[i], body_excl, 44, 0);
    for (int i = 0; i < 3; i++) CHECK(tk_wait_done(&th[i], 20000));
    CHECK_EQ(atomic_load(&turns), 1200);
    tk_stop_all();
}

// Priority preemption: a higher-priority thread of the same core gets the core at the holder's next function entry
// (the preempt word's bit 1, which generated code tests) - not only when the holder waits.
static void body_low(TkThread *t) {
    atomic_store(&t->flag, 1);
    uint64_t end = tk_ms() + 5000;
    while (!atomic_load(&stop) && tk_ms() < end)
        if (__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2) nxrt_preempt_point();   // what a function entry does
    t->n = tk_ms();
}
static void body_high(TkThread *t) { t->n = tk_ms(); atomic_store(&stop, 1); }
static void t_priority_preempts(void) {
    tk_boot(NXRT_F_CORE_GATES);
    TkThread lo = {0}, hi = {0};
    tk_start(&lo, body_low, 40, 0);
    CHECK(tk_wait_flag(&lo.flag, 1, 2000));
    uint64_t t0 = tk_ms();
    tk_start(&hi, body_high, 20, 0);
    CHECK(tk_wait_done(&hi, 6000));
    CHECK(tk_wait_done(&lo, 6000));
    CHECKF(hi.n - t0 < 200, "the high-priority thread waited %llu ms", (unsigned long long)(hi.n - t0));
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    CHECK_EQ(__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2, 0);   // the bit is cleared once nobody waits
    CHECKF(__atomic_load_n(&W->n_preempt_changed, __ATOMIC_RELAXED) >= 2, "preempt_changed called %d times (set + clear)", __atomic_load_n(&W->n_preempt_changed, __ATOMIC_RELAXED));   // (r6)
    tk_stop_all();
}

// Equal priority: no preemption; the second thread runs when the first waits.
static void body_hold(TkThread *t) {
    atomic_store(&t->flag, 1);
    uint64_t end = tk_ms() + 150;
    while (tk_ms() < end)
        if (__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2) nxrt_preempt_point();
    t->n = tk_ms();
    svc(0x0B, 20000000, 0, 0, 0);
}
static void body_stamp(TkThread *t) { t->n = tk_ms(); }
static void t_equal_priority_turns(void) {
    tk_world(NXRT_F_CORE_GATES);
    W->profile.gate_give_up_ms = 2000;
    tk_init();
    TkThread a = {0}, b = {0};
    tk_start(&a, body_hold, 30, 0);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_start(&b, body_stamp, 30, 0);
    CHECK(tk_wait_done(&b, 5000));
    CHECK(tk_wait_done(&a, 5000));
    CHECKF(b.n >= a.n, "an equal-priority thread ran %llu ms before the holder waited", (unsigned long long)(a.n - b.n));
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    tk_stop_all();
}

// Other cores are independent; SetThreadCoreMask moves a thread and its reported core.
static void body_spin(TkThread *t) {
    atomic_store(&t->flag, 1);
    uint64_t end = tk_ms() + 3000;
    while (!atomic_load(&stop) && tk_ms() < end) {}
}
static void body_move(TkThread *t) {
    CHECK_EQ(svc(0x10, 0, 0, 0, 0), 1);                    // GetCurrentProcessorNumber: the core it was created on
    CHECK_EQ(svc(0x0E, 0, 0, PSEUDO, 0), 0);               // GetThreadCoreMask: nothing set yet -> all cores
    CHECK_EQ(tk_x[2], 0xF);
    CHECK_EQ(svc(0x0F, PSEUDO, (uint64_t)-1, 4, 0), 0);    // one core in the mask pins it there, whatever the ideal core
    CHECK_EQ(svc(0x10, 0, 0, 0, 0), 2);
    CHECK_EQ(svc(0x0E, 0, 0, PSEUDO, 0), 0);
    CHECK_EQ(tk_x[1], 2); CHECK_EQ(tk_x[2], 4);
    CHECK_EQ(svc(0x0F, PSEUDO, 3, 0xC, 0), 0);             // two cores: the ideal one is reported
    CHECK_EQ(svc(0x10, 0, 0, 0, 0), 3);
    CHECK_EQ(svc(0x0F, PSEUDO, 0, 0xC, 0), 0);             // ideal core outside the mask: stays where it is
    CHECK_EQ(svc(0x10, 0, 0, 0, 0), 3);
    CHECK_EQ(svc(0x0F, PSEUDO, 0, 0x3, 0), 0);
    CHECK_EQ(svc(0x10, 0, 0, 0, 0), 0);
    atomic_store(&t->flag, 1);
}
static void t_core_mask(void) {
    tk_boot(NXRT_F_CORE_GATES);
    TkThread a = {0}, c = {0}, m = {0}, d = {0};
    tk_start(&a, body_spin, 20, 0);                        // holds core 0 without a preemption point
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    uint64_t t0 = tk_ms();
    tk_start(&c, body_stamp, 40, 1);                       // another core: runs at once
    CHECK(tk_wait_done(&c, 2000));
    CHECK(c.n - t0 < 150);
    tk_start(&m, body_move, 40, 1);
    CHECK(tk_wait_done(&m, 3000));
    // a queued thread of core 0, lower priority: moved to core 3 by handle while it waits; it runs from its next
    // gate change (here: when the wait gives up or the holder leaves)
    CHECK(tk_create(&d, body_stamp, 40, 0) != 0);
    CHECK_EQ(svc(0x0F, d.handle, 3, 8, 0), 0);
    CHECK_EQ(svc(0x09, d.handle, 0, 0, 0), 0);
    CHECK(tk_wait_done(&d, 2000));                         // core 3 is free although core 0 is held
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    atomic_store(&stop, 1);
    CHECK(tk_wait_done(&a, 4000));
    tk_stop_all();
}

// H8: a holder that never reaches a preemption point. The waiter runs beside it after gate_give_up_ms, and the
// give-up is counted (a smoke run fails on it instead of running slowly).
static void t_give_up_counter(void) {
    tk_world(NXRT_F_CORE_GATES);
    W->profile.gate_give_up_ms = 60;
    tk_init();
    TkThread a = {0}, b = {0};
    tk_start(&a, body_spin, 20, 0);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    uint64_t t0 = tk_ms();
    tk_start(&b, body_stamp, 30, 0);
    CHECK(tk_wait_done(&b, 3000));
    CHECKF(b.n - t0 >= 55 && b.n - t0 < 1000, "gave up after %llu ms", (unsigned long long)(b.n - t0));
    CHECK_EQ(tk_stats().gate_give_ups, 1);
    CHECK(strstr(W->log, "core gate 0") != NULL);
    atomic_store(&stop, 1);
    CHECK(tk_wait_done(&a, 4000));
    tk_stop_all();
}

// H9: a holder in guest code (it passes preemption points) keeps its core against an equal-priority waiter for longer
// than gate_give_up_ms, as on the console: no give-up, and the waiter runs only when the holder is done. (H8: a
// holder that reaches no preemption point is still given up on.)
static void body_busy(TkThread *t) {
    atomic_store(&t->flag, 1);
    uint64_t end = tk_ms() + 400;
    while (tk_ms() < end)
        if (__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2) nxrt_preempt_point();   // what a function entry does
    t->n = tk_ms();
}
static void t_holder_in_guest_code(void) {
    tk_world(NXRT_F_CORE_GATES);
    W->profile.gate_give_up_ms = 60;
    tk_init();
    TkThread a = {0}, b = {0};
    tk_start(&a, body_busy, 30, 0);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_start(&b, body_stamp, 30, 0);
    CHECK(tk_wait_done(&b, 5000));
    CHECK(tk_wait_done(&a, 5000));
    CHECKF(b.n >= a.n, "the waiter ran %llu ms before the holder was done", (unsigned long long)(a.n - b.n));
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    CHECK(strstr(W->log, "no give-up") != NULL);
    CHECK_EQ(__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2, 0);   // the probe bit is cleared once nobody waits
    tk_stop_all();
}

// No preempt word (32-bit guests): the gate preempts at SVCs.
static void body_low_svc(TkThread *t) {
    atomic_store(&t->flag, 1);
    uint64_t end = tk_ms() + 5000;
    while (!atomic_load(&stop) && tk_ms() < end) svc(0x1E, 0, 0, 0, 0);
}
static void t_no_preempt_word(void) {
    tk_world(NXRT_F_CORE_GATES | NXRT_F_NO_PREEMPT_WORD);
    W->config.preempt_word = NULL;
    tk_init();
    CHECK(strstr(W->log, "preempt at SVCs only") != NULL);
    TkThread lo = {0}, hi = {0};
    tk_start(&lo, body_low_svc, 40, 0);
    CHECK(tk_wait_flag(&lo.flag, 1, 2000));
    uint64_t t0 = tk_ms();
    tk_start(&hi, body_high, 20, 0);
    CHECK(tk_wait_done(&hi, 6000));
    CHECK(hi.n - t0 < 200);
    CHECK(tk_wait_done(&lo, 6000));
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    tk_stop_all();
}

// A host wait (vsync, GPU): nxrt_block_begin hands the core on, nxrt_block_end takes it back.
static void body_block(TkThread *t) {
    atomic_store(&t->flag, 1);
    nxrt_block_begin();
    CHECK(tk_wait_flag(&stop, 1, 3000));
    nxrt_block_end();
    t->n = tk_ms();
}
static void t_block_begin_end(void) {
    tk_boot(NXRT_F_CORE_GATES);
    TkThread a = {0}, b = {0};
    tk_start(&a, body_block, 20, 0);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_start(&b, body_stamp, 40, 0);
    CHECK(tk_wait_done(&b, 2000));       // ran while the higher-priority thread sat in its host wait
    atomic_store(&stop, 1);
    CHECK(tk_wait_done(&a, 4000));
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    tk_stop_all();
}

// A zero-timeout poll loop backs off (waitsync.c) but keeps its core gate: a lower-priority thread of the same core never
// runs while the higher-priority one polls, as on the console where the poll never blocks (a gate stall, 11-25).
static _Atomic int zp_low_ran, zp_low_during, zp_go;
static void body_zp_low(TkThread *t) { atomic_store(&zp_low_ran, 1); t->n = tk_ms(); }
static void body_zp_poll(TkThread *t) {
    atomic_store(&t->flag, 1);
    while (!atomic_load(&zp_go)) usleep(100);          // (the low thread is queued for this core now)
    for (int i = 0; i < 400; i++)                       // past the free and yield polls: about 40 ms of sleeping polls
        if (svc(0x34, tk_addr(2), 2, 5, 0) != NXRT_R_TIMEOUT) { t->result = 99; return; }
    atomic_store(&zp_low_during, atomic_load(&zp_low_ran));
    svc(0x0B, 20000000, 0, 0, 0);                       // a real wait: now the low thread runs
}
static void t_zero_poll_keeps_gate(void) {
    tk_world(NXRT_F_CORE_GATES);
    W->profile.gate_give_up_ms = 2000;   // (the valve would let the low thread run beside a long holder)
    tk_init();
    *tk_word(2) = 5;
    TkThread hi = {0}, lo = {0};
    tk_start(&hi, body_zp_poll, 20, 0);
    CHECK(tk_wait_flag(&hi.flag, 1, 2000));
    tk_start(&lo, body_zp_low, 40, 0);
    usleep(20000);
    atomic_store(&zp_go, 1);
    CHECK(tk_wait_done(&hi, 6000));
    CHECK(tk_wait_done(&lo, 6000));
    CHECK_EQ(hi.result, 0);
    CHECK_EQ(atomic_load(&zp_low_during), 0);          // the poll loop never handed the core to the lower priority
    CHECK_EQ(atomic_load(&zp_low_ran), 1);
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    tk_stop_all();
}

static const th_case cases[] = {
    TH_CASE(t_one_per_core, "CONTRACTS 5 gates"),
    TH_CASE(t_gates_off, "CONTRACTS 3 NXRT_F_CORE_GATES"),
    TH_CASE(t_priority_preempts, "CONTRACTS 5 gates"),
    TH_CASE(t_equal_priority_turns, "CONTRACTS 5 gates"),
    TH_CASE(t_core_mask, "CONTRACTS 5 SetThreadCoreMask"),
    TH_CASE(t_give_up_counter, "H8"),
    TH_CASE(t_holder_in_guest_code, "CONTRACTS 5 gates; H9"),
    TH_CASE(t_no_preempt_word, "CONTRACTS 3 NXRT_F_NO_PREEMPT_WORD"),
    TH_CASE(t_block_begin_end, "CONTRACTS 5 host waits"),
    TH_CASE(t_zero_poll_keeps_gate, "CONTRACTS 5 gates; WaitForAddress zero-timeout poll"),
};
TH_MAIN(cases)
