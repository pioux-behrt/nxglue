// The SVC table: GetInfo, profiles, overrides, the small ones. SPDX-License-Identifier: MIT
#include "tk.h"
#include <signal.h>
#include <sys/wait.h>
#include "../binders/nxglue_debug.h"

static uint64_t info(uint32_t id, uint64_t *v) {
    uint64_t r = svc(0x29, 0, id, 0xFFFF8001u, 0);
    *v = tk_x[1];
    return r;
}

static void t_getinfo(void) {
    tk_boot(0);
    const NxrtLayout *l = &W->layout;
    nxrt_set_system_resource_size(0x1234000);
    CHECK_EQ(svc(0x01, 0, 0x600000, 0, 0), 0);
    const struct { uint32_t id; uint64_t want; } t[] = {
        {0, 0xF}, {1, ~0ull}, {2, l->alias_base}, {3, l->alias_size}, {4, l->heap_base}, {5, l->heap_max},
        {6, 0xCD500000ull}, {21, 0xCD500000ull}, {7, 0x600000 + 0x4000000}, {22, 0x600000 + 0x4000000}, {8, 0}, {9, 0},
        {12, l->guest_lo}, {13, l->guest_hi - l->guest_lo}, {14, l->stack_base}, {15, l->stack_size},
        {16, 0x1234000}, {17, 0}, {18, 0x0100000000001000ull}, {23, 1}, {28, 0},
    };
    uint64_t v;
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        CHECKF(info(t[i].id, &v) == 0, "GetInfo %u fails", t[i].id);
        CHECKF(v == t[i].want, "GetInfo %u = %llx, want %llx", t[i].id, (unsigned long long)v, (unsigned long long)t[i].want);
    }
    uint64_t r1, r2;
    CHECK_EQ(info(11, &r1), 0); CHECK_EQ(info(11, &r2), 0);
    CHECK(r1 != r2);                                   // random entropy
    // 20: a page of the HLE heap, the same one for the whole boot, writable
    uint64_t p1, p2;
    CHECK_EQ(info(20, &p1), 0); CHECK_EQ(info(20, &p2), 0);
    CHECK(p1 == p2 && p1 >= l->hle_heap && p1 + 0x1000 <= l->hle_heap + l->hle_heap_size);
    memset(nxrt_g2h(p1), 0x11, 0x1000);
    CHECK_EQ(tk_stats().hle_heap_bytes, 0x1000);
    // unknown ids: InvalidEnum and a log line
    const uint32_t bad[] = {10, 19, 24, 25, 26, 27, 29, 0x10000, 0xF0000002u};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECKF(info(bad[i], &v) == NXRT_R_INVALID_ENUM, "GetInfo %u is answered", bad[i]);
        CHECK_EQ(v, 0);
    }
    CHECK(strstr(W->log, "GetInfo unknown id 19") != NULL);
    nxrt_reset();
    CHECK_EQ(info(20, &p2), 0);
    CHECK_EQ(tk_stats().hle_heap_bytes, 0x1000);       // a new boot's page, not the old pointer plus another
}

// Two profiles in one process: nothing of the first survives in the second (no game constant in the library).
static void t_profile2(void) {
    uint64_t v;
    tk_world(0);
    W->profile.title_id = 0x0100AAAA00001000ull;
    W->profile.layout.heap_max = 0x800000;
    tk_init();
    CHECK_EQ(nxrt_game()->title_id, 0x0100AAAA00001000ull);
    CHECK_EQ(info(18, &v), 0); CHECK_EQ(v, 0x0100AAAA00001000ull);
    CHECK_EQ(info(5, &v), 0); CHECK_EQ(v, 0x800000);
    nxrt_set_system_resource_size(0x100000);
    CHECK_EQ(nxrt_init(&W->config), NXRT_E_STATE);     // once
    nxrt_shutdown();
    CHECK(nxrt_game() == NULL);
    tk_world(NXRT_F_CORE_GATES);
    W->profile.title_id = 0x0100BBBB00002000ull;
    W->profile.gate_cores = 3;
    W->profile.app_memory_bytes = 0x80000000ull;
    tk_init();
    CHECK_EQ(info(6, &v), 0); CHECK_EQ(v, 0x80000000ull);   // a profile key, with the hardware value as its default
    CHECK_EQ(info(18, &v), 0); CHECK_EQ(v, 0x0100BBBB00002000ull);
    CHECK_EQ(info(5, &v), 0); CHECK_EQ(v, 0x10000000);
    CHECK_EQ(info(16, &v), 0); CHECK_EQ(v, 0);         // not the first profile's
    CHECK_EQ(nxrt_gates_on, 1);
    nxrt_shutdown();
}

