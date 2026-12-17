// tests/unit/t_diag.c: the SDK diagnostics (include/syshost_diag.h, CONTRACTS 4.19): nn::diag reports with stack
// arguments, the caller chain, sead output, the heaps wrappers around a fake SDK body (scale, cap, failures once per
// caller, reset), the profile value order, and the lock rule (the SDK body runs with no library lock held).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../th.h"
#include "syshost_diag.h"

// ---- a fake runtime: guest memory = one host arena (1:1), a log buffer, a fake SDK body
static uint8_t *g_mem;
static uint64_t g_lo, g_hi;
static char g_log[16384];
static size_t g_logn;
static void f_log(void *ctx, const char *t) {
    (void)ctx;
    size_t n = strlen(t);
    if (g_logn + n < sizeof g_log) memcpy(g_log + g_logn, t, n + 1), g_logn += n;
}
static void *f_g2h(void *ctx, uint64_t a, uint64_t n) {
    (void)ctx;
    return a >= g_lo && a < g_hi && n <= g_hi - a ? (void *)(uintptr_t)a : NULL;
}
static uint64_t g_orig_x[8];
static uint32_t g_orig_entry, g_orig_calls;
static uint64_t g_orig_ret;
static int g_orig_probe;   // 1: the body calls back into the library (deadlocks if a library lock is held)
static void f_orig(void *ctx, const SyshostDiagCall *k, uint32_t entry) {
    (void)ctx;
    memcpy(g_orig_x, k->x, sizeof g_orig_x);
    g_orig_entry = entry, g_orig_calls++;
    if (g_orig_probe) {
        SyshostHeapsValues v = {.size = sizeof v};
        syshost_heaps_values(&v);
    }
    k->x[30] = 0xdead;   // (the body clobbers lr; the binder restores it, the library must not need it after)
    k->x[0] = g_orig_ret;
}
static const char *g_port_val;
static const char *f_setting(void *ctx, const char *x) {
    (void)ctx;
    return !strcmp(x, "UNIT_HEAP_SCALE") ? g_port_val : NULL;
}
static uint64_t gput(uint64_t off, const void *p, size_t n) { memcpy(g_mem + off, p, n); return g_lo + off; }
static uint64_t gstr(uint64_t off, const char *s) { return gput(off, s, strlen(s) + 1); }

static void setup(const char *defaults) {
    if (!g_mem) {
        g_mem = (uint8_t *)aligned_alloc(4096, 1u << 20);
        memset(g_mem, 0, 1u << 20);
        g_lo = (uint64_t)(uintptr_t)g_mem, g_hi = g_lo + (1u << 20);
    }
    g_logn = 0, g_log[0] = 0, g_orig_calls = 0, g_orig_ret = 0, g_orig_probe = 0, g_port_val = NULL;
    unsetenv("SYSHOST_UNIT_HEAP_SCALE"), unsetenv("SYSHOST_LOG_HEAPS"), unsetenv("SYSHOST_STDALLOC_CAP_MB");
    setenv("NXGLUE_PROFILE", "none", 1);
    SyshostDiagHost h = {.size = sizeof h};
    h.log = f_log, h.g2h = f_g2h, h.call_orig = f_orig, h.setting = f_setting, h.defaults = defaults;
    h.main_lo = g_lo, h.main_hi = g_lo + 0x1000;
    syshost_diag_init(&h);
    syshost_diag__test_reload();
}
static void regs0(uint64_t *x) { memset(x, 0, 31 * sizeof *x); }

