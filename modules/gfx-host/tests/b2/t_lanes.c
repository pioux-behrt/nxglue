// B2: C2 GFXHOST_E_WRONG_LANE: public calls made from inside a worker-lane callback.
// CONTRACTS §0 (lanes table, C2, sentinel rows), §1 lane columns; "Lanes";
// header "lanes" comment (thread-local lane marker). The worker lane is reached with SYNC_WORKERS: prep_add queues a
// BACKGROUND job and gfxhost_run_jobs runs on_shader on this thread, so the marker must be set and cleared here.
// The present lane (R) is reached through the scripted guest's frames: present_record runs
// on the thread that executes a frame (here the test's, gfxhost_test_run_frames under MANUAL_RENDER). The inline lane
// (on_draw) needs recorded draws (M1b). In B2 no hook is ever called (CONTRACTS §1.12), so every test here is B3.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"

static GfxhostInstance *g_inst;
static uint32_t g_rule;
typedef struct Seen {
    int ran;
    GfxhostResult rule_state, cache_state, caps, prep_add, pacing, setting_get;
    uint32_t rule_id, rule_id_err, device_state, device_state_err, threads, threads_err;
    uint32_t version, abi, err_len;
    const char *name;
    uint64_t seq;
} Seen;
static Seen g_seen;

static void on_shader_calls(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) {
    (void)c; (void)s; (void)e;
    if (g_seen.ran++) return;
    GfxhostRuleState rs = { .size = sizeof rs };
    GfxhostCacheState cs = { .size = sizeof cs };
    GfxhostCaps caps = { .size = sizeof caps };
    g_seen.rule_state = gfxhost_rule_state(g_inst, g_rule, &rs);
    g_seen.cache_state = gfxhost_cache_state(g_inst, &cs);
    g_seen.caps = gfxhost_caps(g_inst, &caps);
    char sv[GFXHOST_MAX_SETTING_VALUE + 1];
    g_seen.setting_get = gfxhost_setting_get(g_inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", sv, sizeof sv, NULL);   // lanes P, R only
    g_seen.rule_id = gfxhost_plugin_rule_id(g_inst, 1, 0);
    g_seen.rule_id_err = gfxhost_last_error(NULL, NULL, 0);
    g_seen.device_state = gfxhost_device_state(g_inst);
    g_seen.device_state_err = gfxhost_last_error(NULL, NULL, 0);
    GfxhostThreadInfo ti[8];
    memset(ti, 0, sizeof ti);
    for (int i = 0; i < 8; i++) ti[i].size = (uint32_t)sizeof ti[i];
    g_seen.threads = gfxhost_threads(g_inst, ti, 8);
    g_seen.threads_err = gfxhost_last_error(NULL, NULL, 0);
    GfxhostPacing p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    p.policy = GFXHOST_PACE_TRUTHFUL;
    g_seen.pacing = gfxhost_pacing_set(g_inst, &p);
    g_seen.seq = gfxhost_last_setter_seq(g_inst);
    uint8_t code[64] = { 0 };
    GfxhostShaderBlob b;
    memset(&b, 0, sizeof b);
    b.size = (uint32_t)sizeof b;
    b.stage = GFXHOST_STAGE_FS;
    b.code = code;
    b.len = sizeof code;
    b.const_size = 0;
    g_seen.prep_add = gfxhost_prep_add(g_inst, &b, 1, 0);
    // the calls every lane may make
    g_seen.version = gfxhost_version();
    g_seen.abi = GFXHOST_PLUGIN_ABI;
    g_seen.name = gfxhost_result_name(GFXHOST_E_WRONG_LANE);
    g_seen.err_len = gfxhost_last_error(NULL, NULL, 0);
}

static void run_in_worker(B2Env *e) {
    static GfxhostPlugin p;
    static GfxhostShaderRule r;
    static const GfxhostPlugin *pl[1];
    b2_env_init(e, B2_SYNC);
    b2_plugin(&p, "b2-lanes");
    p.interest = GFXHOST_WANT_SHADER;
    p.on_shader = on_shader_calls;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(7), GFXHOST_Q_NO_OPT);
    p.rules = &r;
    p.rule_count = 1;
    pl[0] = &p;
    e->cfg.plugins = pl;
    e->cfg.plugin_count = 1;
    e->cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    g_inst = b2_create(e);
    g_rule = gfxhost_plugin_rule_id(g_inst, 1, 0);
    CHECK(g_rule != 0);
    static uint8_t code[256];
    for (unsigned i = 0; i < sizeof code; i++) code[i] = (uint8_t)(i * 7 + 3);
    GfxhostShaderBlob b;
    memset(&b, 0, sizeof b);
    b.size = (uint32_t)sizeof b;
    b.stage = GFXHOST_STAGE_FS;
    b.code = code;
    b.len = sizeof code;
    b.const_offset = 192;                 // code, then the constants (CONTRACTS §1.5: const_offset 0 is E_INVALID)
    b.const_size = 64;
    CHECK_SUCCEEDED(gfxhost_prep_add(g_inst, &b, 1, 0));
    gfxhost_run_jobs(g_inst, 0);
    CHECKF(g_seen.ran, "on_shader never ran for a prep_add blob (CONTRACTS §1.5 r5: it runs before decode)");
}

