// The neutral kernel (CONTRACTS 15): library object kinds, wait-N (any / all), guest threads from a start context, a
// personality's SVC table and gate values. Synthetic only: a fake personality with an event, a semaphore and a mutex
// kind, run through nxrt_svc from fake-CPU guest threads. SPDX-License-Identifier: MIT
#include "tk.h"

// ---- a fake personality's kinds
typedef struct { int auto_reset; } FEvent;                    // auto_reset: a wait takes the signal
typedef struct { int count, max; } FSem;
typedef struct { NxrtThread *owner; int depth; } FMutex;
static _Atomic int destroyed[3];
static bool ev_acquire(void *o, NxrtThread *t) { (void)t; FEvent *e = o; return !e->auto_reset; }
static void ev_destroy(void *o) { (void)o; atomic_fetch_add(&destroyed[0], 1); }
static bool sem_acquire(void *o, NxrtThread *t) { (void)t; FSem *s = o; return --s->count > 0; }
static void sem_destroy(void *o) { (void)o; atomic_fetch_add(&destroyed[1], 1); }
static bool mx_ready(void *o, NxrtThread *t) { FMutex *m = o; return !m->owner || m->owner == t; }
static bool mx_acquire(void *o, NxrtThread *t) { FMutex *m = o; m->owner = t; m->depth++; return false; }
static void mx_destroy(void *o) { (void)o; atomic_fetch_add(&destroyed[2], 1); }
static uint32_t K_EV, K_SEM, K_MX;

static void register_kinds(void) {
    NxrtKobjKind ev = {sizeof ev, NXGLUE_ABI, "event", NULL, ev_acquire, ev_destroy};
    NxrtKobjKind sem = {sizeof sem, NXGLUE_ABI, "semaphore", NULL, sem_acquire, sem_destroy};
    NxrtKobjKind mx = {sizeof mx, NXGLUE_ABI, "mutex", mx_ready, mx_acquire, mx_destroy};
    CHECK_EQ(nxrt_kobj_kind_register(&ev, &K_EV), NXRT_OK);
    CHECK_EQ(nxrt_kobj_kind_register(&sem, &K_SEM), NXRT_OK);
    CHECK_EQ(nxrt_kobj_kind_register(&mx, &K_MX), NXRT_OK);
    CHECK_EQ(K_EV, 1); CHECK_EQ(K_SEM, 2); CHECK_EQ(K_MX, 3);
    for (int i = 0; i < 3; i++) atomic_store(&destroyed[i], 0);
}
static uint32_t new_event(int auto_reset) {
    uint32_t h = 0;
    FEvent *e = nxrt_kobj_create(K_EV, sizeof *e, &h);
    CHECK(e != NULL && h != 0);
    e->auto_reset = auto_reset;
    return h;
}
static uint32_t new_sem(int count, int max) {
    uint32_t h = 0;
    FSem *s = nxrt_kobj_create(K_SEM, sizeof *s, &h);
    CHECK(s != NULL && h != 0);
    s->count = count; s->max = max;
    if (count > 0) nxrt_kobj_signal(s);
    return h;
}
static bool sem_release_fn(void *o, void *arg) { FSem *s = o; s->count += *(int *)arg; return s->count > 0; }
static bool mx_release_fn(void *o, void *arg) { (void)arg; FMutex *m = o; if (--m->depth == 0) m->owner = NULL; return m->owner == NULL; }
static void signal_h(uint32_t h) { void *o = nxrt_kobj_get(h, 0); CHECK(o); nxrt_kobj_signal(o); nxrt_kobj_put(o); }
static bool is_signaled(uint32_t h) {   // (a semaphore's flag, through update: a wait would take it)
    void *o = nxrt_kobj_get(h, K_SEM);
    CHECK(o);
    int zero = 0;
    bool s = nxrt_kobj_update(o, sem_release_fn, &zero);
    nxrt_kobj_put(o);
    return s;
}

