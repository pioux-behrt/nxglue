// Horizon mutex words and condition-variable keys: one test per rule of CONTRACTS 5.
// The lock / unlock helpers do what the SDK does in user space around ArbitrateLock / ArbitrateUnlock.
// SPDX-License-Identifier: MIT
#include "tk.h"

#define M  tk_word(0)
#define MA tk_addr(0)
#define K  tk_word(1)
#define KA tk_addr(1)
static uint32_t ld(uint32_t *p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
static bool cas(uint32_t *p, uint32_t *e, uint32_t v) { return __atomic_compare_exchange_n(p, e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }

static void m_lock(uint32_t *m, uint64_t addr, uint32_t tag) {
    for (;;) {
        uint32_t v = 0;
        if (cas(m, &v, tag)) return;
        if (!(v & WAITERS)) { if (!cas(m, &v, v | WAITERS)) continue; v |= WAITERS; }
        CHECK_EQ(svc(0x1A, v & ~WAITERS, addr, tag, 0), 0);
        if ((ld(m) & ~WAITERS) == tag) return;
    }
}
static void m_unlock(uint32_t *m, uint64_t addr, uint32_t tag) {
    uint32_t v = tag;
    if (cas(m, &v, 0)) return;
    CHECK_EQ(svc(0x1B, addr, 0, 0, 0), 0);
}

// ArbitrateLock returns at once when the word is no longer "owner | waiters" (the caller tries again in user space).
static void body_stale(TkThread *t) {
    *M = 0x999;
    t->result = svc(0x1A, 0x555, MA, t->handle, 0);
    t->n = ld(M);
}
static void t_mutex_stale_owner(void) {
    tk_boot(0);
    TkThread a = {0};
    tk_start(&a, body_stale, 44, -1);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, 0);
    CHECK_EQ(a.n, 0x999);
    tk_stop_all();
}

// Hand-over: ArbitrateUnlock gives the word to the highest-priority waiter (its tag; the waiters bit if more wait);
// nobody waiting: the word becomes 0.
static _Atomic int order[4], norder;
static void body_waiter(TkThread *t) {
    uint32_t owner = (uint32_t)t->n;
    atomic_store(&t->flag, 1);
    t->result = svc(0x1A, owner, MA, t->handle, 0);
    t->n = ld(M);
    order[atomic_fetch_add(&norder, 1)] = (int)t->handle;
    atomic_store(&t->flag, 2);
    CHECK(tk_wait_flag(&t->flag, 3, 5000));
}
static void t_mutex_handover_priority(void) {
    tk_boot(0);
    const uint32_t owner = 0x777;   // "a thread" that holds the mutex; the test plays it
    *M = owner | WAITERS;
    TkThread w[3] = {{0}};
    const int prio[3] = {40, 20, 30};
    for (int i = 0; i < 3; i++) {
        w[i].n = owner;
        tk_start(&w[i], body_waiter, prio[i], -1);
        CHECK(tk_wait_flag(&w[i].flag, 1, 2000));
    }
    tk_sleep_ms(50);   // all three are in the kernel now
    CHECK_EQ(ld(M), owner | WAITERS);
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);
    CHECK(tk_wait_flag(&w[1].flag, 2, 2000));         // priority 20 first
    CHECK_EQ(w[1].result, 0);
    CHECK_EQ(w[1].n, w[1].handle | WAITERS);          // its tag, and others still wait
    tk_sleep_ms(20);
    CHECK_EQ(atomic_load(&norder), 1);                // exactly one woke
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);
    CHECK(tk_wait_flag(&w[2].flag, 2, 2000));         // then priority 30
    CHECK_EQ(w[2].n, w[2].handle | WAITERS);
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);
    CHECK(tk_wait_flag(&w[0].flag, 2, 2000));
    CHECK_EQ(w[0].n, w[0].handle);                    // the last waiter: no waiters bit
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);
    CHECK_EQ(ld(M), 0);                               // nobody waits: free
    for (int i = 0; i < 3; i++) { atomic_store(&w[i].flag, 3); CHECK(tk_wait_done(&w[i], 2000)); }
    tk_stop_all();
}

