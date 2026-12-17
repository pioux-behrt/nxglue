// The in-place reboot: stop every guest thread at a safe point, reset, boot again. SPDX-License-Identifier: MIT
#include "tk.h"

#define NT 30
static TkThread th[NT];
static _Atomic int running, resets_run;
static uint32_t ev_never;

static void body_waitsync(TkThread *t) { (void)t; atomic_fetch_add(&running, 1); svc(0x18, 0, (uint64_t)(uintptr_t)&ev_never, 1, (uint64_t)-1); for (;;) svc(0x0B, 1000000, 0, 0, 0); }
static void body_condvar(TkThread *t) { atomic_fetch_add(&running, 1); svc(0x1C, tk_addr(10), tk_addr(11), t->handle, (uint64_t)-1); for (;;) svc(0x0B, 1000000, 0, 0, 0); }
static void body_arbiter(TkThread *t) { (void)t; atomic_fetch_add(&running, 1); svc(0x34, tk_addr(12), 2, 0, (uint64_t)-1); for (;;) svc(0x0B, 1000000, 0, 0, 0); }
static void body_sleep(TkThread *t) { (void)t; atomic_fetch_add(&running, 1); for (;;) svc(0x0B, 10000000000ull, 0, 0, 0); }   // 10 s
static void body_loop(TkThread *t) {   // guest code that calls host functions: each call is a safe point
    (void)t;
    atomic_fetch_add(&running, 1);
    for (;;) {
        nxrt_unwind_point();
        for (volatile int k = 0; k < 500; k++) {}
        if (nxrt_gates_on) svc(0x0B, 0, 0, 0, 0);   // (with gates: a loop that never waits would keep its core)
    }
}
static void body_mutex(TkThread *t) { atomic_fetch_add(&running, 1); svc(0x1A, 0x777, tk_addr(13), t->handle, 0); for (;;) svc(0x0B, 1000000, 0, 0, 0); }

static void on_reset(void) { atomic_fetch_add(&resets_run, 1); }
static _Atomic int idles;
static void idle(void) { atomic_fetch_add(&idles, 1); }

static void boot_round(uint32_t flags_cores) {
    atomic_store(&running, 0);
    memset(th, 0, sizeof th);
    memset(nxrt_g2h(tk_addr(10)), 0, 64 * 4);
    *tk_word(13) = 0x777 | WAITERS;
    CHECK_EQ(svc(0x45, 0, 0, 0, 0), 0);
    ev_never = (uint32_t)tk_x[2];
    for (int i = 0; i < NT; i++) {
        void (*fn)(TkThread *) = i < 8 ? body_waitsync : i < 13 ? body_condvar : i < 18 ? body_arbiter : i < 23 ? body_sleep : i < 27 ? body_loop : body_mutex;
        tk_start(&th[i], fn, 30 + i % 5, flags_cores ? i % 4 : -1);
    }
    CHECK(tk_wait_flag(&running, NT, 10000));
}

static void rounds(uint32_t flags, int n) {
    static const NxrtResetFn resets[] = {on_reset, NULL};
    tk_world(flags);
    W->config.resets = resets;
    W->config.nresets = 2;
    tk_init();
    NxrtEvent *late = NULL;
    uint64_t worst = 0;
    for (int r = 0; r < n; r++) {
        boot_round(flags);
        if (r == 0) late = nxrt_event_create(NULL, NULL);
        if (r % 10 == 0) tk_sleep_ms(5);               // (some rounds: every thread is deep in its wait)
        CHECK_EQ(tk_stats().threads_live, NT);
        uint64_t t0 = tk_ms();
        nxrt_teardown(idle);
        uint64_t dt = tk_ms() - t0;
        if (dt > worst) worst = dt;
        NxrtStats s = tk_stats();
        CHECK_EQ(s.threads_live, 0); CHECK_EQ(s.handles_live, 0); CHECK_EQ(s.regions, 0); CHECK_EQ(s.tls_slots_live, 0);
        CHECK_EQ(s.boots, (uint64_t)r + 1);
        CHECK_EQ(nxrt_unwind_flag, 0);
        CHECK_EQ(atomic_load(&resets_run), r + 1);
        nxrt_event_signal(late);                       // a host thread that still holds last boot's event
    }
    NxrtStats s = tk_stats();
    CHECK_EQ(s.threads_created, (uint64_t)n * NT);
    CHECK_EQ(s.dead_signals, (uint64_t)n);
    CHECK_EQ(s.gate_give_ups, 0);
    nxrt_event_release(late);
    fprintf(stderr, "    (%d rounds of %d threads, slowest teardown %llu ms)\n", n, NT, (unsigned long long)worst);
    CHECKF(worst < 3000, "a teardown took %llu ms", (unsigned long long)worst);
}
static void t_reboot_100(void) { rounds(0, 100); }
static void t_reboot_gates(void) { rounds(NXRT_F_CORE_GATES, 30); }

