// Guest threads: create, start, exit, reap, names. SPDX-License-Identifier: MIT
#include "tk.h"

static void body_flag(TkThread *t) { atomic_store(&t->flag, 1); }
static void body_exit_svc(TkThread *t) {
    atomic_store(&t->flag, 1);
    atomic_store(&t->done, 1);
    svc(0x0A, 0, 0, 0, 0);   // ExitThread
    atomic_store(&t->flag, 2);   // not reached
}
static void body_wait_thread(TkThread *t) {
    uint32_t h = (uint32_t)t->n;
    t->result = svc(0x18, 0, (uint64_t)(uintptr_t)&h, 1, 2000000000);   // a thread handle is signaled at exit
}
static void body_ids(TkThread *t) {
    CHECK_EQ(svc(0x25, 0, PSEUDO, 0, 0), 0);          // GetThreadId
    t->n = tk_x[1];
    CHECK_EQ(svc(0x0C, 0, PSEUDO, 0, 0), 0);          // GetThreadPriority
    t->result = tk_x[1];
    CHECK(nxrt_thread_current() != NULL);
    CHECK_EQ(nxrt_thread_handle(nxrt_thread_current()), t->handle);
    CHECK_EQ(nxrt_thread_tls(nxrt_thread_current()), t->tls);
    CHECK(((NxrtTestCtx *)nxrt_current_ctx())->x[0] == (uint64_t)(uintptr_t)t);
}

static void t_create_start_exit(void) {
    tk_boot(0);
    TkThread a = {0}, b = {0}, c = {0}, d = {0};
    CHECK(tk_create(&a, body_flag, 44, -2) != 0);
    CHECK_EQ(a.handle, 0x101);
    tk_sleep_ms(20);
    CHECK_EQ(atomic_load(&a.flag), 0);                // created, not started
    CHECK_EQ(tk_stats().threads_live, 0);
    CHECK_EQ(svc(0x09, a.handle, 0, 0, 0), 0);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(atomic_load(&a.flag), 1);
    tk_start(&b, body_exit_svc, 44, -2);
    CHECK(tk_wait_live(0, 2000));
    CHECK_EQ(atomic_load(&b.flag), 1);
    c.n = b.handle;
    tk_start(&c, body_wait_thread, 44, -2);
    CHECK(tk_wait_done(&c, 2000));
    CHECK_EQ(c.result, 0);
    tk_start(&d, body_ids, 31, 2);
    CHECK(tk_wait_done(&d, 2000));
    CHECK_EQ(d.n, 0x53);                              // ids count up from 0x50
    CHECK_EQ(d.result, 31);
    CHECK_EQ(W->thread_starts, 4);
    CHECK(nxrt_thread_current() == NULL && nxrt_current_ctx() == NULL);
    tk_stop_all();
}

// H5: a second StartThread must not run a second host thread on the same context.
static _Atomic int runs;
static void body_count(TkThread *t) { (void)t; atomic_fetch_add(&runs, 1); tk_sleep_ms(30); }
static void t_double_start(void) {
    tk_boot(0);
    TkThread a = {0};
    tk_start(&a, body_count, 44, -2);
    CHECK_EQ(svc(0x09, a.handle, 0, 0, 0), NXRT_R_INVALID_STATE);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(svc(0x09, a.handle, 0, 0, 0), NXRT_R_INVALID_STATE);   // nor after it ended
    tk_sleep_ms(50);
    CHECK_EQ(atomic_load(&runs), 1);
    tk_stop_all();
}

// 2,000 short threads: finished threads are joined and freed, their TLS slots used again.
static _Atomic uint64_t max_tls;
static void body_tls(TkThread *t) {
    uint64_t cur = atomic_load(&max_tls);
    while (t->tls > cur && !atomic_compare_exchange_weak(&max_tls, &cur, t->tls)) {}
    uint64_t *p = nxrt_g2h(t->tls);
    for (int i = 0; i < 0x40; i++) CHECK_EQ(p[i], 0);   // a slot handed out again is zero, as a fresh one
    memset(p, 0xCC, 0x200);
}
static void t_many_short_threads(void) {
    tk_boot(0);
    static TkThread th[2000];
    for (int i = 0; i < 2000; i++) {
        tk_start(&th[i], body_tls, 44, -2);
        CHECK(tk_wait_done(&th[i], 5000));
        CHECK_EQ(svc(0x16, th[i].handle, 0, 0, 0), 0);
    }
    NxrtStats s = tk_stats();
    CHECK_EQ(s.threads_created, 2000);
    CHECKF(s.threads_reaped >= 1990 && s.threads_freed >= 1990, "reaped %llu freed %llu", (unsigned long long)s.threads_reaped, (unsigned long long)s.threads_freed);
    CHECKF(s.tls_slots_live <= 8, "%llu TLS slots live", (unsigned long long)s.tls_slots_live);
    CHECKF(atomic_load(&max_tls) < W->layout.tls_base + 16 * 0x200, "TLS walked to slot %llu",
           (unsigned long long)((atomic_load(&max_tls) - W->layout.tls_base) / 0x200));
    CHECK_EQ(s.handles_live, 0);
    tk_stop_all();
}

