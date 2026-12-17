// White-box tests of device loss as a state (src/api/lost.c, CONTRACTS C3 and §3 LOST): the
// library's one submit wrapper enters LOST from GFXHOST_FAULT_DEVICE_LOST (and would from the driver's
// VK_ERROR_DEVICE_LOST), once; GFXHOST_EV_DEVICE_LOST is posted once and is lossless; every call not marked
// "survives loss" then returns GFXHOST_E_DEVICE_LOST after its lane and C1 checks, and before its own codes; the
// survivors keep working and destroy still frees everything. No real submit happens in B2 (C4 drives one in B3), so
// the wrapper is called here with an empty submit.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static GfxhostFault g_lost = { .size = sizeof(GfxhostFault), .point = GFXHOST_FAULT_DEVICE_LOST, .after_n = 0, .count = 1 };

static int is_lost_error(GfxhostInstance *inst) {
    return strstr(b2_err_text(inst), "GFXHOST_E_DEVICE_LOST") != NULL;
}
#define EXPECT_LOST(expr) EXPECT_RES(expr, GFXHOST_E_DEVICE_LOST)
#define EXPECT_LOST_SENTINEL(expr, sentinel) do { EXPECT((expr) == (sentinel)); \
    EXPECTF_LOST(#expr); } while (0)
#define EXPECTF_LOST(what) do { if (!is_lost_error(inst)) { \
    th__report(__FILE__, __LINE__, "%s: last_error \"%s\", want GFXHOST_E_DEVICE_LOST", what, b2_err_text(inst)); \
    th__soft_failures++; } } while (0)

static void t_lib_lost_submit_ok(void) {   // no fault: the wrapper submits and the device stays OK
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(gfxhost__queue_submit(inst, 0, NULL, VK_NULL_HANDLE), VK_SUCCESS);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    uint64_t reached = 0, fired = 0;
    CHECK_RES(gfxhost_test_fault_counts(inst, GFXHOST_FAULT_DEVICE_LOST, &reached, &fired), GFXHOST_OK);
    EXPECT_EQ(reached, 1);
    EXPECT_EQ(fired, 0);
    b2_destroy(&e);
}

static void t_lib_lost_fault_point(void) {   // GFXHOST_FAULT_DEVICE_LOST: LOST once, one lossless event, one ERROR
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.test.faults = &g_lost;
    e.test.fault_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_DEVICE_LOST, 1, 0, &q), GFXHOST_OK);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    unsigned errors = b2_log_count[GFXHOST_LOG_ERROR];
    EXPECT_EQ(gfxhost__queue_submit(inst, 0, NULL, VK_NULL_HANDLE), VK_ERROR_DEVICE_LOST);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_LOST);
    EXPECT_EQ(b2_log_count[GFXHOST_LOG_ERROR], errors + 1);
    // later submits and later losses change nothing: no second event, no second log, the fault isn't reached again
    EXPECT_EQ(gfxhost__queue_submit(inst, 0, NULL, VK_NULL_HANDLE), VK_ERROR_DEVICE_LOST);
    gfxhost__device_lost(inst, "a second loss");
    EXPECT_EQ(b2_log_count[GFXHOST_LOG_ERROR], errors + 1);
    uint64_t reached = 0, fired = 0;
    CHECK_RES(gfxhost_test_fault_counts(inst, GFXHOST_FAULT_DEVICE_LOST, &reached, &fired), GFXHOST_OK);
    EXPECT_EQ(reached, 1);
    EXPECT_EQ(fired, 1);
    GfxhostEvent ev[2];
    EXPECT_EQ(gfxhost_events_poll(q, ev, 2), 1);
    EXPECT_EQ(ev[0].kind, GFXHOST__EV_LOST_KIND);
    EXPECT_EQ(ev[0].dropped, 0);
    EXPECT_EQ(gfxhost_events_poll(q, ev, 2), 0);
    gfxhost_events_close(q);   // survives loss
    b2_destroy(&e);            // survives loss, and frees everything (the end check)
}