// nxrt_init checks sizes and versions; a shorter (older) struct is accepted.
static void t_init_args(void) {
    tk_world(0);
    CHECK_STR(nxrt_version_string(), NXGLUE_RT_VERSION_STRING);
    CHECK_EQ(nxrt_init(NULL), NXRT_E_ARG);
    W->config.abi = 7;   // a former NXGLUE_RT_ABI number: one library version now (S2L F2)
    CHECK_EQ(nxrt_init(&W->config), NXRT_E_ARG);
    W->config.abi = NXGLUE_ABI;
    W->profile.abi = 0;
    CHECK_EQ(nxrt_init(&W->config), NXRT_E_ARG);
    W->profile.abi = NXGLUE_ABI;
    W->profile.guest_bits = 48;
    CHECK_EQ(nxrt_init(&W->config), NXRT_E_ARG);
    W->profile.guest_bits = 64;
    W->cpu.ctx_run = NULL;
    CHECK_EQ(nxrt_init(&W->config), NXRT_E_ARG);
    W->cpu.ctx_run = nxrt_test_ctx_run;
    W->profile.gate_cores = 9;
    CHECK_EQ(nxrt_init(&W->config), NXRT_E_ARG);
    W->profile.gate_cores = 0;
    W->config.size = offsetof(NxrtConfig, resets);     // an older port: no extension tables
    W->host.size = offsetof(NxrtHost, host_symbol);
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    uint64_t v;
    CHECK_EQ(info(18, &v), 0);
    NxrtStats s;
    memset(&s, 0xFF, sizeof s);
    s.size = offsetof(NxrtStats, threads_created);     // an older caller: only what fits is written
    nxrt_stats(&s);
    CHECK_EQ(s.svcs, 1);
    CHECK_EQ(s.threads_created, ~0ull);
}

// Small SVCs and the override table.
static bool ovr_info(uint64_t *x, uint64_t pc) {
    (void)pc;
    if (x[1] != 0x999) return false;                   // not ours: the library's answer
    x[0] = 0; x[1] = 0xABCD;
    return true;
}
static void body_exitprocess(TkThread *t) {
    atomic_store(&t->flag, 1);
    svc(0x07, 0, 0, 0, 0);
    atomic_store(&t->flag, 2);                         // not reached: the thread ends
}
static void t_small_and_overrides(void) {
    static const NxrtSvcOverride ovr[] = {{0x29, 0, ovr_info}};
    tk_world(0);
    W->config.svc_overrides = ovr;
    W->config.nsvc_overrides = 1;
    tk_init();
    uint64_t v;
    CHECK_EQ(info(0x999, &v), 0); CHECK_EQ(v, 0xABCD);
    CHECK_EQ(info(18, &v), 0); CHECK_EQ(v, 0x0100000000001000ull);
    CHECK_EQ(svc(0x5F, 0, 0x1000, 0, 0), 0);           // FlushProcessDataCache
    CHECK_EQ(svc(0x24, 0, 0xFFFF8001u, 0, 0), 0);      // GetProcessId
    CHECK_EQ(tk_x[1], 0x81);
    CHECK_EQ(svc(0x26, 0x80000001u, 0, 0, 0), 0);      // Break, notification only
    const char msg[] = "hello from the guest";
    CHECK_EQ(svc(0x27, (uint64_t)(uintptr_t)msg, sizeof msg - 1, 0, 0), 0);
    CHECK(strstr(W->log, "[guest] hello from the guest\n") != NULL);
    CHECK_EQ(svc(0x1F, 0, (uint64_t)(uintptr_t)"nope:", 0, 0), NXRT_R_NOT_FOUND);   // (only sm: is a named port)
    CHECK_EQ(svc(0x1F, 0, (uint64_t)(uintptr_t)"sm:", 0, 0), NXRT_R_OK);
    CHECK_EQ(svc(0x22, G(SCRATCH), 0x100, 0x999, 0), NXRT_R_INVALID_HANDLE);
    // ExitProcess: the host's quit hook, never exit(); the calling thread ends
    TkThread a = {0};
    tk_start(&a, body_exitprocess, 44, -1);
    CHECK(tk_wait_live(0, 2000));
    CHECK_EQ(atomic_load(&a.flag), 1);
    CHECK_EQ(W->quits, 1);
    CHECK_STR(W->quit_why, "ExitProcess");
    CHECK(tk_stats().svcs >= 9);
    tk_stop_all();
}