// ---- the fake personality's SVC table: 0x01 echo+1, 0x17 CreateEvent(auto), 0x18 Signal, 0x25 WaitSyncN, 0x0A exit
static _Atomic int unknown_imm = -1;
static void p_echo(uint64_t *x, uint32_t imm, uint64_t pc) { (void)imm; (void)pc; x[0] = x[1] + 1; }
static void p_create_event(uint64_t *x, uint32_t imm, uint64_t pc) { (void)imm; (void)pc; x[1] = new_event((int)x[1]); x[0] = 0; }
static void p_signal(uint64_t *x, uint32_t imm, uint64_t pc) { (void)imm; (void)pc; signal_h((uint32_t)x[0]); x[0] = 0; }
static void p_waitn(uint64_t *x, uint32_t imm, uint64_t pc) {   // (handles, count, wait_all, timeout) -> r0 result, r1 index
    (void)imm; (void)pc;
    int32_t idx = -7;
    x[0] = nxrt_wait_handles((const uint32_t *)(uintptr_t)x[0], (int32_t)x[1], x[2] ? NXRT_WAIT_ALL : 0, (int64_t)x[3], &idx);
    x[1] = (uint64_t)(int64_t)idx;
}
static void p_exit(uint64_t *x, uint32_t imm, uint64_t pc) { (void)x; (void)imm; (void)pc; nxrt_guest_thread_exit(); }
static void p_sleep(uint64_t *x, uint32_t imm, uint64_t pc) { (void)imm; (void)pc; nxrt_guest_sleep((int64_t)x[0]); x[0] = 0; }
static void p_unknown(uint64_t *x, uint32_t imm, uint64_t pc) { (void)pc; atomic_store(&unknown_imm, (int)imm); x[0] = 0xF00D; }
static NxrtSvcFn p_fns[0x40];
static NxrtPersonality fake_personality(uint32_t gates, uint32_t give_up) {
    memset(p_fns, 0, sizeof p_fns);
    p_fns[0x01] = p_echo; p_fns[0x17] = p_create_event; p_fns[0x18] = p_signal; p_fns[0x25] = p_waitn; p_fns[0x0A] = p_exit;
    p_fns[0x0B] = p_sleep;
    NxrtPersonality p = {.size = sizeof p, .abi = NXGLUE_ABI, .name = "fake", .fns = p_fns, .nfns = 0x40, .gate_cores = gates,
                         .unknown = p_unknown, .gate_give_up_ms = give_up};
    return p;
}

// ---- guest bodies (the fake CPU runs them as guest threads)
static uint64_t fnaddr(void (*f)(NxrtTestCtx *)) { uint64_t a; memcpy(&a, &f, sizeof a); return a; }
// tk_start through the neutral API (with a personality on, svc 0x08 is its own, not the NX CreateThread)
static void tp_start(TkThread *t, void (*fn)(TkThread *), int prio, int core) {
    t->fn = fn;
    atomic_store(&t->done, 0);
    NxrtThreadSpec s = {.size = sizeof s, .entry = fnaddr(tk_entry), .stack_top = G(0x6000000 + 0x10000), .nargs = 1, .prio = prio, .core = core};
    s.args[0] = (uint64_t)(uintptr_t)t;
    CHECK_EQ(nxrt_guest_thread_create(&s, &t->handle), NXRT_OK);
    CHECK_EQ(nxrt_guest_thread_start(t->handle), NXRT_R_OK);
}
static uint32_t wset[4];
static void body_waitn(TkThread *t) {   // t->n: timeout; t->arg: (count | wait_all << 8)
    uintptr_t a = (uintptr_t)t->arg;
    atomic_store(&t->flag, 1);
    t->result = svc(0x25, (uint64_t)(uintptr_t)wset, a & 0xFF, (a >> 8) & 1, t->n);
    t->n = tk_x[1];
    atomic_store(&t->flag, 2);
}

