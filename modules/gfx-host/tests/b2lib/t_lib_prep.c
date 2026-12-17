// White-box tests of gfxhost_prep_add with code (src/api/prep.c, CONTRACTS §1.5):
// the stage read from a stage-0 blob's header, WANT_FILTERED, the on_shader hook statistics and the insert limit,
// the rule-match log line with its note, a per-game folder that can't be made at the freeze, and E_NO_MEMORY at
// every allocation of a batch (all or nothing). The black-box side is tests/b2/t_gameid.c, t_hash.c, t_lanes.c.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static uint64_t g_now;
static uint64_t clock_now(void *ctx) { (void)ctx; return g_now; }
static GfxhostPlatform g_plat = { .size = sizeof(GfxhostPlatform), .now_ns = clock_now };

static uint8_t g_code[4][256];
// a synthetic blob (no game data): code bytes, with the SPH's first word (at 0x30, after NVN's 0x30-byte header,
// D36) set to header0
static GfxhostShaderBlob blob(unsigned which, uint32_t stage, uint32_t header0) {
    for (unsigned i = 0; i < 256; i++) g_code[which][i] = (uint8_t)(i * (which + 5) + 11 * which);
    memcpy(g_code[which] + 0x30, &header0, 4);
    GfxhostShaderBlob b = { .size = sizeof b, .stage = stage, .code = g_code[which], .len = 256, .const_offset = 192,
                          .const_size = 64 };
    return b;
}
static uint64_t hash_of(const GfxhostShaderBlob *b) { return gfxhost__hash_v1(b->code, b->const_offset + b->const_size); }

typedef struct Seen {
    unsigned n;
    uint64_t hash[16];
    uint32_t stage[16], rule_id[16], words[16];
    uint32_t inserts;                // the edit's insert_count to return
    uint64_t cost;                   // virtual ns each call takes
} Seen;
static void on_shader_rec(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) {
    Seen *v = c->plugin_ctx;
    if (v->n < 16) v->hash[v->n] = s->hash, v->stage[v->n] = s->stage, v->rule_id[v->n] = s->rule_id, v->words[v->n] = s->code_words;
    v->n++;
    g_now += v->cost;
    e->insert_count = v->inserts;
}

static void plugin(GfxhostPlugin *p, const char *name, Seen *v) {
    b2_plugin(p, name);
    p->interest = GFXHOST_WANT_SHADER;
    p->on_shader = on_shader_rec;
    p->plugin_ctx = v;
}

