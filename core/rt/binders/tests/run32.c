// The A32 binder (binders/nxglue_rt_guestlifter32.h) run against the library (make binders-run32): a main thread started
// through its NxrtCpuOps (AAPCS32 arguments, the fifth on the stack, TLS in TPIDRURO), then SVCs from the A32 register
// file through guest-lifter's own src/a32/svc32.c (64-bit values in register pairs, results in r1:r2) into nxrt_svc.
// "Guest code" is this file's guest_call32. The window is mapped below 4 GB. SPDX-License-Identifier: MIT
#include <stdatomic.h>
#define NXRT_GUESTLIFTER32_DEFINE
#include "nxglue_rt_guestlifter32.h"
#include "nxglue_rt_testing.h"
#include "th.h"
#define GUESTLIFTER_RT_IMPLEMENTATION
#include "rt/a32/svc32_impl.h"  // (guest-lifter rt/a32: the one A32 SVC shim)
#undef GUESTLIFTER_RT_IMPLEMENTATION

#define W (&nxrt_tw)
// ---- what the rest of guest-lifter's runtime would provide (src/dispatch.c, fnprof.c, src/a32/dispatch32.c)
volatile int g_fnprof;
void syshost_plat_crash_handler_install(void) {}   // (plat_crash_handler_install: compat nxglue_platform_names.h)
void rt_fatal_trace(void) { abort(); }
void *hle32_alloc(uint64_t size) { (void)size; return NULL; }
void rt32_print_guest_chain(const Cpu32 *c) { (void)c; }
NxrtGl32HostFn hle32_lookup_impl(const char *name) { (void)name; return NULL; }
uint32_t hle32_register(const char *name, NxrtGl32HostFn fn) { (void)name; (void)fn; return 0; }

static _Atomic int entered;
static uint32_t seen_r[4], seen_stack, seen_tls, seen_prio, seen_tick_lo, seen_tick_hi, seen_lo, seen_hi, seen_r0_sleep;
static bool view_ok;
void guest_call32(Cpu32 *c, uint32_t addr) {
    (void)addr;
    memcpy(seen_r, c->r, sizeof seen_r);
    memcpy(&seen_stack, nxrt_g2h(c->r[13]), 4);
    seen_tls = c->tpidruro;
    view_ok = kernel_current_cpu32() == c && kernel_current_cpu() != NULL;
    c->r[1] = 0xFFFF8000u;                       // GetThreadPriority(_, pseudo handle): r1 out
    rt32_svc(c, 0x0C, 0x1000);
    seen_prio = c->r[1];
    rt32_svc(c, 0x1E, 0x1004);                   // GetSystemTick: r0:r1
    seen_tick_lo = c->r[0], seen_tick_hi = c->r[1];
    c->r[1] = 12, c->r[2] = 0, c->r[0] = 0, c->r[3] = 0;   // GetInfo(_, 12 = address space base, 0, id1 r0:r3)
    rt32_svc(c, 0x29, 0x1008);
    seen_lo = c->r[1], seen_hi = c->r[2];
    c->r[0] = 0, c->r[1] = 0;                    // SleepThread(0 ns as r0:r1): a yield
    rt32_svc(c, 0x0B, 0x100C);
    seen_r0_sleep = c->r[0];
    c->r[0] = 0x77;
    atomic_store(&entered, 1);
}

static bool low_window(void) {
    for (uint64_t hint = 0x40000000ull; hint + NXRT_TEST_WINDOW <= 0x100000000ull; hint += 0x20000000ull) {
        void *p = mmap((void *)(uintptr_t)hint, NXRT_TEST_WINDOW, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) continue;
        if ((uint64_t)(uintptr_t)p + NXRT_TEST_WINDOW <= 0x100000000ull) { W->base = p; return true; }
        munmap(p, NXRT_TEST_WINDOW);
    }
    return false;
}

static void t_binder32(void) {
    CHECK(low_window());
    CHECK(nxrt_test_world(0));
    W->profile.guest_bits = 32;
    W->layout.addr_bits = W->profile.layout.addr_bits = 32;
    W->config.cpu = nxrt_guestlifter32_cpu_ops();
    CHECK_EQ(nxrt_guestlifter32_cpu_ops()->ctx_size, sizeof(NxrtGl32Ctx));
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    uint64_t entry = W->layout.guest_lo + 0x100;
    NxrtThread *t = nxrt_main_thread_create(entry, 0x10000, 44);
    CHECK(t != NULL);
    uint64_t args[5] = {nxrt_thread_handle(t), 0x1111, 0x2222, 0x3333, 0x4444};
    CHECK_EQ(nxrt_main_thread_run(t, args, 5), NXRT_OK);
    uint64_t t0 = nxrt_test_now(W);
    while (!atomic_load(&entered) && nxrt_test_now(W) - t0 < 3000000000ull) { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); }
    CHECK(atomic_load(&entered));
    CHECK_EQ(seen_r[0], (uint32_t)args[0]);
    CHECK(seen_r[1] == 0x1111 && seen_r[2] == 0x2222 && seen_r[3] == 0x3333);
    CHECK_EQ(seen_stack, 0x4444);                // AAPCS32: the fifth argument on the stack
    CHECK(seen_tls >= W->layout.tls_base && seen_tls < W->layout.tls_base + W->layout.tls_size);
    CHECK(view_ok);
    CHECK_EQ(seen_prio, 44);
    CHECK(seen_tick_lo || seen_tick_hi);
    CHECK_EQ(((uint64_t)seen_hi << 32 | seen_lo), W->layout.guest_lo);   // a u64 result in r1:r2
    CHECK_EQ(seen_r0_sleep, 0);
    nxrt_teardown(NULL);
    nxrt_shutdown();
}

static const th_case cases[] = {
    TH_CASE(t_binder32, "CONTRACTS 2 CPU boundary (A32 binder)"),
};
TH_MAIN(cases)
