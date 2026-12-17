// White-box tests of the B2 library's fault seam (src/api/faults.c, create.c). They read details that are not part
// of the contract (the phase a create failed in, from the detail part of last_error), so they live here and not in
// tests/b2, which is written from CONTRACTS alone. Built only against the library (make test-b2-lib).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

// GFXHOST_FAULT_ALLOC (§4: "a host allocation in the library fails") reaches every phase of create that allocates:
// the config copy, the Vulkan setup's own arrays (device, queue and extension lists), the cache-folder list and,
// with a config id, the prewarm job (scheduler, B3 H3).
static void t_lib_create_fault_phases(void) {   // CONTRACTS §4 fault injection; §1.2 E_NO_MEMORY
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = 1;                                // the per-game folder too
    e.cfg.game_id[0] = 0x07;
    uint64_t n = b2_create_allocs(&e);
    b2_rmrf(e.root);
    CHECK(mkdir(e.root, 0700) == 0);
    unsigned copy = 0, vk = 0, folders = 0, sched = 0;
    for (uint32_t k = 0; k < n; k++) {
        b2_fail_alloc(&e, k);
        GfxhostInstance *inst = NULL;
        CHECK_RES(gfxhost_create(&e.cfg, &inst), GFXHOST_E_NO_MEMORY);
        const char *t = b2_err_text(NULL);
        if (strstr(t, "(config copy)")) copy++;
        else if (strstr(t, "(Vulkan setup)")) vk++;
        else if (strstr(t, "cache folder list")) folders++;
        else if (strstr(t, "(scheduler)")) sched++;
        else CHECKF(0, "k=%u: \"%s\" names no phase", k, t);
        CHECKF(b2_tree_count(e.root) == 0, "k=%u: %u entries left in the cache root", k, b2_tree_count(e.root));
    }
    EXPECT(copy >= 2);       // the instance and its rule table
    EXPECT(vk >= 3);         // vk_setup.c: the device list, the queue families, the device extensions
    EXPECT(folders >= 3);    // the list of folders made, and a record per path component
    EXPECT_EQ(sched, 1);     // the config id's prewarm job
    printf("    %llu allocations: config copy %u, Vulkan setup %u, cache folders %u, scheduler %u\n",
           (unsigned long long)n, copy, vk, folders, sched);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_create_fault_phases, "CONTRACTS §4 GFXHOST_FAULT_ALLOC, §1.2 (white-box)"),
};
TH_MAIN(cases)
