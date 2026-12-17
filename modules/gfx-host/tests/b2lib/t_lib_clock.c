// White-box tests of the guest clock (src/api/clock.c): host time before any call, a rate
// change rebased where the clock is (no jump), an offset moving it forward, a backward step held until the clock
// catches up, the 614.4 MHz tick view, and many readers racing a writer without a read going back. The host clock
// is the platform override (gfxhost_testing.h clock rule), so every value is exact.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"
#include <stdatomic.h>

static _Atomic uint64_t g_now;
static uint64_t clock_now(void *ctx) { (void)ctx; return atomic_load(&g_now); }
static GfxhostPlatform g_plat = { .size = sizeof(GfxhostPlatform), .now_ns = clock_now };

static GfxhostInstance *setup(B2Env *e) {
    atomic_store(&g_now, 1000000000ull);
    b2_env_init(e, B2_SYNC);
    e->host.platform = &g_plat;
    return b2_create(e);
}

static void t_lib_clock_mapping(void) {   // : host * num / den + offset, rebased at each change
    B2Env e;
    GfxhostInstance *inst = setup(&e);
    EXPECT_EQ(gfxhost__guest_now_ns(inst), 1000000000ull);         // 1 / 1, offset 0: host time
    atomic_store(&g_now, 1500000000ull);
    EXPECT_EQ(gfxhost__guest_now_ns(inst), 1500000000ull);
    CHECK_RES(gfxhost_set_guest_clock(inst, 2, 1, 0), GFXHOST_OK);  // fast-forward from here, no jump
    EXPECT_EQ(gfxhost__guest_now_ns(inst), 1500000000ull);
    atomic_store(&g_now, 1600000000ull);
    EXPECT_EQ(gfxhost__guest_now_ns(inst), 1700000000ull);          // 100 ms of host = 200 ms of guest
    CHECK_RES(gfxhost_set_guest_clock(inst, 2, 1, 50000000), GFXHOST_OK);   // +50 ms offset: forward at once
    EXPECT_EQ(gfxhost__guest_now_ns(inst), 1750000000ull);
    CHECK_RES(gfxhost_set_guest_clock(inst, 1, 3, 50000000), GFXHOST_OK);   // a third of the speed
    atomic_store(&g_now, 1900000000ull);
    EXPECT_EQ(gfxhost__guest_now_ns(inst), 1850000000ull);          // 300 ms of host = 100 ms of guest
    // the 614.4 MHz view: 384 ticks per 625 ns
    EXPECT_EQ(gfxhost__guest_now_ticks(inst), 1850000000ull * 384 / 625);
    b2_destroy(&e);
}

static void t_lib_clock_never_back(void) {   //  "kept monotonic across changes": a backward offset is held
    B2Env e;
    GfxhostInstance *inst = setup(&e);
    CHECK_RES(gfxhost_set_guest_clock(inst, 1, 1, 0), GFXHOST_OK);
    uint64_t at = gfxhost__guest_now_ns(inst);
    CHECK_RES(gfxhost_set_guest_clock(inst, 1, 1, -200000000), GFXHOST_OK);   // 200 ms back
    EXPECT_EQ(gfxhost__guest_now_ns(inst), at);                      // held
    atomic_store(&g_now, 1000000000ull + 100000000ull);
    EXPECT_EQ(gfxhost__guest_now_ns(inst), at);                      // still held: the mapping is behind
    atomic_store(&g_now, 1000000000ull + 300000000ull);
    EXPECT_EQ(gfxhost__guest_now_ns(inst), at + 100000000ull);       // running again, 200 ms behind host
    b2_destroy(&e);
}

static GfxhostInstance *g_inst;
static atomic_int g_stop, g_back;
static void *reader(void *arg) {
    (void)arg;
    uint64_t last = 0;
    while (!atomic_load(&g_stop)) {
        uint64_t g = gfxhost__guest_now_ns(g_inst);
        if (g < last) atomic_store(&g_back, 1);
        last = g;
    }
    return NULL;
}
static void t_lib_clock_readers(void) {   // lock-free reads against a writer never go back
    B2Env e;
    g_inst = setup(&e);
    atomic_store(&g_stop, 0), atomic_store(&g_back, 0);
    pthread_t t[4];
    for (int i = 0; i < 4; i++) CHECK(pthread_create(&t[i], NULL, reader, NULL) == 0);
    for (uint32_t i = 0; i < 20000; i++) {
        atomic_fetch_add(&g_now, 1000);
        CHECK_RES(gfxhost_set_guest_clock(g_inst, 1 + i % 5, 1 + i % 3, (int64_t)(i % 7) * 1000 - 3000), GFXHOST_OK);
    }
    atomic_store(&g_stop, 1);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    EXPECT_EQ(atomic_load(&g_back), 0);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_clock_mapping, "; CONTRACTS §1.6 set_guest_clock (white-box)"),
    TH_CASE(t_lib_clock_never_back, " monotonic (white-box)"),
    TH_CASE(t_lib_clock_readers, "; lock-free reads (white-box)"),
};
TH_MAIN(cases)
