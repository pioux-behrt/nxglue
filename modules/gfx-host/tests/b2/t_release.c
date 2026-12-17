// B2: a release library (built without GFXHOST_TESTING) refuses GfxhostConfig.testing. This file is linked against
// the release build of the library (the Makefile's B2_LIB_RELEASE; the stub built without GFXHOST_TESTING by default).
// The test itself includes gfxhost_testing.h only for the GfxhostTestConfig type.
// CONTRACTS §1.2 (E_UNSUPPORTED), §4 (fault injection); gfxhost_testing.h header comment; F5.9.
// SPDX-License-Identifier: MIT
#include "b2.h"

static void t_release_refuses_testing(void) {
    B2Env e;
    b2_env_init(&e, 0);                       // cfg.testing points to a (harmless) GfxhostTestConfig
    b2_create_fails(&e, GFXHOST_E_UNSUPPORTED);
    CHECK_EQ(b2_tree_count(e.root), 0);      // §1.2 Post: nothing was written to the cache root
    b2_destroy(&e);
}

static void t_release_creates_without_testing(void) {
    B2Env e;
    b2_env_init(&e, B2_NO_TEST);
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_release_sync_workers_allowed(void) {   // GFXHOST_CFG_SYNC_WORKERS is an all-builds flag (§4)
    B2Env e;
    b2_env_init(&e, B2_NO_TEST);
    e.cfg.flags = GFXHOST_CFG_SYNC_WORKERS;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 0);
    CHECK_EQ(b2_err_len(inst), 0);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_release_refuses_testing, "CONTRACTS §1.2, §4; F6.20"),
    TH_CASE(t_release_creates_without_testing, "CONTRACTS §1.2"),
    TH_CASE(t_release_sync_workers_allowed, "CONTRACTS §4; "),
};
TH_MAIN(cases)
