// B2: the error convention for calls that don't return GfxhostResult (CONTRACTS §0 "Calls that don't return
// GfxhostResult", r4). One test per row of the §0 table: the failure value, the last error it sets, and that a
// success clears the thread's last error..
// SPDX-License-Identifier: MIT
#include "b2.h"

// Leaves a last error on this thread (a known failing call), so a following success can be seen to clear it.
static void set_error(GfxhostInstance *inst) {
    GfxhostRuleState rs = { .size = sizeof rs };
    CHECK_RES(gfxhost_rule_state(inst, 0xFFFFFFF0u, &rs), GFXHOST_E_NOT_FOUND);
    CHECK(b2_err_len(inst) > 0);
}
#define CLEARS(inst, expr_ok) do { set_error(inst); CHECK(expr_ok); \
    CHECKF(b2_err_len(inst) == 0, "%s succeeded but left the last error set (§0: success clears it)", #expr_ok); \
    } while (0)
#define FAILS_SETS(inst, expr_fail) do { CLEARS(inst, gfxhost_device_state(inst) == GFXHOST_DEVICE_OK); \
    CHECK(expr_fail); CHECKF(b2_err_len(inst) > 0, "%s failed without a last error (§0)", #expr_fail); } while (0)

// ---- void calls: misuse is logged and ignored (fatal only under GFXHOST_VALIDATE)

static void t_void_calls_null_ignored(void) {   // CONTRACTS §0 table row 1
    gfxhost_reset(NULL);
    gfxhost_cancel_waits(NULL);
    gfxhost_os_write_begin(NULL, NULL, 0);
    gfxhost_os_write_end(NULL);
    gfxhost_events_close(NULL);
    gfxhost_pack_close(NULL, NULL);
    // reaching here is the check: none of them crashed or ended the process (§0 r5: NULL instance does nothing)
}

static void t_guest_zero_result(void) {   // §0 table r5 / §1.3: guest_zero returns GfxhostResult (no longer void)
    CHECK_RES(gfxhost_guest_zero(NULL, 1), GFXHOST_E_INVALID);   // C1
    CHECK(b2_err_len(NULL) > 0);
}
static void t_guest_zero_unknown_region(void) {   // §1.3 r5 E_NOT_FOUND: unknown id
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_RES(gfxhost_guest_zero(inst, 7), GFXHOST_E_NOT_FOUND);
    b2_destroy(&e);
}

static void t_void_misuse_logged(void) {   // CONTRACTS §0 table row 1 ("logged"), §1.3 os_write pairs, §1.9 pack_close
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    unsigned before = b2_log_total;
    gfxhost_os_write_end(inst);          // _end without _begin: a broken precondition
    EXPECT(b2_log_total > before);
    before = b2_log_total;
    gfxhost_pack_close(inst, NULL);      // a NULL handle
    EXPECT(b2_log_total > before);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);   // ignored: the instance is unchanged
    b2_destroy(&e);
}

// §1.3: os_write_begin / _end pair on one thread and are thread-safe per thread. Two guest threads with overlapping
// pairs are two correct pairs: nothing is logged. A thread that ends without its own begin is still misuse.
typedef struct OsWrite { GfxhostInstance *inst; pthread_barrier_t *b; } OsWrite;
static void *os_write_b(void *arg) {
    OsWrite *w = arg;
    pthread_barrier_wait(w->b);                        // A's pair is open
    gfxhost_os_write_begin(w->inst, NULL, 0);
    gfxhost_os_write_end(w->inst);
    pthread_barrier_wait(w->b);
    return NULL;
}
static void t_os_write_per_thread(void) {   // CONTRACTS §1.3 os_write pairs (per thread), §0 void calls
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    pthread_barrier_t b;
    pthread_barrier_init(&b, NULL, 2);
    OsWrite w = { inst, &b };
    pthread_t t;
    unsigned before = b2_log_count[GFXHOST_LOG_WARN] + b2_log_count[GFXHOST_LOG_ERROR];
    gfxhost_os_write_begin(inst, NULL, 0);               // thread A
    CHECK(pthread_create(&t, NULL, os_write_b, &w) == 0);
    pthread_barrier_wait(&b);
    pthread_barrier_wait(&b);                          // B's whole pair ran inside A's
    gfxhost_os_write_end(inst);
    pthread_join(t, NULL);
    EXPECT_EQ(b2_log_count[GFXHOST_LOG_WARN] + b2_log_count[GFXHOST_LOG_ERROR], before);
    before = b2_log_total;
    gfxhost_os_write_end(inst);                          // A again, with no begin of its own: misuse, logged
    EXPECT(b2_log_total > before);
    pthread_barrier_destroy(&b);
    b2_destroy(&e);
}