static void t_lib_prep_header_stage(void) {   // §1.5: stage 0 = the library reads the header (SPH ShaderType)
    static Seen v;
    memset(&v, 0, sizeof v);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    plugin(&p, "b2-stage", &v);
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl, e.cfg.plugin_count = 1, e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b[3] = { blob(0, 0, 1u << 10), blob(1, 0, 5u << 10), blob(2, 0, 0) };   // VS, FS, none
    CHECK_RES(gfxhost_prep_add(inst, b, 3, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 3);
    CHECK_EQ(v.n, 3);
    EXPECT_EQ(v.stage[0], GFXHOST_STAGE_VS);
    EXPECT_EQ(v.stage[1], GFXHOST_STAGE_FS);
    EXPECT_EQ(v.stage[2], 0);                         // on_shader runs before decode, so it still sees the blob
    EXPECT_EQ(v.words[0], 192 / 4);                   // code_words = const_offset / 4
    pthread_mutex_lock(&inst->lock);
    EXPECT_EQ(inst->shader_count, 3);
    EXPECT(inst->shaders_failed >= 1);                // no graphics stage: FAILED (the other two are byte noise:
    EXPECT(gfxhost__shader_find(inst, hash_of(&b[0]))->state != GFXHOST__SH_QUEUED);   // translated or FAILED, X1)
    EXPECT_EQ(gfxhost__shader_find(inst, hash_of(&b[2]))->state, GFXHOST__SH_FAILED);
    pthread_mutex_unlock(&inst->lock);
    b2_destroy(&e);
}

static void t_lib_prep_filtered(void) {   // GFXHOST_PLUGIN_WANT_FILTERED: on_shader only for the plugin's HOOK rules
    static Seen all, hooked;
    memset(&all, 0, sizeof all), memset(&hooked, 0, sizeof hooked);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostShaderBlob b[2] = { blob(0, GFXHOST_STAGE_FS, 0), blob(1, GFXHOST_STAGE_FS, 0) };
    GfxhostPlugin p[2];
    plugin(&p[0], "b2-all", &all);
    plugin(&p[1], "b2-filtered", &hooked);
    p[1].flags |= GFXHOST_PLUGIN_WANT_FILTERED;
    GfxhostShaderRule r[2];
    b2_rule(&r[0], GFXHOST_STAGE_ANY, hash_of(&b[1]), GFXHOST_Q_HOOK);
    b2_rule(&r[1], GFXHOST_STAGE_FS, hash_of(&b[0]), GFXHOST_Q_PRECISE);   // a rule, but not a HOOK rule
    p[1].rules = r, p[1].rule_count = 2;
    const GfxhostPlugin *pl[2] = { &p[0], &p[1] };
    e.cfg.plugins = pl, e.cfg.plugin_count = 2, e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, b, 2, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    EXPECT_EQ(all.n, 2);
    CHECK_EQ(hooked.n, 1);
    EXPECT_EQ(hooked.hash[0], hash_of(&b[1]));
    EXPECT_EQ(hooked.rule_id[0], gfxhost_plugin_rule_id(inst, 2, 0));   // ANY matches the FS blob
    EXPECT_EQ(all.rule_id[0], 0);                      // the other plugin's rules are not its rules
    b2_destroy(&e);
}

static void t_lib_prep_hook_stats(void) {   // gfxhost_hook_stats for on_shader on the platform clock; insert limit
    static Seen v;
    memset(&v, 0, sizeof v);
    v.cost = 5000;
    g_now = 1000;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.host.platform = &g_plat;
    GfxhostPlugin p;
    plugin(&p, "b2-stats", &v);
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl, e.cfg.plugin_count = 1, e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b = blob(0, GFXHOST_STAGE_VS, 0);
    CHECK_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    v.cost = 7000;
    v.inserts = GFXHOST_MAX_INSERTS + 1;               // over the limit: the edit is ignored and counted
    unsigned warns = b2_log_count[GFXHOST_LOG_WARN];
    GfxhostShaderBlob c = blob(1, GFXHOST_STAGE_VS, 0);
    CHECK_RES(gfxhost_prep_add(inst, &c, 1, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    EXPECT(b2_log_count[GFXHOST_LOG_WARN] > warns);
    GfxhostHookStats hs[4];
    memset(hs, 0, sizeof hs);
    CHECK_EQ(gfxhost_hook_stats(inst, hs, 4), 1);
    EXPECT_EQ(hs[0].plugin_id, 1);
    EXPECT_EQ(hs[0].hook, GFXHOST_HOOK_ON_SHADER);
    EXPECT_EQ(hs[0].budget_ns, 0);                    // worker lane: no budget
    EXPECT_EQ(hs[0].calls, 2);
    EXPECT_EQ(hs[0].total_ns, 12000);
    EXPECT_EQ(hs[0].max_ns, 7000);
    EXPECT_EQ(hs[0].budget_errors, 1);
    b2_destroy(&e);
}

static char g_lines[8][1024];
static unsigned g_nlines;
static void log_keep(void *ctx, uint32_t level, const char *msg) {
    b2_host_log(ctx, level, msg);
    if (level == GFXHOST_LOG_DEBUG && strncmp(msg, "rule ", 5) == 0 && g_nlines < 8)
        snprintf(g_lines[g_nlines++], sizeof g_lines[0], "%s", msg);
}
static void t_lib_prep_rule_note_logged(void) {   // CONTRACTS §1.11 r12: a match is logged with the rule's note
    static Seen v;
    memset(&v, 0, sizeof v);
    g_nlines = 0;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.host.log = log_keep;
    GfxhostShaderBlob b = blob(0, GFXHOST_STAGE_FS, 0);
    GfxhostPlugin p;
    plugin(&p, "b2-note", &v);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, hash_of(&b), GFXHOST_Q_PRECISE);
    r.note = "keeps the fog precise";
    p.rules = &r, p.rule_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl, e.cfg.plugin_count = 1, e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    char want[256];
    snprintf(want, sizeof want, "rule 1 (plugin b2-note, fs %016llx) matched: keeps the fog precise",
             (unsigned long long)hash_of(&b));
    int found = 0;
    for (unsigned i = 0; i < g_nlines; i++) found |= strcmp(g_lines[i], want) == 0;
    CHECKF(found, "no line \"%s\" (%u rule lines, first \"%s\")", want, g_nlines, g_nlines ? g_lines[0] : "");
    EXPECT_EQ(v.rule_id[0], 1);
    b2_destroy(&e);
}

static void t_lib_prep_game_dir_failed(void) {   // §2.5: the per-game folder can't be made: flagged, run continues
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    char games[GFXHOST_CACHE_PATH_MAX];
    snprintf(games, sizeof games, "%s/v%u/games", e.root, GFXHOST_CACHE_FORMAT);
    FILE *f = fopen(games, "w");                       // a file where the games folder would go
    CHECK(f != NULL);
    fclose(f);
    GfxhostShaderBlob b = blob(0, GFXHOST_STAGE_VS, 0);
    unsigned warns = b2_log_count[GFXHOST_LOG_WARN];
    CHECK_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostCacheState cs = { .size = sizeof cs };
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_FROZEN);
    EXPECT(strncmp(cs.id_name, "fb-", 3) == 0);
    EXPECT_STR(cs.game_dir, "");
    EXPECT(cs.flags & GFXHOST_CACHE_F_GAME_DIR_FAILED);
    EXPECT_EQ(cs.io_errors, 1);
    char tail[GFXHOST_CACHE_ID_NAME_MAX + 16];
    snprintf(tail, sizeof tail, "/pipelines-%s.bin", cs.id_name);
    EXPECT(strlen(cs.pipeline_file) > strlen(tail) && strcmp(cs.pipeline_file + strlen(cs.pipeline_file) - strlen(tail), tail) == 0);
    EXPECT(b2_log_count[GFXHOST_LOG_WARN] > warns);
    b2_destroy(&e);
}

static void t_lib_prep_no_memory(void) {   // §0 C4 / C5: E_NO_MEMORY at any allocation of a batch leaves no trace
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    uint64_t base = b2_create_allocs(&e);
    unsigned failed = 0;
    for (uint32_t k = 0;; k++) {
        CHECK(k < 64);
        b2_fail_alloc(&e, (uint32_t)base + k);
        GfxhostInstance *inst = b2_create(&e);
        GfxhostShaderBlob b[2] = { blob(0, GFXHOST_STAGE_VS, 0), blob(1, GFXHOST_STAGE_FS, 0) };
        GfxhostResult r = gfxhost_prep_add(inst, b, 2, GFXHOST_PREP_LAST);
        GfxhostCacheState cs = { .size = sizeof cs };
        CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
        GfxhostQueueStats qs[3];
        memset(qs, 0, sizeof qs);
        CHECK_EQ(gfxhost_queue_stats(inst, qs, 3), 3);
        if (r == GFXHOST_OK) {
            EXPECT_EQ(cs.id_state, GFXHOST_ID_FROZEN);
            EXPECT_EQ(qs[2].depth, 3);                   // two translations and prewarm
            b2_destroy(&e);
            break;
        }
        CHECK_RES(r, GFXHOST_E_NO_MEMORY);
        failed++;
        EXPECT_EQ(cs.id_state, GFXHOST_ID_OPEN);
        EXPECT_EQ(cs.prewarm_state, GFXHOST_PREWARM_WAITING);
        EXPECT_EQ(qs[2].depth, 0);
        pthread_mutex_lock(&inst->lock);
        EXPECT_EQ(inst->shader_count, 0);
        pthread_mutex_unlock(&inst->lock);
        b2_destroy(&e);   // (and gfxhost_test_live: nothing leaked)
    }
    EXPECT(failed >= 10);   // 4 batch arrays, 2 copies, 2 codes, 2 jobs, the table, the sort buffer, prewarm
}

static const th_case cases[] = {
    TH_CASE(t_lib_prep_header_stage, "CONTRACTS §1.5 stage 0; (white-box)"),
    TH_CASE(t_lib_prep_filtered, "header GFXHOST_PLUGIN_WANT_FILTERED; (white-box)"),
    TH_CASE(t_lib_prep_hook_stats, "gfxhost_hook_stats; CONTRACTS §6 GFXHOST_MAX_INSERTS (white-box)"),
    TH_CASE(t_lib_prep_rule_note_logged, "CONTRACTS §1.11 r12 rule note (white-box)"),
    TH_CASE(t_lib_prep_game_dir_failed, "CONTRACTS §2.5 GFXHOST_CACHE_F_GAME_DIR_FAILED (white-box)"),
    TH_CASE(t_lib_prep_no_memory, "CONTRACTS §0 C4, C5; §1.5 (white-box)"),
};
TH_MAIN(cases)