// 1. lifetime: a kind's destroy runs once, on the last reference (handles + get), also at a reboot
static void t_kind_lifetime(void) {
    tk_boot(0);
    register_kinds();
    uint32_t h1 = new_event(0), h2 = 0;
    void *o = nxrt_kobj_get(h1, K_EV);
    CHECK(o);
    CHECK(nxrt_kobj_get(h1, K_SEM) == NULL);           // the wrong kind
    CHECK_EQ(nxrt_kobj_kind_of(h1), K_EV);
    CHECK_EQ(nxrt_kobj_kind_of(0x1234), 0);
    CHECK_EQ(nxrt_kobj_handle_new(o, &h2), NXRT_OK);
    CHECK(h2 != h1);
    uint64_t live = tk_stats().handles_live;
    CHECK_EQ(nxrt_handle_close(h1), NXRT_R_OK);
    CHECK_EQ(tk_stats().handles_live, live - 1);
    CHECK_EQ(svc(0x16, h2, 0, 0, 0), 0);               // (the NX CloseHandle closes library objects as well)
    CHECK_EQ(atomic_load(&destroyed[0]), 0);           // the get still holds it
    nxrt_kobj_put(o);
    CHECK_EQ(atomic_load(&destroyed[0]), 1);
    CHECK(nxrt_kobj_get(h2, 0) == NULL);
    // unknown kind, kind limit
    uint32_t h;
    CHECK(nxrt_kobj_create(99, 8, &h) == NULL);
    NxrtKobjKind k = {sizeof k, NXGLUE_ABI, "k", NULL, NULL, NULL};
    uint32_t id;
    for (int i = 3; i < NXRT_KOBJ_MAX_KINDS; i++) CHECK_EQ(nxrt_kobj_kind_register(&k, &id), NXRT_OK);
    CHECK_EQ(nxrt_kobj_kind_register(&k, &id), NXRT_E_NOMEM);
    k.abi = 0;
    CHECK_EQ(nxrt_kobj_kind_register(&k, &id), NXRT_E_ARG);
    // a reboot closes every handle: the destroy runs once for each object
    new_sem(1, 1); new_sem(0, 1);
    tk_stop_all();
    nxrt_reset();
    CHECK_EQ(atomic_load(&destroyed[1]), 2);
    CHECK_EQ(atomic_load(&destroyed[0]), 1);
}

// 2. wait-any: the lowest ready index, acquired by the kind (auto-reset event cleared, semaphore count taken)
static void t_wait_any(void) {
    tk_boot(0);
    register_kinds();
    NxrtPersonality p = fake_personality(0, 0);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_OK);
    wset[0] = new_event(1); wset[1] = new_sem(0, 5); wset[2] = new_event(0);
    TkThread a = {0};
    a.arg = (void *)(uintptr_t)3; a.n = (uint64_t)-1;
    tp_start(&a, body_waitn, 44, -1);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_sleep_ms(30);
    CHECK_EQ(atomic_load(&a.flag), 1);                 // nothing ready: still waiting
    void *s = nxrt_kobj_get(wset[1], K_SEM);
    int two = 2;
    CHECK(nxrt_kobj_update(s, sem_release_fn, &two));  // release 2
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, NXRT_R_OK); CHECK_EQ(a.n, 1);
    CHECK_EQ(((FSem *)s)->count, 1);                   // one taken
    CHECK(is_signaled(wset[1]));
    // both the auto-reset event and the semaphore ready: index 0 wins and the event is taken, the semaphore not
    CHECK_EQ(svc(0x18, wset[0], 0, 0, 0), 0);
    TkThread b = {0};
    b.arg = (void *)(uintptr_t)3; b.n = 0;
    tp_start(&b, body_waitn, 44, -1);
    CHECK(tk_wait_done(&b, 2000));
    CHECK_EQ(b.result, NXRT_R_OK); CHECK_EQ(b.n, 0);
    CHECK_EQ(((FSem *)s)->count, 1);
    TkThread c = {0};                                  // the event was auto-reset: now the semaphore
    c.arg = (void *)(uintptr_t)2; c.n = 0;
    tp_start(&c, body_waitn, 44, -1);
    CHECK(tk_wait_done(&c, 2000));
    CHECK_EQ(c.result, NXRT_R_OK); CHECK_EQ(c.n, 1);
    CHECK_EQ(((FSem *)s)->count, 0);
    CHECK(!is_signaled(wset[1]));
    TkThread d = {0};                                  // nothing ready, poll: TIMEOUT
    d.arg = (void *)(uintptr_t)2; d.n = 0;
    tp_start(&d, body_waitn, 44, -1);
    CHECK(tk_wait_done(&d, 2000));
    CHECK_EQ(d.result, NXRT_R_TIMEOUT);
    uint64_t t0 = tk_ms();                             // a timeout
    TkThread e = {0};
    e.arg = (void *)(uintptr_t)2; e.n = 40000000;
    tp_start(&e, body_waitn, 44, -1);
    CHECK(tk_wait_done(&e, 2000));
    CHECK_EQ(e.result, NXRT_R_TIMEOUT);
    CHECK(tk_ms() - t0 >= 38);
    nxrt_kobj_put(s);
    tk_stop_all();
}