static void t_abort_report_with_stack_args(void) {
    setup(NULL);
    uint64_t x[31];
    regs0(x);
    // AbortImpl(cond, fn, file, line, const Result *, fmt, ...): fmt in x5, arguments x6, x7, then the stack
    x[0] = gstr(0x100, "ptr != nullptr"), x[1] = gstr(0x140, "Load"), x[2] = gstr(0x180, "a.cpp"), x[3] = 42;
    uint32_t res = 0x2a02;
    x[4] = gput(0x1c0, &res, 4);
    x[5] = gstr(0x200, "n=%d s=%s h=%#x tail=%lu");
    x[6] = (uint64_t)-7, x[7] = gstr(0x240, "word");
    uint64_t stack[2] = {0xbeef, 99};
    SyshostDiagCall k = {x, gput(0x300, stack, sizeof stack), NULL};
    // a frame-pointer chain of two frames
    uint64_t f1[2] = {g_lo + 0x420, 0x7100001234}, f2[2] = {0, 0x7100005678};
    gput(0x400, f1, 16), gput(0x420, f2, 16);
    x[29] = g_lo + 0x400, x[30] = 0x71000000aa;
    char why[128];
    CHECK_EQ(syshost_diag_entry(SYSHOST_DIAG_ABORT_RES_FMT, &k, why, sizeof why), 1);
    CHECK_STR(why, "SDK abort (see [diag] lines)");
    CHECKF(strstr(g_log, "\n[diag] abort: ptr != nullptr\n"), "%s", g_log);
    CHECK(strstr(g_log, "[diag]   in Load\n"));
    CHECK(strstr(g_log, "[diag]   at a.cpp:42\n"));
    CHECK(strstr(g_log, "[diag]   result 0x2a02 (module 2, description 21)\n"));
    CHECKF(strstr(g_log, "[diag]   lr 71000000aa <- 7100001234 <- 7100005678\n"), "%s", g_log);
    CHECKF(strstr(g_log, "[diag]   n=-7 s=word h=0xbeef tail=99\n"), "%s", g_log);
}
static void t_assert_and_unmapped_strings(void) {
    setup(NULL);
    uint64_t x[31];
    regs0(x);
    x[1] = 0x10, x[2] = 0, x[3] = 0, x[4] = 0;   // (an address outside guest memory reads as "(null)")
    SyshostDiagCall k = {x, 0, NULL};
    char why[128];
    CHECK_EQ(syshost_diag_entry(SYSHOST_DIAG_ASSERT, &k, why, sizeof why), 1);
    CHECK_STR(why, "SDK assertion failed (see [diag] lines)");
    CHECK(strstr(g_log, "[diag] assertion failed: (null)\n"));
    CHECK(!strstr(g_log, "[diag]   at"));
}
static void t_sead_print_goes_on(void) {
    setup(NULL);
    uint64_t x[31];
    regs0(x);
    x[0] = gstr(0x500, "hello"), x[1] = (uint64_t)-1;
    SyshostDiagCall k = {x, 0, NULL};
    char why[16] = "x";
    CHECK_EQ(syshost_diag_entry(SYSHOST_DIAG_SEAD_PRINT, &k, why, sizeof why), 0);
    CHECK_STR(g_log, "[sead] hello\n");
    CHECK_STR(why, "");
}
static void t_sead_halt_heap_chain(void) {
    setup(NULL);
    uint64_t x[31];
    regs0(x);
    uint64_t h = g_lo + 0x2000;   // (the vtable must be in main [g_lo, g_lo + 0x1000))
    uint64_t vt = g_lo + 0x10;            // in main [g_lo, g_lo + 0x1000)
    gput(0x2000, &vt, 8);
    uint64_t name = gstr(0x2400, "GameHeap"), start = 0x123000, size = 0x4000;
    gput(0x2028, &name, 8), gput(0x2038, &start, 8), gput(0x2040, &size, 8);
    x[21] = h, x[20] = 0x80;
    SyshostDiagCall k = {x, 0, NULL};
    char why[128];
    CHECK_EQ(syshost_diag_entry(SYSHOST_DIAG_SEAD_HALT, &k, why, sizeof why), 1);
    CHECKF(strstr(g_log, "[diag] sead halt (x20 0x80)\n"), "%s", g_log);
    CHECKF(strstr(g_log, "\"GameHeap\" start 123000 size 0x4000"), "%s", g_log);
    CHECK_STR(why, "SDK sead halt (see [diag] lines)");
}

