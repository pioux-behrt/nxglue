// t_suspend: SetThreadActivity (0x32) + GetThreadContext3 (0x33) for stop-the-world collectors (suspend.c).
// The "guest code" here keeps a guest pointer only in a C local of an outer frame, as REGS=lazy keeps x19-x28: neither
// the context nor the guest stack shows it. A paused thread must stop at a safe point, and the context call must make
// the pointer visible to a collector that scans the context and the whole guest stack mapping (Boehm in Unity titles).
// SPDX-License-Identifier: MIT
#include "tk.h"

void nxrt_suspend_counters(uint64_t out[3]);   // (suspend.c)

#define STK_LO G(0x6000000)
#define STK_SIZE 0x40000ull
#define STK_TOP (STK_LO + STK_SIZE)
#define STK2_LO G(0x6100000)
#define STK2_TOP (STK2_LO + STK_SIZE)
#define CTXBUF G(SCRATCH + 0x10000)
#define OBJ_A G(SCRATCH + 0x12340)
#define OBJ_B G(SCRATCH + 0x15670)

static _Atomic int phase_a, phase_b, done_a, done_b;
static volatile uint64_t sink;

// a loop with no calls but its back edge, which lifted code makes a safe point (LOOP_EDGE -> kernel_preempt_point)
__attribute__((noinline)) static void spin_leaf(NxrtTestCtx *c) {
    atomic_store(&phase_a, 1);
    while (atomic_load(&phase_a) == 1) {
        c->x[19] = 0;            // (what the struct holds: lazy never stores x19)
        nxrt_preempt_point();
    }
}
__attribute__((noinline)) static void holder_a(NxrtTestCtx *c, uint64_t obj) {
    uint64_t keep = obj;        // the only copy: a host register or host stack slot of this frame
    __asm__ volatile("" : "+r"(keep));
    spin_leaf(c);
    sink = keep;
}
static void entry_a(NxrtTestCtx *c) {
    uint64_t obj = c->x[0];
    c->x[0] = 0;
    holder_a(c, obj);
    atomic_store(&done_a, 1);
}

// blocked in the kernel (SleepThread) with the pointer in an outer frame
__attribute__((noinline)) static void sleeper_b(NxrtTestCtx *c) {
    (void)c;
    uint64_t x[8] = {0};
    atomic_store(&phase_b, 1);
    while (atomic_load(&phase_b) == 1) nxrt_test_svc(x, 0x0B, 20000000, 0, 0, 0, 0, 0);   // 20 ms
}
__attribute__((noinline)) static void holder_b(NxrtTestCtx *c, uint64_t obj) {
    uint64_t keep = obj;
    __asm__ volatile("" : "+r"(keep));
    sleeper_b(c);
    sink = keep;
}
static void entry_b(NxrtTestCtx *c) {
    uint64_t obj = c->x[0];
    c->x[0] = 0;
    holder_b(c, obj);
    atomic_store(&done_b, 1);
}

static uint32_t start(void (*fn)(NxrtTestCtx *), uint64_t arg, uint64_t stack_top) {
    uint64_t entry;
    memcpy(&entry, &fn, sizeof entry);
    CHECK_EQ(svc6(0x08, 0, entry, arg, stack_top, 44, 1), 0);
    uint32_t h = (uint32_t)tk_x[1];
    CHECK_EQ(svc(0x09, h, 0, 0, 0), 0);
    return h;
}

// what a conservative collector sees of a paused thread: the context's x0-x30 and every word of its stack mapping
static bool collector_sees(uint64_t obj, uint64_t stk_lo, bool with_ctx) {
    if (with_ctx)
        for (int i = 0; i < 31; i++)
            if (((const uint64_t *)(uintptr_t)CTXBUF)[i] == obj) return true;
    for (uint64_t a = stk_lo; a < stk_lo + STK_SIZE; a += 8)
        if (*(const uint64_t *)(uintptr_t)a == obj) return true;
    return false;
}