// 3. wait-all: OK only when every object is ready at once, in either signal order; each acquired in that one step;
// a timeout takes nothing
static void wait_all_order(bool reverse) {
    tk_boot(0);
    register_kinds();
    NxrtPersonality p = fake_personality(0, 0);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_OK);
    wset[0] = new_event(1); wset[1] = new_sem(0, 5);
    void *s = nxrt_kobj_get(wset[1], K_SEM);
    int one = 1;
    TkThread a = {0};
    a.arg = (void *)(uintptr_t)(2 | 1 << 8); a.n = (uint64_t)-1;
    tp_start(&a, body_waitn, 44, -1);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_sleep_ms(20);
    if (reverse) nxrt_kobj_update(s, sem_release_fn, &one);
    else CHECK_EQ(svc(0x18, wset[0], 0, 0, 0), 0);
    tk_sleep_ms(30);
    CHECK_EQ(atomic_load(&a.flag), 1);                 // one of two: still waiting, nothing taken
    CHECK_EQ(((FSem *)s)->count, reverse ? 1 : 0);
    if (reverse) CHECK_EQ(svc(0x18, wset[0], 0, 0, 0), 0);
    else nxrt_kobj_update(s, sem_release_fn, &one);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, NXRT_R_OK); CHECK_EQ((int64_t)a.n, -1);
    CHECK_EQ(((FSem *)s)->count, 0);                   // both taken
    TkThread b = {0};                                  // the event was taken too: a poll finds nothing
    b.arg = (void *)(uintptr_t)1; b.n = 0;
    tp_start(&b, body_waitn, 44, -1);
    CHECK(tk_wait_done(&b, 2000));
    CHECK_EQ(b.result, NXRT_R_TIMEOUT);
    // a wait-all that times out with one ready takes nothing
    nxrt_kobj_update(s, sem_release_fn, &one);
    TkThread c = {0};
    c.arg = (void *)(uintptr_t)(2 | 1 << 8); c.n = 30000000;
    tp_start(&c, body_waitn, 44, -1);
    CHECK(tk_wait_done(&c, 2000));
    CHECK_EQ(c.result, NXRT_R_TIMEOUT);
    CHECK_EQ(((FSem *)s)->count, 1);
    nxrt_kobj_put(s);
    tk_stop_all();
}
static void t_wait_all_order(void) { wait_all_order(false); }
static void t_wait_all_reverse(void) { wait_all_order(true); }

// 4. errors and edges: a bad handle (its index), count 0, off a guest thread, a cancel
static void body_wait_bad(TkThread *t) {
    uint32_t hs[2] = {wset[0], 0x777};
    int32_t idx = -9;
    t->result = nxrt_wait_handles(hs, 2, 0, -1, &idx);
    t->n = (uint64_t)(int64_t)idx;
    int32_t i2 = 5;
    t->tls = nxrt_wait_handles(NULL, 0, NXRT_WAIT_ALL, -1, &i2);   // count 0, wait-all: OK at once
    atomic_store(&t->flag, i2 == -1 ? 3 : 4);
}
static void t_wait_errors(void) {
    tk_boot(0);
    register_kinds();
    wset[0] = new_event(0);
    int32_t idx;
    CHECK_EQ(nxrt_wait_handles(wset, 1, 0, 0, &idx), NXRT_R_INVALID_STATE);   // the test's main thread is no guest
    TkThread a = {0};
    tk_start(&a, body_wait_bad, 44, -1);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, NXRT_R_INVALID_HANDLE); CHECK_EQ(a.n, 1);
    CHECK_EQ(a.tls, NXRT_R_OK); CHECK_EQ(atomic_load(&a.flag), 3);
    tk_stop_all();
}
static void body_wait_direct(TkThread *t) {
    atomic_store(&t->flag, 1);
    int32_t idx;
    t->result = nxrt_wait_handles(wset, 1, 0, -1, &idx);
}
static void t_wait_cancel(void) {
    tk_boot(0);
    register_kinds();
    wset[0] = new_event(0);
    TkThread a = {0};
    tk_start(&a, body_wait_direct, 44, -1);
    CHECK(tk_wait_flag(&a.flag, 1, 2000));
    tk_sleep_ms(20);
    CHECK_EQ(svc(0x19, a.handle, 0, 0, 0), 0);         // CancelSynchronization
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, NXRT_R_CANCELLED);
    tk_stop_all();
}