static void t_worker_lane_result_calls(void) {   // §0 C2: GfxhostResult calls from W return E_WRONG_LANE
    B2Env e;
    run_in_worker(&e);
    EXPECT_RES(g_seen.rule_state, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_seen.cache_state, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_seen.caps, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_seen.pacing, GFXHOST_E_WRONG_LANE);      // plain setters are P / R only
    EXPECT_RES(g_seen.prep_add, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_seen.setting_get, GFXHOST_E_WRONG_LANE);   // CONTRACTS §1.2 setting_get lanes P, R
    b2_destroy(&e);
}

static void t_worker_lane_sentinel_calls(void) {   // §0 sentinel table: 0 "wrong lane" with last_error set
    B2Env e;
    run_in_worker(&e);
    EXPECT_EQ(g_seen.rule_id, 0);
    EXPECT(g_seen.rule_id_err > 0);
    EXPECT_EQ(g_seen.device_state, 0);
    EXPECT(g_seen.device_state_err > 0);
    EXPECT_EQ(g_seen.threads, 0);
    EXPECT(g_seen.threads_err > 0);
    EXPECT_EQ(g_seen.seq, 0);
    b2_destroy(&e);
}

static void t_worker_lane_exempt_calls(void) {   // §0: version, abi, result_name, last_error work from every lane
    B2Env e;
    run_in_worker(&e);
    EXPECT_EQ(g_seen.version, gfxhost_version());
    EXPECT_EQ(g_seen.abi, GFXHOST_PLUGIN_ABI);
    CHECK(g_seen.name != NULL);
    EXPECT_STR(g_seen.name, "GFXHOST_E_WRONG_LANE");
    EXPECT(g_seen.err_len > 0);                          // the last wrong-lane error is still readable
    b2_destroy(&e);
}

static void t_worker_lane_no_side_effect(void) {   // §0 C5: a refused call changes nothing
    B2Env e;
    run_in_worker(&e);
    EXPECT_EQ(gfxhost_last_setter_seq(g_inst), 0);         // the refused pacing_set took no number
    GfxhostPacing p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    p.policy = GFXHOST_PACE_TRUTHFUL;
    CHECK_RES(gfxhost_pacing_set(g_inst, &p), GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_setter_seq(g_inst), 1);
    b2_destroy(&e);
}

static void t_lane_marker_cleared(void) {   // header: the marker is per callback; after run_jobs this thread is P
    B2Env e;
    run_in_worker(&e);
    GfxhostRuleState rs = { .size = sizeof rs };
    EXPECT_RES(gfxhost_rule_state(g_inst, g_rule, &rs), GFXHOST_OK);
    GfxhostCaps caps = { .size = sizeof caps };
    EXPECT_RES(gfxhost_caps(g_inst, &caps), GFXHOST_OK);
    EXPECT(gfxhost_plugin_rule_id(g_inst, 1, 0) == g_rule);
    b2_destroy(&e);
}