// Mutual exclusion under contention (gates off and on).
static uint64_t counter;
static void body_contend(TkThread *t) {
    for (int i = 0; i < 20000; i++) {
        m_lock(M, MA, t->handle);
        uint64_t c = counter;
        if ((i & 255) == 0) sched_yield();
        counter = c + 1;
        m_unlock(M, MA, t->handle);
    }
}
static void contend(uint32_t flags) {
    tk_boot(flags);
    TkThread th[4] = {{0}};
    for (int i = 0; i < 4; i++) tk_start(&th[i], body_contend, 40 + i % 2, i % 2);
    for (int i = 0; i < 4; i++) CHECK(tk_wait_done(&th[i], 50000));
    CHECK_EQ(counter, 80000);
    CHECK_EQ(ld(M), 0);
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    tk_stop_all();
}
static void t_mutex_contended(void) { contend(0); }
static void t_mutex_contended_gates(void) { contend(NXRT_F_CORE_GATES); }

// WaitProcessWideKeyAtomic releases the mutex and sets the key word; a signal hands the mutex back to the waiter
// before it returns; the key word is cleared when no waiter is left.
static void body_cv_wait(TkThread *t) {
    m_lock(M, MA, t->handle);
    atomic_store(&t->flag, 1);
    t->result = svc(0x1C, MA, KA, t->handle, (uint64_t)(int64_t)t->n);
    t->n = ld(M);
    atomic_store(&t->flag, 2);
    if (t->result == 0) m_unlock(M, MA, t->handle);
}
static bool wait_word(uint32_t *p, uint32_t want, unsigned ms) {
    for (uint64_t end = tk_ms() + ms; ld(p) != want;) { if (tk_ms() > end) return false; usleep(200); }
    return true;
}
static void t_condvar_signal(void) {
    tk_boot(0);
    TkThread a = {0};
    a.n = (uint64_t)-1;
    tk_start(&a, body_cv_wait, 44, -1);
    CHECK(wait_word(K, 1, 2000));                     // waiting: the key word says so
    CHECK_EQ(ld(M), 0);                               // and the mutex was released
    CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);
    CHECK(tk_wait_flag(&a.flag, 2, 2000));
    CHECK_EQ(a.result, 0);
    CHECK_EQ(a.n & ~WAITERS, a.handle);               // returned owning the mutex
    CHECK_EQ(ld(K), 0);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(ld(M), 0);
    tk_stop_all();
}

// The signalled waiter whose mutex is held becomes that mutex's waiter and returns when it is handed over.
static void t_condvar_signal_mutex_held(void) {
    tk_boot(0);
    TkThread a = {0};
    a.n = (uint64_t)-1;
    tk_start(&a, body_cv_wait, 44, -1);
    CHECK(wait_word(K, 1, 2000));
    *M = 0x777;                                       // "another thread" took the mutex meanwhile
    CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);
    tk_sleep_ms(50);
    CHECK_EQ(atomic_load(&a.flag), 1);                // still waiting, now for the mutex
    CHECK_EQ(ld(M), 0x777 | WAITERS);
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);              // the owner unlocks through the kernel
    CHECK(tk_wait_flag(&a.flag, 2, 2000));
    CHECK_EQ(a.result, 0);
    CHECK_EQ(a.n, a.handle);
    CHECK(tk_wait_done(&a, 2000));
    tk_stop_all();
}