// A quit that starts while threads are being stopped: the stop returns at once (false), nothing is reset; the
// threads are as they were. A thread with no safe point does not hold the quit up.
static _Atomic int release;
static void body_nosafe(TkThread *t) {
    atomic_fetch_add(&running, 1);
    while (!atomic_load(&release)) {}
    (void)t;
}
static void idle_then_quit(void) { if (atomic_fetch_add(&idles, 1) == 3) __atomic_store_n(&W->quitting, 1, __ATOMIC_SEQ_CST); }
static void t_quit_during_stop(void) {
    tk_boot(0);
    TkThread a = {0}, b = {0};
    tk_start(&a, body_nosafe, 44, -1);
    tk_start(&b, body_sleep, 44, -1);
    CHECK(tk_wait_flag(&running, 2, 2000));
    uint64_t t0 = tk_ms();
    CHECK(!nxrt_stop_threads(idle_then_quit));
    CHECK(tk_ms() - t0 < 1000);
    CHECK(tk_stats().threads_live >= 1);               // the spinner still runs (the sleeper may be in its last slice)
    nxrt_teardown(idle_then_quit);                     // a teardown under a quit: stops there, no reset
    CHECK_EQ(tk_stats().boots, 0);
    CHECK(strstr(W->log, "quit during the stop") != NULL);
    // (the process would end here. For the test: let the spinner go and finish the teardown.)
    __atomic_store_n(&W->quitting, 0, __ATOMIC_SEQ_CST);
    atomic_store(&release, 1);
    nxrt_teardown(NULL);
    CHECK_EQ(tk_stats().boots, 1);
    CHECK_EQ(tk_stats().threads_live, 0);
}
static void idle_then_quit_late(void) { if (atomic_fetch_add(&idles, 1) == 1500) __atomic_store_n(&W->quitting, 1, __ATOMIC_SEQ_CST); }   // ~3 s

// A guest thread in a call-free spin-wait (generated code: only loop back edges and function entries, each a test
// of the preempt word's bit 1, e.g. render workers polling a job cursor the stopped main thread no longer moves):
// the stop sets bit 1, so the back edge reaches nxrt_preempt_point, which is a safe point while the stop is on.
static _Atomic int cursor;
static void body_spinwait(TkThread *t) {
    (void)t;
    atomic_fetch_add(&running, 1);
    while (!atomic_load(&cursor))
        if (__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2) nxrt_preempt_point();   // what a loop back edge does
}
static void spinwait_round(uint32_t flags) {
    tk_boot(flags);
    atomic_store(&running, 0);
    TkThread w[3] = {{0}, {0}, {0}}, s = {0};
    for (int i = 0; i < 3; i++) tk_start(&w[i], body_spinwait, 45, flags ? i : -1);
    tk_start(&s, body_sleep, 44, flags ? 3 : -1);
    CHECK(tk_wait_flag(&running, 4, 2000));
    tk_sleep_ms(5);
    CHECK_EQ(__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2, 0);
    atomic_store(&idles, 0);
    uint64_t t0 = tk_ms();
    nxrt_teardown(idle_then_quit_late);                // (unfixed: the spinners never stop; the quit ends the test)
    uint64_t dt = tk_ms() - t0;
    CHECKF(tk_stats().boots == 1 && dt < 1000, "spin-waiting threads were not stopped (%llu ms)", (unsigned long long)dt);
    CHECK_EQ(tk_stats().threads_live, 0);
    CHECK_EQ(nxrt_unwind_flag, 0);
    CHECK_EQ(__atomic_load_n(&W->preempt_word, __ATOMIC_RELAXED) & 2, 0);   // the bit goes with the stop
    if (tk_stats().boots != 1) {                       // (let a failed run end cleanly)
        __atomic_store_n(&W->quitting, 0, __ATOMIC_SEQ_CST);
        atomic_store(&cursor, 1);
        nxrt_teardown(NULL);
        atomic_store(&cursor, 0);
    }
}
static void t_reboot_spinwait(void) { spinwait_round(0); }
static void t_reboot_spinwait_gates(void) { spinwait_round(NXRT_F_CORE_GATES); }

static const th_case cases[] = {
    TH_CASE(t_reboot_100, "CONTRACTS 8"),
    TH_CASE(t_reboot_gates, "CONTRACTS 8 + gates"),
    TH_CASE(t_quit_during_stop, "H11"),
    TH_CASE(t_reboot_spinwait, "CONTRACTS 8 stop protocol: preemption points"),
    TH_CASE(t_reboot_spinwait_gates, "CONTRACTS 8 stop protocol: preemption points + gates"),
};
TH_MAIN(cases)
