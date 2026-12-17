// B2: result codes, code ranges, gfxhost_result_name, gfxhost_last_error and the results any call may give (C1, C5).
// CONTRACTS §0 (common rules, code ranges), §1.1 (codes), F6.22.
// SPDX-License-Identifier: MIT
#include "b2.h"

// ---- code values and ranges (header facts; these pass against any library)

static void t_code_ranges(void) {   // CONTRACTS §0 "Code ranges"
    CHECK(GFXHOST_OK == 0u && GFXHOST_PENDING == 1u && GFXHOST_FROZEN == 2u);
    const GfxhostResult errs[] = { GFXHOST_E_INVALID, GFXHOST_E_ABI, GFXHOST_E_UNSUPPORTED, GFXHOST_E_NO_MEMORY,
                                 GFXHOST_E_DEVICE, GFXHOST_E_DEVICE_LOST, GFXHOST_E_CONFLICT, GFXHOST_E_STALE,
                                 GFXHOST_E_NOT_FOUND, GFXHOST_E_HASH_VERSION, GFXHOST_E_MODULE_VERSION, GFXHOST_E_BUSY,
                                 GFXHOST_E_TIMEOUT, GFXHOST_E_WRONG_LANE, GFXHOST_E_HASH_ZERO, GFXHOST_E_GLSL_ABI,
                                 GFXHOST_E_BUDGET, GFXHOST_E_NO_PRESENT, GFXHOST_E_NOT_RECORDING, GFXHOST_E_LIMIT,
                                 GFXHOST_E_IO };
    for (size_t i = 0; i < sizeof errs / sizeof errs[0]; i++) {
        EXPECT(errs[i] >= 0x100u);
        EXPECT(GFXHOST_FAILED(errs[i]) && !GFXHOST_SUCCEEDED(errs[i]));
        for (size_t j = 0; j < i; j++) EXPECT(errs[i] != errs[j]);
    }
    const GfxhostResult oks[] = { GFXHOST_OK, GFXHOST_PENDING, GFXHOST_FROZEN };
    for (size_t i = 0; i < 3; i++) EXPECT(oks[i] <= 0x0Fu && GFXHOST_SUCCEEDED(oks[i]) && !GFXHOST_FAILED(oks[i]));
    // boundaries of the macros
    EXPECT(GFXHOST_SUCCEEDED(0xFFu) && GFXHOST_FAILED(0x100u) && GFXHOST_FAILED(0xFFFFFFFFu));
}

static void t_tex_codes_outside_results(void) {   // CONTRACTS §0: on_texture's values at 0x10-0x1F, KEEP = OK
    CHECK(GFXHOST_TEX_KEEP == GFXHOST_OK);
    CHECK(GFXHOST_TEX_EDITED >= 0x10u && GFXHOST_TEX_EDITED <= 0x1Fu);
    CHECK(GFXHOST_TEX_WANT_DATA >= 0x10u && GFXHOST_TEX_WANT_DATA <= 0x1Fu);
    CHECK(GFXHOST_TEX_EDITED != GFXHOST_TEX_WANT_DATA);
}

// ---- gfxhost_result_name (§1.1: a static string, "GFXHOST_UNKNOWN" for an unknown value, never NULL)

static void t_result_name_each_code(void) {   // CONTRACTS §1.1 ("the constant's name")
    const GfxhostResult all[] = { GFXHOST_OK, GFXHOST_PENDING, GFXHOST_FROZEN, GFXHOST_E_INVALID, GFXHOST_E_ABI,
                                GFXHOST_E_UNSUPPORTED, GFXHOST_E_NO_MEMORY, GFXHOST_E_DEVICE, GFXHOST_E_DEVICE_LOST,
                                GFXHOST_E_CONFLICT, GFXHOST_E_STALE, GFXHOST_E_NOT_FOUND, GFXHOST_E_HASH_VERSION,
                                GFXHOST_E_MODULE_VERSION, GFXHOST_E_BUSY, GFXHOST_E_TIMEOUT, GFXHOST_E_WRONG_LANE,
                                GFXHOST_E_HASH_ZERO, GFXHOST_E_GLSL_ABI, GFXHOST_E_BUDGET, GFXHOST_E_NO_PRESENT,
                                GFXHOST_E_NOT_RECORDING, GFXHOST_E_LIMIT, GFXHOST_E_IO };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) EXPECT_STR(gfxhost_result_name(all[i]), b2_code_name(all[i]));
}