// ---- gfxhost_version, gfxhost_abi

static void t_version_nonzero_packed(void) {   // CONTRACTS §0 table ("can 0 mean success? no"), §1.1; N4.6
    uint32_t v = gfxhost_version();
    CHECKF(v != 0, "gfxhost_version() returned 0");
    CHECKF((v >> 24) == 0, "0x%x is not (major << 16) | (minor << 8) | patch", v);
    CHECK_EQ(gfxhost_version(), v);      // a value, the same on every call
}

static void t_version_string_matches(void) {   // CONTRACTS §1.1 gfxhost_version_string
    const char *s = gfxhost_version_string();
    CHECKF(s != NULL && s[0], "gfxhost_version_string() is empty");
    if (!s) return;
    char want[32];
    uint32_t v = gfxhost_version();
    snprintf(want, sizeof want, "%u.%u.%u", v >> 16, (v >> 8) & 0xFF, v & 0xFF);
    size_t n = strlen(want);
    CHECKF(!strncmp(s, want, n) && (s[n] == 0 || s[n] == '-' || s[n] == '+'), "\"%s\" does not start with %s", s, want);
    CHECK_EQ(v, (uint32_t)GFXHOST_LIB_VERSION);   // the header the port built against is the library it runs
    CHECKF(gfxhost_version_string() == s, "not a static string");
}

// ---- gfxhost_vk_instance_extensions: never fails; count can't be 0

static void t_vk_instance_extensions(void) {   // CONTRACTS §0 table, §1.1
    uint32_t n = gfxhost_vk_instance_extensions(NULL, 0);
    CHECKF(n > 0, "count 0 (0 is never a success here, §0)");
    CHECK(n < 64);
    const char *names[64];
    for (unsigned i = 0; i < 64; i++) names[i] = (const char *)(uintptr_t)0x1;
    CHECK_EQ(gfxhost_vk_instance_extensions(names, 64), n);
    for (uint32_t i = 0; i < n; i++) {
        CHECK(names[i] != NULL && names[i] != (const char *)(uintptr_t)0x1);
        EXPECT(strncmp(names[i], "VK_", 3) == 0);
        for (uint32_t j = 0; j < i; j++) EXPECT(strcmp(names[i], names[j]) != 0);
    }
    EXPECT(names[n] == (const char *)(uintptr_t)0x1);   // nothing written past count
    // max smaller than count: only the first max names
    const char *one[2] = { (const char *)(uintptr_t)0x1, (const char *)(uintptr_t)0x1 };
    CHECK_EQ(gfxhost_vk_instance_extensions(one, 1), n);
    CHECK(one[0] != NULL);
    EXPECT_STR(one[0], names[0]);
    if (n > 1) EXPECT(one[1] == (const char *)(uintptr_t)0x1);
    // max 0 with an array: the count, and nothing written (§1.1 Post: the first min(count, max) names)
    one[0] = (const char *)(uintptr_t)0x1;
    CHECK_EQ(gfxhost_vk_instance_extensions(one, 0), n);
    EXPECT(one[0] == (const char *)(uintptr_t)0x1);
}

// ---- count / id / state / handle calls

static void t_threads_failure(void) {   // §0 table: gfxhost_threads 0 on failure
    gfxhost_last_error(NULL, NULL, 0);
    CHECK_EQ(gfxhost_threads(NULL, NULL, 0), 0);
    CHECK(b2_err_len(NULL) > 0);
}