// Signal counts and order: count 1 wakes the highest-priority waiter only; count <= 0 wakes all; the key word
// stays 1 while a waiter is left.
static void t_condvar_counts(void) {
    tk_boot(0);
    TkThread w[3] = {{0}};
    const int prio[3] = {40, 20, 30};
    for (int i = 0; i < 3; i++) {
        w[i].n = (uint64_t)-1;
        tk_start(&w[i], body_cv_wait, prio[i], -1);
        CHECK(tk_wait_flag(&w[i].flag, 1, 2000));
        CHECK(wait_word(M, 0, 2000));                 // (it released the mutex: it is in the wait)
    }
    tk_sleep_ms(30);
    CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);
    CHECK(tk_wait_done(&w[1], 2000));                 // priority 20
    tk_sleep_ms(30);
    CHECK_EQ(atomic_load(&w[0].flag), 1); CHECK_EQ(atomic_load(&w[2].flag), 1);
    CHECK_EQ(ld(K), 1);
    CHECK_EQ(svc(0x1D, KA, (uint64_t)-1, 0, 0), 0);   // all
    CHECK(tk_wait_done(&w[0], 2000)); CHECK(tk_wait_done(&w[2], 2000));
    CHECK_EQ(ld(K), 0);
    CHECK_EQ(ld(M), 0);
    tk_stop_all();
}

// H1 (second half): a condvar wait that times out returns WITHOUT the mutex. The SDK takes it again itself; a
// kernel that retook it made the thread wait for a mutex it already held.
static void t_condvar_no_retake(void) {
    tk_boot(0);
    TkThread a = {0};
    a.n = 30000000;   // 30 ms
    tk_start(&a, body_cv_wait, 44, -1);
    CHECK(tk_wait_flag(&a.flag, 2, 3000));
    CHECK_EQ(a.result, NXRT_R_TIMEOUT);
    CHECKF(a.n == 0, "after a timeout the mutex word is %x: the kernel retook the mutex", (unsigned)a.n);
    CHECK_EQ(ld(K), 0);   // nobody waits on the key any more (12-01; it used to stay 1 until the next signal)
    CHECK(tk_wait_done(&a, 2000));
    tk_stop_all();
}