static void t_result_name_unknown(void) {   // CONTRACTS §1.1, §0 table: "GFXHOST_UNKNOWN", never NULL
    const GfxhostResult unk[] = { 3u, 0x0Fu, GFXHOST_TEX_EDITED, GFXHOST_TEX_WANT_DATA, 0x20u, 0xFFu, 0x115u, 0x7FFFFFFFu,
                                0xFFFFFFFFu };   // §1.1 r5: 0x10-0xFF included
    for (size_t i = 0; i < sizeof unk / sizeof unk[0]; i++) {
        const char *s = gfxhost_result_name(unk[i]);
        CHECK(s != NULL);
        EXPECT_STR(s, "GFXHOST_UNKNOWN");
    }
}

// ---- gfxhost_last_error (§1.1)

static void t_last_error_after_failed_create(void) {   // §1.2 Post, §1.1: inst may be NULL after a failed create
    GfxhostInstance *inst = NULL;
    CHECK_RES(gfxhost_create(NULL, &inst), GFXHOST_E_INVALID);
    CHECK(inst == NULL);
    uint32_t len = gfxhost_last_error(NULL, NULL, 0);
    CHECKF(len > 0, "no last error after a failed create");
}

static void t_last_error_truncates(void) {   // §1.1 Post: truncated to n - 1 bytes, NUL-terminated; returns full length
    GfxhostInstance *inst = NULL;
    CHECK_RES(gfxhost_create(NULL, &inst), GFXHOST_E_INVALID);
    uint32_t len = gfxhost_last_error(NULL, NULL, 0);
    CHECK(len > 0);
    char full[2048];
    CHECK(len < sizeof full);
    CHECK_EQ(gfxhost_last_error(NULL, full, len + 1), len);
    CHECK_EQ(strlen(full), len);
    char small[4] = { 'x', 'x', 'x', 'x' };
    CHECK_EQ(gfxhost_last_error(NULL, small, 4), len);
    size_t want = len < 3 ? len : 3;
    CHECK_EQ(strlen(small), want);
    CHECK(memcmp(small, full, want) == 0);
    char one[1] = { 'x' };
    CHECK_EQ(gfxhost_last_error(NULL, one, 1), len);
    CHECK_EQ(one[0], 0);
    // buf NULL with n 0 writes nothing and still reports the length (checked above); a second read is the same
    CHECK_EQ(gfxhost_last_error(NULL, NULL, 0), len);
}

// §1.1: the return value is the full length of the message, also when it is longer than the library keeps (a
// long unknown key in the detail); the text read back is NUL-terminated and starts with the call and the code.
static void t_last_error_full_length(void) {   // §1.1 last_error results ("the full length of the message")
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    static char key[4001];
    memcpy(key, "GFXHOST_", 8);
    memset(key + 8, 'K', sizeof key - 9);
    key[sizeof key - 1] = 0;
    char v[8];
    CHECK_RES(gfxhost_setting_get(inst, key, v, sizeof v, NULL), GFXHOST_E_NOT_FOUND);
    uint32_t len = gfxhost_last_error(inst, NULL, 0);
    CHECKF(len > strlen(key), "length %u, but the detail names a %zu-byte key", len, strlen(key));
    static char buf[8192];
    CHECK_EQ(gfxhost_last_error(inst, buf, sizeof buf), len);
    CHECK(strlen(buf) <= len);
    EXPECT(strncmp(buf, "gfxhost_setting_get: GFXHOST_E_NOT_FOUND: ", 38) == 0);
    b2_destroy(&e);
}

