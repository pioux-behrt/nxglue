// tests/unit/t_sdk_os.c: the nn::os sync rows (src/sdk/os.c) on a pthread fake of the kernel's sync SVCs, with
// contention: exclusion, recursion counts, no lost wake-up, timeouts, auto / manual clear, barrier rounds, the
// struct bytes each Initialize writes, and the bytes of a static (all-zero) object. The fake follows the kernel's
// rules (core/rt src/kernel/sync.c + arbiter.c, CONTRACTS 5): mutex hand-off to the first waiter, a condvar waiter
// moved to the mutex's waiters when the mutex is taken, a timed-out waiter returns without the mutex.
// Guest addresses are host addresses here (g2h is the identity). SPDX-License-Identifier: MIT
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../th.h"
#include "syshost_sdk.h"

// ---- the fake kernel
#define W 0x40000000u
enum { K_NONE, K_MUTEX, K_CONDVAR, K_ARB };
typedef struct Waiter { struct Waiter *next; int kind; uint64_t addr, mutex; uint32_t tag; } Waiter;
static pthread_mutex_t K = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t KC = PTHREAD_COND_INITIALIZER;
static Waiter *wl;
static unsigned long n_arb_lock, n_arb_unlock, n_wait_key, n_signal_key, n_wait_addr, n_signal_addr;
static uint32_t *U(uint64_t a) { return (uint32_t *)(uintptr_t)a; }
static void wl_add(Waiter *w) { Waiter **p = &wl; while (*p) p = &(*p)->next; w->next = NULL; *p = w; }   // (FIFO: equal priorities)
static void wl_del(Waiter *w) { for (Waiter **p = &wl; *p; p = &(*p)->next) if (*p == w) { *p = w->next; return; } }
static void release(uint64_t m) {
    Waiter *first = NULL;
    int n = 0;
    for (Waiter *w = wl; w; w = w->next) if (w->kind == K_MUTEX && w->addr == m) { if (!first) first = w; n++; }
    if (!first) { __atomic_store_n(U(m), 0u, __ATOMIC_SEQ_CST); return; }
    __atomic_store_n(U(m), first->tag | (n > 1 ? W : 0), __ATOMIC_SEQ_CST);
    first->kind = K_NONE;
    pthread_cond_broadcast(&KC);
}
static int acquire_or_mark(uint64_t m, uint32_t tag) {
    for (;;) {
        uint32_t v = __atomic_load_n(U(m), __ATOMIC_SEQ_CST);
        if ((v & ~W) == tag) return 1;
        if (!v) { if (__atomic_compare_exchange_n(U(m), &v, tag, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return 1; }
        else if ((v & W) || __atomic_compare_exchange_n(U(m), &v, v | W, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return 0;
    }
}
static int block(Waiter *w, int64_t timeout) {   // (K held) 0 woken, 0xEA01 timed out
    struct timespec ts;
    if (timeout >= 0) {
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += timeout / 1000000000; ts.tv_nsec += timeout % 1000000000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    }
    wl_add(w);
    int r = 0;
    while (w->kind != K_NONE) {
        if (timeout < 0) pthread_cond_wait(&KC, &K);
        else if (pthread_cond_timedwait(&KC, &K, &ts) == ETIMEDOUT && w->kind != K_NONE) { w->kind = K_NONE; r = 0xEA01; }
    }
    wl_del(w);
    return r;
}
static int k_arb_lock(void *ctx, uint64_t a, uint32_t owner, uint32_t self) {
    (void)ctx;
    pthread_mutex_lock(&K);
    n_arb_lock++;
    if (__atomic_load_n(U(a), __ATOMIC_SEQ_CST) != (owner | W)) { pthread_mutex_unlock(&K); return 0; }
    Waiter w = {NULL, K_MUTEX, a, 0, self};
    block(&w, -1);
    pthread_mutex_unlock(&K);
    return 0;
}
static int k_arb_unlock(void *ctx, uint64_t a) { (void)ctx; pthread_mutex_lock(&K); n_arb_unlock++; release(a); pthread_mutex_unlock(&K); return 0; }
static int k_wait_key(void *ctx, uint64_t m, uint64_t key, uint32_t self, int64_t timeout) {
    (void)ctx;
    pthread_mutex_lock(&K);
    n_wait_key++;
    release(m);
    Waiter w = {NULL, K_CONDVAR, key, m, self};
    __atomic_store_n(U(key), 1u, __ATOMIC_SEQ_CST);
    int r = block(&w, timeout);
    pthread_mutex_unlock(&K);
    return r;
}
static int k_signal_key(void *ctx, uint64_t key, int32_t count) {
    (void)ctx;
    pthread_mutex_lock(&K);
    n_signal_key++;
    int woken = 0, left = 0;
    for (Waiter *w = wl; w; w = w->next) {
        if (w->kind != K_CONDVAR || w->addr != key) continue;
        if (count > 0 && woken >= count) { left = 1; continue; }
        woken++;
        if (acquire_or_mark(w->mutex, w->tag)) w->kind = K_NONE;
        else { w->kind = K_MUTEX; w->addr = w->mutex; }
    }
    if (!left) __atomic_store_n(U(key), 0u, __ATOMIC_SEQ_CST);
    pthread_cond_broadcast(&KC);
    pthread_mutex_unlock(&K);
    return 0;
}
static int k_wait_addr(void *ctx, uint64_t a, uint32_t type, int32_t value, int64_t timeout) {
    (void)ctx;
    pthread_mutex_lock(&K);
    n_wait_addr++;
    int32_t cur = (int32_t)__atomic_load_n(U(a), __ATOMIC_SEQ_CST);
    int wait = type == 2 ? cur == value : cur < value;
    if (type == 1 && wait) __atomic_store_n(U(a), (uint32_t)(cur - 1), __ATOMIC_SEQ_CST);
    if (!wait) { pthread_mutex_unlock(&K); return 0xFA01; }
    if (!timeout) { pthread_mutex_unlock(&K); return 0xEA01; }
    Waiter w = {NULL, K_ARB, a, 0, 0};
    int r = block(&w, timeout);
    pthread_mutex_unlock(&K);
    return r;
}
static int arb_wake(uint64_t a, int32_t count) {
    int n = 0;
    for (Waiter *w = wl; w; w = w->next)
        if (w->kind == K_ARB && w->addr == a && (count <= 0 || n < count)) { w->kind = K_NONE; n++; }
    pthread_cond_broadcast(&KC);
    return n;
}
static int k_signal_addr(void *ctx, uint64_t a, uint32_t type, int32_t value, int32_t count) {
    (void)ctx;
    pthread_mutex_lock(&K);
    n_signal_addr++;
    int r = 0;
    int32_t cur = (int32_t)__atomic_load_n(U(a), __ATOMIC_SEQ_CST);
    if (type == 0) arb_wake(a, count);
    else if (cur != value) r = 0xFA01;
    else if (type == 1) { __atomic_store_n(U(a), (uint32_t)(cur + 1), __ATOMIC_SEQ_CST); arb_wake(a, count); }
    else {
        int waiting = 0;
        for (Waiter *w = wl; w; w = w->next) if (w->kind == K_ARB && w->addr == a) waiting++;
        int32_t nv = count <= 0 ? (waiting > 0 ? value - 2 : value + 1) : (waiting == 0 ? value + 1 : (waiting <= count ? value - 1 : value));
        __atomic_store_n(U(a), (uint32_t)nv, __ATOMIC_SEQ_CST);
        arb_wake(a, count);
    }
    pthread_mutex_unlock(&K);
    return r;
}
static uint64_t k_ticks(void *ctx) {
    (void)ctx;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 19200000u + (uint64_t)t.tv_nsec * 192u / 10000u;
}

// ---- guest threads: a TLS block whose +0x1F8 points at a ThreadType with the handle at +0x1B0
typedef struct GThread { uint8_t tls[0x200]; uint8_t thread[0x200]; } GThread;
static __thread GThread *cur_gt;
static uint64_t k_cur_tls(void *ctx) { (void)ctx; return (uint64_t)(uintptr_t)cur_gt->tls; }
static void gthread_bind(GThread *g, uint32_t handle) {
    uint64_t t = (uint64_t)(uintptr_t)g->thread;
    memcpy(g->tls + 0x1F8, &t, 8);
    memcpy(g->thread + 0x1B0, &handle, 4);
    cur_gt = g;
}
static uint64_t self_thread(void) { return (uint64_t)(uintptr_t)cur_gt->thread; }

static void *g2h(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx, (void)n, (void)w; return (void *)(uintptr_t)a; }
static NxSdkEnv E = {sizeof(NxSdkEnv), NULL, g2h, NULL, NULL};

static NxSdkFn row(const char *name, const char *sig) {
    uint32_t n;
    const NxSdkRow *r = syshost_sdk_table(&n);
    for (uint32_t i = 0; i < n; i++) if (!strcmp(r[i].mangled, name)) { CHECKF(!strcmp(r[i].sig, sig), "%s sig %s", name, r[i].sig); return r[i].fn; }
    CHECKF(0, "no row %s", name);
    return NULL;
}
typedef void (*Fp)(const NxSdkEnv *, uint64_t);
typedef int32_t (*Fpi)(const NxSdkEnv *, uint64_t);
typedef void (*Fpp)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*Fppl)(const NxSdkEnv *, uint64_t, uint64_t, uint64_t);
typedef int32_t (*Fpl)(const NxSdkEnv *, uint64_t, uint64_t);
typedef void (*Fpii)(const NxSdkEnv *, uint64_t, int32_t, int32_t);
typedef void (*Fpn)(const NxSdkEnv *, uint64_t, int32_t);

#define ICS(s) "_ZN2nn2os6detail36InternalCriticalSectionImplByHorizon" s
static Fp ics_enter, ics_leave, mx_lock, mx_unlock, cv_signal, cv_broadcast, cv_init, le_signal, le_wait, le_clear, bar_await,
    srm_lock, srm_unlock, srm_init;
static Fpi ics_try, mx_try, mx_locked, le_try;
static Fpp cv_wait, scv_wait_r;
static Fppl cv_timed;
static Fpl le_timed;
static Fpii mx_init, le_init;
static Fpn bar_init;
static void setup(void) {
    static int done;
    static const SyshostSync S = {sizeof(SyshostSync), NULL, NULL, k_arb_lock, k_arb_unlock, k_wait_key, k_signal_key, k_wait_addr,
                                  k_signal_addr, NULL, NULL, k_ticks, k_cur_tls};
    CHECK_EQ(syshost_set_sync(NULL, &S), SYSHOST_OK);
    static GThread main_gt;
    gthread_bind(&main_gt, 0x1001);
    if (done) return;
    done = 1;
    ics_enter = (Fp)row(ICS("5EnterEv"), "Bt");
    ics_leave = (Fp)row(ICS("5LeaveEv"), "t");
    ics_try = (Fpi)row(ICS("8TryEnterEv"), "t>i");
    mx_init = (Fpii)row("_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi", "pii");
    mx_lock = (Fp)row("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE", "Bp");
    mx_unlock = (Fp)row("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE", "p");
    mx_try = (Fpi)row("_ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE", "p>i");
    mx_locked = (Fpi)row("_ZN2nn2os28IsMutexLockedByCurrentThreadEPKNS0_9MutexTypeE", "p>i");
    cv_init = (Fp)row("_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE", "p");
    cv_signal = (Fp)row("_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE", "p");
    cv_broadcast = (Fp)row("_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE", "p");
    cv_wait = (Fpp)row("_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE", "Bpp");
    cv_timed = (Fppl)row("_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE", "Bppl>i");
    le_init = (Fpii)row("_ZN2nn2os20InitializeLightEventEPNS0_14LightEventTypeEbNS0_14EventClearModeE", "pii");
    le_signal = (Fp)row("_ZN2nn2os16SignalLightEventEPNS0_14LightEventTypeE", "p");
    le_wait = (Fp)row("_ZN2nn2os14WaitLightEventEPNS0_14LightEventTypeE", "Bp");
    le_clear = (Fp)row("_ZN2nn2os15ClearLightEventEPNS0_14LightEventTypeE", "p");
    le_try = (Fpi)row("_ZN2nn2os17TryWaitLightEventEPNS0_14LightEventTypeE", "p>i");
    le_timed = (Fpl)row("_ZN2nn2os19TimedWaitLightEventEPNS0_14LightEventTypeENS_8TimeSpanE", "Bpl>i");
    bar_init = (Fpn)row("_ZN2nn2os17InitializeBarrierEPNS0_11BarrierTypeEi", "pi");
    bar_await = (Fp)row("_ZN2nn2os12AwaitBarrierEPNS0_11BarrierTypeE", "Bp");
    srm_init = (Fp)row("_ZN2nn2os21SdkRecursiveMutexType10InitializeEv", "t");
    srm_lock = (Fp)row("_ZN2nn2os21SdkRecursiveMutexType4LockEv", "Bt");
    srm_unlock = (Fp)row("_ZN2nn2os21SdkRecursiveMutexType6UnlockEv", "t");
    scv_wait_r = (Fpp)row("_ZN2nn2os24SdkConditionVariableType4WaitERNS0_21SdkRecursiveMutexTypeE", "Btp");
}
#define A(p) ((uint64_t)(uintptr_t)(p))

// ---- contention runner: n threads, each with its own guest thread (handle 0x2000 + i)
typedef struct Run { void (*fn)(int i, void *arg); void *arg; int i; GThread g; } Run;
static void *run_main(void *p) { Run *r = p; gthread_bind(&r->g, 0x2000u + (uint32_t)r->i); r->fn(r->i, r->arg); return NULL; }
static void run(int n, void (*fn)(int, void *), void *arg) {
    pthread_t t[16];
    Run *r = calloc((size_t)n, sizeof *r);
    for (int i = 0; i < n; i++) { r[i] = (Run){fn, arg, i, {{0}, {0}}}; CHECK(!pthread_create(&t[i], NULL, run_main, &r[i])); }
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    free(r);
}

typedef struct Shared { uint8_t obj[0x40] __attribute__((aligned(8))); uint8_t obj2[0x40] __attribute__((aligned(8))); long counter, q, produced, consumed; int stop; long per[16]; } Shared;
#define ITER 20000

static void ics_body(int i, void *p) {
    Shared *s = p;
    for (int k = 0; k < ITER; k++) {
        if ((k & 7) == 3 && ics_try(&E, A(s->obj))) { s->counter++; ics_leave(&E, A(s->obj)); continue; }
        ics_enter(&E, A(s->obj));
        long c = s->counter; s->counter = c + 1;
        ics_leave(&E, A(s->obj));
    }
    (void)i;
}
static void t_ics_contention(void) {
    setup();
    Shared *s = calloc(1, sizeof *s);
    unsigned long a0 = n_arb_lock;
    run(8, ics_body, s);
    EXPECT_EQ(s->counter, 8L * ITER);
    EXPECT_EQ(*U(A(s->obj)), 0);   // free, no waiter bit left
    fprintf(stderr, "ics: %lu ArbitrateLock, %lu ArbitrateUnlock calls under contention\n", n_arb_lock - a0, n_arb_unlock);
    free(s);
}

static void mx_body(int i, void *p) {
    Shared *s = p;
    for (int k = 0; k < ITER / 2; k++) {
        mx_lock(&E, A(s->obj));
        mx_lock(&E, A(s->obj));   // recursive
        CHECK(mx_locked(&E, A(s->obj)));
        s->counter++;
        mx_unlock(&E, A(s->obj));
        CHECK(mx_locked(&E, A(s->obj)));
        mx_unlock(&E, A(s->obj));
    }
    (void)i;
}
static void t_mutex_recursive_contention(void) {
    setup();
    Shared *s = calloc(1, sizeof *s);
    memset(s->obj, 0xA5, sizeof s->obj);
    mx_init(&E, A(s->obj), 1, 7);
    static const uint8_t want[16] = {1, 1, 0xA5, 0xA5, 7, 0, 0, 0, 0, 0, 0, 0, 0xA5, 0xA5, 0xA5, 0xA5};
    CHECK(!memcmp(s->obj, want, 16));   // state, recursive, level, nest; +0x02, +0x0C..0x0F untouched
    for (int k = 0x10; k < 0x1C; k++) EXPECT_EQ(s->obj[k], 0);
    EXPECT_EQ(s->obj[0x1C], 0xA5);
    run(6, mx_body, s);
    EXPECT_EQ(s->counter, 6L * (ITER / 2));
    uint32_t nest; memcpy(&nest, s->obj + 8, 4);
    EXPECT_EQ(nest, 0);
    uint64_t owner; memcpy(&owner, s->obj + 0x10, 8);
    EXPECT_EQ(owner, 0);
    // TryLock from another thread while held: 0
    mx_lock(&E, A(s->obj));
    EXPECT_EQ(mx_try(&E, A(s->obj)), 1);   // recursive: the owner may take it again
    mx_unlock(&E, A(s->obj));
    mx_unlock(&E, A(s->obj));
    free(s);
}

static void t_mutex_static_zero(void) {   // an object the game statically initialised (all zero), never Initialize'd
    setup();
    Shared *s = calloc(1, sizeof *s);
    mx_lock(&E, A(s->obj));
    EXPECT_EQ(mx_locked(&E, A(s->obj)), 1);
    uint64_t owner; memcpy(&owner, s->obj + 0x10, 8);
    EXPECT_EQ(owner, self_thread());
    EXPECT_EQ(*U(A(s->obj) + 0x18), 0x1001);
    mx_unlock(&E, A(s->obj));
    EXPECT_EQ(*U(A(s->obj) + 0x18), 0);
    free(s);
}

// producer / consumer on MutexType + ConditionVariableType: every item consumed once, no lost wake-up
#define ITEMS 4000
static void pc_body(int i, void *p) {
    Shared *s = p;
    uint64_t m = A(s->obj), c = A(s->obj2);
    if (i & 1) {   // producer
        for (int k = 0; k < ITEMS; k++) {
            mx_lock(&E, m);
            s->q++; s->produced++;
            if (k & 1) cv_signal(&E, c); else cv_broadcast(&E, c);
            mx_unlock(&E, m);
        }
    } else {
        for (;;) {
            mx_lock(&E, m);
            while (!s->q && s->consumed < 4L * ITEMS) {
                if (i & 2) cv_wait(&E, c, m);
                else (void)cv_timed(&E, c, m, 1000000);   // 1 ms: timed-out waits retake the mutex
                CHECK(mx_locked(&E, m));
            }
            if (s->consumed >= 4L * ITEMS) { cv_broadcast(&E, c); mx_unlock(&E, m); return; }
            s->q--; s->consumed++; s->per[i]++;
            if (s->consumed == 4L * ITEMS) cv_broadcast(&E, c);
            mx_unlock(&E, m);
        }
    }
}
static void t_condvar_producer_consumer(void) {
    setup();
    Shared *s = calloc(1, sizeof *s);
    mx_init(&E, A(s->obj), 0, 0);
    cv_init(&E, A(s->obj2));
    EXPECT_EQ(s->obj2[0], 1);
    run(8, pc_body, s);
    EXPECT_EQ(s->produced, 4L * ITEMS);
    EXPECT_EQ(s->consumed, 4L * ITEMS);
    EXPECT_EQ(s->q, 0);
    free(s);
}

static void t_condvar_timeout(void) {
    setup();
    Shared *s = calloc(1, sizeof *s);
    mx_init(&E, A(s->obj), 1, 0);
    cv_init(&E, A(s->obj2));
    mx_lock(&E, A(s->obj));
    mx_lock(&E, A(s->obj));   // nest 2: the wait keeps the owner field, the kernel lock is released
    uint64_t t0 = k_ticks(NULL);
    EXPECT_EQ(cv_timed(&E, A(s->obj2), A(s->obj), 3000000), 0);   // 3 ms, no signal: Timeout
    EXPECT(k_ticks(NULL) - t0 >= 3 * 19200 - 2);
    uint32_t nest; memcpy(&nest, s->obj + 8, 4);
    EXPECT_EQ(nest, 2);
    EXPECT_EQ(mx_locked(&E, A(s->obj)), 1);
    EXPECT_EQ(*U(A(s->obj) + 0x18) & ~W, 0x1001);
    EXPECT_EQ(cv_timed(&E, A(s->obj2), A(s->obj), 0), 0);   // zero: leave + enter, no SVC wait
    mx_unlock(&E, A(s->obj));
    mx_unlock(&E, A(s->obj));
    free(s);
}

// light events
typedef struct LeArg { Shared *s; int woke; } LeArg;
static void le_waiter(int i, void *p) {
    LeArg *a = p;
    if (i == 0) {   // the signaller: waits until the others sleep in the kernel, then signals once
        for (int k = 0; k < 2000 && __atomic_load_n(U(A(a->s->obj)), __ATOMIC_SEQ_CST) != 1; k++) { struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); }
        struct timespec ts = {0, 5000000}; nanosleep(&ts, NULL);
        le_signal(&E, A(a->s->obj));
        return;
    }
    le_wait(&E, A(a->s->obj));
    __atomic_add_fetch(&a->woke, 1, __ATOMIC_SEQ_CST);
}
static void t_lightevent(void) {
    setup();
    Shared *s = calloc(1, sizeof *s);
    memset(s->obj, 0xA5, 16);
    le_init(&E, A(s->obj), 0, 1);   // auto clear
    static const uint8_t want[12] = {0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0};
    CHECK(!memcmp(s->obj, want, 12));
    EXPECT_EQ(s->obj[12], 0xA5);
    EXPECT_EQ(le_try(&E, A(s->obj)), 0);
    le_signal(&E, A(s->obj));
    EXPECT_EQ(*U(A(s->obj)), 2);
    EXPECT_EQ(le_try(&E, A(s->obj)), 1);   // auto: consumed
    EXPECT_EQ(le_try(&E, A(s->obj)), 0);
    EXPECT_EQ(le_timed(&E, A(s->obj), 2000000), 0);   // 2 ms, nobody signals
    EXPECT_EQ(*U(A(s->obj)), 1);                       // (left "clear with waiters", as the SDK leaves it)
    le_clear(&E, A(s->obj));
    EXPECT_EQ(*U(A(s->obj)), 1);                       // Clear only clears a signalled event
    // manual clear: one signal wakes every waiter and stays signalled
    le_init(&E, A(s->obj), 0, 0);
    LeArg a = {s, 0};
    run(5, le_waiter, &a);
    EXPECT_EQ(a.woke, 4);
    EXPECT_EQ(*U(A(s->obj)), 2);
    EXPECT_EQ(le_try(&E, A(s->obj)), 1);
    EXPECT_EQ(le_try(&E, A(s->obj)), 1);
    le_clear(&E, A(s->obj));
    EXPECT_EQ(*U(A(s->obj)), 0);
    // auto clear with waiters: each signal releases one waiter
    le_init(&E, A(s->obj), 0, 1);
    a.woke = 0;
    run(2, le_waiter, &a);
    EXPECT_EQ(a.woke, 1);
    free(s);
}

static void bar_body(int i, void *p) {
    Shared *s = p;
    for (int r = 0; r < 200; r++) {
        __atomic_add_fetch(&s->counter, 1, __ATOMIC_SEQ_CST);
        bar_await(&E, A(s->obj));
        CHECK(__atomic_load_n(&s->counter, __ATOMIC_SEQ_CST) >= 6L * (r + 1));   // nobody passes before all arrived
        bar_await(&E, A(s->obj));
    }
    (void)i;
}
static void t_barrier(void) {
    setup();
    Shared *s = calloc(1, sizeof *s);
    bar_init(&E, A(s->obj), 6);
    uint16_t total; memcpy(&total, s->obj, 2);
    EXPECT_EQ(total, 6);
    run(6, bar_body, s);
    EXPECT_EQ(s->counter, 6L * 200);
    uint64_t gen; memcpy(&gen, s->obj + 4, 8);
    EXPECT_EQ(gen, 6u * 400);
    free(s);
}

static void srm_body(int i, void *p) {
    Shared *s = p;
    for (int k = 0; k < 2000; k++) {
        srm_lock(&E, A(s->obj));
        if (i == 0) {   // the waiter: holds the lock once
            while (!s->stop && s->q == 0) scv_wait_r(&E, A(s->obj2), A(s->obj));
            if (s->q) { s->q--; s->consumed++; }
        } else {
            srm_lock(&E, A(s->obj));
            s->q++; s->produced++;
            cv_signal(&E, A(s->obj2) - 4);   // (SignalConditionVariable is ICV +4: the SDK CV is a bare ICV)
            srm_unlock(&E, A(s->obj));
        }
        int done = i == 0 && s->consumed == s->produced && k > 1000;
        srm_unlock(&E, A(s->obj));
        if (done) break;
    }
}
static void t_sdk_recursive_condvar(void) {
    setup();
    Shared *s = calloc(1, sizeof *s);
    srm_init(&E, A(s->obj));
    run(2, srm_body, s);
    uint32_t cnt; memcpy(&cnt, s->obj + 4, 4);
    EXPECT_EQ(cnt, 0);
    EXPECT_EQ(*U(A(s->obj)), 0);
    EXPECT(s->consumed <= s->produced);
    free(s);
}

static void t_counts(void) {   // the trace-level shape: uncontended paths make no SVC
    setup();
    Shared *s = calloc(1, sizeof *s);
    unsigned long a = n_arb_lock, u = n_arb_unlock, k = n_signal_key;
    mx_init(&E, A(s->obj), 0, 0);
    for (int i = 0; i < 1000; i++) { mx_lock(&E, A(s->obj)); mx_unlock(&E, A(s->obj)); }
    EXPECT_EQ(n_arb_lock - a, 0);
    EXPECT_EQ(n_arb_unlock - u, 0);
    cv_init(&E, A(s->obj2));
    cv_signal(&E, A(s->obj2));   // SignalProcessWideKey is always called (the SDK does)
    EXPECT_EQ(n_signal_key - k, 1);
    free(s);
}

static const th_case cases[] = {
    TH_CASE(t_ics_contention, "CONTRACTS 4.9 os.ics"),
    TH_CASE(t_mutex_recursive_contention, "CONTRACTS 4.9 os.mutex"),
    TH_CASE(t_mutex_static_zero, "CONTRACTS 4.9 os.mutex"),
    TH_CASE(t_condvar_producer_consumer, "CONTRACTS 4.9 os.condvar"),
    TH_CASE(t_condvar_timeout, "CONTRACTS 4.9 os.condvar"),
    TH_CASE(t_lightevent, "CONTRACTS 4.9 os.lightevent"),
    TH_CASE(t_barrier, "CONTRACTS 4.9 os.barrier"),
    TH_CASE(t_sdk_recursive_condvar, "CONTRACTS 4.9 os.sdkrmutex"),
    TH_CASE(t_counts, "CONTRACTS 4.9 os"),
};
TH_MAIN(cases)