// ---- lane R: what present_record may call (header present_record, the lanes columns of CONTRACTS §1)
typedef struct RSeen {
    int calls;
    GfxhostResult rule_state, cache_state, setting_get, stats, events_poll_err, handles, target, hook_stats_err;
    GfxhostResult caps, prep_add, events_open, add_rules, destroy, set_at, prep_err;
    uint32_t rule_id, device_state, threads, threads_err, polled, version;
    VkInstance vki;
    GfxhostVkPresentTarget vt;
    uint32_t w, h, slot[2], slots, gen;
} RSeen;
static RSeen g_r;
static GfxhostEventQueue *g_rq;
static void present_lane_calls(void *ctx, const GfxhostPresentTarget *t) {
    (void)ctx;
    int first = g_r.calls++ == 0;
    if (g_r.calls <= 2) g_r.slot[g_r.calls - 1] = t->frame_slot;
    if (!first) return;
    g_r.w = t->width, g_r.h = t->height, g_r.slots = t->frame_slots, g_r.gen = t->format_generation;
    GfxhostRuleState rs = { .size = sizeof rs };
    GfxhostCacheState cs = { .size = sizeof cs };
    GfxhostFrameRecord fr = { .size = sizeof fr };
    g_r.rule_state = gfxhost_rule_state(g_inst, g_rule, &rs);
    g_r.cache_state = gfxhost_cache_state(g_inst, &cs);
    char sv[GFXHOST_MAX_SETTING_VALUE + 1];
    g_r.setting_get = gfxhost_setting_get(g_inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", sv, sizeof sv, NULL);
    g_r.stats = gfxhost_stats(g_inst, 0, &fr);   // (this frame hasn't finished: E_NOT_FOUND, not a lane error)
    g_r.rule_id = gfxhost_plugin_rule_id(g_inst, 1, 0);
    g_r.device_state = gfxhost_device_state(g_inst);
    GfxhostThreadInfo ti[4];
    memset(ti, 0, sizeof ti);
    for (int i = 0; i < 4; i++) ti[i].size = (uint32_t)sizeof ti[i];
    g_r.threads = gfxhost_threads(g_inst, ti, 4);
    g_r.threads_err = gfxhost_last_error(NULL, NULL, 0);
    GfxhostEvent ev[4];
    g_r.polled = gfxhost_events_poll(g_rq, ev, 4);
    g_r.events_poll_err = gfxhost_last_error(NULL, NULL, 0);
    GfxhostHookStats hs[4];
    memset(hs, 0, sizeof hs);
    for (int i = 0; i < 4; i++) hs[i].size = (uint32_t)sizeof hs[i];
    (void)gfxhost_hook_stats(g_inst, hs, 4);
    g_r.hook_stats_err = gfxhost_last_error(NULL, NULL, 0);
    g_r.vki = gfxhost_vk_instance(g_inst);
    GfxhostVkHandles h = { .size = sizeof h };
    g_r.handles = gfxhost_vk_handles(g_inst, &h);
    g_r.vt.size = (uint32_t)sizeof g_r.vt;
    g_r.target = gfxhost_vk_present_target(g_inst, t, &g_r.vt);
    // P-only calls: E_WRONG_LANE from R
    GfxhostCaps caps = { .size = sizeof caps };
    g_r.caps = gfxhost_caps(g_inst, &caps);
    static uint8_t code[256];
    GfxhostShaderBlob b;
    memset(&b, 0, sizeof b);
    b.size = (uint32_t)sizeof b;
    b.stage = GFXHOST_STAGE_FS;
    b.code = code;
    b.len = sizeof code;
    b.const_offset = 192;
    b.const_size = 64;
    g_r.prep_add = gfxhost_prep_add(g_inst, &b, 1, 0);
    GfxhostEventQueue *q = NULL;
    g_r.events_open = gfxhost_events_open(g_inst, GFXHOST_EV_FRAME, 4, 0, &q);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(9), GFXHOST_Q_NO_OPT);
    g_r.add_rules = gfxhost_add_shader_rules(g_inst, 1, &r, 1, GFXHOST_HASH_V1, NULL);
    g_r.destroy = gfxhost_destroy(g_inst, 0, 0);
    GfxhostPresentState ps = { .size = sizeof ps };
    g_r.set_at = gfxhost_present_set_at(g_inst, GFXHOST_CMDBUF_CURRENT, &ps);
    g_r.version = gfxhost_version();   // (every lane)
}