// H1 (first half): a wake that races the timeout. The waker has handed the mutex to the waiter; the wait must
// then report success (the waker's result), never the timeout: "timeout" means "you do not hold the mutex".
// B signals in a burst around the moment A's timed wait comes back; the invariant is checked on every return.
// Where that moment lies is the host's business (Linux: tens of us past the deadline; Wine and a loaded box: a timer
// tick, a millisecond or more), so it is measured, not assumed (12-16: a fixed aim of +-60 us around the deadline
// never reached a Wine timeout under gate load, "0 timed out", 4 gates failed): every timeout reports how late it came
// back (race_late), and a run of wakes with no timeout widens the aim. The run lasts until both outcomes were seen
// RACE_MIN times (and at least t->n ms), with a cap.
#define RACE_MIN 20
static _Atomic uint64_t arm;          // A's deadline (real ns) for B to aim at; 0: none
static _Atomic int64_t race_late;     // how far past the deadline B's aim reaches (ns)
static _Atomic int race_stop, violations, oks, timeouts;
static void body_race_waiter(TkThread *t) {
    uint64_t start = tk_ms(), cap = t->n + 15000;
    unsigned quiet = 0;   // wakes since the last timeout
    m_lock(M, MA, t->handle);
    while (!atomic_load(&violations)) {
        uint64_t now = tk_ms();
        if (now >= start + cap) break;
        if (now >= start + t->n && atomic_load(&oks) >= RACE_MIN && atomic_load(&timeouts) >= RACE_MIN) break;
        uint64_t dl = nxrt_test_real_ns() + 1000000;
        atomic_store(&arm, dl);
        uint64_t r = svc(0x1C, MA, KA, t->handle, 1000000);   // 1 ms
        int64_t back = (int64_t)(nxrt_test_real_ns() - dl);
        uint32_t w = ld(M);
        if (r == 0) {
            atomic_fetch_add(&oks, 1);
            if ((w & ~WAITERS) != t->handle) atomic_fetch_add(&violations, 1);   // woken without the mutex
            if (++quiet >= 16) {   // B's aim ends before the host's timeout comes back: reach further
                int64_t l = atomic_load(&race_late);
                atomic_store(&race_late, l < 25000000 ? 2 * l : 50000000);
                quiet = 0;
            }
        } else {
            atomic_fetch_add(&timeouts, 1);
            if ((w & ~WAITERS) == t->handle) { atomic_fetch_add(&violations, 1); break; }   // "timeout" while owning it
            quiet = 0;
            atomic_store(&race_late, (back > 0 ? back : 0) + 50000);   // the measured lateness of this host's timeout
            m_lock(M, MA, t->handle);
        }
    }
    atomic_store(&race_stop, 1);
}
static void body_race_signaller(TkThread *t) {
    (void)t;
    for (unsigned it = 0; !atomic_load(&race_stop); it++) {
        uint64_t d = atomic_exchange(&arm, 0);
        if (!d) continue;
        int64_t late = atomic_load(&race_late);
        d += (uint64_t)(-60000 + (int64_t)(it % 9) * (late + 60000) / 8);   // aim from 60 us before the deadline to race_late after
        while (nxrt_test_real_ns() < d && !atomic_load(&arm) && !atomic_load(&race_stop)) {}
        while (nxrt_test_real_ns() < d + 100000 && !atomic_load(&arm) && !atomic_load(&race_stop)) svc(0x1D, KA, 1, 0, 0);
    }
}
static void t_condvar_timeout_race(void) {
    tk_boot(0);
    TkThread a = {0}, b = {0};
    atomic_store(&race_late, 60000);
    a.n = getenv("TK_LONG") ? 8000 : 1500;
    tk_start(&b, body_race_signaller, 44, -1);
    tk_start(&a, body_race_waiter, 44, -1);
    CHECK(tk_wait_done(&a, a.n + 20000));
    CHECK(tk_wait_done(&b, 2000));
    fprintf(stderr, "    (timeout race: %d woken, %d timed out, aim reaches %lld us past the deadline)\n", atomic_load(&oks),
            atomic_load(&timeouts), (long long)(atomic_load(&race_late) / 1000));
    CHECKF(atomic_load(&violations) == 0, "a wait returned a result that contradicts the mutex word (%d woken, %d timed out)",
           atomic_load(&oks), atomic_load(&timeouts));
    CHECKF(atomic_load(&oks) >= RACE_MIN && atomic_load(&timeouts) >= RACE_MIN,
           "both outcomes must be exercised %d times (%d woken, %d timed out)", RACE_MIN, atomic_load(&oks), atomic_load(&timeouts));
    tk_stop_all();
}

// Key before release (12-01). Rule: WaitProcessWideKeyAtomic sets the key word to 1 before it gives the mutex up. The
// SDK reads the key in user space while it holds the mutex and signals only when it is non-zero, so a free mutex
// with key 0 during a wait is a lost wake. A watcher samples (mutex, then key) inside each wait: the key is preset to 2
// (not set yet), so a free mutex while it still reads 2 is the lost wake. Key 0 after the timeout is the 12-01 reset (no waiter left).
static _Atomic uint32_t kf_seq;       // odd: the waiter is inside its wait SVC (only the kernel writes M and K)
static _Atomic int kf_stop, kf_bad, kf_rounds;
static void body_kf_waiter(TkThread *t) {
    uint64_t end = tk_ms() + t->n;
    while (tk_ms() < end && !atomic_load(&kf_bad)) {
        m_lock(M, MA, t->handle);
        __atomic_store_n(K, 2, __ATOMIC_SEQ_CST);   // 2 = not set yet (the kernel writes 1, and 0 after a timeout)
        atomic_fetch_add(&kf_seq, 1);
        svc(0x1C, MA, KA, t->handle, 20000);   // 20 us: times out, returns without the mutex
        atomic_fetch_add(&kf_seq, 1);
        atomic_fetch_add(&kf_rounds, 1);
    }
    atomic_store(&kf_stop, 1);
}
static void body_kf_watcher(TkThread *t) {
    (void)t;
    while (!atomic_load(&kf_stop)) {
        uint32_t s1 = atomic_load(&kf_seq);
        if (!(s1 & 1)) continue;
        uint32_t w = ld(M), k = ld(K);
        if (w == 0 && k == 2 && atomic_load(&kf_seq) == s1) atomic_fetch_add(&kf_bad, 1);
    }
}
static void t_condvar_key_before_release(void) {
    tk_boot(0);
    TkThread a = {0}, b = {0};
#ifdef _WIN32
    a.n = getenv("TK_LONG") ? 8000 : 3000;   // (a 20 us timed wait takes a timer tick there: about 16 ms)
#else
    a.n = getenv("TK_LONG") ? 8000 : 1000;
#endif
    tk_start(&b, body_kf_watcher, 44, -1);
    tk_start(&a, body_kf_waiter, 44, -1);
    CHECK(tk_wait_done(&a, 20000));
    CHECK(tk_wait_done(&b, 2000));
    fprintf(stderr, "    (key before release: %d waits)\n", atomic_load(&kf_rounds));
    CHECKF(atomic_load(&kf_bad) == 0, "the mutex was free while the key still read 0 (%d times in %d waits)",
           atomic_load(&kf_bad), atomic_load(&kf_rounds));
    CHECK(atomic_load(&kf_rounds) > 100);
    tk_stop_all();
}