// svcBreak (not a notification) is fatal: before it, the reason's kind and, with a 4-byte info, the failed Result's
// module and description go to the log. Run in a child (the fatal aborts); its log comes back on the pipe.
static void t_break_report(void) {
    int pfd[2];
    CHECK(pipe(pfd) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], 2);
        nxglue_debug_setenv("NXGLUE_DEBUG_LOG:test_log", "1");
        tk_boot(0);
        *tk_word(0) = (123u << 9) | 2u;                   // module 2, description 123
        svc(0x26, 0, tk_addr(0), 4, 0);
        _exit(3);                                         // not reached
    }
    close(pfd[1]);
    static char out[1 << 16];
    size_t n = 0;
    ssize_t r;
    while (n + 1 < sizeof out && (r = read(pfd[0], out + n, sizeof out - 1 - n)) > 0) n += (size_t)r;
    out[n] = 0;
    close(pfd[0]);
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    CHECKF(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT, "child status %#x", st);
    CHECK(strstr(out, "[kernel] svcBreak: panic (reason 0)") != NULL);
    CHECK(strstr(out, "(module 2, description 123)") != NULL);
    CHECK(strstr(out, "svcBreak(reason=0") != NULL);
}

static void t_trace_knob(void) {
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_LOG:trace_svc", "1");
    tk_init();
    svc(0x5F, 1, 2, 3, 4);
    CHECK(strstr(W->log, "[svc] 5f(1, 2, 3, 4) -> 0") != NULL);
}

static void t_fibers_stub(void) {   // (flag off: the old answers; the fibers themselves: t_fiber)
    tk_boot(0);
    NxrtFiber *f = (NxrtFiber *)1;
    CHECK_EQ(nxrt_fiber_create(1, 2, 3, &f), NXRT_E_UNSUPPORTED);
    CHECK(f == NULL && nxrt_fiber_current() == NULL);
    CHECK_EQ(nxrt_fiber_switch(NULL), NXRT_E_UNSUPPORTED);
    CHECK_EQ(nxrt_fiber_destroy(NULL), NXRT_E_UNSUPPORTED);
    CHECK_EQ(nxrt_fiber_init(5, 2, 3, 4, &f), NXRT_E_UNSUPPORTED);
    CHECK(nxrt_fiber_find(5) == NULL && nxrt_fiber_key(NULL) == 0);
}


static const th_case cases[] = {
    TH_CASE(t_getinfo, "CONTRACTS 5 GetInfo"),
    TH_CASE(t_profile2, "CONTRACTS 3 profiles"),
    TH_CASE(t_init_args, "CONTRACTS 1"),
    TH_CASE(t_small_and_overrides, "CONTRACTS 5 SVC table, 9"),
    TH_CASE(t_break_report, "CONTRACTS 5 SVC table"),
    TH_CASE(t_trace_knob, "CONTRACTS 0 knobs"),
    TH_CASE(t_fibers_stub, "CONTRACTS 10"),
};
TH_MAIN(cases)