static void t_plugin_rule_id_sentinel(void) {   // §0 table: 0 for unknown (ids start at 1); §1.2
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-conv");
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(1), GFXHOST_Q_SKIP);
    p.rules = &r;
    p.rule_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    FAILS_SETS(inst, gfxhost_plugin_rule_id(inst, 2, 0) == 0);    // unknown plugin
    FAILS_SETS(inst, gfxhost_plugin_rule_id(inst, 1, 1) == 0);    // unknown index
    FAILS_SETS(inst, gfxhost_plugin_rule_id(inst, 0, 0) == 0);    // plugin ids start at 1
    CLEARS(inst, gfxhost_plugin_rule_id(inst, 1, 0) != 0);
    b2_destroy(&e);
    CHECK_EQ(gfxhost_plugin_rule_id(NULL, 1, 0), 0);
    CHECK(b2_err_len(NULL) > 0);
}

static void t_device_state(void) {   // §0 table: 0 for inst NULL; states are 1 and 2; §1.4
    CHECK_EQ(gfxhost_device_state(NULL), 0);
    CHECK(b2_err_len(NULL) > 0);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_device_state(inst) == GFXHOST_DEVICE_OK);
    b2_destroy(&e);
}

static int g_stack_probe;
// No guest region exists in B2 (§1.12), so "outside every region" is guaranteed here; the region half (a fault
// inside a region returns 1) is B3. What B2 proves is the result for an unknown address and the last-error rule.
static void t_handle_fault_not_ours(void) {   // §0 table r5: 0 = "not the library's"; never touches last error
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_device_state(inst) == GFXHOST_DEVICE_OK);
    CHECK_EQ(gfxhost_handle_fault(inst, &g_stack_probe, 1, GFXHOST_GUEST_FAULT_ACCESS), 0);   // outside every region
    CHECK_EQ(b2_err_len(inst), 0);                                        // async-signal-safe: sets no last error
    CHECK_EQ(gfxhost_handle_fault(NULL, &g_stack_probe, 0, GFXHOST_GUEST_FAULT_NO_BACKING), 0);
    CHECK_EQ(b2_err_len(NULL), 0);
    b2_leave_error();                                                     // r5: never touches it, not even to clear
    uint32_t before = b2_err_len(inst);
    CHECK_EQ(gfxhost_handle_fault(inst, &g_stack_probe, 1, GFXHOST_GUEST_FAULT_ACCESS), 0);
    EXPECT_EQ(b2_err_len(inst), before);
    b2_destroy(&e);
}

static void t_stats_passes_failure(void) {   // §0 table r5: 0 with E_NOT_FOUND for an unknown frame
    CHECK_EQ(gfxhost_stats_passes(NULL, 0, NULL, 0), 0);
    CHECK(b2_err_len(NULL) > 0);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    const uint64_t serials[] = { 0, 5 };                  // no frame has finished in B2 (§1.12)
    for (int i = 0; i < 2; i++) {
        b2_leave_error();
        CLEARS(inst, gfxhost_device_state(inst) == GFXHOST_DEVICE_OK);
        CHECK_EQ(gfxhost_stats_passes(inst, serials[i], NULL, 0), 0);
        CHECKF(strstr(b2_err_text(inst), "GFXHOST_E_NOT_FOUND") != NULL, "last_error \"%s\"", b2_err_text(inst));
    }
    b2_destroy(&e);
}

static void t_stats_no_frame(void) {   // §1.8 gfxhost_stats E_NOT_FOUND; §1.12 "stats (E_NOT_FOUND: no frame yet)"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostFrameRecord fr;
    memset(&fr, 0, sizeof fr);
    fr.size = (uint32_t)sizeof fr;
    EXPECT_RES(gfxhost_stats(inst, 0, &fr), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_stats(inst, 1, &fr), GFXHOST_E_NOT_FOUND);
    b2_destroy(&e);
}

