// The address arbiter. SPDX-License-Identifier: MIT
#include "tk.h"

#define A  tk_word(2)
#define AA tk_addr(2)
static void body_wait(TkThread *t) {
    atomic_store(&t->flag, 1);
    t->result = svc(0x34, AA, t->n >> 32, (uint32_t)t->n, (uint64_t)(int64_t)(intptr_t)t->arg);
    atomic_store(&t->flag, 2);
}
static void spawn_p(TkThread *t, uint32_t type, int32_t value, int64_t timeout, int prio) {
    t->n = (uint64_t)type << 32 | (uint32_t)value;
    t->arg = (void *)(intptr_t)timeout;
    tk_start(t, body_wait, prio, -1);
    for (uint64_t end = tk_ms() + 2000; !atomic_load(&t->flag);) { CHECK(tk_ms() < end); usleep(200); }
}
static void spawn(TkThread *t, uint32_t type, int32_t value, int64_t timeout) { spawn_p(t, type, value, timeout, 44); }

static void t_wait_rules(void) {
    tk_boot(0);
    TkThread a = {0}, b = {0}, c = {0}, d = {0}, e = {0};
    *A = 5;
    spawn(&a, 0, 5, -1);                              // WaitIfLessThan(5): 5 is not less
    CHECK(tk_wait_done(&a, 2000)); CHECK_EQ(a.result, NXRT_R_INVALID_STATE);
    spawn(&b, 2, 4, -1);                              // WaitIfEqual(4): 5 is not equal
    CHECK(tk_wait_done(&b, 2000)); CHECK_EQ(b.result, NXRT_R_INVALID_STATE);
    spawn(&c, 2, 5, 0);                               // would wait, timeout 0
    CHECK(tk_wait_done(&c, 2000)); CHECK_EQ(c.result, NXRT_R_TIMEOUT);
    spawn(&d, 7, 5, -1);
    CHECK(tk_wait_done(&d, 2000)); CHECK_EQ(d.result, NXRT_R_INVALID_ENUM);
    uint64_t t0 = tk_ms();
    spawn(&e, 2, 5, 40000000);                        // 40 ms
    CHECK(tk_wait_done(&e, 2000)); CHECK_EQ(e.result, NXRT_R_TIMEOUT);
    CHECK(tk_ms() - t0 >= 38);
    tk_stop_all();
}

static void t_wait_and_signal(void) {
    tk_boot(0);
    TkThread a = {0}, b = {0}, c = {0};
    *A = 3;
    spawn(&a, 1, 5, -1);                              // DecrementAndWaitIfLessThan(5): 3 -> 2, waits
    tk_sleep_ms(30);
    CHECK_EQ(__atomic_load_n(A, __ATOMIC_SEQ_CST), 2);   // (the kernel wrote it on the waiting thread)
    CHECK_EQ(atomic_load(&a.flag), 1);
    spawn(&b, 0, 5, -1);
    spawn(&c, 2, 2, -1);
    tk_sleep_ms(30);
    CHECK_EQ(svc(0x35, AA, 0, 0, 1), 0);              // Signal, count 1: exactly one wakes
    tk_sleep_ms(50);
    CHECK_EQ(atomic_load(&a.done) + atomic_load(&b.done) + atomic_load(&c.done), 1);
    CHECK_EQ(svc(0x35, AA, 0, 0, 0), 0);              // count 0: all
    CHECK(tk_wait_done(&a, 2000)); CHECK(tk_wait_done(&b, 2000)); CHECK(tk_wait_done(&c, 2000));
    CHECK_EQ(a.result | b.result | c.result, 0);
    CHECK_EQ(svc(0x35, AA, 9, 0, 0), NXRT_R_INVALID_ENUM);
    tk_stop_all();
}

static void t_signal_modes(void) {
    tk_boot(0);
    *A = 10;
    CHECK_EQ(svc(0x35, AA, 1, 9, 1), NXRT_R_INVALID_STATE);   // SignalAndIncrementIfEqual: not equal
    CHECK_EQ(*A, 10);
    CHECK_EQ(svc(0x35, AA, 1, 10, 1), 0);
    CHECK_EQ(*A, 11);
    // SignalAndModifyByWaitingCountIfEqual
    CHECK_EQ(svc(0x35, AA, 2, 11, 1), 0);             // no waiter: value + 1
    CHECK_EQ(*A, 12);
    CHECK_EQ(svc(0x35, AA, 2, 99, 1), NXRT_R_INVALID_STATE);
    TkThread a = {0}, b = {0};
    spawn(&a, 2, 12, -1);
    spawn(&b, 2, 12, -1);
    tk_sleep_ms(40);
    CHECK_EQ(svc(0x35, AA, 2, 12, 1), 0);             // 2 waiters > count 1: value unchanged, one wakes
    CHECK_EQ(*A, 12);
    tk_sleep_ms(40);
    CHECK_EQ(atomic_load(&a.done) + atomic_load(&b.done), 1);
    CHECK_EQ(svc(0x35, AA, 2, 12, 1), 0);             // 1 waiter <= count 1: value - 1
    CHECK_EQ(*A, 11);
    CHECK(tk_wait_done(&a, 2000)); CHECK(tk_wait_done(&b, 2000));
    TkThread c = {0};
    spawn(&c, 2, 11, -1);
    tk_sleep_ms(40);
    CHECK_EQ(svc(0x35, AA, 2, 11, 0), 0);             // count <= 0 with a waiter: value - 2, all wake
    CHECK_EQ(*A, 9);
    CHECK(tk_wait_done(&c, 2000));
    tk_stop_all();
}

