// Fibers (CONTRACTS 10) on the fake CPU: switches, the result rule, thread state carried, resume on another
// thread, ExitThread and a reboot on a fiber, the guard page, many fibers, a short mixed stress.
// SPDX-License-Identifier: MIT
#include "tk.h"   // (first: _GNU_SOURCE)
#include <signal.h>
#include <unistd.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#define KEY(i) (G(SCRATCH + 0x10000) + 0x100 * (uint64_t)(i))   // guest FiberType objects (keys)
#define GSTACK(i) (G(0x6000000) + 0x8000 * (uint64_t)((i) + 1))
static uint64_t fnaddr(void (*fn)(NxrtTestCtx *)) { uint64_t a; memcpy(&a, &fn, sizeof a); return a; }
static NxrtFiber *mk(int i, void (*fn)(NxrtTestCtx *), uint64_t arg) {
    NxrtFiber *f = NULL;
    CHECK_EQ(nxrt_fiber_init(KEY(i), fnaddr(fn), arg, GSTACK(i), &f), NXRT_OK);
    CHECK(f != NULL);
    return f;
}
// run fn as a guest thread to its end
static void run_thread(TkThread *t, void (*fn)(TkThread *), int prio, int core) {
    tk_start(t, fn, prio, core);
    CHECK(tk_wait_done(t, 10000));
}

// ---- ping-pong: base -> A -> B -> A ... -> base; current(), the current context and the thread's TLS inside each
static _Atomic int pp_a, pp_b, pp_bad;
static uint64_t pp_tls;
static NxrtFiber *pp_fa, *pp_fb;
static void pp_check(NxrtTestCtx *c, NxrtFiber *me) {
    if (nxrt_fiber_current() != me || nxrt_current_ctx() != (void *)c || c->tls != pp_tls || c->owner != nxrt_thread_current()) atomic_fetch_add(&pp_bad, 1);
}
static void pp_fiber_a(NxrtTestCtx *c) {
    if (c->x[0] != 111) atomic_fetch_add(&pp_bad, 1);
    for (int i = 0; i < 1000; i++) {
        pp_check(c, pp_fa);
        atomic_fetch_add(&pp_a, 1);
        if (nxrt_fiber_switch(pp_fb) != NXRT_OK) atomic_fetch_add(&pp_bad, 1);
    }
    nxrt_fiber_switch(NULL);
    atomic_fetch_add(&pp_bad, 100);   // (never resumed)
}
static void pp_fiber_b(NxrtTestCtx *c) {
    for (;;) {
        pp_check(c, pp_fb);
        svc(0x0B, 0, 0, 0, 0);   // an SVC on a fiber (yield)
        atomic_fetch_add(&pp_b, 1);
        nxrt_fiber_switch(pp_fa);
    }
}
static void pp_body(TkThread *t) {
    pp_tls = t->tls;
    pp_fa = mk(0, pp_fiber_a, 111);
    pp_fb = mk(1, pp_fiber_b, 222);
    CHECK(nxrt_fiber_current() == NULL);
    CHECK_EQ(nxrt_fiber_switch(NULL), NXRT_OK);   // (already on the thread's own context: nothing)
    void *own = nxrt_current_ctx();
    CHECK_EQ(nxrt_fiber_switch(pp_fa), NXRT_OK);
    CHECK(nxrt_fiber_current() == NULL && nxrt_current_ctx() == own);
    CHECK_EQ(nxrt_fiber_destroy(pp_fa), NXRT_OK);
    CHECK_EQ(nxrt_fiber_destroy(pp_fb), NXRT_OK);
}
static void t_fiber_ping_pong(void) {
    tk_boot(NXRT_F_FIBERS | NXRT_F_CORE_GATES);
    TkThread t = {0};
    run_thread(&t, pp_body, 44, 0);
    CHECK_EQ(atomic_load(&pp_bad), 0);
    CHECK_EQ(atomic_load(&pp_a), 1000);
    CHECK_EQ(atomic_load(&pp_b), 1000);
    CHECK_EQ(tk_stats().fibers_live, 0);
    nxrt_teardown(NULL);
}