static uint32_t g_other_len;
static GfxhostResult g_other_res;
static void *other_thread_reads(void *arg) {
    (void)arg;
    g_other_len = gfxhost_last_error(NULL, NULL, 0);
    return NULL;
}
static void *other_thread_fails(void *arg) {
    (void)arg;
    GfxhostConfig bad;
    memset(&bad, 0, sizeof bad);
    bad.size = 4;                       // smaller than the version-1 struct: C1
    GfxhostInstance *inst = NULL;
    g_other_res = gfxhost_create(&bad, &inst);
    g_other_len = gfxhost_last_error(NULL, NULL, 0);
    return NULL;
}

static void t_last_error_per_thread(void) {   // §1.1: per thread
    GfxhostInstance *inst = NULL;
    CHECK_RES(gfxhost_create(NULL, &inst), GFXHOST_E_INVALID);
    char mine[1024];
    uint32_t len = gfxhost_last_error(NULL, mine, sizeof mine);
    CHECK(len > 0);
    pthread_t t;
    g_other_len = 12345;
    pthread_create(&t, NULL, other_thread_reads, NULL);
    pthread_join(t, NULL);
    CHECKF(g_other_len == 0, "a fresh thread sees another thread's last error (%u bytes)", g_other_len);
    pthread_create(&t, NULL, other_thread_fails, NULL);
    pthread_join(t, NULL);
    CHECK_RES(g_other_res, GFXHOST_E_INVALID);
    CHECK(g_other_len > 0);
    char again[1024];
    CHECK_EQ(gfxhost_last_error(NULL, again, sizeof again), len);   // ours is untouched by the other thread's failure
    CHECK_STR(again, mine);
}

static void t_last_error_kept_by_result_name(void) {   // §1.1 r5: calls that can't fail leave it
    GfxhostInstance *inst = NULL;
    CHECK_RES(gfxhost_create(NULL, &inst), GFXHOST_E_INVALID);
    uint32_t len = b2_err_len(NULL);
    CHECK(len > 0);
    (void)gfxhost_result_name(GFXHOST_E_INVALID);   // can't fail: never touches it (§0 r5)
    CHECK_EQ(b2_err_len(NULL), len);
}

static void t_last_error_format(void) {   // §0 r5: "<call>: <GFXHOST_E_ name>: <detail>"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostRuleState rs;
    memset(&rs, 0, sizeof rs);
    rs.size = (uint32_t)sizeof rs;
    CHECK_RES(gfxhost_rule_state(inst, 0xFFFFFFF0u, &rs), GFXHOST_E_NOT_FOUND);
    const char *head = "gfxhost_rule_state: GFXHOST_E_NOT_FOUND: ";
    CHECKF(strncmp(b2_err_text(inst), head, strlen(head)) == 0, "last_error \"%s\"", b2_err_text(inst));
    EXPECT(gfxhost_plugin_rule_id(inst, 9, 0) == 0);
    head = "gfxhost_plugin_rule_id: GFXHOST_E_";
    CHECKF(strncmp(b2_err_text(inst), head, strlen(head)) == 0, "last_error \"%s\"", b2_err_text(inst));
    b2_destroy(&e);
}

static void t_last_error_cleared_by_success(void) {   // §1.1 r5: a success clears it, a failure replaces it
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCaps caps;
    memset(&caps, 0, sizeof caps);
    caps.size = (uint32_t)sizeof caps;
    b2_leave_error();                                     // gfxhost_caps: GFXHOST_E_INVALID
    CHECK_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    EXPECT_EQ(b2_err_len(inst), 0);
    GfxhostRuleState rs;
    memset(&rs, 0, sizeof rs);
    rs.size = (uint32_t)sizeof rs;
    b2_leave_error();
    CHECK_RES(gfxhost_rule_state(inst, 0xFFFFFFF0u, &rs), GFXHOST_E_NOT_FOUND);   // replaced, not appended
    EXPECT(strncmp(b2_err_text(inst), "gfxhost_rule_state: ", 18) == 0);
    b2_destroy(&e);
}