static uint32_t hs_draw(GfxhostInlineCtx *c, const GfxhostDraw *d, GfxhostDrawEdit *e) { (void)c; (void)d; (void)e; return 0; }
static uint32_t hs_tex(GfxhostInlineCtx *c, const GfxhostTexEvent *t, GfxhostTexEdit *e) { (void)c; (void)t; (void)e; return 0; }
static void hs_target(GfxhostInlineCtx *c, const GfxhostTargetDesc *t, GfxhostTargetPolicy *p) { (void)c; (void)t; (void)p; }
static void hs_shader(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) { (void)c; (void)s; (void)e; }
static void hs_tex_data(GfxhostWorkerCtx *c, const GfxhostTexData *t, GfxhostTexEdit *e) { (void)c; (void)t; (void)e; }
static uint32_t hs_enabled(GfxhostInlineCtx *c, const GfxhostFrameInfo *f) { (void)c; (void)f; return 1; }
static void hs_record(GfxhostInlineCtx *c, GfxhostRec *r, const GfxhostPassCtx *p) { (void)c; (void)r; (void)p; }
static void t_hook_stats(void) {   // §0 table: 0 also means "no plugins"; §1.8
    CHECK_EQ(gfxhost_hook_stats(NULL, NULL, 0), 0);
    CHECK(b2_err_len(NULL) > 0);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_hook_stats(inst, NULL, 0) == 0);    // no plugins: 0 records, a success
    b2_destroy(&e);
    // §1.8: one record per (plugin, hook) for every hook a plugin sets, ordered by plugin_id, then GFXHOST_HOOK_*;
    // plugin 1 sets all seven (two of them through a pass), plugin 2 only on_draw. Budgets: the GFXHOST_BUDGET_*
    // of each inline hook, 0 for the worker lane (on_shader, on_texture_data: GfxhostHookStats.budget_ns).
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin a, b;
    b2_plugin(&a, "b2-hs-all");
    b2_plugin(&b, "b2-hs-draw");
    a.interest = GFXHOST_WANT_DRAW | GFXHOST_WANT_TEXTURE | GFXHOST_WANT_TARGET | GFXHOST_WANT_SHADER;
    a.on_draw = hs_draw;
    a.on_texture = hs_tex;
    a.on_target_create = hs_target;
    a.on_shader = hs_shader;
    a.on_texture_data = hs_tex_data;
    GfxhostPassDesc pass[2];
    memset(pass, 0, sizeof pass);
    pass[0].size = pass[1].size = (uint32_t)sizeof pass[0];
    pass[0].name = "b2-enabled-only";
    pass[0].enabled = hs_enabled;
    pass[1].name = "b2-record-only";
    pass[1].record = hs_record;
    a.passes = pass;
    a.pass_count = 2;
    b.interest = GFXHOST_WANT_DRAW;
    b.on_draw = hs_draw;
    const GfxhostPlugin *pl[2] = { &a, &b };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    inst = b2_create(&e);
    static const struct { uint32_t plugin, hook, budget; } want[8] = {
        { 1, GFXHOST_HOOK_ON_DRAW, GFXHOST_BUDGET_ON_DRAW_NS }, { 1, GFXHOST_HOOK_ON_TEXTURE, GFXHOST_BUDGET_ON_TEXTURE_NS },
        { 1, GFXHOST_HOOK_ON_TARGET, GFXHOST_BUDGET_ON_TARGET_NS }, { 1, GFXHOST_HOOK_ON_SHADER, 0 },
        { 1, GFXHOST_HOOK_ON_TEXTURE_DATA, 0 }, { 1, GFXHOST_HOOK_PASS_ENABLED, GFXHOST_BUDGET_PASS_ENABLED_NS },
        { 1, GFXHOST_HOOK_PASS_RECORD, GFXHOST_BUDGET_PASS_RECORD_NS }, { 2, GFXHOST_HOOK_ON_DRAW, GFXHOST_BUDGET_ON_DRAW_NS },
    };
    GfxhostHookStats hs[9];
    memset(hs, 0x5A, sizeof hs);
    CLEARS(inst, gfxhost_hook_stats(inst, hs, 9) == 8);
    for (int i = 0; i < 8; i++) {
        EXPECT_EQ(hs[i].size, sizeof hs[i]);
        EXPECT_EQ(hs[i].plugin_id, want[i].plugin);
        EXPECT_EQ(hs[i].hook, want[i].hook);
        EXPECT_EQ(hs[i].budget_ns, want[i].budget);
        EXPECT_EQ(hs[i].calls, 0);
        EXPECT_EQ(hs[i].overruns, 0);
    }
    const uint8_t *g = (const uint8_t *)&hs[8];            // nothing written past the count
    for (size_t k = 0; k < sizeof hs[8]; k++) CHECKF(g[k] == 0x5A, "hook_stats wrote record 8 byte %zu", k);
    // max below the count: the total, and only the first max records (§1.8 "the first max records"; §0 output arrays)
    memset(hs, 0x5A, sizeof hs);
    CLEARS(inst, gfxhost_hook_stats(inst, hs, 3) == 8);
    EXPECT_EQ(hs[2].hook, GFXHOST_HOOK_ON_TARGET);
    for (int i = 3; i < 9; i++) {
        g = (const uint8_t *)&hs[i];
        for (size_t k = 0; k < sizeof hs[i]; k++) CHECKF(g[k] == 0x5A, "max 3: hook_stats wrote record %d", i);
    }
    CLEARS(inst, gfxhost_hook_stats(inst, NULL, 0) == 8);
    b2_destroy(&e);
}