// 5. a mutex kind: ready asks the kind (its owner may take it again); a release hands it to the waiter
static _Atomic(NxrtThread *) mx_owner_seen;
static void body_mx(TkThread *t) {
    int32_t idx;
    atomic_store(&t->flag, 1);
    t->result = nxrt_wait_handles(wset, 1, 0, -1, &idx);
    void *m = nxrt_kobj_get(wset[0], K_MX);
    if (t->n) {   // the owner: take it again (ready: it is the owner; a poll), then hold until told
        t->result |= nxrt_wait_handles(wset, 1, 0, 0, &idx);
        atomic_store(&t->flag, 2);
        tk_wait_flag(&t->flag, 3, 5000);
        CHECK(!nxrt_kobj_update(m, mx_release_fn, NULL));   // depth 2 -> 1: still owned, no wake
        CHECK(((FMutex *)m)->owner != NULL);
        CHECK(nxrt_kobj_update(m, mx_release_fn, NULL));    // depth 0: free, the waiter wakes
    } else {
        atomic_store(&mx_owner_seen, ((FMutex *)m)->owner);
        atomic_store(&t->flag, 2);
    }
    nxrt_kobj_put(m);
}
static void t_mutex_kind(void) {
    tk_boot(0);
    register_kinds();
    uint32_t h;
    FMutex *m = nxrt_kobj_create(K_MX, sizeof *m, &h);
    CHECK(m);
    wset[0] = h;
    TkThread own = {0}, w = {0};
    own.n = 1;
    tk_start(&own, body_mx, 44, -1);
    CHECK(tk_wait_flag(&own.flag, 2, 2000));
    CHECK_EQ(own.result, NXRT_R_OK);
    CHECK_EQ(m->depth, 2);                             // taken twice by its owner
    tk_start(&w, body_mx, 44, -1);
    CHECK(tk_wait_flag(&w.flag, 1, 2000));
    tk_sleep_ms(30);
    CHECK_EQ(atomic_load(&w.flag), 1);                 // owned: waits
    atomic_store(&own.flag, 3);
    CHECK(tk_wait_done(&w, 2000));
    CHECK_EQ(w.result, NXRT_R_OK);
    CHECK(atomic_load(&mx_owner_seen) != NULL);
    CHECK_EQ(m->depth, 1);
    tk_stop_all();
}