// H2 "already ours". Rule: a thread never becomes a waiter of a mutex whose word names it as the owner (it could
// only be woken by itself). If the word already holds the waiter's tag when its condvar wait is signalled, the
// signal completes the wait: success, the thread owns the mutex.
static void t_already_ours(void) {
    tk_boot(0);
    TkThread a = {0};
    a.n = (uint64_t)-1;
    tk_start(&a, body_cv_wait, 44, -1);
    CHECK(wait_word(K, 1, 2000));
    __atomic_store_n(M, a.handle, __ATOMIC_SEQ_CST);  // the word names the waiter already
    CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);
    CHECKF(tk_wait_flag(&a.flag, 2, 1500), "the thread waits for a mutex it owns (word %x)", ld(M));
    CHECK_EQ(a.result, 0);
    CHECK_EQ(a.n & ~WAITERS, a.handle);
    CHECK(tk_wait_done(&a, 2000));
    tk_stop_all();
}

// CancelSynchronization ends a mutex or condvar wait of the target thread too (result Cancelled; ArbitrateLock
// reports OK and the caller looks at the word again).
static void t_cancel(void) {
    tk_boot(0);
    TkThread a = {0};
    a.n = (uint64_t)-1;
    tk_start(&a, body_cv_wait, 44, -1);
    CHECK(wait_word(K, 1, 2000));
    CHECK_EQ(svc(0x19, a.handle, 0, 0, 0), 0);
    CHECK(tk_wait_flag(&a.flag, 2, 2000));
    CHECK_EQ(a.result, NXRT_R_CANCELLED);
    CHECK_EQ(a.n, 0);                                 // without the mutex
    CHECK_EQ(svc(0x19, 0x100, 0, 0, 0), NXRT_R_INVALID_HANDLE);
    tk_stop_all();
}

// ---- 12-01 (proposal core-rt/20261201-eowfork-kernel-sync): wake order, waiters bit, key after a timeout.

// Rule: among equal priorities the thread that has waited longest goes first (the console's order); a higher
// priority still goes before. Mutex hand-over: three waiters at 30 in order w0, w1, w2, then one at 20.
static void t_mutex_tie_oldest_first(void) {
    tk_boot(0);
    atomic_store(&norder, 0);
    const uint32_t owner = 0x777;
    *M = owner | WAITERS;
    TkThread w[4] = {{0}};
    const int prio[4] = {30, 30, 30, 20};
    for (int i = 0; i < 4; i++) {
        w[i].n = owner;
        tk_start(&w[i], body_waiter, prio[i], -1);
        CHECK(tk_wait_flag(&w[i].flag, 1, 2000));
        tk_sleep_ms(30);                              // (it is in the kernel before the next one starts)
    }
    const int want[4] = {3, 0, 1, 2};
    for (int k = 0; k < 4; k++) {
        CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);
        CHECKF(tk_wait_flag(&w[want[k]].flag, 2, 2000), "hand-over %d: waiter %d (priority %d) did not get the mutex",
               k, want[k], prio[want[k]]);
        CHECK_EQ(w[want[k]].n, w[want[k]].handle | (k < 3 ? WAITERS : 0));
        tk_sleep_ms(10);
        CHECK_EQ(atomic_load(&norder), k + 1);
    }
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);
    CHECK_EQ(ld(M), 0);
    for (int i = 0; i < 4; i++) { atomic_store(&w[i].flag, 3); CHECK(tk_wait_done(&w[i], 2000)); }
    tk_stop_all();
}