static void t_last_error_with_instance(void) {   // §1.1: the instance's calls report through last_error too (C5)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostRuleState rs;
    memset(&rs, 0, sizeof rs);
    rs.size = (uint32_t)sizeof rs;
    CHECK_RES(gfxhost_rule_state(inst, 0xFFFFFFF0u, &rs), GFXHOST_E_NOT_FOUND);
    CHECK(b2_err_len(inst) > 0);
    b2_destroy(&e);
}

// ---- C1: inst NULL on every GfxhostResult call (§0 "Results that any call may give")

#define C1(expr) do { GfxhostResult r_ = (expr); \
    if (r_ != GFXHOST_E_INVALID) { th__report(__FILE__, __LINE__, "%s returned %s, want GFXHOST_E_INVALID (C1)", #expr, \
                                            b2_code_name(r_)); th__soft_failures++; } \
    else if (b2_err_len(NULL) == 0) { th__report(__FILE__, __LINE__, "%s: no last error (C5)", #expr); \
                                      th__soft_failures++; } } while (0)

static void t_c1_null_instance_every_call(void) {   // CONTRACTS §0 C1 (inst NULL), C5
    GfxhostRuleState rs = { .size = sizeof rs };
    GfxhostPresentState ps = { .size = sizeof ps };
    GfxhostScene sc = { .size = sizeof sc };
    GfxhostPacing pc = { .size = sizeof pc, .policy = GFXHOST_PACE_TRUTHFUL };
    GfxhostRenderScale rsc = { .size = sizeof rsc, .mode = GFXHOST_SCALE_MATCH };
    GfxhostFrameRecord fr = { .size = sizeof fr };
    GfxhostCacheState cs = { .size = sizeof cs };
    GfxhostCaps caps = { .size = sizeof caps };
    GfxhostVkHandles vh = { .size = sizeof vh };
    GfxhostPresentTarget pt = { .size = sizeof pt, .backend = GFXHOST_BACKEND_VULKAN };
    GfxhostVkPresentTarget vpt = { .size = sizeof vpt };
    GfxhostReadbackDesc rd = { .size = sizeof rd, .what = 1 };
    GfxhostReadbackInfo ri = { .size = sizeof ri };
    GfxhostTexEdit te = { .size = sizeof te };
    GfxhostShaderRule rule;
    b2_rule(&rule, GFXHOST_STAGE_VS, b2_hash(0), GFXHOST_Q_SKIP);
    static uint8_t code[64];
    GfxhostShaderBlob blob = { .size = sizeof blob, .stage = GFXHOST_STAGE_VS, .code = code, .len = 64,
                             .const_offset = 48, .const_size = 16 };
    GfxhostEventQueue *q = NULL;
    GfxhostPack *pk = NULL;
    GfxhostTicket tk = 0;
    uint32_t st = 0, id = 0;
    uint64_t u = 0, u2 = 0;
    char pack[64] = { 0 };
    char buf[64];

    C1(gfxhost_guest_commit(NULL, 1, 0, 4096, 3));
    C1(gfxhost_guest_decommit(NULL, 1, 0, 4096));
    C1(gfxhost_guest_protect(NULL, 1, 0, 4096, 1));
    C1(gfxhost_guest_alias(NULL, 1, 0, 4096, 0x100000000ull));
    C1(gfxhost_vk_surface_set(NULL, VK_NULL_HANDLE, 0, 0));
    C1(gfxhost_vk_handles(NULL, &vh));
    C1(gfxhost_vk_present_target(NULL, &pt, &vpt));
    C1(gfxhost_prep_add(NULL, &blob, 1, 0));
    C1(gfxhost_add_variants(NULL, 1, "", 0, GFXHOST_VARIANTS_FMT_V1));
    C1(gfxhost_add_shader_rules(NULL, 1, &rule, 1, GFXHOST_HASH_V1, &id));
    C1(gfxhost_rule_state(NULL, 1, &rs));
    C1(gfxhost_present_set(NULL, &ps));
    C1(gfxhost_present_set_at(NULL, GFXHOST_CMDBUF_CURRENT, &ps));
    C1(gfxhost_scene_set(NULL, GFXHOST_CMDBUF_CURRENT, &sc));
    C1(gfxhost_rule_enable(NULL, 1, 1));
    C1(gfxhost_rule_enable_at(NULL, GFXHOST_CMDBUF_CURRENT, 1, 1));
    C1(gfxhost_cmd_marker(NULL, GFXHOST_CMDBUF_CURRENT, 1, 7));
    C1(gfxhost_signal(NULL, GFXHOST_CMDBUF_CURRENT, GFXHOST_SIG_FORCE_CUT, 0));
    C1(gfxhost_pacing_set(NULL, &pc));
    C1(gfxhost_set_render_scale(NULL, &rsc));
    C1(gfxhost_set_guest_clock(NULL, 1, 1, 0));
    C1(gfxhost_ticket_state(NULL, 1, &st, &u));
    C1(gfxhost_readback_request(NULL, &rd, 0, &tk));
    C1(gfxhost_readback_take(NULL, 1, buf, sizeof buf, &ri));
    C1(gfxhost_events_open(NULL, GFXHOST_EV_FRAME, 4, 0, &q));
    C1(gfxhost_stats(NULL, 0, &fr));
    C1(gfxhost_cache_state(NULL, &cs));
    C1(gfxhost_caps(NULL, &caps));
    C1(gfxhost_guest_zero(NULL, 1));
    { char sv[8]; C1(gfxhost_setting_get(NULL, "NXGLUE_DEBUG_FEATURE:cb_vec4", sv, sizeof sv, NULL)); }
    C1(gfxhost_pack_open(NULL, pack, sizeof pack, 0, &pk));
    C1(gfxhost_destroy(NULL, 0, 0));
    C1(gfxhost_test_fault_counts(NULL, GFXHOST_FAULT_ALLOC, &u, &u2));
    C1(gfxhost_test_mark_sampled(NULL, 1, GFXHOST_TEXKEY_V1));
    // the supplier calls take the supplier as their handle
    C1(gfxhost_supply_texture(NULL, 1, &te));
    C1(gfxhost_supply_ticket_state(NULL, 1, &st, &u));
    C1(gfxhost_supply_readback_take(NULL, 1, buf, sizeof buf, &ri));
}