static void t_present_lane(void) {   // §0 C2 for R: the header's list works from present_record, the rest doesn't
    B2Env e;
    static GfxhostGuestRegion heap;
    static GfxhostPlugin p;
    static GfxhostShaderRule r;
    static const GfxhostPlugin *pl[1];
    nvs_frames_init(&e, &heap);
    b2_plugin(&p, "b2-present-lane");
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(7), GFXHOST_Q_NO_OPT);
    p.rules = &r;
    p.rule_count = 1;
    pl[0] = &p;
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    e.host.present_record = present_lane_calls;
    memset(&g_r, 0, sizeof g_r);
    NvsScript *s = nvs_frames_start(&e);
    g_inst = e.inst;
    g_rule = gfxhost_plugin_rule_id(g_inst, 1, 0);
    CHECK(g_rule != 0);
    CHECK_RES(gfxhost_events_open(g_inst, GFXHOST_EV_CACHE, 4, 0, &g_rq), GFXHOST_OK);
    nvs_present(s, 2);
    CHECK_EQ(gfxhost_test_run_frames(g_inst, 2), 2);
    CHECKF(g_r.calls == 2, "present_record ran %d times for 2 frames", g_r.calls);
    EXPECT_RES(g_r.rule_state, GFXHOST_OK);
    EXPECT_RES(g_r.cache_state, GFXHOST_OK);
    EXPECT_RES(g_r.setting_get, GFXHOST_OK);
    EXPECT_RES(g_r.stats, GFXHOST_E_NOT_FOUND);
    EXPECT_EQ(g_r.rule_id, g_rule);
    EXPECT_EQ(g_r.device_state, GFXHOST_DEVICE_OK);
    EXPECT_EQ(g_r.threads_err, 0);                         // (SYNC + MANUAL_RENDER: no thread, and no error)
    EXPECT_EQ(g_r.events_poll_err, 0);
    EXPECT_EQ(g_r.hook_stats_err, 0);
    EXPECT(g_r.vki != VK_NULL_HANDLE);
    EXPECT_RES(g_r.handles, GFXHOST_OK);
    EXPECT_RES(g_r.target, GFXHOST_OK);
    EXPECT(g_r.vt.cb != VK_NULL_HANDLE && g_r.vt.image != VK_NULL_HANDLE && g_r.vt.view != VK_NULL_HANDLE);
    EXPECT(g_r.vt.format != 0);
    EXPECT_EQ(g_r.w, 64);                                  // the presented texture's size (no surface: §2.6 NONE)
    EXPECT_EQ(g_r.h, 64);
    EXPECT_EQ(g_r.slots, 2);                               // frames_in_flight 0: device policy
    EXPECT(g_r.slot[0] != g_r.slot[1]);
    EXPECT_EQ(g_r.gen, 1);
    EXPECT_RES(g_r.caps, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_r.prep_add, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_r.events_open, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_r.add_rules, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_r.destroy, GFXHOST_E_WRONG_LANE);
    EXPECT_RES(g_r.set_at, GFXHOST_E_WRONG_LANE);
    EXPECT_EQ(g_r.version, gfxhost_version());
    GfxhostCaps caps = { .size = sizeof caps };
    EXPECT_RES(gfxhost_caps(g_inst, &caps), GFXHOST_OK);   // the marker is per callback: this thread is P again
    gfxhost_events_close(g_rq);
    nvs_close(s);
    b2_destroy(&e);
}
static void t_inline_lane(void) {   // §0 C2 for I (on_draw, on_texture, on_target_create, pass callbacks)
    M1B_TEST("needs recorded draws reaching on_draw (M1b) through the scripted guest");
}
static void t_validate_wrong_lane_fatal(void) {   // §0: fatal under GFXHOST_VALIDATE with the call's name
    TH_SKIP("VALIDATE: needs a GFXHOST_VALIDATE build of the library; the B2 makefile builds the default configuration");
}
static void t_service_from_other_lane(void) {   // §0 services callable only from their own lane
    B3_TEST("needs an inline-lane context (B3) to pass a worker service across lanes");
}

static const th_case cases[] = {
    TH_CASE(t_worker_lane_result_calls, "CONTRACTS §0 lanes, C2; (B3)"),
    TH_CASE(t_worker_lane_sentinel_calls, "CONTRACTS §0 sentinel table, C2 (B3)"),
    TH_CASE(t_worker_lane_exempt_calls, "CONTRACTS §0 lanes (exempt calls) (B3)"),
    TH_CASE(t_worker_lane_no_side_effect, "CONTRACTS §0 C2, C5; §1.6 (B3)"),
    TH_CASE(t_lane_marker_cleared, "header lanes comment; CONTRACTS §0 (B3)"),
    TH_CASE(t_present_lane, "CONTRACTS §0 C2, lane R; header present_record (B3 C2b)"),
    TH_CASE(t_inline_lane, "CONTRACTS §0 C2, lane I (M1b)"),
    TH_CASE(t_validate_wrong_lane_fatal, "CONTRACTS §0 VALIDATE"),
    TH_CASE(t_service_from_other_lane, "CONTRACTS §0 services, §1.10"),
};
TH_MAIN(cases)