static void t_queue_stats(void) {   // §0 table: 3, 0 on failure; §1.8;
    CHECK_EQ(gfxhost_queue_stats(NULL, NULL, 0), 0);
    CHECK(b2_err_len(NULL) > 0);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_queue_stats(inst, NULL, 0) == 3);
    GfxhostQueueStats qs[4];
    memset(qs, 0, sizeof qs);
    for (int i = 0; i < 4; i++) qs[i].size = (uint32_t)sizeof qs[i];
    qs[3].job_class = 0xEEu;
    CHECK_EQ(gfxhost_queue_stats(inst, qs, 4), 3);
    unsigned seen = 0;
    for (int i = 0; i < 3; i++) {
        CHECK(qs[i].job_class >= GFXHOST_JOB_CRITICAL && qs[i].job_class <= GFXHOST_JOB_BACKGROUND);
        seen |= 1u << qs[i].job_class;
        EXPECT_EQ(qs[i].depth, 0);        // a fresh SYNC_WORKERS instance with nothing queued
        EXPECT_EQ(qs[i].running, 0);
    }
    CHECK_EQ(seen, (1u << GFXHOST_JOB_CRITICAL) | (1u << GFXHOST_JOB_VISIBLE) | (1u << GFXHOST_JOB_BACKGROUND));
    EXPECT_EQ(qs[3].job_class, 0xEEu);   // only 3 written
    b2_destroy(&e);
}

static void t_run_jobs_needs_sync_flag(void) {   // §0 table, §1.8: 0 with E_UNSUPPORTED without SYNC_WORKERS
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_device_state(inst) == GFXHOST_DEVICE_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 0);
    CHECK(strncmp(b2_err_text(inst), "gfxhost_run_jobs: GFXHOST_E_UNSUPPORTED", 35) == 0);   // §0 r5 text
    b2_destroy(&e);
}

static void t_run_jobs_empty(void) {   // §0 table: 0 also means "nothing queued"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_run_jobs(inst, 0) == 0);
    b2_destroy(&e);
    CHECK_EQ(gfxhost_run_jobs(NULL, 0), 0);
    CHECK(b2_err_len(NULL) > 0);
}