// ---- the result rule: a fiber's function returns the next fiber (0: the thread's own context); a finished fiber
// cannot be switched to; InitializeFiber again starts it over; find / key; FinalizeFiber of a running fiber refused
static _Atomic int rr_order[8], rr_n, rr_bad;
static void rr_note(int v) { int i = atomic_fetch_add(&rr_n, 1); if (i < 8) atomic_store(&rr_order[i], v); }
static void rr_one(NxrtTestCtx *c) { rr_note(1); c->x[0] = KEY(2); }           // -> fiber 2
static void rr_two(NxrtTestCtx *c) {
    rr_note(2);
    if (nxrt_fiber_destroy(nxrt_fiber_current()) != NXRT_E_STATE) atomic_fetch_add(&rr_bad, 1);
    c->x[0] = 0;                                                                // -> back to the thread
}
static void rr_body(TkThread *t) {
    (void)t;
    NxrtFiber *f1 = mk(1, rr_one, 0), *f2 = mk(2, rr_two, 0);
    CHECK(nxrt_fiber_find(KEY(1)) == f1 && nxrt_fiber_find(KEY(2)) == f2 && nxrt_fiber_find(KEY(3)) == NULL && nxrt_fiber_find(0) == NULL);
    CHECK_EQ(nxrt_fiber_key(f2), KEY(2));
    CHECK_EQ(nxrt_fiber_switch(f1), NXRT_OK);
    rr_note(9);
    CHECK_EQ(nxrt_fiber_switch(f1), NXRT_E_STATE);   // finished
    CHECK(mk(1, rr_one, 0) == f1);                    // InitializeFiber again: same object, starts over
    CHECK(mk(2, rr_two, 0) == f2);
    CHECK_EQ(nxrt_fiber_switch(f1), NXRT_OK);
    rr_note(9);
    CHECK_EQ(tk_stats().fibers_live, 2);
}
static void t_fiber_result(void) {
    tk_boot(NXRT_F_FIBERS);
    TkThread t = {0};
    run_thread(&t, rr_body, 44, -1);
    CHECK_EQ(atomic_load(&rr_bad), 0);
    static const int want[] = {1, 2, 9, 1, 2, 9};
    CHECK_EQ(atomic_load(&rr_n), 6);
    for (int i = 0; i < 6; i++) CHECK_EQ(atomic_load(&rr_order[i]), want[i]);
    nxrt_teardown(NULL);
    CHECK_EQ(tk_stats().fibers_live, 0);
}

// ---- a fiber left on one thread goes on on another: its TLS and owner are the new thread's; while it runs there
// the first thread cannot take it
static NxrtFiber *mg_f;
static _Atomic int mg_stage, mg_bad;
static uint64_t mg_tls[2];
static NxrtThread *mg_thr[2];
static void mg_fiber(NxrtTestCtx *c) {
    if (c->tls != mg_tls[0] || nxrt_thread_current() != mg_thr[0]) atomic_fetch_add(&mg_bad, 1);
    atomic_store(&mg_stage, 1);
    nxrt_fiber_switch(NULL);                                      // back to thread 0
    // resumed by thread 1
    if (c->tls != mg_tls[1] || c->owner != mg_thr[1] || nxrt_thread_current() != mg_thr[1]) atomic_fetch_add(&mg_bad, 10);
    atomic_store(&mg_stage, 3);
    while (atomic_load(&mg_stage) != 4) svc(0x0B, 100000, 0, 0, 0);   // thread 0 tries to take it meanwhile
    c->x[0] = 0;                                                  // -> thread 1's own context
}
static void mg_t0(TkThread *t) {
    mg_tls[0] = t->tls, mg_thr[0] = nxrt_thread_current();
    mg_f = mk(0, mg_fiber, 0);
    CHECK_EQ(nxrt_fiber_switch(mg_f), NXRT_OK);
    CHECK_EQ(atomic_load(&mg_stage), 1);
    atomic_store(&mg_stage, 2);
    while (atomic_load(&mg_stage) != 3) svc(0x0B, 100000, 0, 0, 0);
    if (nxrt_fiber_switch(mg_f) != NXRT_E_STATE) atomic_fetch_add(&mg_bad, 100);   // running on thread 1
    atomic_store(&mg_stage, 4);
}
static void mg_t1(TkThread *t) {
    mg_tls[1] = t->tls, mg_thr[1] = nxrt_thread_current();
    while (atomic_load(&mg_stage) != 2) svc(0x0B, 100000, 0, 0, 0);
    CHECK_EQ(nxrt_fiber_switch(mg_f), NXRT_OK);
    CHECK(nxrt_fiber_current() == NULL);
}
static void t_fiber_other_thread(void) {
    tk_boot(NXRT_F_FIBERS | NXRT_F_CORE_GATES);
    TkThread a = {0}, b = {0};
    tk_start(&b, mg_t1, 44, 1);
    tk_start(&a, mg_t0, 44, 0);
    CHECK(tk_wait_done(&a, 10000) && tk_wait_done(&b, 10000));
    CHECK_EQ(atomic_load(&mg_bad), 0);
    CHECK_EQ(nxrt_fiber_switch(mg_f), NXRT_E_STATE);   // (not a guest thread)
    nxrt_teardown(NULL);
    CHECK_EQ(tk_stats().fibers_live, 0);
}