static void t_lib_lost_lossless(void) {   // a full queue holds the loss back as an overflow entry: never dropped
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_DEVICE_LOST | GFXHOST_EV_CACHE, 1, 0, &q), GFXHOST_OK);
    gfxhost__event_post(inst, GFXHOST__EV_CACHE_KIND, 0, 0);   // fills the depth-1 ring
    gfxhost__device_lost(inst, "test");
    GfxhostEvent ev[4];
    uint32_t n = gfxhost_events_poll(q, ev, 4);
    int seen = 0;
    for (uint32_t i = 0; i < n; i++) seen |= ev[i].kind == GFXHOST__EV_LOST_KIND;
    if (!seen) seen = gfxhost_events_poll(q, ev, 4) == 1 && ev[0].kind == GFXHOST__EV_LOST_KIND;
    EXPECT(seen);
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_lib_lost_c3_everywhere(void) {   // every call not marked "survives loss", with valid C1 arguments
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    gfxhost__device_lost(inst, "test");
    GfxhostPresentState ps = { .size = sizeof ps };
    GfxhostScene sc = { .size = sizeof sc };
    GfxhostPacing pc = { .size = sizeof pc, .policy = GFXHOST_PACE_TRUTHFUL };
    GfxhostRenderScale rs = { .size = sizeof rs, .mode = GFXHOST_SCALE_MATCH };
    GfxhostReadbackDesc rd;
    memset(&rd, 0, sizeof rd);
    rd.size = (uint32_t)sizeof rd;   // (C1 checks the size first, C5)
    GfxhostTicket tk = GFXHOST_TICKET_NONE;
    char dst[16];
    struct GfxhostPresentNative nat = { .backend = GFXHOST_BACKEND_VULKAN };
    GfxhostPresentTarget pt = { .size = sizeof pt, .backend = GFXHOST_BACKEND_VULKAN, .native = &nat };
    GfxhostVkPresentTarget vpt = { .size = sizeof vpt };
    GfxhostEventQueue *q = (GfxhostEventQueue *)&e;
    GfxhostPack *pk = (GfxhostPack *)&e;
    uint32_t first = 0;
    static const uint8_t code[256];

    EXPECT_LOST(gfxhost_add_variants(inst, 1, "", 0, GFXHOST_VARIANTS_FMT_V1));
    EXPECT_LOST(gfxhost_add_shader_rules(inst, 1, NULL, 0, GFXHOST_HASH_V1, &first));
    EXPECT_LOST(gfxhost_rule_enable(inst, 1, 1));
    EXPECT_LOST(gfxhost_rule_enable_at(inst, GFXHOST_CMDBUF_CURRENT, 1, 1));
    EXPECT_LOST(gfxhost_present_set(inst, &ps));
    EXPECT_LOST(gfxhost_present_set_at(inst, GFXHOST_CMDBUF_CURRENT, &ps));
    EXPECT_LOST(gfxhost_scene_set(inst, GFXHOST_CMDBUF_CURRENT, &sc));
    EXPECT_LOST(gfxhost_cmd_marker(inst, GFXHOST_CMDBUF_CURRENT, 1, 0));
    EXPECT_LOST(gfxhost_signal(inst, GFXHOST_CMDBUF_CURRENT, 0, 0));
    EXPECT_LOST(gfxhost_pacing_set(inst, &pc));
    EXPECT_LOST(gfxhost_set_render_scale(inst, &rs));
    EXPECT_LOST(gfxhost_set_guest_clock(inst, 1, 1, 0));
    EXPECT_LOST(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 4, 0, &q));
    EXPECT(q == (GfxhostEventQueue *)&e);   // C5: nothing written
    GfxhostShaderBlob b = { .size = sizeof b, .code = code, .len = sizeof code };
    EXPECT_LOST(gfxhost_prep_add(inst, &b, 1, 0));
    EXPECT_LOST(gfxhost_prep_add(inst, NULL, 0, 0));
    EXPECT_LOST(gfxhost_vk_surface_set(inst, VK_NULL_HANDLE, 640, 480));
    EXPECT_LOST(gfxhost_vk_present_target(inst, &pt, &vpt));
    EXPECT_LOST(gfxhost_readback_request(inst, &rd, 0, &tk));
    EXPECT_LOST(gfxhost_readback_take(inst, 1, dst, sizeof dst, NULL));
    EXPECT_LOST_SENTINEL(gfxhost_run_jobs(inst, 0), 0u);
    EXPECT_LOST(gfxhost_pack_open(inst, code, sizeof code, 0, &pk));
    EXPECT(pk == NULL);
    b2_destroy(&e);
}