static void t_test_run_frames(void) {   // §0 table; gfxhost_testing.h: without MANUAL_RENDER 0 and E_UNSUPPORTED
    B2Env e;
    b2_env_init(&e, 0);                 // testing config without GFXHOST_TEST_MANUAL_RENDER
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_device_state(inst) == GFXHOST_DEVICE_OK);
    CHECK_EQ(gfxhost_test_run_frames(inst, 0), 0);
    CHECK(b2_err_len(inst) > 0);
    b2_destroy(&e);
    B2Env m;
    b2_env_init(&m, B2_SYNC);
    inst = b2_create(&m);
    CLEARS(inst, gfxhost_test_run_frames(inst, 0) == 0);   // nothing recorded yet: 0, a success
    b2_destroy(&m);
}

static void t_last_setter_seq_initial(void) {   // §0 table: 0 = no setter yet on this thread
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_last_setter_seq(inst) == 0);
    b2_destroy(&e);
    CHECK_EQ(gfxhost_last_setter_seq(NULL), 0);
    CHECK(b2_err_len(NULL) > 0);
}

static void t_blocked_ns_failure(void) {   // §0 table: gfxhost_blocked_ns 0
    int ctx;
    CHECK_EQ(gfxhost_blocked_ns(NULL, &ctx), 0);
    CHECK(b2_err_len(NULL) > 0);
}

static void t_vk_instance(void) {   // §0 table: VK_NULL_HANDLE on failure, never on success; §1.4
    CHECK(gfxhost_vk_instance(NULL) == VK_NULL_HANDLE);
    CHECK(b2_err_len(NULL) > 0);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CLEARS(inst, gfxhost_vk_instance(inst) != VK_NULL_HANDLE);
    b2_destroy(&e);
}

static void t_proc_lookup(void) {   // §0 table: gfxhost_proc NULL for an unknown name; §1.9
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    FAILS_SETS(inst, gfxhost_proc(inst, "nvnB2NoSuchEntryPoint") == NULL);
    // nvnDeviceInitialize is a row of tests/data/nvn_signatures.tsv (our own entry points). They are the stage-A
    // core (src/nvn/): a testing library has it through the C0 bridge, a library without the core
    // (B2's, or a release build before M1b) skips the rest. NULL sets the last error either way (§0).
    if (gfxhost_proc(inst, "nvnDeviceInitialize") == NULL) {
        CHECK(b2_err_len(inst) > 0);
        b2_destroy(&e);
        CHECK(gfxhost_proc(NULL, "nvnDeviceInitialize") == NULL);
        CHECK(b2_err_len(NULL) > 0);
        M1B_TEST("no NVN entry points: the stage-A core links LASRecomp until M1b (CONTRACTS §1.12 doesn't list them)");
    }
    CLEARS(inst, gfxhost_proc(inst, "nvnDeviceInitialize") != NULL);
    // (NVN 20 entry points an SDK 20 game resolves: present, as no-ops or logged stubs - src/nvn/objects.c, cmdbuf.c)
    static const char *const nvn20[] = {"nvnCommandBufferSetProvokingVertexMode", "nvnCommandBufferSetZCullZF32CompressionEnable",
                                        "nvnCommandBufferInsertCheckpointStatic", "nvnCommandBufferOverrideSubtileSize",
                                        "nvnDeviceSetAutomaticCheckpointsByDebugGroup", "nvnDeviceSetAutomaticCheckpointsEnable",
                                        "nvnDeviceSetAutomaticCheckpointsMask", "nvnDeviceSetAutomaticCheckpointsSamplingInterval",
                                        "nvnInstallGlobalDebugCallback", "nvnProgramGetSubtileSize"};
    for (size_t i = 0; i < sizeof nvn20 / sizeof nvn20[0]; i++) EXPECT(gfxhost_proc(inst, nvn20[i]) != NULL);
    b2_destroy(&e);
    CHECK(gfxhost_proc(NULL, "nvnDeviceInitialize") == NULL);
    CHECK(b2_err_len(NULL) > 0);
}