// ---- ExitThread on a fiber: the thread ends from its own stack; the fiber is finished; the next thread starts clean
static NxrtFiber *ex_f;
static _Atomic int ex_after;
static void ex_fiber(NxrtTestCtx *c) {
    (void)c;
    svc(0x0A, 0, 0, 0, 0);    // ExitThread
    atomic_store(&ex_after, 1);
}
static void ex_body(TkThread *t) {
    (void)t;
    ex_f = mk(0, ex_fiber, 0);
    nxrt_fiber_switch(ex_f);
    atomic_store(&ex_after, 2);
}
static void ex_probe(TkThread *t) {
    t->result = nxrt_fiber_switch(ex_f);
    if (nxrt_current_ctx() == NULL || nxrt_fiber_current() != NULL) t->result = 99;
}
static void t_fiber_exit_thread(void) {
    tk_boot(NXRT_F_FIBERS);
    TkThread t = {0}, p = {0};
    tk_start(&t, ex_body, 44, -1);
    CHECK(tk_wait_live(0, 5000));
    CHECK_EQ(atomic_load(&ex_after), 0);
    CHECK(!atomic_load(&t.done));
    run_thread(&p, ex_probe, 44, -1);
    CHECK_EQ(p.result, NXRT_E_STATE);
    CHECK_EQ(nxrt_fiber_destroy(ex_f), NXRT_OK);
    CHECK_EQ(tk_stats().fibers_live, 0);
    nxrt_teardown(NULL);
}

// ---- reboot while threads sit on fibers (in waits, in host-call loops, between fibers): 20 rounds
#define RB_T 8
static TkThread rb_th[RB_T];
static _Atomic int rb_running;
static uint32_t rb_ev;
static void rb_wait(NxrtTestCtx *c) { (void)c; svc(0x18, 0, (uint64_t)(uintptr_t)&rb_ev, 1, (uint64_t)-1); for (;;) svc(0x0B, 1000000, 0, 0, 0); }
static void rb_loop(NxrtTestCtx *c) { (void)c; for (;;) { nxrt_unwind_point(); svc(0x0B, 0, 0, 0, 0); } }
static void rb_hop(NxrtTestCtx *c) {   // two fibers per thread passing control forever
    NxrtFiber *other = nxrt_fiber_find(c->x[0]);
    for (;;) { svc(0x0B, 0, 0, 0, 0); if (other) nxrt_fiber_switch(other); }
}
static void rb_body(TkThread *t) {
    int i = (int)t->n;
    NxrtFiber *f;
    if (i % 3 == 0) f = mk(2 * i, rb_wait, 0);
    else if (i % 3 == 1) f = mk(2 * i, rb_loop, 0);
    else { f = mk(2 * i, rb_hop, KEY(2 * i + 1)); mk(2 * i + 1, rb_hop, KEY(2 * i)); }
    atomic_fetch_add(&rb_running, 1);
    nxrt_fiber_switch(f);
    for (;;) svc(0x0B, 1000000, 0, 0, 0);
}
static void t_fiber_reboot(void) {
    tk_world(NXRT_F_FIBERS | NXRT_F_CORE_GATES);
    tk_init();
    for (int r = 0; r < 20; r++) {
        atomic_store(&rb_running, 0);
        memset(rb_th, 0, sizeof rb_th);
        CHECK_EQ(svc(0x45, 0, 0, 0, 0), 0);
        rb_ev = (uint32_t)tk_x[2];
        for (int i = 0; i < RB_T; i++) { rb_th[i].n = (uint64_t)i; tk_start(&rb_th[i], rb_body, 30 + i % 4, i % 4); }
        CHECK(tk_wait_flag(&rb_running, RB_T, 10000));
        if (r % 4 == 0) tk_sleep_ms(5);   // (some rounds: every fiber deep in its wait)
        CHECK(tk_stats().fibers_live >= RB_T);
        nxrt_teardown(NULL);
        NxrtStats s = tk_stats();
        CHECK_EQ(s.threads_live, 0); CHECK_EQ(s.fibers_live, 0); CHECK_EQ(s.handles_live, 0); CHECK_EQ(s.tls_slots_live, 0);
        for (int i = 0; i < RB_T; i++) CHECK(!atomic_load(&rb_th[i].done));   // (they unwound, never returned)
    }
}