// The TLS region has an end: CreateThread answers OutOfResource there instead of walking past it.
static void t_tls_full(void) {
    tk_world(0);
    W->profile.layout.tls_size = 4 * 0x200;
    tk_init();
    TkThread th[5] = {{0}};
    for (int i = 0; i < 4; i++) CHECK(tk_create(&th[i], body_flag, 44, -2) != 0);
    CHECK_EQ(tk_create(&th[4], body_flag, 44, -2), 0);
    CHECK_EQ(tk_x[0], NXRT_R_OUT_OF_RESOURCE);
    CHECK_EQ(svc(0x16, th[1].handle, 0, 0, 0), 0);    // a never-started thread with no handle is freed, its slot too
    CHECK(tk_create(&th[4], body_flag, 44, -2) != 0);
    CHECK_EQ(tk_stats().tls_slots_live, 4);
    tk_stop_all();
}

// H4: threads that end at once while other threads start threads (each start reaps): the join must never read a
// host thread id that is not written yet.
static void body_nop(TkThread *t) { (void)t; }
static void body_spawner(TkThread *t) {
    static TkThread kids[4][300];
    TkThread *k = kids[t->n];
    for (int i = 0; i < 300; i++) {
        tk_start(&k[i], body_nop, 44, -1);
        CHECK_EQ(svc(0x16, k[i].handle, 0, 0, 0), 0);
    }
}
static void t_reaper_race(void) {
    tk_boot(0);
    TkThread sp[4] = {{0}};
    for (int i = 0; i < 4; i++) { sp[i].n = (uint64_t)i; tk_start(&sp[i], body_spawner, 44, -1); }
    for (int i = 0; i < 4; i++) CHECK(tk_wait_done(&sp[i], 30000));
    tk_stop_all();
    NxrtStats s = tk_stats();
    CHECK_EQ(s.threads_created, 1204);
    CHECK_EQ(s.threads_live, 0);
}

// Names: g<id>p<prio>c<core> by default, the guest's own once a hook reports it.
static void body_name(TkThread *t) {
    char n[32];
    pthread_getname_np(pthread_self(), n, sizeof n);
    CHECK_STR(n, "g80p33c1");
    atomic_store(&t->flag, 1);
    CHECK(tk_wait_flag(&t->flag, 2, 3000));
    pthread_getname_np(pthread_self(), n, sizeof n);
    CHECK_STR(n, "WorkerThread0");
    nxrt_thread_set_name(nxrt_thread_current(), "AVeryLongThreadNameIndeed");
    pthread_getname_np(pthread_self(), n, sizeof n);
    CHECK_STR(n, "AVeryLongThread");
}
static void t_names(void) {
    tk_boot(0);
    TkThread a = {0};
    tk_start(&a, body_name, 33, 1);
    CHECK(tk_wait_flag(&a.flag, 1, 3000));
    NxrtThread *t = nxrt_thread_by_arg((uint64_t)(uintptr_t)&a);
    CHECK(t != NULL && nxrt_thread_id(t) == 0x50);
    CHECK(nxrt_thread_by_arg(12345) == NULL);
    memcpy(nxrt_g2h(a.tls + 0x1f8), &a.tls, 8);
    CHECK(nxrt_thread_by_tls_word(0x1f8, a.tls) == t);
    nxrt_thread_set_name(t, "WorkerThread0");
    atomic_store(&a.flag, 2);
    CHECK(tk_wait_done(&a, 3000));
    tk_stop_all();
}