static void t_lib_lost_survivors(void) {   // the calls marked "survives loss" keep working
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_DEVICE_LOST, 4, 0, &q), GFXHOST_OK);   // opened before the loss
    gfxhost__device_lost(inst, "test");
    EXPECT(gfxhost_version() != 0);
    char buf[256];
    uint32_t src = 0;
    EXPECT_RES(gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", buf, sizeof buf, &src), GFXHOST_OK);
    gfxhost_threads(inst, NULL, 0);
    EXPECT(!is_lost_error(inst));
    EXPECT(gfxhost_vk_instance(inst) != VK_NULL_HANDLE);
    GfxhostVkHandles h = { .size = sizeof h };
    EXPECT_RES(gfxhost_vk_handles(inst, &h), GFXHOST_OK);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_LOST);
    GfxhostCaps caps = { .size = sizeof caps };
    EXPECT_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    GfxhostRuleState rst = { .size = sizeof rst };
    EXPECT_RES(gfxhost_rule_state(inst, 1, &rst), GFXHOST_E_NOT_FOUND);   // its own code, not E_DEVICE_LOST
    uint32_t state = 0;
    EXPECT_RES(gfxhost_ticket_state(inst, 1, &state, NULL), GFXHOST_OK);
    GfxhostEvent ev[4];
    EXPECT_EQ(gfxhost_events_poll(q, ev, 4), 1);
    GfxhostFrameRecord fr = { .size = sizeof fr };
    EXPECT_RES(gfxhost_stats(inst, 0, &fr), GFXHOST_E_NOT_FOUND);
    gfxhost_hook_stats(inst, NULL, 0);
    EXPECT(!is_lost_error(inst));
    GfxhostQueueStats qs[3];
    EXPECT_EQ(gfxhost_queue_stats(inst, qs, 3), 3);
    GfxhostCacheState cs = { .size = sizeof cs };
    EXPECT_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    // the four pure reads the owner marked "survives loss": their own answers, not E_DEVICE_LOST
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 1, 0), 0u);   // (unknown plugin: 0 with its own error)
    EXPECT(!is_lost_error(inst));
    EXPECT(b2_err_len(inst) > 0);
    EXPECT_EQ(gfxhost_stats_passes(inst, 0, NULL, 0), 0u);   // (no finished frame: E_NOT_FOUND, as gfxhost_stats)
    EXPECT(!is_lost_error(inst));
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0u);   // (no setter on this thread: 0 with last error clear)
    EXPECT_EQ(b2_err_len(inst), 0);
    EXPECT_EQ(gfxhost_blocked_ns(inst, NULL), 0u);
    EXPECT_EQ(b2_err_len(inst), 0);
    // the three entry-point calls: an instance without the core gets a plain
    // no-op for a known name (never NULL, nothing attached), NULL with E_NOT_FOUND for an unknown one
    uint32_t pc = gfxhost_proc_count(inst);
    EXPECT(pc > 0);
    EXPECT(!is_lost_error(inst));
    const char *n0 = gfxhost_proc_name(inst, 0);
    EXPECT(n0 != NULL);
    EXPECT_EQ(b2_err_len(inst), 0);
    EXPECT(gfxhost_proc_name(inst, pc) == NULL);
    EXPECT(!is_lost_error(inst));
    GfxhostProc init = gfxhost_proc(inst, "nvnDeviceInitialize"), fin = gfxhost_proc(inst, "nvnQueueFinish");
    EXPECT(init && fin);
    EXPECT_EQ(b2_err_len(inst), 0);
    EXPECT(!inst->core_attached);
    if (init && fin) {
        uint64_t x[8] = { 77 };
        GfxhostArgs a = { .size = sizeof a, .x = x, .inst = inst };
        init(&a);
        EXPECT_EQ(x[0], 1u);   // an Initialize answers its success flag
        x[0] = 77;
        fin(&a);
        EXPECT_EQ(x[0], 0u);
    }
    EXPECT(gfxhost_proc(inst, "nvnNoSuchEntryPoint") == NULL);
    EXPECT(strstr(b2_err_text(inst), "GFXHOST_E_NOT_FOUND") != NULL);
    gfxhost_cancel_waits(inst);
    gfxhost_reset(inst);   // void, its Pre allows LOST
    gfxhost_events_close(q);
    b2_destroy(&e);
}