// 6. guest threads from a start context: arguments, TLS, info, start once, exit through the personality, a wait on it
static void ctx_body(NxrtTestCtx *c) {
    TkThread *t = (TkThread *)(uintptr_t)c->x[0];
    t->result = c->x[1] + c->x[2];
    t->tls = c->tls;
    atomic_store(&t->flag, 1);
    if (t->n) { atomic_store(&t->done, 1); svc(0x0A, 0, 0, 0, 0); atomic_store(&t->flag, 9); }   // ExitThread: never returns
    atomic_store(&t->done, 1);
}
static void body_wait_thread(TkThread *t) {
    uint32_t hs[2] = {(uint32_t)t->n, (uint32_t)(t->n >> 32)};
    int32_t idx;
    t->result = nxrt_wait_handles(hs, 2, NXRT_WAIT_ALL, 2000000000, &idx);
}
static void t_thread_from_context(void) {
    tk_boot(0);
    NxrtPersonality p = fake_personality(2, 0);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_OK);
    TkThread a = {0}, b = {0};
    b.n = 1;
    NxrtThreadSpec s = {.size = sizeof s, .entry = fnaddr(ctx_body), .stack_top = G(0x6000000 + 0x20008), .nargs = 3, .prio = 40, .core = 1};
    s.args[0] = (uint64_t)(uintptr_t)&a; s.args[1] = 40; s.args[2] = 2;
    uint32_t ha = 0, hb = 0;
    CHECK_EQ(nxrt_guest_thread_create(&s, &ha), NXRT_OK);
    s.args[0] = (uint64_t)(uintptr_t)&b; s.core = -2;
    CHECK_EQ(nxrt_guest_thread_create(&s, &hb), NXRT_OK);
    NxrtThreadInfo in;
    CHECK_EQ(nxrt_guest_thread_info(ha, &in), NXRT_OK);
    CHECK(!in.started); CHECK_EQ(in.prio, 40); CHECK_EQ(in.core, 1); CHECK(in.tls != 0);
    CHECK_EQ(nxrt_guest_thread_set_prio(ha, 41), NXRT_OK);
    CHECK_EQ(nxrt_guest_thread_info(ha, &in), NXRT_OK);
    CHECK_EQ(in.prio, 41);
    CHECK_EQ(nxrt_guest_thread_info(0x999, &in), NXRT_E_NOT_FOUND);
    // a third thread waits for both to end (wait-all on thread objects)
    TkThread w = {0};
    w.n = (uint64_t)ha | (uint64_t)hb << 32;
    tp_start(&w, body_wait_thread, 44, -1);
    CHECK_EQ(nxrt_guest_thread_start(ha), NXRT_R_OK);
    CHECK_EQ(nxrt_guest_thread_start(ha), NXRT_R_INVALID_STATE);
    CHECK_EQ(nxrt_guest_thread_start(hb), NXRT_R_OK);
    CHECK(tk_wait_done(&a, 2000)); CHECK(tk_wait_done(&b, 2000));
    CHECK_EQ(a.result, 42);
    CHECK_EQ(a.tls, in.tls);
    CHECK(tk_wait_done(&w, 3000));
    CHECK_EQ(w.result, NXRT_R_OK);
    CHECK_EQ(nxrt_guest_thread_info(hb, &in), NXRT_OK);
    CHECK(in.started); CHECK(in.finished); CHECK(atomic_load(&b.flag) != 9);
    NxrtThreadSpec bad = s;
    bad.nargs = 6;
    CHECK_EQ(nxrt_guest_thread_create(&bad, &ha), NXRT_E_ARG);
    bad = s; bad.size = 8;
    CHECK_EQ(nxrt_guest_thread_create(&bad, &ha), NXRT_E_ARG);
    tk_stop_all();
}