static void t_unit_heap_scaled_and_freed(void) {
    setup(NULL);
    uint64_t x[31];
    regs0(x);
    x[0] = g_lo + 0x8000, x[1] = 0x500, x[2] = 0x50, x[5] = g_lo + 0x9000, x[30] = 0x7100000100;
    g_orig_ret = g_lo + 0x9000;
    SyshostDiagCall k = {x, 0, NULL};
    syshost_heaps_entry(SYSHOST_HEAPS_CREATE_UNIT, &k);
    CHECK_EQ(g_orig_calls, 1);
    CHECK_EQ(g_orig_entry, SYSHOST_HEAPS_CREATE_UNIT);
    CHECK(g_orig_x[0] != g_lo + 0x8000);          // our buffer, 4 times the size (the default scale)
    CHECK_EQ(g_orig_x[1], 0x1400);
    CHECK_EQ(g_orig_x[2], 0x50);
    SyshostHeapsValues v = {.size = sizeof v};
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_heap_scale, 4);
    CHECK_EQ(v.unit_buffers, 1);
    CHECK_STR(g_log, "");                         // (LOG_HEAPS off)
    regs0(x);
    x[0] = g_lo + 0x9000;
    syshost_heaps_entry(SYSHOST_HEAPS_DESTROY_UNIT, &k);
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_buffers, 0);
    // reset frees what is left
    regs0(x);
    x[1] = 0x100, x[2] = 0x10;
    syshost_heaps_entry(SYSHOST_HEAPS_CREATE_UNIT, &k);
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_buffers, 1);
    syshost_heaps_reset();
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_buffers, 0);
}
static void t_log_and_fail_once(void) {
    setup(NULL);
    setenv("SYSHOST_LOG_HEAPS", "1", 1);
    syshost_diag__test_reload();
    uint64_t x[31];
    regs0(x);
    x[1] = 0x2000, x[30] = 0x7100000200;
    SyshostDiagCall k = {x, 0, NULL};
    syshost_heaps_entry(SYSHOST_HEAPS_CREATE_FRAME, &k);
    CHECKF(strstr(g_log, "[heaps] frame heap 0x2000 bytes from lr 7100000200\n"), "%s", g_log);
    g_logn = 0, g_log[0] = 0;
    for (int i = 0; i < 3; i++) {   // the same caller three times, then another: two lines
        regs0(x);
        x[1] = 0x40, x[30] = i < 2 ? 0x7100000300 : 0x7100000304;
        g_orig_ret = 0;
        syshost_heaps_entry(SYSHOST_HEAPS_STD_ALLOC, &k);
    }
    CHECKF(!strcmp(g_log, "[heaps] standard allocation FAILED (size 0x40) from lr 7100000300\n"
                          "[heaps] standard allocation FAILED (size 0x40) from lr 7100000304\n"), "%s", g_log);
    CHECK_EQ(x[30], 0xdead);   // (lr is the binder's to keep: the library left the body's value)
    unsetenv("SYSHOST_LOG_HEAPS");
}
static void t_stdalloc_cap(void) {
    setup("STDALLOC_CAP_MB=64");   // the port's compiled default
    uint64_t x[31];
    regs0(x);
    x[1] = 0, x[2] = 0x10000000, x[30] = 0x7100000400;   // null address, 256 MB asked
    SyshostDiagCall k = {x, 0, NULL};
    syshost_heaps_entry(SYSHOST_HEAPS_STD_INIT_B, &k);
    CHECK_EQ(g_orig_x[2], 64ull << 20);
    CHECKF(strstr(g_log, "0x10000000 bytes asked, 0x4000000 given (stdalloc_cap_mb 64)"), "%s", g_log);
    regs0(x);
    x[1] = g_lo, x[2] = 0x10000000;                         // the game's own memory: never cut
    syshost_heaps_entry(SYSHOST_HEAPS_STD_INIT, &k);
    CHECK_EQ(g_orig_x[2], 0x10000000);
    setup(NULL);                                            // default 0 = off
    regs0(x);
    x[2] = 0x10000000;
    syshost_heaps_entry(SYSHOST_HEAPS_STD_INIT, &k);
    CHECK_EQ(g_orig_x[2], 0x10000000);
    CHECK_STR(g_log, "");
}
// the port's typed default (SyshostDiagHost.stdalloc_cap_mb, the port table's .stdalloc_cap_mb, shape sdk-rows-3 k)
static void diag_host_cap(uint32_t cap_mb, const char *defaults, uint32_t size) {
    setup(NULL);
    SyshostDiagHost h = {.size = size};
    h.log = f_log, h.g2h = f_g2h, h.call_orig = f_orig, h.setting = f_setting, h.defaults = defaults;
    h.stdalloc_cap_mb = cap_mb;
    syshost_diag_init(&h);
    syshost_diag__test_reload();
}
static void t_stdalloc_cap_typed(void) {
    SyshostHeapsValues v = {.size = sizeof v};
    diag_host_cap(64, NULL, sizeof(SyshostDiagHost));
    syshost_heaps_values(&v);
    CHECK_EQ(v.stdalloc_cap_mb, 64);                        // the typed value reaches heaps.c
    CHECK_EQ(v.unit_heap_scale, 4);                         // (nothing else moves)
    uint64_t x[31];
    regs0(x);
    x[1] = 0, x[2] = 0x10000000, x[30] = 0x7100000500;      // null address, 256 MB asked
    SyshostDiagCall k = {x, 0, NULL};
    syshost_heaps_entry(SYSHOST_HEAPS_STD_INIT, &k);
    CHECK_EQ(g_orig_x[2], 64ull << 20);
    CHECKF(strstr(g_log, "0x10000000 bytes asked, 0x4000000 given (stdalloc_cap_mb 64)"), "%s", g_log);
    diag_host_cap(64, "STDALLOC_CAP_MB=32;UNIT_HEAP_SCALE=2", sizeof(SyshostDiagHost));
    syshost_heaps_values(&v);
    CHECK_EQ(v.stdalloc_cap_mb, 64);                        // typed above the "X=v" defaults string
    CHECK_EQ(v.unit_heap_scale, 2);                         // (the string still gives the other values)
    diag_host_cap(0, "STDALLOC_CAP_MB=32", sizeof(SyshostDiagHost));
    syshost_heaps_values(&v);
    CHECK_EQ(v.stdalloc_cap_mb, 32);                        // 0 = none: the string as before
    diag_host_cap(64, NULL, sizeof(SyshostDiagHost));
    setenv("SYSHOST_STDALLOC_CAP_MB", "128", 1);
    syshost_diag__test_reload();
    syshost_heaps_values(&v);
    CHECK_EQ(v.stdalloc_cap_mb, 128);                       // the player's environment over the port default
    unsetenv("SYSHOST_STDALLOC_CAP_MB");
    diag_host_cap(64, NULL, (uint32_t)offsetof(SyshostDiagHost, stdalloc_cap_mb));
    syshost_heaps_values(&v);
    CHECK_EQ(v.stdalloc_cap_mb, 0);                         // size-gated: a host table without the field reads 0
    diag_host_cap(0, NULL, sizeof(SyshostDiagHost));
    syshost_heaps_values(&v);
    CHECK_EQ(v.stdalloc_cap_mb, 0);                         // 0 = today's behaviour (off)
}
static void t_value_order(void) {
    SyshostHeapsValues v = {.size = sizeof v};
    setup("UNIT_HEAP_SCALE=2");
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_heap_scale, 2);                         // port default over the library's 4
    setenv("SYSHOST_UNIT_HEAP_SCALE", "3", 1);
    syshost_diag__test_reload();
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_heap_scale, 3);                         // environment over the port default
    g_port_val = "1";
    syshost_diag__test_reload();
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_heap_scale, 1);                         // the port's own name (its lookup) wins
    g_port_val = "0";
    syshost_diag__test_reload();
    syshost_heaps_values(&v);
    CHECK_EQ(v.unit_heap_scale, 1);                         // (below 1 = 1)
    unsetenv("SYSHOST_UNIT_HEAP_SCALE");
}
static void t_body_runs_without_library_lock(void) {
    setup(NULL);
    g_orig_probe = 1;   // the fake body calls syshost_heaps_values (takes every heaps lock): a held lock = hang
    uint64_t x[31];
    for (uint32_t e = 0; e < SYSHOST_HEAPS_N_ENTRIES; e++) {
        regs0(x);
        x[1] = 0x100, x[2] = 0x10;
        SyshostDiagCall k = {x, 0, NULL};
        syshost_heaps_entry(e, &k);
    }
    CHECK_EQ(g_orig_calls, SYSHOST_HEAPS_N_ENTRIES);
    syshost_heaps_reset();
}
static void t_no_body_fails_softly(void) {
    setup(NULL);
    SyshostDiagHost h = {.size = sizeof h};
    h.log = f_log, h.g2h = f_g2h;   // (no call_orig)
    syshost_diag_init(&h);
    uint64_t x[31];
    regs0(x);
    x[0] = 1, x[1] = 0x40;
    SyshostDiagCall k = {x, 0, NULL};
    syshost_heaps_entry(SYSHOST_HEAPS_STD_ALLOC, &k);
    CHECK_EQ(x[0], 0);
    CHECK(strstr(g_log, "no SDK body to call"));
}

static const th_case cases[] = {
    TH_CASE(t_abort_report_with_stack_args, "CONTRACTS 4.19"),
    TH_CASE(t_assert_and_unmapped_strings, "CONTRACTS 4.19"),
    TH_CASE(t_sead_print_goes_on, "CONTRACTS 4.19"),
    TH_CASE(t_sead_halt_heap_chain, "CONTRACTS 4.19"),
    TH_CASE(t_unit_heap_scaled_and_freed, "CONTRACTS 4.19"),
    TH_CASE(t_log_and_fail_once, "CONTRACTS 4.19"),
    TH_CASE(t_stdalloc_cap, "CONTRACTS 4.19"),
    TH_CASE(t_stdalloc_cap_typed, "CONTRACTS 4.19 (shape sdk-rows-3 k)"),
    TH_CASE(t_value_order, "CONTRACTS 4.19"),
    TH_CASE(t_body_runs_without_library_lock, "CONTRACTS 4.19 lock rule"),
    TH_CASE(t_no_body_fails_softly, "CONTRACTS 4.19"),
};
TH_MAIN(cases)