// C1 with a live instance: a required pointer NULL, and a struct whose size is smaller than the version-1 struct
static void t_c1_required_pointer_null(void) {   // CONTRACTS §0 C1
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostEventQueue *q = NULL;
    EXPECT_RES(gfxhost_cache_state(inst, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_caps(inst, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_vk_handles(inst, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_stats(inst, 0, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_present_set(inst, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_pacing_set(inst, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_set_render_scale(inst, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 4, 0, NULL), GFXHOST_E_INVALID);
    // C5: the failed open left no queue behind, so all GFXHOST_MAX_EVENT_QUEUES can still be opened
    GfxhostEventQueue *qs[GFXHOST_MAX_EVENT_QUEUES] = { 0 };
    for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++)
        EXPECT_RES(gfxhost_events_open(inst, GFXHOST_EV_FRAME, 4, 0, &qs[i]), GFXHOST_OK);
    for (uint32_t i = 0; i < GFXHOST_MAX_EVENT_QUEUES; i++)
        if (qs[i]) gfxhost_events_close(qs[i]);
    (void)q;
    b2_destroy(&e);
}

static void t_c1_struct_size_too_small(void) {   // CONTRACTS §0 C1; §1.4 vk_handles "out->size set"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostPresentState ps = { .size = 4 };
    GfxhostPacing pc = { .size = 4, .policy = GFXHOST_PACE_TRUTHFUL };
    GfxhostRenderScale rsc = { .size = 4, .mode = GFXHOST_SCALE_MATCH };
    GfxhostCacheState cs = { .size = 4 };
    GfxhostVkHandles vh = { .size = 4 };
    GfxhostCaps caps = { .size = 4 };
    EXPECT_RES(gfxhost_present_set(inst, &ps), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_pacing_set(inst, &pc), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_set_render_scale(inst, &rsc), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_cache_state(inst, &cs), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_vk_handles(inst, &vh), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_caps(inst, &caps), GFXHOST_E_INVALID);
    // C5: none of them took a setter number
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);
    b2_destroy(&e);
}

// C1 at the boundary: one byte under the version-1 size is E_INVALID for every sized struct a B2 call reads or
// writes (the library must not write a struct it was told is smaller), and changes nothing (C5).
#define ONE_SHORT(T, var) T var; memset(&var, 0, sizeof var); var.size = (uint32_t)sizeof var - 1
static void t_c1_struct_size_one_short(void) {   // CONTRACTS §0 C1 (smaller than the version-1 struct), C5
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    ONE_SHORT(GfxhostPresentState, ps);
    ONE_SHORT(GfxhostPacing, pc);
    pc.policy = GFXHOST_PACE_TRUTHFUL;
    ONE_SHORT(GfxhostRenderScale, rsc);
    rsc.mode = GFXHOST_SCALE_MATCH;
    EXPECT_RES(gfxhost_present_set(inst, &ps), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_pacing_set(inst, &pc), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_set_render_scale(inst, &rsc), GFXHOST_E_INVALID);
    EXPECT_EQ(gfxhost_last_setter_seq(inst), 0);            // C5: no setter number taken
    // outputs: a guard byte just past the declared size stays as it was
    struct { GfxhostCaps v; uint8_t guard[8]; } caps;
    struct { GfxhostCacheState v; uint8_t guard[8]; } cs;
    struct { GfxhostVkHandles v; uint8_t guard[8]; } vh;
    struct { GfxhostFrameRecord v; uint8_t guard[8]; } fr;
    memset(&caps, 0x5A, sizeof caps);
    memset(&cs, 0x5A, sizeof cs);
    memset(&vh, 0x5A, sizeof vh);
    memset(&fr, 0x5A, sizeof fr);
    caps.v.size = (uint32_t)sizeof caps.v - 1;
    cs.v.size = (uint32_t)sizeof cs.v - 1;
    // (r24: GfxhostVkHandles' version-1 size is the HOST_ABI 7 struct, up to present_format)
    vh.v.size = (uint32_t)(offsetof(GfxhostVkHandles, present_format) + sizeof vh.v.present_format) - 1;
    fr.v.size = (uint32_t)sizeof fr.v - 1;
    EXPECT_RES(gfxhost_caps(inst, &caps.v), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_cache_state(inst, &cs.v), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_vk_handles(inst, &vh.v), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_stats(inst, 0, &fr.v), GFXHOST_E_INVALID);
    const uint8_t *b = (const uint8_t *)&caps.v;           // nothing written: every byte but size is still 0x5A
    for (size_t i = sizeof caps.v.size; i < sizeof caps; i++) EXPECT_EQ(b[i], 0x5A);
    b = (const uint8_t *)&cs.v;
    for (size_t i = sizeof cs.v.size; i < sizeof cs; i++) CHECKF(b[i] == 0x5A, "cache_state wrote byte %zu", i);
    b = (const uint8_t *)&vh.v;
    for (size_t i = sizeof vh.v.size; i < sizeof vh; i++) EXPECT_EQ(b[i], 0x5A);
    ONE_SHORT(GfxhostRuleState, rs);
    EXPECT_RES(gfxhost_rule_state(inst, 1, &rs), GFXHOST_E_INVALID);
    b2_destroy(&e);
    // create's own structs (each alone, the rest valid)
    b2_env_init(&e, B2_SYNC);
    e.cfg.size = (uint32_t)sizeof e.cfg - 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.size = (uint32_t)sizeof e.cfg;
    e.host.size = (uint32_t)sizeof e.host - 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.host.size = (uint32_t)sizeof e.host;
    e.test.size = (uint32_t)sizeof e.test - 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.test.size = (uint32_t)sizeof e.test;
    GfxhostPlugin p;
    b2_plugin(&p, "b2-short");
    p.size = (uint32_t)sizeof p - 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    EXPECT_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}

// C1 the other way: a larger size is accepted. On input the unknown tail is ignored; on output the library writes
// the fields it knows and leaves the rest (the tail keeps the caller's bytes).
static void t_c1_struct_size_larger_accepted(void) {   // CONTRACTS §0 C1 ("A larger size is accepted")
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    struct { GfxhostConfig v; uint8_t tail[64]; } cfg;   // the config and the host with a tail of garbage
    struct { GfxhostHost v; uint8_t tail[64]; } host;
    memset(&cfg, 0xA5, sizeof cfg);
    memset(&host, 0xA5, sizeof host);
    cfg.v = e.cfg;
    host.v = e.host;
    cfg.v.size = (uint32_t)sizeof cfg;
    host.v.size = (uint32_t)sizeof host;
    cfg.v.host = &host.v;
    GfxhostInstance *inst = NULL;
    CHECKF(gfxhost_create(&cfg.v, &inst) == GFXHOST_OK, "a larger cfg / host size: %s", b2_err_text(NULL));
    e.inst = inst;
    struct { GfxhostPresentState v; uint8_t tail[32]; } ps;
    struct { GfxhostPacing v; uint8_t tail[32]; } pc;
    struct { GfxhostRenderScale v; uint8_t tail[32]; } rsc;
    memset(&ps, 0xA5, sizeof ps);
    memset(&pc, 0xA5, sizeof pc);
    memset(&rsc, 0xA5, sizeof rsc);
    memset(&ps.v, 0, sizeof ps.v);
    memset(&pc.v, 0, sizeof pc.v);
    memset(&rsc.v, 0, sizeof rsc.v);
    ps.v.size = (uint32_t)sizeof ps;
    pc.v.size = (uint32_t)sizeof pc;
    pc.v.policy = GFXHOST_PACE_TRUTHFUL;
    rsc.v.size = (uint32_t)sizeof rsc;
    rsc.v.mode = GFXHOST_SCALE_MATCH;
    EXPECT_RES(gfxhost_present_set(inst, &ps.v), GFXHOST_OK);
    EXPECT_RES(gfxhost_pacing_set(inst, &pc.v), GFXHOST_OK);
    EXPECT_RES(gfxhost_set_render_scale(inst, &rsc.v), GFXHOST_OK);
    struct { GfxhostCaps v; uint8_t tail[64]; } caps;
    struct { GfxhostCacheState v; uint8_t tail[64]; } cs;
    struct { GfxhostVkHandles v; uint8_t tail[64]; } vh;
    struct { GfxhostRuleState v; uint8_t tail[64]; } rs;
    memset(&caps, 0x5A, sizeof caps);
    memset(&cs, 0x5A, sizeof cs);
    memset(&vh, 0x5A, sizeof vh);
    memset(&rs, 0x5A, sizeof rs);
    caps.v.size = (uint32_t)sizeof caps;
    cs.v.size = (uint32_t)sizeof cs;
    vh.v.size = (uint32_t)sizeof vh;
    rs.v.size = (uint32_t)sizeof rs;
    CHECK_RES(gfxhost_caps(inst, &caps.v), GFXHOST_OK);
    CHECK_RES(gfxhost_cache_state(inst, &cs.v), GFXHOST_OK);
    CHECK_RES(gfxhost_vk_handles(inst, &vh.v), GFXHOST_OK);
    EXPECT(caps.v.device_name[0] != 0x5A && vh.v.device != VK_NULL_HANDLE);   // the known fields are written
    for (size_t i = 0; i < sizeof caps.tail; i++) CHECKF(caps.tail[i] == 0x5A, "caps wrote tail byte %zu", i);
    for (size_t i = 0; i < sizeof cs.tail; i++) CHECKF(cs.tail[i] == 0x5A, "cache_state wrote tail byte %zu", i);
    for (size_t i = 0; i < sizeof vh.tail; i++) CHECKF(vh.tail[i] == 0x5A, "vk_handles wrote tail byte %zu", i);
    EXPECT_RES(gfxhost_rule_state(inst, 1, &rs.v), GFXHOST_E_NOT_FOUND);   // (no rule: the size check passed first)
    b2_destroy(&e);
}

static void t_reserved_written_zero(void) {   // CONTRACTS §0: reserved fields are written as 0 on output
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs;
    memset(&cs, 0xAB, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.reserved0, 0);
    EXPECT_EQ(cs.reserved1, 0);
    GfxhostCaps caps;
    memset(&caps, 0xAB, sizeof caps);
    caps.size = (uint32_t)sizeof caps;
    CHECK_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    EXPECT_EQ(caps.reserved0, 0);
    // GfxhostTestLive's last field was reserved; it is the C0 bridge's bridge_vk now, 0 while no
    // core holds a destroyed instance's device. (GfxhostThreadInfo's reserved field is checked in t_threads.)
    GfxhostTestLive live;
    memset(&live, 0xAB, sizeof live);
    live.size = (uint32_t)sizeof live;
    CHECK_RES(gfxhost_test_live(&live), GFXHOST_OK);
    EXPECT_EQ(live.bridge_vk, 0);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_code_ranges, "CONTRACTS §0 code ranges; F5.9"),
    TH_CASE(t_tex_codes_outside_results, "CONTRACTS §0 code ranges"),
    TH_CASE(t_result_name_each_code, "CONTRACTS §1.1 result_name; F6.22"),
    TH_CASE(t_result_name_unknown, "CONTRACTS §1.1, §0 table; F6.22"),
    TH_CASE(t_last_error_after_failed_create, "CONTRACTS §1.1, §1.2 Post; F5.9"),
    TH_CASE(t_last_error_full_length, "CONTRACTS §1.1 last_error"),
    TH_CASE(t_last_error_truncates, "CONTRACTS §1.1 Post; F6.22"),
    TH_CASE(t_last_error_per_thread, "CONTRACTS §1.1 thread-safe per thread; F5.9"),
    TH_CASE(t_last_error_kept_by_result_name, "CONTRACTS §1.1 Post"),
    TH_CASE(t_last_error_format, "CONTRACTS §0 r5 last_error text"),
    TH_CASE(t_last_error_cleared_by_success, "CONTRACTS §0 r5, §1.1 r5"),
    TH_CASE(t_last_error_with_instance, "CONTRACTS §0 C5, §1.1"),
    TH_CASE(t_c1_null_instance_every_call, "CONTRACTS §0 C1, C5; F6.22"),
    TH_CASE(t_c1_required_pointer_null, "CONTRACTS §0 C1"),
    TH_CASE(t_c1_struct_size_too_small, "CONTRACTS §0 C1, C5; §1.4"),
    TH_CASE(t_c1_struct_size_one_short, "CONTRACTS §0 C1, C5"),
    TH_CASE(t_c1_struct_size_larger_accepted, "CONTRACTS §0 C1 (larger size accepted, tail ignored / left)"),
    TH_CASE(t_reserved_written_zero, "CONTRACTS §0 reserved fields"),
};
TH_MAIN(cases)
