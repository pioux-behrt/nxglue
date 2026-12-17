// White-box tests of gfxhost_destroy's flags (src/api/create.c, CONTRACTS §1.2 destroy):
// NO_SAVE and unknown flag bits, and GFXHOST_DESTROY_FAST, which does no GPU teardown: the device is left to the
// process's exit, so that test is the last of the file and turns the end-of-test device check off. The saves the
// time limit bounds come with the cache store (H7, tests/cache_stress).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static void t_lib_destroy_no_save(void) {   // §1.2: NO_SAVE skips the saves; the rest of the teardown is the same
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostInstance *inst = b2_create(&e);
    CHECK(gfxhost_threads(inst, NULL, 0) > 0);
    b2_leave_error();
    CHECK_RES(gfxhost_destroy(inst, GFXHOST_DESTROY_NO_SAVE, 0), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_error(NULL, NULL, 0), 0);
    e.inst = NULL;
    b2_destroy(&e);
}

static void t_lib_destroy_unknown_flags(void) {   // §0: unknown flag bits are ignored
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_destroy(inst, 1u << 9, 0), GFXHOST_OK);
    e.inst = NULL;
    b2_destroy(&e);
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
static void t_lib_destroy_fast(void) {   // : FAST = process exit, no GPU teardown; host side all freed
    B2Live before = b2_live();
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostInstance *inst = b2_create(&e);
    uint64_t t0 = now_ms();
    CHECK_RES(gfxhost_destroy(inst, GFXHOST_DESTROY_FAST, 50), GFXHOST_OK);
    EXPECT(now_ms() - t0 < 1000);
    e.inst = NULL;
    B2Live after = b2_live();
    EXPECT_EQ(after.vk_devices, before.vk_devices + 1);     // left to the process's exit
    EXPECT_EQ(after.vk_instances, before.vk_instances + 1);
    CHECK(after.have_lib);
    EXPECT_EQ(after.lib.instances, 0);                      // the library's own state is gone
    EXPECT_EQ(after.lib.event_queues, 0);
    EXPECT_EQ(after.lib.host_allocs, 0);
    // a new instance can be made after a FAST destroy (the next run of a port that didn't exit)
    B2Env f;
    b2_env_init(&f, B2_SYNC);
    b2_create(&f);
    b2_destroy(&f);
    b2_destroy(&e);
    b2_no_end_check = 1;                                    // the abandoned device stays until exit
}

static const th_case cases[] = {
    TH_CASE(t_lib_destroy_no_save, "CONTRACTS §1.2 destroy NO_SAVE (white-box)"),
    TH_CASE(t_lib_destroy_unknown_flags, "CONTRACTS §0 unknown flags; §1.2 destroy (white-box)"),
    TH_CASE(t_lib_destroy_fast, " FAST; CONTRACTS §1.2 destroy (white-box; last: leaves the device)"),
};
TH_MAIN(cases)