// The same for condvar signals (count 1 each): w0, w1, w2 at 30, then w3 at 20; wake order w3, w0, w1, w2.
static void t_condvar_tie_oldest_first(void) {
    tk_boot(0);
    TkThread w[4] = {{0}};
    const int prio[4] = {30, 30, 30, 20};
    for (int i = 0; i < 4; i++) {
        w[i].n = (uint64_t)-1;
        tk_start(&w[i], body_cv_wait, prio[i], -1);
        CHECK(tk_wait_flag(&w[i].flag, 1, 2000));
        CHECK(wait_word(M, 0, 2000));
        tk_sleep_ms(30);
    }
    const int want[4] = {3, 0, 1, 2};
    for (int k = 0; k < 4; k++) {
        CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);
        CHECKF(tk_wait_done(&w[want[k]], 2000), "signal %d: waiter %d (priority %d) did not wake", k, want[k], prio[want[k]]);
        CHECK_EQ(w[want[k]].result, 0);
        for (int j = k + 1; j < 4; j++) CHECK_EQ(atomic_load(&w[want[j]].flag), 1);
    }
    CHECK_EQ(ld(K), 0);
    CHECK_EQ(ld(M), 0);
    tk_stop_all();
}

// A signalled condvar waiter whose mutex is held queues for the mutex from the signal on: a thread already waiting
// for that mutex (same priority) gets it first, though it started waiting later.
static void t_condvar_mutex_queue_order(void) {
    tk_boot(0);
    atomic_store(&norder, 0);
    TkThread y = {0}, x = {0};
    y.n = (uint64_t)-1;
    tk_start(&y, body_cv_wait, 30, -1);               // y: the condvar wait (the older wait)
    CHECK(wait_word(K, 1, 2000));
    CHECK(wait_word(M, 0, 2000));
    const uint32_t owner = 0x777;
    *M = owner | WAITERS;                             // "another thread" holds the mutex
    x.n = owner;
    tk_start(&x, body_waiter, 30, -1);                // x: waits for the mutex
    CHECK(tk_wait_flag(&x.flag, 1, 2000));
    tk_sleep_ms(30);
    CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);              // y now waits for the mutex too, behind x
    tk_sleep_ms(20);
    CHECK_EQ(atomic_load(&y.flag), 1);
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);
    CHECKF(tk_wait_flag(&x.flag, 2, 2000), "the mutex went to the signalled condvar waiter before the older mutex waiter");
    CHECK_EQ(x.n, x.handle | WAITERS);
    CHECK_EQ(atomic_load(&y.flag), 1);
    CHECK_EQ(svc(0x1B, MA, 0, 0, 0), 0);              // (x's unlock)
    CHECK(tk_wait_flag(&y.flag, 2, 2000));
    CHECK_EQ(y.result, 0);
    CHECK_EQ(y.n, y.handle);
    CHECK(tk_wait_done(&y, 2000));                    // (y unlocked in user space)
    CHECK_EQ(ld(M), 0);
    atomic_store(&x.flag, 3);
    CHECK(tk_wait_done(&x, 2000));
    tk_stop_all();
}