// ---- ExitThread from below a hand-made host frame: the jump back to the thread's start must not walk the frames it
// drops (lifted musttail chains; Windows: mingw-w64's plain longjmp would, through the SEH tables; plan 2.3). Windows
// gives the frame an unwind handler that notes an unwind (a variant built with plain setjmp FAILs, checked 12-15);
// elsewhere the frame has no unwind information and junk where an unwinder would look for a return address.
#if defined(__x86_64__) || (defined(__aarch64__) && defined(__ELF__))
#define RF_BUILT 1
#if defined(__ELF__)
__attribute__((visibility("hidden")))
#endif
void (*volatile rf_target)(void);
void rf_call(void);
#if defined(__APPLE__)
#define RF_SYM(n) "_" #n
#else
#define RF_SYM(n) #n
#endif
#if defined(__x86_64__) && defined(_WIN32)
// Windows: the frame has unwind data whose handler notes any unwind that passes through it (mingw-w64's plain
// longjmp would call it with EXCEPTION_UNWINDING); the jump must leave rf_unwound at 0
static _Atomic int rf_unwound;
__attribute__((used)) static int rf_handler(void *rec, void *frame, void *ctx, void *disp) {
    (void)rec, (void)frame, (void)ctx, (void)disp;
    atomic_store(&rf_unwound, 1);
    return 1;   // ExceptionContinueSearch
}
__asm__(".text\n.p2align 4\n.globl rf_call\n.def rf_call; .scl 2; .type 32; .endef\nrf_call:\n"
        ".seh_proc rf_call\n.seh_handler rf_handler, @unwind, @except\n"
        "pushq %rbp\n.seh_pushreg %rbp\n movq %rsp, %rbp\n.seh_setframe %rbp, 0\n subq $64, %rsp\n.seh_stackalloc 64\n"
        ".seh_endprologue\n"
        "movq rf_target(%rip), %rax\n call *%rax\n nop\n"
        "movq %rbp, %rsp\n popq %rbp\n ret\n.seh_endproc\n");
#elif defined(__x86_64__)
__asm__(".text\n.p2align 4\n.globl " RF_SYM(rf_call) "\n" RF_SYM(rf_call) ":\n"
        "pushq %rbp\n movq %rsp, %rbp\n subq $64, %rsp\n"
        "movq $0x1234, (%rsp)\n movq $0x1234, 8(%rsp)\n"
        "movq " RF_SYM(rf_target) "(%rip), %rax\n call *%rax\n"
        "movq %rbp, %rsp\n popq %rbp\n ret\n");
#else
__asm__(".text\n.p2align 4\n.globl rf_call\nrf_call:\n"
        "hint #34\n stp x29, x30, [sp, #-32]!\n mov x29, sp\n mov x9, #0x1234\n str x9, [sp, #16]\n"
        "adrp x9, rf_target\n ldr x9, [x9, :lo12:rf_target]\n blr x9\n ldp x29, x30, [sp], #32\n ret\n");
#endif
static _Atomic int rf_after;
static void rf_exit(void) { svc(0x0A, 0, 0, 0, 0); atomic_store(&rf_after, 1); }   // ExitThread
static void rf_body(TkThread *t) {
    (void)t;
    rf_target = rf_exit;
    rf_call();
    atomic_store(&rf_after, 2);
}
#endif
static void t_exit_over_raw_frame(void) {
#ifdef RF_BUILT
    tk_boot(0);
    TkThread t = {0};
    tk_start(&t, rf_body, 44, -1);
    CHECK(tk_wait_live(0, 5000));
    CHECK_EQ(atomic_load(&rf_after), 0);
    CHECK(!atomic_load(&t.done));
#if defined(__x86_64__) && defined(_WIN32)
    CHECKF(atomic_load(&rf_unwound) == 0, "the jump back unwound the dropped frames (an SEH unwind ran)");
#endif
    tk_stop_all();
#else
    TH_SKIP("no raw frame for this host");
#endif
}

static const th_case cases[] = {
    TH_CASE(t_exit_over_raw_frame, "CONTRACTS 5 ExitThread, plan W3 non-unwinding jump"),
    TH_CASE(t_create_start_exit, "CONTRACTS 5 threads"),
    TH_CASE(t_double_start, "H5"),
    TH_CASE(t_many_short_threads, "CONTRACTS 5 reap, TLS reuse"),
    TH_CASE(t_tls_full, "CONTRACTS 6 TLS"),
    TH_CASE(t_reaper_race, "H4"),
    TH_CASE(t_names, "CONTRACTS 5 names"),
};
TH_MAIN(cases)