// ---- the guard page: a host stack overflow on a fiber faults, with a report, instead of writing below the stack.
// The default host stack (1 MB) overflows on 1.5 MB of frames; a larger profile value lets the same recursion end.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define GD_SAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define GD_SAN 1
#endif
#endif
__attribute__((noinline)) static int gd_deep(int n) {
    volatile char buf[16384];
    buf[0] = (char)n;
    __asm__ volatile("" : : "r"(buf) : "memory");   // (buf escapes: clang keeps all 16 KB, as gcc does)
    int r = n ? gd_deep(n - 1) : 0;   // (not a tail call: every frame stays)
    return r + buf[0];
}
static void gd_fiber(NxrtTestCtx *c) {
    if (nxrt_fiber_fault_note((uint64_t)(uintptr_t)&c)) _exit(9);   // (an address on the stack, not the guard: no note)
    c->x[1] = (uint64_t)gd_deep(96);   // 1.5 MB of frames
    _exit(3);
}

#ifdef _WIN32
// Windows: the host's part is a vectored handler (as sys-host plat/windows.c's); the child is a sub_ case of this
// executable (th_spawn_case), its profile value in GD_BYTES
static LONG CALLBACK gd_veh(EXCEPTION_POINTERS *e) {
    DWORD c = e->ExceptionRecord->ExceptionCode;
    if ((c == EXCEPTION_STACK_OVERFLOW || c == EXCEPTION_ACCESS_VIOLATION) && e->ExceptionRecord->NumberParameters >= 2)
        nxrt_fiber_fault_note((uint64_t)e->ExceptionRecord->ExceptionInformation[1]);
    return EXCEPTION_CONTINUE_SEARCH;   // (unhandled: the exception ends the child)
}
// the last filter ends the child with the exception's code (Wine would start its debugger and exit otherwise)
static LONG WINAPI gd_last(EXCEPTION_POINTERS *e) {
    TerminateProcess(GetCurrentProcess(), e->ExceptionRecord->ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}
static void gd_body(TkThread *t) {
    (void)t;
    AddVectoredExceptionHandler(1, gd_veh);
    SetUnhandledExceptionFilter(gd_last);
    int here = 0;
    if (nxrt_fiber_fault_note((uint64_t)(uintptr_t)&here)) _exit(8);   // (not on a fiber: no note)
    nxrt_fiber_switch(mk(0, gd_fiber, 0));
    _exit(4);
}
static void sub_gd_child(void) {
    const char *b = getenv("GD_BYTES");
    tk_world(NXRT_F_FIBERS);
    W->profile.fiber_host_stack_bytes = b ? strtoull(b, NULL, 0) : 0;
    tk_init();
    TkThread t = {0};
    tk_start(&t, gd_body, 44, -1);
    Sleep(20000);
    _exit(5);
}
static unsigned gd_run(uint64_t bytes, char *err, size_t errn) {
    char v[32];
    snprintf(v, sizeof v, "%llu", (unsigned long long)bytes);
    SetEnvironmentVariableA("GD_BYTES", v);
    unsigned code = th_spawn_case("sub_gd_child", err, errn);
    SetEnvironmentVariableA("GD_BYTES", NULL);
    return code;
}
static void t_fiber_guard(void) {
    static char err[1 << 16];
    unsigned st = gd_run(0, err, sizeof err);
    // the OS ends the child on the overflow (a stack overflow, or an access violation on the guard), never a normal end;
    // the library's note (from the handler) names the fiber and its 1 MB host stack
    CHECKF((st == 0xC00000FDu || st == 0xC0000005u) && strstr(err, "[fiber] host stack overflow: fiber key ") &&
           strstr(err, "(host stack 0x100000 bytes"), "status %#x, stderr: %.300s", st, err);
    // the per-game profile value: 8 MB holds the same recursion, which ends normally
    st = gd_run(8u << 20, err, sizeof err);
    CHECKF(st == 3, "8 MB: child status %#x, stderr: %.300s", st, err);
}
#else
// the host's part (as sys-host's crash handler): on an alternate signal stack, ask the library, then die on the fault
static void gd_fault(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    nxrt_fiber_fault_note((uint64_t)(uintptr_t)si->si_addr);
    signal(sig, SIG_DFL);   // (the access faults again on return and the signal ends the child)
}
static char gd_alt[64 << 10];
static void gd_body(TkThread *t) {
    (void)t;
    stack_t ss = {.ss_sp = gd_alt, .ss_size = sizeof gd_alt};
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = gd_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    if (nxrt_fiber_fault_note((uint64_t)(uintptr_t)&ss)) _exit(8);   // (not on a fiber: no note)
    nxrt_fiber_switch(mk(0, gd_fiber, 0));
    _exit(4);
}
// run the recursion in a child with fiber_host_stack_bytes = bytes (0: the default); its status and stderr
static int gd_run(uint64_t bytes, char *err, size_t errn) {
    int pfd[2];
    CHECK(pipe(pfd) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 2);
        tk_world(NXRT_F_FIBERS);
        W->profile.fiber_host_stack_bytes = bytes;
        tk_init();
        TkThread t = {0};
        tk_start(&t, gd_body, 44, -1);
        sleep(20);
        _exit(5);
    }
    close(pfd[1]);
    size_t n = 0;
    ssize_t r;
    while (n + 1 < errn && (r = read(pfd[0], err + n, errn - 1 - n)) > 0) n += (size_t)r;
    err[n] = 0;
    close(pfd[0]);
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    return st;
}
static void t_fiber_guard(void) {
    static char err[1 << 16];
    int st = gd_run(0, err, sizeof err);
    // a fault (or a sanitizer's stack-overflow report), never a normal end
    CHECKF(WIFSIGNALED(st) ? (WTERMSIG(st) == SIGSEGV || WTERMSIG(st) == SIGBUS) : (WEXITSTATUS(st) != 3 && WEXITSTATUS(st) != 4 && WEXITSTATUS(st) != 5 && WEXITSTATUS(st) != 0),
           "child status %#x", st);
#ifndef GD_SAN
    // the library's note (from the host's handler) names the fiber and its 1 MB host stack; the fault ends the child
    CHECKF(WIFSIGNALED(st) && strstr(err, "[fiber] host stack overflow: fiber key ") && strstr(err, "(host stack 0x100000 bytes"),
           "status %#x, stderr: %.300s", st, err);
#endif
    // the per-game profile value: 8 MB holds the same recursion, which ends normally
    st = gd_run(8u << 20, err, sizeof err);
    CHECKF(WIFEXITED(st) && WEXITSTATUS(st) == 3, "8 MB: child status %#x, stderr: %.300s", st, err);
}
#endif