// Rule: when the kernel gives a free mutex word to a signalled thread while other threads wait on that word, the
// word keeps the waiters bit. Without it the new owner's user-space unlock stores 0 and the waiters sleep for ever.
static void t_mutex_take_keeps_waiters_bit(void) {
    tk_boot(0);
    atomic_store(&norder, 0);
    TkThread y = {0}, x = {0};
    y.n = (uint64_t)-1;
    tk_start(&y, body_cv_wait, 30, -1);
    CHECK(wait_word(K, 1, 2000));
    CHECK(wait_word(M, 0, 2000));
    const uint32_t owner = 0x777;
    *M = owner | WAITERS;
    x.n = owner;
    tk_start(&x, body_waiter, 30, -1);
    CHECK(tk_wait_flag(&x.flag, 1, 2000));
    tk_sleep_ms(30);
    __atomic_store_n(M, 0, __ATOMIC_SEQ_CST);         // the owner stored 0 itself: free, with x still waiting
    CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);              // y takes the free word
    CHECK(tk_wait_flag(&y.flag, 2, 2000));
    CHECKF(y.n == (y.handle | WAITERS), "y took the word as %x with a waiter left (want the waiters bit)", (unsigned)y.n);
    CHECKF(tk_wait_flag(&x.flag, 2, 1500), "y's unlock did not wake the mutex waiter (word %x)", ld(M));
    CHECK_EQ(x.n, x.handle);
    CHECK(tk_wait_done(&y, 2000));
    atomic_store(&x.flag, 3);
    CHECK(tk_wait_done(&x, 2000));
    tk_stop_all();
}

// Timeout 0 does not wait: Timeout, without the mutex, and the key reads 0 when nobody else waits. A timed-out wait
// leaves the key 1 while another thread still waits on it.
static void t_condvar_timeout_key(void) {
    tk_boot(0);
    TkThread z = {0}, a = {0}, b = {0};
    z.n = 0;
    tk_start(&z, body_cv_wait, 44, -1);
    CHECK(tk_wait_flag(&z.flag, 2, 2000));
    CHECK_EQ(z.result, NXRT_R_TIMEOUT);
    CHECK_EQ(z.n, 0);
    CHECK_EQ(ld(K), 0);
    CHECK(tk_wait_done(&z, 2000));
    a.n = (uint64_t)-1;
    tk_start(&a, body_cv_wait, 44, -1);
    CHECK(wait_word(K, 1, 2000));
    CHECK(wait_word(M, 0, 2000));
    b.n = 20000000;                                   // 20 ms
    tk_start(&b, body_cv_wait, 44, -1);
    CHECK(tk_wait_flag(&b.flag, 2, 2000));
    CHECK_EQ(b.result, NXRT_R_TIMEOUT);
    CHECK_EQ(ld(K), 1);                               // a still waits
    CHECK_EQ(svc(0x1D, KA, 1, 0, 0), 0);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, 0);
    CHECK_EQ(ld(K), 0);
    tk_stop_all();
}