// Zero-timeout polling (back-off, waitsync.c): a loop of WaitForAddress polls with the word unchanged is slowed down and
// mostly sleeps; once the word changes, the next poll sees it at once (INVALID_STATE: the condition no longer holds).
static uint64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static uint64_t thread_cpu_ns(void) { struct timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static _Atomic uint64_t zp_wall, zp_cpu, zp_seen_ns;
static _Atomic int zp_phase;
static void body_spin(TkThread *t) {
    uint64_t w0 = mono_ns(), c0 = thread_cpu_ns();
    for (int i = 0; i < 1000; i++)
        if (svc(0x34, AA, 2, 5, 0) != NXRT_R_TIMEOUT) { t->result = 99; return; }
    zp_wall = mono_ns() - w0; zp_cpu = thread_cpu_ns() - c0;
    atomic_store(&zp_phase, 1);
    while (atomic_load(&zp_phase) != 2) usleep(100);
    uint64_t t1 = mono_ns();
    t->result = svc(0x34, AA, 2, 5, 0);
    zp_seen_ns = mono_ns() - t1;
}
static void t_zero_timeout_poll_backoff(void) {
    tk_boot(0);
    TkThread a = {0};
    *A = 5;
    tk_start(&a, body_spin, 44, -1);
    CHECK(tk_wait_flag(&zp_phase, 1, 5000));
    CHECK(zp_wall >= 40000000ull);                     // backed off (free-running polls: microseconds)
    CHECK(zp_cpu * 4 < zp_wall);                       // mostly asleep
    CHECK(zp_wall < 2000000000ull);                    // capped
    __atomic_store_n(A, 6, __ATOMIC_SEQ_CST);
    atomic_store(&zp_phase, 2);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, NXRT_R_INVALID_STATE);
    CHECK(zp_seen_ns < 5000000ull);
    tk_stop_all();
}

// Wake order (12-01): SignalToAddress with a count wakes the higher priority first, then the longest waiting (as the
// console does; it used to wake in list order, the newest first, whatever the priority). w0, w1, w2 at 30, w3 at 20.
static void t_signal_tie_order(void) {
    tk_boot(0);
    TkThread w[4] = {{0}};
    const int prio[4] = {30, 30, 30, 20};
    *A = 5;
    for (int i = 0; i < 4; i++) { spawn_p(&w[i], 2, 5, -1, prio[i]); tk_sleep_ms(30); }
    const int want[4] = {3, 0, 1, 2};
    for (int k = 0; k < 4; k++) {
        CHECK_EQ(svc(0x35, AA, 0, 0, 1), 0);
        CHECKF(tk_wait_done(&w[want[k]], 2000), "signal %d: waiter %d (priority %d) did not wake", k, want[k], prio[want[k]]);
        CHECK_EQ(w[want[k]].result, 0);
        tk_sleep_ms(10);
        for (int j = k + 1; j < 4; j++) CHECK_EQ(atomic_load(&w[want[j]].flag), 1);
    }
    tk_stop_all();
}

// Kernel updates of the word are compare-and-swap (12-01): a guest atomic add racing SignalToAddress
// (IncrementIfEqual, ModifyByWaitingCountIfEqual) is never lost. One thread adds 1 << 16 with host atomics while
// another signals with the value it just read; the final word must count every add and every successful signal.
static _Atomic int cr_stop;
static void body_cr_add(TkThread *t) {
    for (uint64_t i = 0; i < t->n; i++) __atomic_fetch_add(A, 1u << 16, __ATOMIC_SEQ_CST);
    atomic_store(&cr_stop, 1);
}
static void body_cr_signal(TkThread *t) {
    for (unsigned it = 0; !atomic_load(&cr_stop); it++) {
        uint32_t v = __atomic_load_n(A, __ATOMIC_SEQ_CST);
        if (svc(0x35, AA, (it & 1) ? 1 : 2, v, 1) == 0) t->n++;   // +1 each (no waiter)
        t->result++;
    }
}
static void t_arbiter_cas_race(void) {
    tk_boot(0);
    TkThread a = {0}, s = {0};
    *A = 0;
    a.n = getenv("TK_LONG") ? 20000000 : 4000000;
    tk_start(&s, body_cr_signal, 44, -1);
    tk_start(&a, body_cr_add, 44, -1);
    CHECK(tk_wait_done(&a, 30000));
    CHECK(tk_wait_done(&s, 2000));
    uint32_t want = (uint32_t)(a.n << 16) + (uint32_t)s.n, got = __atomic_load_n(A, __ATOMIC_SEQ_CST);
    fprintf(stderr, "    (cas race: %llu signals, %llu updated)\n", (unsigned long long)s.result, (unsigned long long)s.n);
    CHECKF(got == want, "word %x, want %x: %d guest adds were lost", got, want, (int)((want - got) >> 16));
    CHECK(s.n > 1000);
    tk_stop_all();
}

static const th_case cases[] = {
    TH_CASE(t_zero_timeout_poll_backoff, "CONTRACTS 5 WaitForAddress zero-timeout poll"),
    TH_CASE(t_wait_rules, "CONTRACTS 5 WaitForAddress"),
    TH_CASE(t_wait_and_signal, "CONTRACTS 5 SignalToAddress"),
    TH_CASE(t_signal_modes, "CONTRACTS 5 SignalToAddress"),
    TH_CASE(t_signal_tie_order, "CONTRACTS 5 SignalToAddress wake order"),
    TH_CASE(t_arbiter_cas_race, "CONTRACTS 5 SignalToAddress compare-and-swap"),
};
TH_MAIN(cases)