// 7. the personality: its table after the port's overrides, unknown numbers, gate values, set once before any thread;
// without one the NX table answers as before
static bool ovr_01(uint64_t *x, uint64_t pc) { (void)pc; if (x[1] != 100) return false; x[0] = 0xABC; return true; }
static void t_personality_table(void) {
    tk_world(0);
    static const NxrtSvcOverride ovr[] = {{0x01, 0, ovr_01}};
    W->config.svc_overrides = ovr;
    W->config.nsvc_overrides = 1;
    W->profile.gate_cores = 4;
    W->profile.gate_give_up_ms = 250;
    tk_init();
    CHECK(nxrt_personality_name() == NULL);
    NxrtGateInfo gi;
    nxrt_gate_info(&gi);
    CHECK_EQ(gi.cores, 4); CHECK_EQ(gi.give_up_ms, 250);
    NxrtPersonality p = fake_personality(2, 400);
    NxrtPersonality big = p;
    big.nfns = 300;
    CHECK_EQ(nxrt_personality_set(&big), NXRT_E_ARG);
    big = p; big.gate_cores = 9;
    CHECK_EQ(nxrt_personality_set(&big), NXRT_E_ARG);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_OK);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_E_STATE);  // once
    CHECK_STR(nxrt_personality_name(), "fake");
    nxrt_gate_info(&gi);
    CHECK_EQ(gi.cores, 2); CHECK_EQ(gi.give_up_ms, 400);
    CHECK_EQ(svc(0x01, 0, 5, 0, 0), 6);                // the personality's 0x01
    CHECK_EQ(svc(0x01, 0, 100, 0, 0), 0xABC);          // the port's override first
    CHECK_EQ(svc(0x1E, 0, 0, 0, 0), 0xF00D);           // not in its table: its unknown (no NX GetSystemTick)
    CHECK_EQ(atomic_load(&unknown_imm), 0x1E);
    CHECK_EQ(svc(0x7F, 0, 0, 0, 0), 0xF00D);           // past nfns
    CHECK_EQ(atomic_load(&unknown_imm), 0x7F);
    CHECK(strstr(W->log, "personality fake") != NULL);
}
static void t_personality_after_thread(void) {
    tk_boot(0);
    TkThread a = {0};
    CHECK(tk_create(&a, body_wait_direct, 44, -1) != 0);   // a thread exists (created, not started)
    NxrtPersonality p = fake_personality(0, 0);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_E_STATE);
    CHECK(nxrt_personality_name() == NULL);
    CHECK(svc(0x1E, 0, 0, 0, 0) != 0xF00D);            // NX GetSystemTick
    tk_stop_all();
}
static void t_personality_before_init(void) {
    tk_world(0);
    NxrtPersonality p = fake_personality(0, 0);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_E_STATE);
}

// 8. a one-gate personality (appcore only) with core gates on: two threads pinned to core 0 never run at once
static _Atomic int in_guest, overlap;
static void body_gate(TkThread *t) {
    for (int i = 0; i < 50; i++) {
        if (atomic_fetch_add(&in_guest, 1) != 0) atomic_store(&overlap, 1);
        usleep(200);
        atomic_fetch_sub(&in_guest, 1);
        svc(0x0B, i & 1 ? 0 : 100000, 0, 0, 0);   // the personality's SleepThread: hands the gate on, nxrt_svc takes it back
    }
    (void)t;
}
static void t_one_gate(void) {
    tk_boot(NXRT_F_CORE_GATES);
    NxrtPersonality p = fake_personality(1, 0);
    CHECK_EQ(nxrt_personality_set(&p), NXRT_OK);
    NxrtGateInfo gi;
    nxrt_gate_info(&gi);
    CHECK_EQ(gi.cores, 1); CHECK(gi.on);
    TkThread a = {0}, b = {0};
    tp_start(&a, body_gate, 44, 0);
    tp_start(&b, body_gate, 44, -2);
    CHECK(tk_wait_done(&a, 5000)); CHECK(tk_wait_done(&b, 5000));
    CHECK_EQ(atomic_load(&overlap), 0);
    CHECK_EQ(tk_stats().gate_give_ups, 0);
    tk_stop_all();
}

static const th_case cases[] = {
    TH_CASE(t_kind_lifetime, "CONTRACTS 15 kinds: destroy once on the last reference; reboot"),
    TH_CASE(t_wait_any, "CONTRACTS 15 wait-any"),
    TH_CASE(t_wait_all_order, "CONTRACTS 15 wait-all"),
    TH_CASE(t_wait_all_reverse, "CONTRACTS 15 wait-all (other signal order)"),
    TH_CASE(t_wait_errors, "CONTRACTS 15 wait errors"),
    TH_CASE(t_wait_cancel, "CONTRACTS 15 wait cancel"),
    TH_CASE(t_mutex_kind, "CONTRACTS 15 kinds: ready + acquire"),
    TH_CASE(t_thread_from_context, "CONTRACTS 15 guest threads"),
    TH_CASE(t_personality_table, "CONTRACTS 15 personality"),
    TH_CASE(t_personality_after_thread, "CONTRACTS 15 personality: before the first thread"),
    TH_CASE(t_personality_before_init, "CONTRACTS 15 personality: after nxrt_init"),
    TH_CASE(t_one_gate, "CONTRACTS 15 gate values: one gate"),
};
TH_MAIN(cases)