static void t_lib_lost_precedence(void) {   // §0: C2, then C1, then C3, then the row's codes
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    gfxhost__device_lost(inst, "test");
    GfxhostPresentState ps = { .size = sizeof ps };
    uint32_t was = gfxhost__lane_enter(GFXHOST__LANE_W);
    EXPECT_RES(gfxhost_present_set(inst, &ps), GFXHOST_E_WRONG_LANE);   // C2 first
    gfxhost__lane_leave(was);
    EXPECT_RES(gfxhost_present_set(inst, NULL), GFXHOST_E_INVALID);     // then C1
    GfxhostPresentState small = { .size = 4 };
    EXPECT_RES(gfxhost_present_set(inst, &small), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_add_variants(inst, 1, NULL, 4, GFXHOST_VARIANTS_FMT_V1), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_set_guest_clock(inst, 0, 1, 0), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_events_open(inst, 0, 4, 0, NULL), GFXHOST_E_INVALID);
    // then C3, before E_NOT_FOUND, E_NOT_RECORDING, E_UNSUPPORTED, E_LIMIT and content
    EXPECT_LOST(gfxhost_cmd_marker(inst, GFXHOST_CMDBUF_CURRENT, 99, 0));             // unknown plugin
    EXPECT_LOST(gfxhost_rule_enable(inst, 99, 1));                                    // unknown rule
    EXPECT_LOST(gfxhost_add_variants(inst, 1, "x", 1, 999));                           // unknown format (and plugin)
    GfxhostPacing skip = { .size = sizeof skip, .policy = GFXHOST_PACE_SKIP };
    EXPECT_LOST(gfxhost_pacing_set(inst, &skip));                                     // E_UNSUPPORTED
    GfxhostPresentState flip = { .size = sizeof flip, .set = GFXHOST_PRESENT_FLIP, .flip = 1 };
    EXPECT_LOST(gfxhost_present_set(inst, &flip));
    EXPECT_LOST(gfxhost_prep_add(inst, NULL, 0, 0));
    EXPECT_LOST(gfxhost_readback_take(inst, 7, (char[4]){0}, 4, NULL));                // E_STALE
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_lost_submit_ok, ": the submit wrapper (white-box)"),
    TH_CASE(t_lib_lost_fault_point, "CONTRACTS C3, §3 LOST, §4 GFXHOST_FAULT_DEVICE_LOST (white-box)"),
    TH_CASE(t_lib_lost_lossless, "CONTRACTS §1.10 EV_DEVICE_LOST lossless (white-box)"),
    TH_CASE(t_lib_lost_c3_everywhere, "CONTRACTS C3: every call not marked survives loss (white-box)"),
    TH_CASE(t_lib_lost_survivors, "CONTRACTS C3: the survivors (white-box)"),
    TH_CASE(t_lib_lost_precedence, "CONTRACTS §0 precedence C2, C1, C3 (white-box)"),
};
TH_MAIN(cases)