int main(void) {
    tk_boot(0);
    // the stacks as nn::os maps them (MapMemory: a type 0xB mapping the collector is given as the thread's stack)
    CHECK_EQ(svc(0x04, STK_LO, G(0x6800000), STK_SIZE, 0), 0);
    CHECK_EQ(svc(0x04, STK2_LO, G(0x6900000), STK_SIZE, 0), 0);

    // 1. a running thread in a call-free loop
    uint32_t ha = start(entry_a, OBJ_A, STK_TOP);
    CHECK(tk_wait_flag(&phase_a, 1, 2000));
    CHECK_EQ(svc(0x33, CTXBUF, ha, 0, 0), NXRT_R_INVALID_STATE);         // not paused
    uint64_t t0 = tk_ms();
    CHECK_EQ(svc(0x32, ha, 1, 0, 0), 0);                                  // pause: returns once it is at a safe point
    uint64_t pause_ms = tk_ms() - t0;
    CHECK_EQ(svc(0x32, ha, 1, 0, 0), NXRT_R_INVALID_STATE);               // (already paused)
    CHECK(!collector_sees(OBJ_A, STK_LO, false));                         // the gap: nothing in guest memory holds it
    memset((void *)(uintptr_t)CTXBUF, 0, 0x320);
    CHECK_EQ(svc(0x33, CTXBUF, ha, 0, 0), 0);
    CHECK_EQ(((const uint64_t *)(uintptr_t)CTXBUF)[0xF8 / 8], STK_TOP);  // sp
    CHECK(collector_sees(OBJ_A, STK_LO, true));                           // the harvest made it visible
    uint64_t cnt[3];
    nxrt_suspend_counters(cnt);
    CHECK(cnt[0] > 0);
    CHECK_EQ(cnt[1], 0);
    printf("t_suspend: running thread paused in %llu ms, %llu guest words harvested\n", (unsigned long long)pause_ms, (unsigned long long)cnt[0]);
    CHECK_EQ(svc(0x32, ha, 0, 0, 0), 0);                                  // resume: the harvest is cleared
    CHECK(!collector_sees(OBJ_A, STK_LO, false));
    CHECK_EQ(svc(0x32, ha, 0, 0, 0), NXRT_R_INVALID_STATE);
    atomic_store(&phase_a, 2);
    CHECK(tk_wait_flag(&done_a, 1, 2000));                                // it went on and returned (keep was intact)
    CHECK_EQ(sink, OBJ_A);

    // 2. a thread blocked in the kernel is stopped already: the pause does not wait for its sleep to end
    uint32_t hb = start(entry_b, OBJ_B, STK2_TOP);
    CHECK(tk_wait_flag(&phase_b, 1, 2000));
    tk_sleep_ms(5);
    CHECK_EQ(svc(0x32, hb, 1, 0, 0), 0);
    CHECK_EQ(svc(0x33, CTXBUF, hb, 0, 0), 0);
    CHECK(collector_sees(OBJ_B, STK2_LO, true));
    atomic_store(&phase_b, 2);                                            // (it would leave its loop if it ran)
    tk_sleep_ms(60);
    CHECK_EQ(atomic_load(&done_b), 0);                                    // paused: woke from the sleep and parked
    CHECK_EQ(svc(0x33, CTXBUF, hb, 0, 0), 0);
    CHECK(collector_sees(OBJ_B, STK2_LO, true));
    CHECK_EQ(svc(0x32, hb, 0, 0, 0), 0);
    CHECK(tk_wait_flag(&done_b, 1, 2000));
    CHECK_EQ(sink, OBJ_B);

    // 3. many rounds against a busy thread (the handshake under churn)
    atomic_store(&phase_a, 0);
    atomic_store(&done_a, 0);
    ha = start(entry_a, OBJ_A, STK_TOP);
    CHECK(tk_wait_flag(&phase_a, 1, 2000));
    for (int i = 0; i < 200; i++) {
        CHECK_EQ(svc(0x32, ha, 1, 0, 0), 0);
        CHECK_EQ(svc(0x33, CTXBUF, ha, 0, 0), 0);
        CHECK(collector_sees(OBJ_A, STK_LO, true));
        CHECK_EQ(svc(0x32, ha, 0, 0, 0), 0);
    }
    atomic_store(&phase_a, 2);
    CHECK(tk_wait_flag(&done_a, 1, 2000));
    nxrt_suspend_counters(cnt);
    CHECK_EQ(cnt[1], 0);
    CHECK_EQ(cnt[2], 0);
    tk_stop_all();
    printf("t_suspend: ok\n");
    return 0;
}