// Stress (lost wakes): producers and consumers of one counter under one mutex and condvar, SDK-style (a producer
// signals only when it reads a non-zero key), equal priorities, consumers that never time out, and one thread that
// keeps timing out on the same key (its key resets interleave with the real waits). A lost wake hangs a consumer:
// the test then fails on its time limit.
#define PC_PROD 2
#define PC_CONS 3
static uint64_t pc_items, pc_taken;                  // (under the mutex)
static _Atomic int pc_fin;
static uint64_t pc_n(void) { return getenv("TK_LONG") ? 200000 : 40000; }
static void body_pc_prod(TkThread *t) {
    for (uint64_t i = 0; i < t->n; i++) {
        m_lock(M, MA, t->handle);
        pc_items++;
        if (ld(K)) svc(0x1D, KA, 1, 0, 0);
        m_unlock(M, MA, t->handle);
        if ((i & 63) == 0) sched_yield();
    }
}
static void body_pc_cons(TkThread *t) {
    const uint64_t total = pc_n() * PC_PROD;
    m_lock(M, MA, t->handle);
    for (;;) {
        while (pc_items == 0 && pc_taken < total) {
            uint64_t r = svc(0x1C, MA, KA, t->handle, (uint64_t)-1);
            if (r != 0) { t->result = r; m_lock(M, MA, t->handle); }
        }
        if (pc_taken >= total) break;
        pc_items--;
        if (++pc_taken == total) svc(0x1D, KA, (uint64_t)-1, 0, 0);   // the last one: everybody out
        t->n++;
    }
    m_unlock(M, MA, t->handle);
}
static void body_pc_timer(TkThread *t) {
    while (!atomic_load(&pc_fin)) {
        m_lock(M, MA, t->handle);
        uint64_t r = svc(0x1C, MA, KA, t->handle, 50000);   // 50 us
        if (r == 0) {                                        // signalled: it holds the mutex; pass the wake on
            if (pc_items) svc(0x1D, KA, 1, 0, 0);
            m_unlock(M, MA, t->handle);
        }
        t->n++;
    }
}
static void t_condvar_lost_wake_stress(void) {
    tk_boot(0);
    TkThread p[PC_PROD] = {{0}}, c[PC_CONS] = {{0}}, tm = {0};
    for (int i = 0; i < PC_CONS; i++) tk_start(&c[i], body_pc_cons, 40, -1);
    tk_start(&tm, body_pc_timer, 40, -1);
    for (int i = 0; i < PC_PROD; i++) { p[i].n = pc_n(); tk_start(&p[i], body_pc_prod, 40, -1); }
    for (int i = 0; i < PC_PROD; i++) CHECK(tk_wait_done(&p[i], 30000));
    uint64_t sum = 0;
    for (int i = 0; i < PC_CONS; i++) {
        CHECKF(tk_wait_done(&c[i], 10000), "consumer %d sleeps with %llu items left (a lost wake)", i,
               (unsigned long long)pc_items);
        CHECK_EQ(c[i].result, 0);
        sum += c[i].n;
    }
    atomic_store(&pc_fin, 1);
    CHECK(tk_wait_done(&tm, 2000));
    fprintf(stderr, "    (lost-wake stress: %llu items, %llu timed waits)\n", (unsigned long long)sum, (unsigned long long)tm.n);
    CHECK_EQ(sum, pc_n() * PC_PROD);
    CHECK_EQ(pc_items, 0);
    CHECK_EQ(ld(M), 0);
    tk_stop_all();
}

static const th_case cases[] = {
    TH_CASE(t_mutex_stale_owner, "CONTRACTS 5 ArbitrateLock"),
    TH_CASE(t_mutex_handover_priority, "CONTRACTS 5 hand-over, wake order"),
    TH_CASE(t_mutex_contended, "CONTRACTS 5 mutex"),
    TH_CASE(t_mutex_contended_gates, "CONTRACTS 5 mutex + gates"),
    TH_CASE(t_condvar_signal, "CONTRACTS 5 condvar"),
    TH_CASE(t_condvar_signal_mutex_held, "CONTRACTS 5 condvar"),
    TH_CASE(t_condvar_counts, "CONTRACTS 5 condvar wake order"),
    TH_CASE(t_condvar_no_retake, "H1"),
    TH_CASE(t_condvar_timeout_race, "H1"),
    TH_CASE(t_condvar_key_before_release, "CONTRACTS 5 condvar key order"),
    TH_CASE(t_already_ours, "H2"),
    TH_CASE(t_cancel, "CONTRACTS 5 cancel"),
    TH_CASE(t_mutex_tie_oldest_first, "CONTRACTS 5 hand-over, wake order"),
    TH_CASE(t_condvar_tie_oldest_first, "CONTRACTS 5 condvar wake order"),
    TH_CASE(t_condvar_mutex_queue_order, "CONTRACTS 5 condvar wake order"),
    TH_CASE(t_mutex_take_keeps_waiters_bit, "CONTRACTS 5 waiters bit"),
    TH_CASE(t_condvar_timeout_key, "CONTRACTS 5 condvar timeout"),
    TH_CASE(t_condvar_lost_wake_stress, "CONTRACTS 5 condvar lost wake"),
};
TH_MAIN(cases)
