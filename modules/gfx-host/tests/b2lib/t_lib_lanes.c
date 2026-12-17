// White-box tests of lane enforcement (src/api/lanes.c, CONTRACTS §0 lanes). They set the
// library's thread-local lane marker directly, as the library does around a callback, so every lane can be checked
// before the callbacks that set it exist (W from B3 H3, R and I with frames). The black-box versions
// are tests/b2/t_lanes.c, which reach W through a real on_shader.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

// a call that can fail returns E_WRONG_LANE from a lane it isn't listed for, and sets the last error
#define WRONG(expr) do { gfxhost__clear_error(); EXPECT_RES((expr), GFXHOST_E_WRONG_LANE); \
    EXPECT(strstr(b2_err_text(NULL), "GFXHOST_E_WRONG_LANE") != NULL); } while (0)

static void t_lib_lane_worker(void) {   // §0: from W every public call but the exceptions is E_WRONG_LANE
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint32_t was = gfxhost__lane_enter(GFXHOST__LANE_W);
    GfxhostCacheState cs = { .size = sizeof cs };
    GfxhostCaps caps = { .size = sizeof caps };
    GfxhostPacing p = { .size = sizeof p, .policy = GFXHOST_PACE_TRUTHFUL };
    char buf[64];
    WRONG(gfxhost_cache_state(inst, &cs));
    WRONG(gfxhost_caps(inst, &caps));
    WRONG(gfxhost_pacing_set(inst, &p));
    WRONG(gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST));
    WRONG(gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", buf, sizeof buf, NULL));
    WRONG(gfxhost_cache_state(NULL, NULL));            // C2 comes before C1 (§0 precedence)
    WRONG(gfxhost_destroy(inst, 0, 0));                // destroy is P only: the instance stays
    // sentinel calls: 0 / NULL with the last error set
    gfxhost__clear_error();
    EXPECT_EQ(gfxhost_threads(inst, NULL, 0), 0);
    EXPECT(b2_err_len(NULL) > 0);
    EXPECT_EQ(gfxhost_device_state(inst), 0);
    EXPECT(gfxhost_vk_instance(inst) == VK_NULL_HANDLE);
    EXPECT(gfxhost_proc(inst, "nvnDeviceInitialize") == NULL);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);
    // exempt calls work from every lane and leave the last error alone
    EXPECT_STR(gfxhost_result_name(GFXHOST_E_WRONG_LANE), "GFXHOST_E_WRONG_LANE");
    EXPECT(b2_err_len(NULL) > 0);
    // void calls: logged and ignored
    unsigned warns = b2_log_count[GFXHOST_LOG_WARN];
    gfxhost_reset(inst);
    EXPECT(b2_log_count[GFXHOST_LOG_WARN] > warns);
    gfxhost__lane_leave(was);
    // back on P: the same calls succeed, and the refused pacing_set took no setter number (C5)
    EXPECT_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);
    b2_destroy(&e);
}

static void t_lib_lane_present(void) {   // §1 tables: from R only the calls listed with R; the rest E_WRONG_LANE
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint32_t was = gfxhost__lane_enter(GFXHOST__LANE_R);
    GfxhostCacheState cs = { .size = sizeof cs };
    GfxhostCaps caps = { .size = sizeof caps };
    GfxhostPacing p = { .size = sizeof p, .policy = GFXHOST_PACE_TRUTHFUL };
    EXPECT_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);     // read-only queries: R
    EXPECT_RES(gfxhost_pacing_set(inst, &p), GFXHOST_OK);       // plain setters: R
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 1);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    WRONG(gfxhost_caps(inst, &caps));                           // caps: P only
    WRONG(gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST));
    WRONG(gfxhost_present_set_at(inst, GFXHOST_CMDBUF_CURRENT, NULL));   // markers: P (G)
    GfxhostEventQueue *q = NULL;
    WRONG(gfxhost_events_open(inst, GFXHOST_EV_CACHE, 4, 0, &q));
    gfxhost__lane_leave(was);
    b2_destroy(&e);
}

static void t_lib_lane_inline(void) {   // §0: I is like W for public calls
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint32_t was = gfxhost__lane_enter(GFXHOST__LANE_I);
    GfxhostRuleState rs = { .size = sizeof rs };
    WRONG(gfxhost_rule_state(inst, 1, &rs));
    WRONG(gfxhost_rule_enable(inst, 1, 1));
    gfxhost__clear_error();
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 1, 0), 0);
    EXPECT(strstr(b2_err_text(NULL), "GFXHOST_E_WRONG_LANE") != NULL);
    gfxhost__lane_leave(was);
    EXPECT_EQ(gfxhost__lane, GFXHOST__LANE_P);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_lane_worker, "CONTRACTS §0 lanes, C2, C5, sentinel table (white-box)"),
    TH_CASE(t_lib_lane_present, "CONTRACTS §0, §1 lane R (white-box)"),
    TH_CASE(t_lib_lane_inline, "CONTRACTS §0 lane I (white-box)"),
};
TH_MAIN(cases)
