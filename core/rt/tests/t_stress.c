// Random programs of mutexes, condition variables and the address arbiter on 8 guest threads, with invariants:
// mutual exclusion (an owner word per mutex), the condvar hand-over (a successful wait returns holding the mutex),
// a producer / consumer count that never goes below zero and balances at the end, no thread stuck at the end.
// NXRT_STRESS_S seconds per case (default 10; `make test-stress`: 60), with core gates off and on.
// SPDX-License-Identifier: MIT
#include "tk.h"

#define NT 8
#define NM 4
static uint32_t ld(uint32_t *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static bool cas(uint32_t *p, uint32_t *e, uint32_t v) { return __atomic_compare_exchange_n(p, e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
static _Atomic int stop, bad;
static _Atomic uint64_t inside[NM], ops_m[NM], produced, consumed, cv_waits, cv_timeouts, arb_waits;
static int64_t queue_n;   // (mutex 0)

#define FAILV(...) do { fprintf(stdout, "    " __VA_ARGS__); atomic_store(&bad, 1); } while (0)
static void m_lock(int i, uint32_t tag) {
    uint32_t *m = tk_word(i);
    for (;;) {
        uint32_t v = 0;
        if (cas(m, &v, tag)) return;
        if (!(v & WAITERS)) { if (!cas(m, &v, v | WAITERS)) continue; v |= WAITERS; }
        uint64_t r = svc(0x1A, v & ~WAITERS, tk_addr(i), tag, 0);
        if (r) FAILV("ArbitrateLock -> %llx\n", (unsigned long long)r);
        if ((ld(m) & ~WAITERS) == tag) return;
    }
}
static void m_unlock(int i, uint32_t tag) {
    uint32_t v = tag;
    if (cas(tk_word(i), &v, 0)) return;
    uint64_t r = svc(0x1B, tk_addr(i), 0, 0, 0);
    if (r) FAILV("ArbitrateUnlock -> %llx\n", (unsigned long long)r);
}
static void enter(int i, uint32_t tag) {
    uint64_t z = 0;
    if (!atomic_compare_exchange_strong(&inside[i], &z, tag)) FAILV("mutex %d: %u inside while %llu is\n", i, tag, (unsigned long long)z);
}
static void leave(int i, uint32_t tag) {
    uint64_t t = tag;
    if (!atomic_compare_exchange_strong(&inside[i], &t, 0)) FAILV("mutex %d: left by %u, held by %llu\n", i, tag, (unsigned long long)t);
}

#define KEY tk_addr(8)
#define ARB tk_word(9)
#define ARBA tk_addr(9)
static void body(TkThread *t) {
    uint64_t s = t->n * 0x9E3779B97F4A7C15ull + 1;
    uint32_t tag = t->handle;
    while (!atomic_load(&stop) && !atomic_load(&bad)) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        int op = (int)(s % 10), i = (int)((s >> 8) % NM);
        if (op < 5) {   // a critical section, sometimes with a yield inside
            m_lock(i, tag);
            enter(i, tag);
            atomic_fetch_add(&ops_m[i], 1);
            if ((s >> 16) % 4 == 0) svc(0x0B, 0, 0, 0, 0);
            leave(i, tag);
            m_unlock(i, tag);
        } else if (op < 7) {   // consumer on mutex 0 / KEY
            m_lock(0, tag);
            enter(0, tag);
            for (int tries = 0; queue_n == 0 && tries < 3 && !atomic_load(&stop); tries++) {   // (then gives up: someone must produce)
                leave(0, tag);
                uint64_t r = svc(0x1C, tk_addr(0), KEY, tag, 1000000);   // 1 ms
                atomic_fetch_add(&cv_waits, 1);
                if (r == NXRT_R_TIMEOUT) { atomic_fetch_add(&cv_timeouts, 1); m_lock(0, tag); }   // (no retake on a timeout)
                else if (r) FAILV("WaitProcessWideKey -> %llx\n", (unsigned long long)r);
                else if ((ld(tk_word(0)) & ~WAITERS) != tag) FAILV("woken without the mutex: word %x, tag %x\n", ld(tk_word(0)), tag);
                enter(0, tag);
            }
            if (queue_n > 0) { queue_n--; atomic_fetch_add(&consumed, 1); }
            if (queue_n < 0) FAILV("queue below zero\n");
            leave(0, tag);
            m_unlock(0, tag);
        } else if (op < 9) {   // producer
            m_lock(0, tag);
            enter(0, tag);
            queue_n++;
            atomic_fetch_add(&produced, 1);
            leave(0, tag);
            svc(0x1D, KEY, 1, 0, 0);
            m_unlock(0, tag);
        } else {   // the arbiter: wait while the word is unchanged, or bump it and wake all
            uint32_t v = ld(ARB);
            if ((s >> 20) & 1) {
                uint64_t r = svc(0x34, ARBA, 2, v, 500000);   // WaitIfEqual, 0.5 ms
                atomic_fetch_add(&arb_waits, 1);
                if (r && r != NXRT_R_TIMEOUT && r != NXRT_R_INVALID_STATE) FAILV("WaitForAddress -> %llx\n", (unsigned long long)r);
            } else {
                __atomic_add_fetch(ARB, 1, __ATOMIC_SEQ_CST);
                svc(0x35, ARBA, 0, 0, 0);
            }
        }
    }
}

static unsigned seconds(void) {
    const char *e = getenv("NXRT_STRESS_S");
    unsigned n = e ? (unsigned)atoi(e) : 10;
    return n ? n : 10;
}
static void run(uint32_t flags) {
    tk_boot(flags);
    TkThread t[NT];
    memset(t, 0, sizeof t);
    for (int i = 0; i < NT; i++) {
        t[i].n = (uint64_t)i + 1;
        tk_start(&t[i], body, 40 + i % 4, i % 2 ? -1 : i % 4);
    }
    unsigned s = seconds();
    for (unsigned k = 0; k < s * 10 && !atomic_load(&bad); k++) tk_sleep_ms(100);
    atomic_store(&stop, 1);
    for (int i = 0; i < 20 && atomic_load(&cv_waits) == 0; i++) svc(0x1D, KEY, (uint64_t)-1, 0, 0);
    bool all = true;
    for (int i = 0; i < NT; i++) {
        bool d = false;
        for (int k = 0; k < 100 && !(d = tk_wait_done(&t[i], 100)); k++) svc(0x1D, KEY, (uint64_t)-1, 0, 0);
        all &= d;
    }
    if (!all) nxrt_dump_threads();
    CHECK(all);
    CHECK(!atomic_load(&bad));
    uint64_t m = 0;
    for (int i = 0; i < NM; i++) m += atomic_load(&ops_m[i]);
    fprintf(stdout, "    %us: %llu critical sections, %llu produced, %llu consumed (queue %lld), %llu condvar waits (%llu timeouts), %llu arbiter waits, %llu SVCs, %llu gate give-ups\n",
            s, (unsigned long long)m, (unsigned long long)atomic_load(&produced), (unsigned long long)atomic_load(&consumed), (long long)queue_n,
            (unsigned long long)atomic_load(&cv_waits), (unsigned long long)atomic_load(&cv_timeouts), (unsigned long long)atomic_load(&arb_waits),
            (unsigned long long)tk_stats().svcs, (unsigned long long)tk_stats().gate_give_ups);
    CHECK_EQ((int64_t)(atomic_load(&produced) - atomic_load(&consumed)), queue_n);
    CHECK(m > 1000);
    CHECK(atomic_load(&consumed) > 10);
    for (int i = 0; i < NM; i++) CHECK_EQ(ld(tk_word(i)), 0);
    tk_stop_all();
}
static void t_stress_gates_off(void) { run(0); }
static void t_stress_gates_on(void) { run(NXRT_F_CORE_GATES); }

static const th_case cases[] = {
    TH_CASE(t_stress_gates_off, "CONTRACTS 5 (random programs)"),
    TH_CASE(t_stress_gates_on, "CONTRACTS 5 (random programs, core gates)"),
};
TH_MAIN(cases)