// ---- more fibers than one port's old fixed table (512): made, found, destroyed
static void many_fn(NxrtTestCtx *c) { c->x[0] = 0; }
static void many_body(TkThread *t) {
    (void)t;
    NxrtFiber *f[600];
    for (int i = 0; i < 600; i++) f[i] = mk(i, many_fn, 0);
    CHECK_EQ(tk_stats().fibers_live, 600);
    for (int i = 0; i < 600; i += 7) { CHECK(nxrt_fiber_find(KEY(i)) == f[i]); CHECK_EQ(nxrt_fiber_switch(f[i]), NXRT_OK); }
    for (int i = 0; i < 600; i++) CHECK_EQ(nxrt_fiber_destroy(f[i]), NXRT_OK);
    CHECK_EQ(tk_stats().fibers_live, 0);
}
static void t_fiber_many(void) {
    tk_world(NXRT_F_FIBERS);
    W->profile.fiber_host_stack_bytes = 1 << 20;
    tk_init();
    TkThread t = {0};
    run_thread(&t, many_body, 44, -1);
    nxrt_teardown(NULL);
}

// ---- stress: 4 threads, 6 fibers, each thread hops into a free fiber that hands on to another free one or back
#define ST_F 6
static NxrtFiber *st_f[ST_F];
static _Atomic int st_stop, st_bad;
static _Atomic long st_hops;
static void st_fiber(NxrtTestCtx *c) {
    uint64_t seed = c->x[0];
    for (;;) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        if (nxrt_fiber_current() == NULL || nxrt_current_ctx() != (void *)c || c->owner != nxrt_thread_current()) atomic_fetch_add(&st_bad, 1);
        atomic_fetch_add(&st_hops, 1);
        NxrtErr e = (seed >> 60) < 4 ? nxrt_fiber_switch(NULL) : nxrt_fiber_switch(st_f[(seed >> 33) % ST_F]);
        if (e != NXRT_OK && e != NXRT_E_STATE) atomic_fetch_add(&st_bad, 1);
        if (e == NXRT_E_STATE) nxrt_fiber_switch(NULL);
    }
}
static void st_body(TkThread *t) {
    for (uint64_t k = t->n; !atomic_load(&st_stop); k++) {
        NxrtErr e = nxrt_fiber_switch(st_f[k % ST_F]);
        if (e != NXRT_OK && e != NXRT_E_STATE) atomic_fetch_add(&st_bad, 1);
        if (nxrt_fiber_current() != NULL) atomic_fetch_add(&st_bad, 1);
        if (k % 64 == 0) svc(0x0B, 0, 0, 0, 0);
    }
}
static void t_fiber_stress(void) {
    tk_world(NXRT_F_FIBERS);
    W->profile.fiber_host_stack_bytes = 1 << 20;
    tk_init();
    TkThread t[4];
    memset(t, 0, sizeof t);
    // (made on the host thread: no owner until a guest thread switches in)
    for (int i = 0; i < ST_F; i++) CHECK_EQ(nxrt_fiber_init(KEY(i), fnaddr(st_fiber), 0x1234567ull * (uint64_t)(i + 1), GSTACK(i), &st_f[i]), NXRT_OK);
    for (int i = 0; i < 4; i++) { t[i].n = (uint64_t)i; tk_start(&t[i], st_body, 44, -1); }
    tk_sleep_ms(1500);
    atomic_store(&st_stop, 1);
    for (int i = 0; i < 4; i++) CHECK(tk_wait_done(&t[i], 10000));
    CHECK_EQ(atomic_load(&st_bad), 0);
    CHECK(atomic_load(&st_hops) > 1000);
    nxrt_teardown(NULL);
    CHECK_EQ(tk_stats().fibers_live, 0);
}

static const th_case cases[] = {
    TH_CASE(t_fiber_ping_pong, "CONTRACTS 10 switch, carried state, SVCs on a fiber"),
    TH_CASE(t_fiber_result, "CONTRACTS 10 result rule, init again, find"),
    TH_CASE(t_fiber_other_thread, "CONTRACTS 10 resume on another thread"),
    TH_CASE(t_fiber_exit_thread, "CONTRACTS 10 ExitThread on a fiber"),
    TH_CASE(t_fiber_reboot, "CONTRACTS 8, 10 reboot on fibers"),
    TH_CASE(t_fiber_guard, "CONTRACTS 10 guard page: report, 1 MB default, larger profile value"),
    TH_CASE(t_fiber_many, "CONTRACTS 10 no fixed table"),
    TH_CASE(t_fiber_stress, "CONTRACTS 10 stress"),
#ifdef _WIN32
    TH_CASE(sub_gd_child, "(t_fiber_guard's child)"),
#endif
};
TH_MAIN(cases)