static void t_proc_count_and_names(void) {   // §0 table: count can't be 0; name NULL for i out of range; §1.9
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint32_t n = gfxhost_proc_count(inst);
    if (n == 0) {   // §0 table: 0 is never a success, so it sets the last error; the entry points are M1b
        CHECK(b2_err_len(inst) > 0);
        FAILS_SETS(inst, gfxhost_proc_name(inst, 0) == NULL);
        b2_destroy(&e);
        CHECK_EQ(gfxhost_proc_count(NULL), 0);
        CHECK(b2_err_len(NULL) > 0);
        M1B_TEST("no NVN entry points: the stage-A core links LASRecomp until M1b (CONTRACTS §1.12 doesn't list them)");
    }
    CHECK_EQ(b2_err_len(inst), 0);
    FAILS_SETS(inst, gfxhost_proc_name(inst, n) == NULL);
    FAILS_SETS(inst, gfxhost_proc_name(inst, 0xFFFFFFFFu) == NULL);
    CLEARS(inst, gfxhost_proc_name(inst, 0) != NULL);
    for (uint32_t i = 0; i < n; i++) {
        const char *name = gfxhost_proc_name(inst, i);
        CHECK(name != NULL);
        EXPECT(strncmp(name, "nvn", 3) == 0);
        EXPECT(gfxhost_proc(inst, name) != NULL);
    }
    b2_destroy(&e);
    CHECK_EQ(gfxhost_proc_count(NULL), 0);
    CHECK(b2_err_len(NULL) > 0);
}

static const th_case cases[] = {
    TH_CASE(t_void_calls_null_ignored, "CONTRACTS §0 table (void); F6.22"),
    TH_CASE(t_guest_zero_result, "CONTRACTS §0 table r5, §1.3 guest_zero"),
    TH_CASE(t_guest_zero_unknown_region, "CONTRACTS §1.3 r5 (B3)"),
    TH_CASE(t_void_misuse_logged, "CONTRACTS §0 table (void, logged); F6.22"),
    TH_CASE(t_os_write_per_thread, "CONTRACTS §1.3 os_write (per thread), §0 void calls"),
    TH_CASE(t_version_nonzero_packed, "CONTRACTS §0 table, §1.1; N4.6"),
    TH_CASE(t_version_string_matches, "CONTRACTS §1.1 gfxhost_version_string"),
    TH_CASE(t_vk_instance_extensions, "CONTRACTS §0 table, §1.1"),
    TH_CASE(t_threads_failure, "CONTRACTS §0 table gfxhost_threads; F6.22"),
    TH_CASE(t_plugin_rule_id_sentinel, "CONTRACTS §0 table, §1.2; F6.22, F6.9"),
    TH_CASE(t_device_state, "CONTRACTS §0 table, §1.4; F6.22"),
    TH_CASE(t_handle_fault_not_ours, "CONTRACTS §0 table, §1.3; F6.22"),
    TH_CASE(t_stats_passes_failure, "CONTRACTS §0 table r5, §1.8; F6.22"),
    TH_CASE(t_stats_no_frame, "CONTRACTS §1.8, §1.12"),
    TH_CASE(t_hook_stats, "CONTRACTS §0 table, §1.8; F6.22"),
    TH_CASE(t_queue_stats, "CONTRACTS §0 table, §1.8; F6.22"),
    TH_CASE(t_run_jobs_needs_sync_flag, "CONTRACTS §0 table, §1.8, §4; F6.22"),
    TH_CASE(t_run_jobs_empty, "CONTRACTS §0 table, §1.8; F6.22"),
    TH_CASE(t_test_run_frames, "CONTRACTS §0 table, §4; gfxhost_testing.h; F6.22"),
    TH_CASE(t_last_setter_seq_initial, "CONTRACTS §0 table, §1.6; F6.22"),
    TH_CASE(t_blocked_ns_failure, "CONTRACTS §0 table; F6.22"),
    TH_CASE(t_vk_instance, "CONTRACTS §0 table, §1.4; F6.22"),
    TH_CASE(t_proc_lookup, "CONTRACTS §0 table, §1.9; F6.22"),
    TH_CASE(t_proc_count_and_names, "CONTRACTS §0 table, §1.9; F6.22"),
};
TH_MAIN(cases)
