// B2: rule data. Ids, ownership, copy semantics, hash version and the hash-0 refusal, limits, kinds and the
// enable / generation state, plus the rules text helper.
// (B2: rules with owners); CONTRACTS §1.2 (plugin_rule_id, create's E_HASH_*),
// §1.5 (add_shader_rules, rule_state, rule kinds r5), §1.6 (rule_enable), §1.11 (rules text), §1.12, §2.4, §6,
// F6.9 (B2 parts: owners, ids, copies, hash version, hash 0), F5.9.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "gfxhost_util.h"

#include <ctype.h>

static const char g_ok_replace[] = "void main() { }\n";
static GfxhostRuleState state_of(GfxhostInstance *inst, uint32_t id) {
    GfxhostRuleState rs;
    memset(&rs, 0, sizeof rs);
    rs.size = (uint32_t)sizeof rs;
    CHECK_RES(gfxhost_rule_state(inst, id, &rs), GFXHOST_OK);
    return rs;
}

// two plugins with config rules: A has 3, B has 2
typedef struct Two {
    B2Env e;
    GfxhostPlugin a, b;
    GfxhostShaderRule ra[3], rb[2];
    const GfxhostPlugin *pl[2];
} Two;
static GfxhostInstance *two_plugins(Two *t) {
    b2_env_init(&t->e, B2_SYNC);
    b2_plugin(&t->a, "b2-rules-a");
    b2_plugin(&t->b, "b2-rules-b");
    b2_rule(&t->ra[0], GFXHOST_STAGE_VS, b2_hash(10), GFXHOST_Q_SKIP);
    b2_rule(&t->ra[1], GFXHOST_STAGE_FS, b2_hash(11), GFXHOST_Q_NO_OPT);
    b2_rule(&t->ra[2], GFXHOST_STAGE_FS, b2_hash(12), GFXHOST_Q_SKIP);
    t->ra[2].enabled = 0;
    b2_rule(&t->rb[0], GFXHOST_STAGE_VS, b2_hash(10), GFXHOST_Q_SKIP);    // same hash as A's: owned separately
    b2_rule(&t->rb[1], GFXHOST_STAGE_ANY, b2_hash(20), GFXHOST_Q_PRECISE);
    t->a.rules = t->ra;
    t->a.rule_count = 3;
    t->b.rules = t->rb;
    t->b.rule_count = 2;
    t->pl[0] = &t->a;
    t->pl[1] = &t->b;
    t->e.cfg.plugins = t->pl;
    t->e.cfg.plugin_count = 2;
    return b2_create(&t->e);
}

static void t_rule_ids_config(void) {   // CONTRACTS §1.2 plugin_rule_id; §0 (ids start at 1); F6.9
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t ids[5];
    ids[0] = gfxhost_plugin_rule_id(inst, 1, 0);
    ids[1] = gfxhost_plugin_rule_id(inst, 1, 1);
    ids[2] = gfxhost_plugin_rule_id(inst, 1, 2);
    ids[3] = gfxhost_plugin_rule_id(inst, 2, 0);
    ids[4] = gfxhost_plugin_rule_id(inst, 2, 1);
    for (int i = 0; i < 5; i++) {
        CHECKF(ids[i] != 0, "rule %d has id 0", i);
        for (int j = 0; j < i; j++) CHECKF(ids[i] != ids[j], "rules %d and %d share id %u", i, j, ids[i]);
    }
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 1, 0), ids[0]);       // stable
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 2, 1), ids[4]);
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 1, 3), 0);            // index out of range
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 2, 2), 0);
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 3, 0), 0);            // unknown plugin
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 0, 0), 0);
    b2_destroy(&t.e);
}

static void t_rule_state_config(void) {   // §1.5 rule_state, §2.4 states; GfxhostRuleState kind bits
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostRuleState s0 = state_of(inst, gfxhost_plugin_rule_id(inst, 1, 0));
    GfxhostRuleState s1 = state_of(inst, gfxhost_plugin_rule_id(inst, 1, 1));
    GfxhostRuleState s2 = state_of(inst, gfxhost_plugin_rule_id(inst, 1, 2));
    GfxhostRuleState s4 = state_of(inst, gfxhost_plugin_rule_id(inst, 2, 1));
    EXPECT_EQ(s0.enabled, 1);
    EXPECT_EQ(s2.enabled, 0);                                  // the initial state comes from the rule
    EXPECT(s0.kind & GFXHOST_RULE_DRAW_TIME);                    // SKIP: draw-time
    EXPECT(!(s0.kind & GFXHOST_RULE_TRANSLATION));
    EXPECT(s1.kind & GFXHOST_RULE_TRANSLATION);                  // NO_OPT: translation
    EXPECT(!(s1.kind & GFXHOST_RULE_DRAW_TIME));
    EXPECT(s4.kind & GFXHOST_RULE_TRANSLATION);                  // PRECISE: translation
    EXPECT(!(s0.kind & GFXHOST_RULE_REPLACE_MISMATCH));
    b2_destroy(&t.e);
}

static void t_rule_state_unknown(void) {   // §1.5 rule_state E_NOT_FOUND
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostRuleState rs = { .size = sizeof rs };
    EXPECT_RES(gfxhost_rule_state(inst, 0, &rs), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_rule_state(inst, 0xFFFFFFFFu, &rs), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_rule_state(inst, 1, NULL), GFXHOST_E_INVALID);
    b2_destroy(&t.e);
}

static void t_rule_kind_mixed(void) {   // §2.4 "rule with both draw-time and translation quirks"; header kind bits
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-kinds");
    GfxhostShaderRule r[3];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(30), GFXHOST_Q_SKIP | GFXHOST_Q_NO_OPT);
    b2_rule(&r[1], GFXHOST_STAGE_FS, b2_hash(31), 0);
    r[1].variant = 1;                                          // variant bits: translation
    b2_rule(&r[2], GFXHOST_STAGE_FS, b2_hash(32), 0);
    r[2].replace = "void main() { }\n";                         // a replacement: translation
    r[2].replace_len = (uint32_t)strlen(r[2].replace);
    p.rules = r;
    p.rule_count = 3;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostRuleState s0 = state_of(inst, gfxhost_plugin_rule_id(inst, 1, 0));
    GfxhostRuleState s1 = state_of(inst, gfxhost_plugin_rule_id(inst, 1, 1));
    GfxhostRuleState s2 = state_of(inst, gfxhost_plugin_rule_id(inst, 1, 2));
    EXPECT((s0.kind & (GFXHOST_RULE_DRAW_TIME | GFXHOST_RULE_TRANSLATION)) ==
           (GFXHOST_RULE_DRAW_TIME | GFXHOST_RULE_TRANSLATION));
    EXPECT(s1.kind & GFXHOST_RULE_TRANSLATION);
    EXPECT(s2.kind & GFXHOST_RULE_TRANSLATION);
    b2_destroy(&e);
}

static void t_rule_kind_hook_and_build_policy(void) {   // §1.5 r5 rule kinds; header GFXHOST_RULE_* r5
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-kinds-r5");
    GfxhostShaderRule r[5];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(40), GFXHOST_Q_HOOK);
    b2_rule(&r[1], GFXHOST_STAGE_FS, b2_hash(41), GFXHOST_Q_ASYNC_ONLY);
    b2_rule(&r[2], GFXHOST_STAGE_FS, b2_hash(42), GFXHOST_Q_BLOCKING);
    b2_rule(&r[3], GFXHOST_STAGE_FS, b2_hash(43), 0);           // no quirks, replacement or variant: accepted
    b2_rule(&r[4], GFXHOST_STAGE_FS, b2_hash(44), 1u << 28);    // only an unknown quirk bit (ignored, §0)
    p.rules = r;
    p.rule_count = 5;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    const uint32_t both = GFXHOST_RULE_DRAW_TIME | GFXHOST_RULE_TRANSLATION;
    EXPECT_EQ(state_of(inst, gfxhost_plugin_rule_id(inst, 1, 0)).kind & both, both);    // HOOK: both bits
    EXPECT_EQ(state_of(inst, gfxhost_plugin_rule_id(inst, 1, 1)).kind & both, GFXHOST_RULE_DRAW_TIME);
    EXPECT_EQ(state_of(inst, gfxhost_plugin_rule_id(inst, 1, 2)).kind & both, GFXHOST_RULE_DRAW_TIME);
    EXPECT_EQ(state_of(inst, gfxhost_plugin_rule_id(inst, 1, 3)).kind & both, 0);
    EXPECT_EQ(state_of(inst, gfxhost_plugin_rule_id(inst, 1, 4)).kind & both, 0);
    b2_destroy(&e);
}

// ---- gfxhost_add_shader_rules

static void t_add_rules_ids(void) {   // §1.5: ids *first_id_out .. + n - 1; distinct from config ids
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r[3];
    for (uint32_t i = 0; i < 3; i++) b2_rule(&r[i], GFXHOST_STAGE_FS, b2_hash(100 + i), GFXHOST_Q_SKIP);
    r[1].enabled = 0;
    uint32_t first = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, r, 3, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    CHECK(first != 0);
    for (uint32_t i = 0; i < 3; i++) {
        GfxhostRuleState s = state_of(inst, first + i);
        EXPECT_EQ(s.enabled, r[i].enabled);
        EXPECT(s.kind & GFXHOST_RULE_DRAW_TIME);
        for (uint32_t k = 0; k < 3; k++) EXPECT(first + i != gfxhost_plugin_rule_id(inst, 1, k));
        for (uint32_t k = 0; k < 2; k++) EXPECT(first + i != gfxhost_plugin_rule_id(inst, 2, k));
    }
    uint32_t second = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 2, r, 2, GFXHOST_HASH_V1, &second), GFXHOST_OK);
    CHECK(second != 0);
    EXPECT(second + 1 < first || second > first + 2);          // the two batches' ids don't overlap
    b2_destroy(&t.e);
}

static void t_add_rules_unknown_plugin(void) {   // §1.5 E_NOT_FOUND
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(200), GFXHOST_Q_SKIP);
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 3, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 0, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_NOT_FOUND);
    b2_destroy(&t.e);
}

static void t_add_rules_no_plugins(void) {   // §1.5 E_NOT_FOUND: rules belong to a plugin (F6.9)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(201), GFXHOST_Q_SKIP);
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_NOT_FOUND);
    b2_destroy(&e);
}

static void t_add_rules_hash_version(void) {   // §1.5 E_HASH_VERSION; F6.3 (an unknown version is refused)
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(210), GFXHOST_Q_SKIP);
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, 0, &first), GFXHOST_E_HASH_VERSION);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1 + 100, &first), GFXHOST_E_HASH_VERSION);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_OK);   // V1 stays computable
    b2_destroy(&t.e);
}

static void t_add_rules_hash_zero(void) {   // §1.5 E_HASH_ZERO; F6.3 (hash 0 is invalid);
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r[3];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(220), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_FS, 0, GFXHOST_Q_SKIP);
    b2_rule(&r[2], GFXHOST_STAGE_FS, b2_hash(222), GFXHOST_Q_SKIP);
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r, 3, GFXHOST_HASH_V1, &first), GFXHOST_E_HASH_ZERO);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r[1], 1, GFXHOST_HASH_V1, &first), GFXHOST_E_HASH_ZERO);
    CHECK(b2_err_len(inst) > 0);
    b2_destroy(&t.e);
}

static void t_add_rules_glsl_abi(void) {   // §1.5: E_GLSL_ABI, checked at add time; F6.15
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(230), 0);
    r.replace = "#version 450\nvoid main() { }\n";
    r.replace_len = (uint32_t)strlen(r.replace);
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_GLSL_ABI);
    r.replace = "void main() { double b2d = 1.0; }\n";
    r.replace_len = (uint32_t)strlen(r.replace);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_GLSL_ABI);
    // the message names the plugin, the rule (its index in the batch) and the construct (§1.2, §1.5, §0 r5)
    GfxhostShaderRule two[2];
    b2_rule(&two[0], GFXHOST_STAGE_FS, b2_hash(231), 0);
    two[0].replace = g_ok_replace;
    two[0].replace_len = (uint32_t)strlen(g_ok_replace);
    two[1] = r;
    two[1].replace = "void main() { float b2v = subgroupAdd(1.0); }\n";
    two[1].replace_len = (uint32_t)strlen(two[1].replace);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, two, 2, GFXHOST_HASH_V1, &first), GFXHOST_E_GLSL_ABI);
    const char *err = b2_err_text(inst);
    EXPECT(strncmp(err, "gfxhost_add_shader_rules: GFXHOST_E_GLSL_ABI", 40) == 0);
    CHECKF(strstr(err, "b2-rules-a") && strstr(err, "rule 1") && strstr(err, "subgroup"),
           "last_error \"%s\" must name the plugin, rule 1 and the construct", err);
    GfxhostRuleState rs = { .size = sizeof rs };
    EXPECT_RES(gfxhost_rule_state(inst, 6, &rs), GFXHOST_E_NOT_FOUND);   // all or nothing: rule 0 wasn't added
    b2_destroy(&t.e);
}

static void t_add_rules_invalid(void) {   // C1: element size, NULL rules with n > 0
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r[2];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(240), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_FS, b2_hash(241), GFXHOST_Q_SKIP);
    r[1].size = (uint32_t)sizeof r[1] - 8;
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r, 2, GFXHOST_HASH_V1, &first), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, NULL, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_INVALID);
    b2_destroy(&t.e);
}

static void t_add_rules_empty_batch(void) {   // §1.5 r5: n 0 with rules NULL: OK, nothing added, *first_id_out 0
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t first = 77;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, NULL, 0, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    EXPECT_EQ(first, 0);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, NULL, 0, GFXHOST_HASH_V1, NULL), GFXHOST_OK);
    // first_id_out may be NULL with rules too
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(260), GFXHOST_Q_SKIP);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, NULL), GFXHOST_OK);
    b2_destroy(&t.e);
}

// C4, C5: add_shader_rules and add_variants allocate (§1.5). Each host allocation the call makes fails once in turn
// (GFXHOST_FAULT_ALLOC, from the first one after create on, §4); a failed call adds nothing, and the same call made
// again (the fault has fired) succeeds.
static GfxhostInstance *oom_after_create(B2Env *e, GfxhostPlugin *p, const GfxhostPlugin **pl, uint32_t j) {
    b2_env_init(e, B2_SYNC);
    b2_plugin(p, "b2-rules-no-memory");
    pl[0] = p;
    e->cfg.plugins = pl;
    e->cfg.plugin_count = 1;
    uint64_t n = b2_create_allocs(e);
    b2_fail_alloc(e, (uint32_t)(n + j));
    return b2_create(e);
}
static void t_add_rules_no_memory(void) {   // C4, C5; §1.5 add_shader_rules allocates, all or nothing; §4
    static const char rep[] = "void main() {}\n";
    GfxhostShaderRule r[3];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(900), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_FS, b2_hash(901), 0);
    b2_rule(&r[2], GFXHOST_STAGE_VS, b2_hash(902), 0);
    r[1].replace = r[2].replace = rep;
    r[1].replace_len = r[2].replace_len = (uint32_t)strlen(rep);
    unsigned failures = 0;
    int added = 0;
    for (uint32_t j = 0; j < 64 && !added; j++) {
        B2Env e;
        GfxhostPlugin p;
        const GfxhostPlugin *pl[1];
        GfxhostInstance *inst = oom_after_create(&e, &p, pl, j);
        uint32_t first = 77;
        uint64_t live = b2_live_allocs();
        GfxhostResult res = gfxhost_add_shader_rules(inst, 1, r, 3, GFXHOST_HASH_V1, &first);
        if (res == GFXHOST_OK) {
            added = 1;
        } else {
            CHECKF(res == GFXHOST_E_NO_MEMORY, "allocation %u: %s", j, b2_code_name(res));
            CHECKF(b2_live_allocs() == live, "allocation %u: the failed call left %lld host allocations (C5)", j,
                   (long long)(b2_live_allocs() - live));
            CHECKF(strncmp(b2_err_text(inst), "gfxhost_add_shader_rules: GFXHOST_E_NO_MEMORY", 41) == 0, "last_error \"%s\"",
                   b2_err_text(inst));
            GfxhostRuleState rs;
            memset(&rs, 0, sizeof rs);
            rs.size = (uint32_t)sizeof rs;
            CHECKF(gfxhost_rule_state(inst, 1, &rs) == GFXHOST_E_NOT_FOUND, "allocation %u: a failed call added a rule", j);
            failures++;
            first = 77;
            CHECK_RES(gfxhost_add_shader_rules(inst, 1, r, 3, GFXHOST_HASH_V1, &first), GFXHOST_OK);
        }
        CHECK_EQ(first, 1);
        b2_destroy(&e);
    }
    CHECK(added);
    // a batch of three rules, two of them with replacements, is copied in at least three allocations
    CHECKF(failures >= 3, "only %u of add_shader_rules' allocations can fail (GFXHOST_FAULT_ALLOC must reach them)",
           failures);
}
static void t_add_variants_no_memory(void) {   // C4, C5; §1.5 add_variants allocates, all or nothing; §4
    static const char text[] = "# b2 variants\n";
    unsigned failures = 0;
    int added = 0;
    for (uint32_t j = 0; j < 16 && !added; j++) {
        B2Env e;
        GfxhostPlugin p;
        const GfxhostPlugin *pl[1];
        GfxhostInstance *inst = oom_after_create(&e, &p, pl, j);
        uint64_t live = b2_live_allocs();
        GfxhostResult res = gfxhost_add_variants(inst, 1, text, strlen(text), GFXHOST_VARIANTS_FMT_V1);
        if (res == GFXHOST_OK) {
            added = 1;
        } else {
            CHECKF(res == GFXHOST_E_NO_MEMORY, "allocation %u: %s", j, b2_code_name(res));
            CHECKF(b2_live_allocs() == live, "allocation %u: the failed call left %lld host allocations (C5)", j,
                   (long long)(b2_live_allocs() - live));
            failures++;
            CHECK_RES(gfxhost_add_variants(inst, 1, text, strlen(text), GFXHOST_VARIANTS_FMT_V1), GFXHOST_OK);
        }
        b2_destroy(&e);
    }
    CHECK(added);
    CHECKF(failures >= 1, "add_variants' copy can't fail (GFXHOST_FAULT_ALLOC must reach it)");
}

// §0 precedence: C1 E_INVALID comes before E_NOT_FOUND. A rule with replace_len and replace NULL is C1 (a nonzero
// count with a NULL array), so an unknown plugin with such a rule is E_INVALID.
// Variant text (GFXHOST_VARIANTS_FMT_V1: "G vs=<hex> fs=<hex>" / "C cs=<hex> l=<n>" records, # comments). §1.5
// add_variants: E_NOT_FOUND (plugin), E_UNSUPPORTED (format), E_LIMIT, then content: any malformed line rejects
// the whole text with its line number in last_error. At create a plugin's seed is checked the same way (§1.2: a
// variants_format the library doesn't know is E_UNSUPPORTED, a malformed seed E_INVALID).
static const char g_variants_ok[] = "# b2 seed\nG vs=1a2b fs=3c4d\n\nC cs=5e l=64\n";
static void t_add_variants_validation(void) {   // §1.5 add_variants results, §0 precedence; C5
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    CHECK_RES(gfxhost_add_variants(inst, 1, g_variants_ok, strlen(g_variants_ok), GFXHOST_VARIANTS_FMT_V1), GFXHOST_OK);
    static const struct { const char *text; const char *line; } bad[] = {
        { "G vs=1a2b fs=3c4d\nX vs=1 fs=2\n", "2" },              // not a G / C record
        { "G vs=1a2b\n", "1" },                                    // no fs=
        { "# c\nG vs=0 fs=3\n", "2" },                             // hash 0
        { "C cs=5e\n", "1" },                                      // no l=
        { "G vs=zz fs=1\n", "1" },                                 // not hex
        { "\n\n\n\n\n\n\n\n\n\n\nGvs=1 fs=2\n", "12" },
    };
    for (int i = 0; i < 6; i++) {
        uint64_t live = b2_live_allocs();
        GfxhostResult r = gfxhost_add_variants(inst, 1, bad[i].text, strlen(bad[i].text), GFXHOST_VARIANTS_FMT_V1);
        CHECKF(r == GFXHOST_E_INVALID, "\"%s\": %s", bad[i].text, b2_code_name(r));
        char tok[32];
        snprintf(tok, sizeof tok, "line %s", bad[i].line);
        const char *at = strstr(b2_err_text(inst), tok);
        CHECKF(at && !isdigit((unsigned char)at[strlen(tok)]), "\"%s\": last_error \"%s\" lacks \"%s\"", bad[i].text,
               b2_err_text(inst), tok);
        EXPECT_EQ(b2_live_allocs(), live);                    // C5: nothing kept
    }
    // precedence (§0): an unknown plugin before an unknown format before the size before the content
    static const char junk[] = "junk\n";
    EXPECT_RES(gfxhost_add_variants(inst, 9, junk, 5, 77), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_add_variants(inst, 1, junk, 5, 77), GFXHOST_E_UNSUPPORTED);
    EXPECT_RES(gfxhost_add_variants(inst, 1, junk, 5, GFXHOST_VARIANTS_FMT_V1), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_add_variants(inst, 1, NULL, 5, GFXHOST_VARIANTS_FMT_V1), GFXHOST_E_INVALID);   // C1
    EXPECT_RES(gfxhost_add_variants(inst, 1, NULL, 0, GFXHOST_VARIANTS_FMT_V1), GFXHOST_OK);           // empty text
    b2_destroy(&t.e);
}
static void variants_create_case(const char *text, uint32_t format, GfxhostResult want, const char *line) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-seed");
    p.variants = text;
    p.variants_len = strlen(text);
    p.variants_format = format;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    if (want == GFXHOST_OK) b2_create(&e);
    else {
        b2_create_fails(&e, want);
        EXPECT(strstr(b2_err_text(NULL), "b2-seed") != NULL);
        if (line) {
            char tok[32];
            snprintf(tok, sizeof tok, "line %s", line);
            const char *at = strstr(b2_err_text(NULL), tok);
            CHECKF(at && !isdigit((unsigned char)at[strlen(tok)]), "last_error \"%s\" lacks \"%s\"", b2_err_text(NULL), tok);
        }
        EXPECT_EQ(b2_tree_count(e.root), 0);
    }
    b2_destroy(&e);
}
static void t_config_variants_validation(void) {   // §1.2 E_UNSUPPORTED (format), E_INVALID (seed); §1.5
    variants_create_case(g_variants_ok, GFXHOST_VARIANTS_FMT_V1, GFXHOST_OK, NULL);
    variants_create_case("G vs=1 fs=2\nbad line\n", GFXHOST_VARIANTS_FMT_V1, GFXHOST_E_INVALID, "2");
    variants_create_case(g_variants_ok, GFXHOST_VARIANTS_FMT_V1 + 1, GFXHOST_E_UNSUPPORTED, NULL);
    variants_create_case(g_variants_ok, 0, GFXHOST_E_UNSUPPORTED, NULL);
    variants_create_case("bad line\n", 0, GFXHOST_E_UNSUPPORTED, NULL);   // §0: E_UNSUPPORTED before content
}

static void t_add_rules_c1_before_not_found(void) {   // CONTRACTS §0 precedence, C1; §1.5
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(950), 0);
    r.replace = NULL;
    r.replace_len = 5;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 99, &r, 1, GFXHOST_HASH_V1, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, NULL), GFXHOST_E_INVALID);
    b2_destroy(&t.e);
}

static void t_add_rules_unknown_stage(void) {   // §1.5 r5 E_INVALID: an unknown stage (GFXHOST_STAGE_ANY is valid); C5
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule r[2];
    b2_rule(&r[0], GFXHOST_STAGE_ANY, b2_hash(270), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_CS + 1, b2_hash(271), GFXHOST_Q_SKIP);
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r, 2, GFXHOST_HASH_V1, &first), GFXHOST_E_INVALID);
    r[1].stage = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r, 2, GFXHOST_HASH_V1, &first), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r, 1, GFXHOST_HASH_V1, &first), GFXHOST_OK);   // ANY alone
    b2_destroy(&t.e);
}

static void t_config_rules_unknown_stage(void) {   // §0 r5 unknown selector values: E_INVALID where no code is given
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-stage");
    GfxhostShaderRule r;
    b2_rule(&r, 99, b2_hash(280), GFXHOST_Q_SKIP);
    p.rules = &r;
    p.rule_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

static void t_add_rules_copied(void) {   // §1.5 "copied at the call"; ABI rule 7; F6.9
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    GfxhostShaderRule *r = calloc(2, sizeof *r);
    char *text = strdup("void main() { }\n");
    CHECK(r && text);
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(250), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_FS, b2_hash(251), 0);
    r[1].replace = text;
    r[1].replace_len = (uint32_t)strlen(text);
    r[1].enabled = 0;
    uint32_t first = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, r, 2, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    memset(text, '#', strlen(text));      // the caller reuses its memory
    memset(r, 0xA5, 2 * sizeof *r);
    free(text);
    free(r);
    GfxhostRuleState s0 = state_of(inst, first), s1 = state_of(inst, first + 1);
    EXPECT_EQ(s0.enabled, 1);
    EXPECT_EQ(s1.enabled, 0);
    EXPECT(s0.kind & GFXHOST_RULE_DRAW_TIME);
    EXPECT(s1.kind & GFXHOST_RULE_TRANSLATION);
    b2_destroy(&t.e);
}

static void t_config_rules_copied(void) {   // §1.2 Post: every config array has been copied; N4.5; F6.9
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin *p = calloc(1, sizeof *p);
    GfxhostShaderRule *r = calloc(2, sizeof *r);
    const GfxhostPlugin **pl = calloc(1, sizeof *pl);
    char *name = strdup("b2-copied");
    CHECK(p && r && pl && name);
    b2_plugin(p, name);
    b2_rule(&r[0], GFXHOST_STAGE_VS, b2_hash(260), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_FS, b2_hash(261), GFXHOST_Q_NO_OPT);
    r[1].enabled = 0;
    p->rules = r;
    p->rule_count = 2;
    pl[0] = p;
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    uint32_t id0 = gfxhost_plugin_rule_id(inst, 1, 0), id1 = gfxhost_plugin_rule_id(inst, 1, 1);
    memset(r, 0x5A, 2 * sizeof *r);
    memset(p, 0x5A, sizeof *p);
    memset(name, 'x', strlen(name));
    free(r);
    free(p);
    free(name);
    free(pl);
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 1, 0), id0);
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 1, 1), id1);
    GfxhostRuleState s0 = state_of(inst, id0), s1 = state_of(inst, id1);
    EXPECT_EQ(s0.enabled, 1);
    EXPECT_EQ(s1.enabled, 0);
    // the plugin's name was copied too: an error that names the plugin (§0 r5: a test may match it) still says
    // "b2-copied", though the caller's string is gone
    GfxhostShaderRule z;
    b2_rule(&z, GFXHOST_STAGE_FS, 0, 0);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &z, 1, GFXHOST_HASH_V1, NULL), GFXHOST_E_HASH_ZERO);
    CHECKF(strstr(b2_err_text(inst), "b2-copied") != NULL, "last_error \"%s\" lost the plugin's name (not copied?)",
           b2_err_text(inst));
    b2_destroy(&e);
}

static void config_rule_fails(uint32_t hash_version, uint64_t hash, const char *replace, GfxhostResult want) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-config-rules");
    GfxhostShaderRule r[2];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(270), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_FS, hash, GFXHOST_Q_SKIP);
    if (replace) {
        r[1].replace = replace;
        r[1].replace_len = (uint32_t)strlen(replace);
    }
    p.rules = r;
    p.rule_count = 2;
    p.hash_version = hash_version;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    b2_create_fails(&e, want);
    CHECK_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}
static void t_config_rules_hash_zero(void) {   // §1.2 E_HASH_ZERO in config rules; F6.3
    config_rule_fails(GFXHOST_HASH_V1, 0, NULL, GFXHOST_E_HASH_ZERO);
}
static void t_config_rules_hash_version(void) {   // §1.2 E_HASH_VERSION in config rules; F6.3
    config_rule_fails(GFXHOST_HASH_V1 + 100, b2_hash(271), NULL, GFXHOST_E_HASH_VERSION);
}
static void t_config_rules_glsl_abi(void) {   // §1.2 E_GLSL_ABI: a config rule replacement outside the ABI
    config_rule_fails(GFXHOST_HASH_V1, b2_hash(272), "#extension GL_EXT_b2 : require\nvoid main() { }\n",
                      GFXHOST_E_GLSL_ABI);
    // config_rule_fails puts it in rule 1: last_error names the plugin, the rule index and the construct (§1.2)
    const char *err = b2_err_text(NULL);
    CHECKF(strstr(err, "b2-config-rules") && strstr(err, "rule 1") && strstr(err, "#extension"),
           "last_error \"%s\" must name the plugin, rule 1 and the construct", err);
}

static void t_hash_v1_after_v2(void) {   // F6.3 "a V1 list after V2 exists"
    TH_SKIP("V2: F6.3: only GFXHOST_HASH_V1 exists; the check needs a V2 (later)");
}

// ---- limits (CONTRACTS §6: GFXHOST_MAX_RULES per instance, config + added)

static GfxhostShaderRule *many_rules(uint32_t n, uint32_t salt) {
    GfxhostShaderRule *r = malloc((size_t)n * sizeof *r);
    CHECK(r != NULL);
    for (uint32_t i = 0; i < n; i++) b2_rule(&r[i], GFXHOST_STAGE_FS, b2_hash(salt + i), GFXHOST_Q_SKIP);
    return r;
}

static void t_add_rules_limit(void) {   // §6 GFXHOST_MAX_RULES, E_LIMIT from add_shader_rules; §1.5 Pre
    Two t;
    GfxhostInstance *inst = two_plugins(&t);        // 5 config rules
    uint32_t room = GFXHOST_MAX_RULES - 5;
    GfxhostShaderRule *r = many_rules(room + 1, 1000);
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r, room + 1, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, r, room, GFXHOST_HASH_V1, &first), GFXHOST_OK);   // exactly at the limit
    EXPECT_RES(gfxhost_add_shader_rules(inst, 2, &r[room], 1, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    free(r);
    b2_destroy(&t.e);
}

static void t_add_rules_all_or_nothing(void) {   // §0 r8 precedence example: one slot left, a hash-0 rule -> E_LIMIT
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t room = GFXHOST_MAX_RULES - 5;
    GfxhostShaderRule *r = many_rules(room, 500000);
    uint32_t first = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, r, room - 1, GFXHOST_HASH_V1, &first), GFXHOST_OK);   // one slot left
    GfxhostShaderRule bad[2];
    b2_rule(&bad[0], GFXHOST_STAGE_FS, b2_hash(900000), GFXHOST_Q_SKIP);
    b2_rule(&bad[1], GFXHOST_STAGE_FS, 0, GFXHOST_Q_SKIP);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, bad, 2, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);   // not E_HASH_ZERO
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, bad, 1, GFXHOST_HASH_V1, &first), GFXHOST_OK);   // the slot is still free
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r[room - 1], 1, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    free(r);
    b2_destroy(&t.e);
}
static void t_add_rules_all_or_nothing_content(void) {   // §1.5 all or nothing (C5); §0 r8: "makes the bad batch fit"
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t room = GFXHOST_MAX_RULES - 5;
    GfxhostShaderRule *r = many_rules(room + 1, 600000);
    uint32_t first = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, r, room - 2, GFXHOST_HASH_V1, &first), GFXHOST_OK);   // two slots left
    GfxhostShaderRule bad[2];
    b2_rule(&bad[0], GFXHOST_STAGE_FS, b2_hash(900000), GFXHOST_Q_SKIP);
    b2_rule(&bad[1], GFXHOST_STAGE_FS, 0, GFXHOST_Q_SKIP);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, bad, 2, GFXHOST_HASH_V1, &first), GFXHOST_E_HASH_ZERO);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r[room - 2], 2, GFXHOST_HASH_V1, &first), GFXHOST_OK);   // both still free
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r[room], 1, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    free(r);
    b2_destroy(&t.e);
}

// ---- GFXHOST_MAX_GLSL_BYTES (r8): all snippets and replacements of an instance together, 64 MiB.
// Built from one 64 KiB replacement text shared by every rule: 1,024 maximal pieces are exactly the limit.
#define GLSL_PIECES (GFXHOST_MAX_GLSL_BYTES / GFXHOST_MAX_SNIPPET_BYTES)
static const char g_short_replace[] = "void main() { }\n";   // 16 bytes
static char *max_replace(void) {
    char *t = malloc(GFXHOST_MAX_SNIPPET_BYTES + 1);
    CHECK(t != NULL);
    memset(t, ' ', GFXHOST_MAX_SNIPPET_BYTES);
    memcpy(t, "void main() { }\n//", 18);                 // the rest is a comment
    t[GFXHOST_MAX_SNIPPET_BYTES] = 0;
    return t;
}
static char *max_snippet(void) {
    char *t = malloc(GFXHOST_MAX_SNIPPET_BYTES + 1);
    CHECK(t != NULL);
    memset(t, ' ', GFXHOST_MAX_SNIPPET_BYTES);              // whitespace, then "{ }": a valid INSERT (t_limit_snippet_bytes)
    memcpy(t + GFXHOST_MAX_SNIPPET_BYTES - 3, "{ }", 3);
    t[GFXHOST_MAX_SNIPPET_BYTES] = 0;
    return t;
}
static GfxhostShaderRule *replace_rules(uint32_t n, uint32_t salt, const char *text, uint32_t len) {
    GfxhostShaderRule *r = many_rules(n, salt);
    for (uint32_t i = 0; i < n; i++) {
        b2_rule(&r[i], GFXHOST_STAGE_FS, b2_hash(salt + i), 0);
        r[i].replace = text;
        r[i].replace_len = len;
    }
    return r;
}
static void glsl_snippet(GfxhostSnippet *sn, const char *text) {
    memset(sn, 0, sizeof *sn);
    sn->size = (uint32_t)sizeof *sn;
    sn->kind = GFXHOST_SNIP_INSERT;
    sn->glsl = text;
    sn->len = GFXHOST_MAX_SNIPPET_BYTES;
}
static void t_config_glsl_total(void) {   // §6 r8 GFXHOST_MAX_GLSL_BYTES at create: snippets + replacements, all plugins
    EXPECT_EQ(GFXHOST_MAX_GLSL_BYTES, 64u << 20);
    char *rep = max_replace(), *snip = max_snippet();
    GfxhostSnippet sn;
    glsl_snippet(&sn, snip);
    uint32_t half = GLSL_PIECES / 2;
    GfxhostShaderRule *ra = replace_rules(half - 1, 3000000, rep, GFXHOST_MAX_SNIPPET_BYTES);
    GfxhostShaderRule *rb = replace_rules(half + 1, 3100000, rep, GFXHOST_MAX_SNIPPET_BYTES);
    rb[half].replace = g_short_replace;                   // the extra piece, 16 bytes over
    rb[half].replace_len = (uint32_t)strlen(g_short_replace);
    GfxhostPlugin a, b;
    b2_plugin(&a, "b2-glsl-a");
    b2_plugin(&b, "b2-glsl-b");
    a.snippets = &sn;
    a.snippet_count = 1;
    a.rules = ra;
    a.rule_count = half - 1;                              // 1 snippet + 511 replacements
    b.rules = rb;
    b.rule_count = half;                                  // + 512 replacements: exactly 64 MiB
    const GfxhostPlugin *pl[2] = { &a, &b };
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    b.rule_count = half + 1;                              // 16 bytes over
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
    // the same 16 bytes over, but from an effect module's plugin (§6: every snippet and replacement of the
    // config, plugins and effect modules alike)
    b.rule_count = half;                                  // exactly 64 MiB again
    GfxhostPlugin m;
    b2_plugin(&m, "b2-glsl-effect");
    GfxhostSnippet msn;
    glsl_snippet(&msn, g_short_replace);
    msn.len = (uint32_t)strlen(g_short_replace);          // 16 bytes
    m.snippets = &msn;
    m.snippet_count = 1;
    GfxhostEffectModule mod = { .size = sizeof mod, .api = 1, .name = "b2-glsl-module", .plugin = &m };
    const GfxhostEffectModule *mods[1] = { &mod };
    b2_env_init(&e, B2_SYNC);
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    e.cfg.effects = mods;
    e.cfg.effect_count = 1;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);                             // the module alone, with the plugins under the cap
    a.rule_count = half - 2;
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    e.cfg.effects = mods;
    e.cfg.effect_count = 1;
    b2_create(&e);
    b2_destroy(&e);
    free(ra); free(rb); free(rep); free(snip);
}
static void t_add_rules_glsl_total(void) {   // §1.5 r8 add_shader_rules E_LIMIT on the total GLSL, all or nothing
    char *rep = max_replace(), *snip = max_snippet();
    GfxhostSnippet sn;
    glsl_snippet(&sn, snip);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-glsl-add");
    p.snippets = &sn;                                     // the config's snippet counts toward the total
    p.snippet_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    uint32_t big = GLSL_PIECES - 1 - 23;                  // 1,000 maximal replacements
    GfxhostShaderRule *r = replace_rules(big + 23 + 23, 4000000, rep, GFXHOST_MAX_SNIPPET_BYTES);
    GfxhostShaderRule *batch = replace_rules(24, 4100000, rep, GFXHOST_MAX_SNIPPET_BYTES);
    batch[23].replace = g_short_replace;
    batch[23].replace_len = (uint32_t)strlen(g_short_replace);
    GfxhostShaderRule *small = replace_rules(1, 4200000, g_short_replace, (uint32_t)strlen(g_short_replace));
    uint32_t first = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, r, big, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    // 23 maximal + 16 bytes crosses the limit by 16 bytes: refused whole
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, batch, 24, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    // nothing of it was kept: 23 maximal still fit, exactly to the limit
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r + big, 23, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, small, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r + big + 23, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    // rules without GLSL still fit (the count limit is far away)
    GfxhostShaderRule plain;
    b2_rule(&plain, GFXHOST_STAGE_FS, b2_hash(4300000), GFXHOST_Q_SKIP);
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &plain, 1, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    b2_destroy(&e);
    free(r); free(batch); free(small); free(rep); free(snip);
}

static void t_config_rules_limit(void) {   // §6 GFXHOST_MAX_RULES at create (E_LIMIT)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin a, b;
    b2_plugin(&a, "b2-many-a");
    b2_plugin(&b, "b2-many-b");
    GfxhostShaderRule *r = many_rules(GFXHOST_MAX_RULES + 1, 2000000);
    a.rules = r;
    a.rule_count = GFXHOST_MAX_RULES / 2;
    b.rules = r + GFXHOST_MAX_RULES / 2;
    b.rule_count = GFXHOST_MAX_RULES / 2 + 1;           // one over, split over two plugins
    const GfxhostPlugin *pl[2] = { &a, &b };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b.rule_count = GFXHOST_MAX_RULES / 2;               // exactly the limit
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    free(r);
    b2_destroy(&e);
}

static void t_add_rules_replacement_too_long(void) {   // §6 bytes per replacement 65,536 (E_LIMIT)
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    char *text = malloc(GFXHOST_MAX_SNIPPET_BYTES + 2);
    CHECK(text != NULL);
    memset(text, ' ', GFXHOST_MAX_SNIPPET_BYTES + 1);
    memcpy(text, "void main() { }\n//", 18);
    text[GFXHOST_MAX_SNIPPET_BYTES + 1] = 0;
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(280), 0);
    r.replace = text;
    r.replace_len = GFXHOST_MAX_SNIPPET_BYTES + 1;
    uint32_t first = 0;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_E_LIMIT);
    r.replace_len = GFXHOST_MAX_SNIPPET_BYTES;
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    free(text);
    b2_destroy(&t.e);
}

// ---- rule_enable (plain setter), generations, ownership, reset

static void t_rule_enable_generation(void) {   // §1.6 rule_enable, §2.4 "enable with the current value"; F6.15
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t id = gfxhost_plugin_rule_id(inst, 1, 0);         // draw-time, enabled
    GfxhostRuleState s = state_of(inst, id);
    uint64_t g0 = s.generation, a0 = s.applied_generation, sr0 = s.applied_serial;
    EXPECT_EQ(a0, g0);                                       // APPLIED from create (§2.4 States)
    CHECK_RES(gfxhost_rule_enable(inst, id, 1), GFXHOST_OK);     // same state: OK, no bump
    s = state_of(inst, id);
    EXPECT_EQ(s.generation, g0);
    EXPECT_EQ(s.enabled, 1);
    CHECK_RES(gfxhost_rule_enable(inst, id, 0), GFXHOST_OK);
    s = state_of(inst, id);
    EXPECT_EQ(s.generation, g0 + 1);
    EXPECT_EQ(s.enabled, 0);
    // A plain setter takes effect at the next recorded present (§1.6, header "the applied generation catches up";
    // §2.4 notes "applies at the next recorded present; applied_serial = that present"). With no present in B2,
    // applied_generation and applied_serial stay. (§2.4's To column says "APPLIED, gen+1", which by its own States
    // line would need applied_generation == generation now: an open wording point.)
    EXPECT_EQ(s.applied_generation, a0);
    EXPECT_EQ(s.applied_serial, sr0);
    EXPECT_EQ(s.pending, 0);                                 // a draw-time rule builds nothing
    CHECK_RES(gfxhost_rule_enable(inst, id, 1), GFXHOST_OK);
    s = state_of(inst, id);
    EXPECT_EQ(s.generation, g0 + 2);
    EXPECT_EQ(s.enabled, 1);
    b2_destroy(&t.e);
}

static void t_rule_enable_translation_rule(void) {   // §2.4: translation rule plain enable -> gen+1
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t id = gfxhost_plugin_rule_id(inst, 1, 1);         // NO_OPT
    GfxhostRuleState s = state_of(inst, id);
    uint64_t g0 = s.generation;
    CHECK_RES(gfxhost_rule_enable(inst, id, 0), GFXHOST_OK);
    s = state_of(inst, id);
    EXPECT_EQ(s.generation, g0 + 1);
    EXPECT_EQ(s.enabled, 0);
    EXPECT_EQ(s.pending, 0);                                 // no live shader matches its synthetic hash
    EXPECT(s.applied_generation != s.generation);           // §1.12: PENDING with pending 0 until a present (B3)
    b2_destroy(&t.e);
}

static void t_rule_enable_unknown(void) {   // §1.6 rule_enable E_NOT_FOUND
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    EXPECT_RES(gfxhost_rule_enable(inst, 0, 1), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_rule_enable(inst, 0xFFFFFFF0u, 0), GFXHOST_E_NOT_FOUND);
    b2_destroy(&t.e);
}

static void t_rule_enable_any_plugins_rule(void) {   // §1.6: the port may toggle any plugin's rule; F6.9 owners
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t ida = gfxhost_plugin_rule_id(inst, 1, 0), idb = gfxhost_plugin_rule_id(inst, 2, 0);   // same hash
    CHECK_RES(gfxhost_rule_enable(inst, idb, 0), GFXHOST_OK);
    EXPECT_EQ(state_of(inst, idb).enabled, 0);
    EXPECT_EQ(state_of(inst, ida).enabled, 1);                // A's rule for the same hash is separate
    b2_destroy(&t.e);
}

static void t_rules_survive_reset(void) {   // §1.2 reset Post (rules stay), §2.4 "gfxhost_reset: unchanged"
    Two t;
    GfxhostInstance *inst = two_plugins(&t);
    uint32_t id = gfxhost_plugin_rule_id(inst, 1, 0);
    CHECK_RES(gfxhost_rule_enable(inst, id, 0), GFXHOST_OK);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(300), GFXHOST_Q_SKIP);
    uint32_t added = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 2, &r, 1, GFXHOST_HASH_V1, &added), GFXHOST_OK);
    GfxhostRuleState before = state_of(inst, id);
    gfxhost_reset(inst);
    EXPECT_EQ(gfxhost_plugin_rule_id(inst, 1, 0), id);
    GfxhostRuleState after = state_of(inst, id);
    EXPECT_EQ(after.enabled, 0);
    EXPECT_EQ(after.generation, before.generation);
    EXPECT_EQ(state_of(inst, added).enabled, 1);
    b2_destroy(&t.e);
}

static void t_rule_hook_filter_per_owner(void) {   // F6.9: HOOK filtering per owning plugin
    M1B_TEST("F6.9 routes draws: needs on_draw called by the core (M1b), not only the scripted guest");
}

// ---- the rules text helper (gfxhost_util.h, GFXHOST_RULES_FMT_V1)

static void t_util_rules_empty_and_comments(void) {   // gfxhost_util.h: `#` comments, default hash_version
    GfxhostUtilFiles files;
    memset(&files, 0, sizeof files);
    files.size = (uint32_t)sizeof files;
    const char *texts[] = { "", "# only a comment\n", "\n\n# two\n# comments\n" };
    for (size_t i = 0; i < 3; i++) {
        GfxhostUtilRules out;
        memset(&out, 0, sizeof out);
        out.size = (uint32_t)sizeof out;
        CHECK_RES(gfxhost_util_rules_parse(&files, ".", texts[i], strlen(texts[i]), &out), GFXHOST_OK);
        EXPECT_EQ(out.count, 0);
        EXPECT_EQ(out.hash_version, GFXHOST_HASH_V1);
        gfxhost_util_rules_free(&out);
    }
}

// ---- §1.11 grammar
static char g_read_path[512];   // the last path files->read received
static unsigned g_reads;
static void *read_fixture(void *ctx, const char *path, uint64_t *len_out) {
    (void)ctx;
    snprintf(g_read_path, sizeof g_read_path, "%s", path);
    g_reads++;
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    if (strcmp(name, "b2-replace.glsl") != 0) return NULL;
    static const char body[] = "void main() { }\n";
    char *buf = malloc(sizeof body);
    if (!buf) return NULL;
    memcpy(buf, body, sizeof body);
    *len_out = sizeof body - 1;
    return buf;
}
static void free_fixture(void *ctx, void *buf) { (void)ctx; free(buf); }
static GfxhostUtilFiles fixture_files(void) {
    GfxhostUtilFiles f;
    memset(&f, 0, sizeof f);
    f.size = (uint32_t)sizeof f;
    f.read = read_fixture;
    f.free_fn = free_fixture;
    return f;
}
static GfxhostResult parse(const char *text, GfxhostUtilRules *out) {
    GfxhostUtilFiles f = fixture_files();
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    return gfxhost_util_rules_parse(&f, "b2-rules-dir", text, strlen(text), out);
}

static void t_util_rules_lines(void) {   // §1.11: stages, hashes, q=, v=, replace=, off, comments, \r\n
    const char *text =
        "# header follows\n"
        "hash=v1\n"
        "vs 0x00000000000000AB q=skip\n"
        "\n"
        "FS ab12 q=hook,no_opt v=0x5 off   # a trailing comment\n"
        "any 0x1\tv=3\r\n"
        "tcs ffffffffffffffff q=async_only,blocking,precise\n"
        "Gs 7 replace=b2-replace.glsl\n";
    GfxhostUtilRules out;
    CHECK_RES(parse(text, &out), GFXHOST_OK);
    EXPECT_EQ(out.hash_version, GFXHOST_HASH_V1);
    CHECK_EQ(out.count, 5);
    CHECK(out.rules != NULL);
    const GfxhostShaderRule *r = out.rules;
    for (uint32_t i = 0; i < 5; i++) EXPECT_EQ(r[i].size, (uint32_t)sizeof r[i]);
    EXPECT_EQ(r[0].stage, GFXHOST_STAGE_VS);
    EXPECT_EQ(r[0].hash, 0xABull);
    EXPECT_EQ(r[0].quirks, GFXHOST_Q_SKIP);
    EXPECT_EQ(r[0].variant, 0);
    EXPECT_EQ(r[0].enabled, 1);
    EXPECT(r[0].replace == NULL);
    EXPECT_EQ(r[1].stage, GFXHOST_STAGE_FS);
    EXPECT_EQ(r[1].hash, 0xAB12ull);
    EXPECT_EQ(r[1].quirks, GFXHOST_Q_HOOK | GFXHOST_Q_NO_OPT);
    EXPECT_EQ(r[1].variant, 5);
    EXPECT_EQ(r[1].enabled, 0);
    EXPECT_EQ(r[2].stage, GFXHOST_STAGE_ANY);
    EXPECT_EQ(r[2].hash, 1);
    EXPECT_EQ(r[2].variant, 3);
    EXPECT_EQ(r[3].stage, GFXHOST_STAGE_TCS);
    EXPECT_EQ(r[3].hash, 0xFFFFFFFFFFFFFFFFull);
    EXPECT_EQ(r[3].quirks, GFXHOST_Q_ASYNC_ONLY | GFXHOST_Q_BLOCKING | GFXHOST_Q_PRECISE);
    EXPECT_EQ(r[4].stage, GFXHOST_STAGE_GS);
    CHECK(r[4].replace != NULL);
    EXPECT_EQ(r[4].replace_len, 16);
    EXPECT(memcmp(r[4].replace, "void main() { }\n", 16) == 0);
    gfxhost_util_rules_free(&out);
    CHECK_RES(parse("hash=1\ncs 2\n", &out), GFXHOST_OK);       // a decimal header
    EXPECT_EQ(out.hash_version, GFXHOST_HASH_V1);
    EXPECT_EQ(out.count, 1);
    gfxhost_util_rules_free(&out);
}

// ---- notes and strict mode (CONTRACTS §1.11 r12 "Notes")
static GfxhostResult parse_flags(const char *text, uint32_t flags, GfxhostUtilRules *out) {
    GfxhostUtilFiles f = fixture_files();
    memset(out, 0, sizeof *out);
    out->size = (uint32_t)sizeof *out;
    out->flags = flags;
    return gfxhost_util_rules_parse(&f, "b2-rules-dir", text, strlen(text), out);
}
static void expect_note(const GfxhostShaderRule *r, const char *want) {
    if (!want) { CHECKF(r->note == NULL, "note \"%s\", want none", r->note ? r->note : ""); return; }
    CHECKF(r->note != NULL, "no note, want \"%s\"", want);
    EXPECT_STR(r->note, want);
}
static void t_util_rules_notes(void) {   // §1.11 r12: the comment block directly above, then the trailing comment
    const char *text =
        "# not a note: a blank line follows\n"
        "\n"
        "hash=v1\n"
        "#   why one:  the first line  \n"
        "#and its second line\n"
        "fs 1 q=skip   # trailing\n"
        "vs 2\n"                                 // the block above belonged to the rule before
        "# for three\n"
        "\n"
        "vs 3\n"                                 // a blank line ends a block
        "cs 4 # only trailing\n"
        "#\n"
        "# \n"
        "cs 5\n";                                // empty comments make no note
    GfxhostUtilRules out;
    CHECK_RES(parse_flags(text, 0, &out), GFXHOST_OK);
    CHECK_EQ(out.count, 5);
    EXPECT_EQ(out.flags, 0);
    expect_note(&out.rules[0], "why one:  the first line and its second line trailing");
    expect_note(&out.rules[1], NULL);
    expect_note(&out.rules[2], NULL);
    expect_note(&out.rules[3], "only trailing");
    expect_note(&out.rules[4], NULL);
    gfxhost_util_rules_free(&out);
}
static void t_util_rules_strict(void) {   // §1.11 r12 GFXHOST_UTIL_RULES_STRICT: one # comment directly above each rule
    GfxhostUtilRules out;
    const char *good = "hash=v1\n# skip: draws a black quad on Mali\nfs 1 q=skip\n# keep precise\nvs 2 q=precise\n";
    CHECK_RES(parse_flags(good, GFXHOST_UTIL_RULES_STRICT, &out), GFXHOST_OK);
    EXPECT_EQ(out.count, 2);
    EXPECT_EQ(out.flags, GFXHOST_UTIL_RULES_STRICT);        // left as given
    expect_note(&out.rules[0], "skip: draws a black quad on Mali");
    gfxhost_util_rules_free(&out);
    static const struct { const char *text; const char *line; } bad[] = {
        { "fs 1\n", "line 1" },                                             // no comment at all
        { "# why\nfs 1\nvs 2\n", "line 3" },                                // one comment covers one rule
        { "# why\n\nfs 1\n", "line 3" },                                    // not directly above
        { "fs 1 # trailing only\n", "line 1" },                             // a trailing comment is a note, not the why
        { "#\nfs 1\n", "line 2" },                                          // an empty comment
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        EXPECT_RES(parse_flags(bad[i].text, GFXHOST_UTIL_RULES_STRICT, &out), GFXHOST_E_INVALID);
        CHECKF(strstr(b2_err_text(NULL), bad[i].line) != NULL, "case %zu: \"%s\" doesn't name %s", i, b2_err_text(NULL),
                bad[i].line);
        EXPECT_EQ(out.count, 0);
        EXPECT(out.rules == NULL);
        CHECK_RES(parse_flags(bad[i].text, 0, &out), GFXHOST_OK);           // without strict: accepted
        gfxhost_util_rules_free(&out);
    }
    CHECK_RES(parse_flags("hash=v1\n", GFXHOST_UTIL_RULES_STRICT, &out), GFXHOST_OK);   // the header needs none
    gfxhost_util_rules_free(&out);
    CHECK_RES(parse_flags("# why\nfs 1\n", 0x80000000u | GFXHOST_UTIL_RULES_STRICT, &out), GFXHOST_OK);   // unknown bits ignored
    gfxhost_util_rules_free(&out);
}
static void t_util_rules_note_limit(void) {   // §1.11 r12: a note over GFXHOST_MAX_RULE_NOTE_BYTES is E_LIMIT
    static char text[GFXHOST_MAX_RULE_NOTE_BYTES + 64];
    GfxhostUtilRules out;
    for (int over = 0; over < 2; over++) {
        size_t n = GFXHOST_MAX_RULE_NOTE_BYTES + (size_t)over;
        text[0] = '#';
        memset(text + 1, 'w', n);
        memcpy(text + 1 + n, "\nfs 1\n", 7);
        GfxhostResult r = parse_flags(text, GFXHOST_UTIL_RULES_STRICT, &out);
        if (over) {
            EXPECT_RES(r, GFXHOST_E_LIMIT);
            EXPECT(strstr(b2_err_text(NULL), "line 2") != NULL);
        } else {
            CHECK_RES(r, GFXHOST_OK);
            EXPECT_EQ(strlen(out.rules[0].note), (size_t)GFXHOST_MAX_RULE_NOTE_BYTES);
            gfxhost_util_rules_free(&out);
        }
    }
}
static void t_rules_note_copied_and_logged(void) {   // §1.5 r12: the note is copied; the rule's log line carries it
    static char note_cfg[] = "b2 config why";
    static char note_add[] = "b2 added why";
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-notes");
    GfxhostShaderRule r[1];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(40), GFXHOST_Q_SKIP);
    r[0].note = note_cfg;
    p.rules = r;
    p.rule_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    note_cfg[0] = 'X';                                    // copied at create
    uint32_t id = gfxhost_plugin_rule_id(inst, 1, 0);
    CHECK_RES(gfxhost_rule_enable(inst, id, 0), GFXHOST_OK);
    CHECKF(strstr(b2_last_log, "b2 config why") != NULL, "log \"%s\"", b2_last_log);
    EXPECT(strstr(b2_last_log, "off") != NULL);
    GfxhostShaderRule a[1];
    b2_rule(&a[0], GFXHOST_STAGE_VS, b2_hash(41), GFXHOST_Q_SKIP);
    a[0].note = note_add;
    uint32_t first = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, a, 1, GFXHOST_HASH_V1, &first), GFXHOST_OK);
    note_add[0] = 'X';                                    // copied by the call
    CHECK_RES(gfxhost_rule_enable(inst, first, 0), GFXHOST_OK);
    CHECKF(strstr(b2_last_log, "b2 added why") != NULL, "log \"%s\"", b2_last_log);
    b2_destroy(&e);
}
static void t_rules_note_limit(void) {   // §6 r12: a note over GFXHOST_MAX_RULE_NOTE_BYTES: E_LIMIT, create and add
    static char big[GFXHOST_MAX_RULE_NOTE_BYTES + 2];
    memset(big, 'n', GFXHOST_MAX_RULE_NOTE_BYTES + 1);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-note-limit");
    GfxhostShaderRule r[1];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(42), GFXHOST_Q_SKIP);
    r[0].note = big;
    p.rules = r;
    p.rule_count = 1;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    big[GFXHOST_MAX_RULE_NOTE_BYTES] = 0;                 // exactly at the limit: accepted
    GfxhostInstance *inst = b2_create(&e);
    big[GFXHOST_MAX_RULE_NOTE_BYTES] = 'n';
    EXPECT_RES(gfxhost_add_shader_rules(inst, 1, r, 1, GFXHOST_HASH_V1, NULL), GFXHOST_E_LIMIT);
    b2_destroy(&e);
}

static void t_util_rules_hex_case(void) {   // §1.11 r6: "0x" or "0X", either case, normalised
    GfxhostUtilRules out;
    CHECK_RES(parse("vs 0XABCDEF\nfs 0xAbCd\nany DEADbeef\n", &out), GFXHOST_OK);
    CHECK_EQ(out.count, 3);
    EXPECT_EQ(out.rules[0].hash, 0xABCDEFull);
    EXPECT_EQ(out.rules[1].hash, 0xABCDull);
    EXPECT_EQ(out.rules[2].hash, 0xDEADBEEFull);
    gfxhost_util_rules_free(&out);
}

static void t_util_rules_replace_join(void) {   // §1.11 r6: files->read gets base_dir joined with the path (cwalk)
    GfxhostUtilRules out;
    g_read_path[0] = 0;
    CHECK_RES(parse("fs 1 replace=b2-replace.glsl\n", &out), GFXHOST_OK);
    EXPECT_STR(g_read_path, "b2-rules-dir/b2-replace.glsl");
    gfxhost_util_rules_free(&out);
    CHECK_RES(parse("fs 2 replace=sub/dir/b2-replace.glsl\n", &out), GFXHOST_OK);
    EXPECT_STR(g_read_path, "b2-rules-dir/sub/dir/b2-replace.glsl");
    gfxhost_util_rules_free(&out);
}

static void t_util_rules_replace_refused(void) {   // §1.11 r6: absolute or ".." paths: E_INVALID with the line number
    const char *bad[] = { "/b2-replace.glsl", "C:/b2-replace.glsl", "C:\\b2-replace.glsl", "//host/b2-replace.glsl",
                          "\\\\host\\b2-replace.glsl", "../b2-replace.glsl", "sub/../b2-replace.glsl", "sub/.." };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char text[256];
        snprintf(text, sizeof text, "# line 1\nvs 1\nfs 2 replace=%s\n", bad[i]);
        GfxhostUtilRules out;
        g_reads = 0;
        GfxhostResult r = parse(text, &out);
        CHECKF(r == GFXHOST_E_INVALID, "replace=%s: %s, want GFXHOST_E_INVALID", bad[i], b2_code_name(r));
        CHECKF(strstr(b2_err_text(NULL), "3") != NULL, "replace=%s: last_error \"%s\" lacks line 3", bad[i],
               b2_err_text(NULL));
        EXPECT_EQ(g_reads, 0);                               // refused before anything is read
    }
    // a backslash is an ordinary POSIX file-name character outside a drive / UNC prefix: read, not refused
    GfxhostUtilRules out;
    EXPECT_RES(parse("fs 3 replace=a\\b.glsl\n", &out), GFXHOST_E_NOT_FOUND);
    EXPECT_STR(g_read_path, "b2-rules-dir/a\\b.glsl");
}

static void bad_line(const char *text, GfxhostResult want, const char *line) {
    GfxhostUtilRules out;
    GfxhostResult r = parse(text, &out);
    CHECKF(r == want, "\"%s\": %s, want %s", text, b2_code_name(r), b2_code_name(want));
    if (line) {
        const char *err = b2_err_text(NULL);
        char tok[32];                                     // "line N" as a whole token, so "12" doesn't pass for "2"
        snprintf(tok, sizeof tok, "line %s", line);
        const char *at = strstr(err, tok);
        CHECKF(at != NULL && !isdigit((unsigned char)at[strlen(tok)]), "\"%s\": last_error \"%s\" has no \"%s\" (§1.11)",
               text, err, tok);
    }
}
static void t_util_rules_errors(void) {   // §1.11 results: E_INVALID with the line, E_HASH_ZERO, _VERSION, E_NOT_FOUND
    bad_line("vs 1\nxs 2\n", GFXHOST_E_INVALID, "2");                     // unknown stage
    bad_line("\n\n\n\n\n\n\n\n\n\n\nxs 1\n", GFXHOST_E_INVALID, "12");          // line 12, not "1" or "2"
    bad_line("# c\n\nvs 1 q=fast\n", GFXHOST_E_INVALID, "3");             // unknown quirk
    bad_line("vs 1 z=1\n", GFXHOST_E_INVALID, "1");                       // unknown option
    bad_line("vs 0xg1\n", GFXHOST_E_INVALID, "1");                        // bad hash
    bad_line("vs 1ffffffffffffffff\n", GFXHOST_E_INVALID, "1");           // 17 hex digits
    bad_line("vs 1 off off\n", GFXHOST_E_INVALID, "1");                   // a repeated option
    bad_line("vs 1 q=skip q=hook\n", GFXHOST_E_INVALID, "1");
    bad_line("vs\n", GFXHOST_E_INVALID, "1");                             // no hash
    bad_line("vs 1\nhash=v1\n", GFXHOST_E_INVALID, "2");                  // header after the first rule line
    bad_line("vs 0\n", GFXHOST_E_HASH_ZERO, NULL);
    bad_line("vs 0x0000\n", GFXHOST_E_HASH_ZERO, NULL);
    bad_line("hash=99\nvs 1\n", GFXHOST_E_HASH_VERSION, NULL);
    bad_line("vs 1 replace=b2-missing.glsl\n", GFXHOST_E_NOT_FOUND, NULL);
}

static const th_case cases[] = {
    TH_CASE(t_rule_ids_config, "CONTRACTS §1.2; F6.9"),
    TH_CASE(t_rule_state_config, "CONTRACTS §1.5, §2.4"),
    TH_CASE(t_rule_state_unknown, "CONTRACTS §1.5, §0 C1"),
    TH_CASE(t_rule_kind_mixed, "CONTRACTS §2.4; header GFXHOST_RULE_*"),
    TH_CASE(t_rule_kind_hook_and_build_policy, "CONTRACTS §1.5 r5 rule kinds, §2.4"),
    TH_CASE(t_add_rules_ids, "CONTRACTS §1.5; F6.9"),
    TH_CASE(t_add_rules_unknown_plugin, "CONTRACTS §1.5 E_NOT_FOUND; F5.9"),
    TH_CASE(t_add_rules_no_plugins, "CONTRACTS §1.5 E_NOT_FOUND; F6.9"),
    TH_CASE(t_add_rules_hash_version, "CONTRACTS §1.5 E_HASH_VERSION; F6.3, F5.9"),
    TH_CASE(t_add_rules_hash_zero, "CONTRACTS §1.5 E_HASH_ZERO; F6.3, F5.9"),
    TH_CASE(t_add_rules_glsl_abi, "CONTRACTS §1.5 E_GLSL_ABI; F6.15"),
    TH_CASE(t_add_rules_invalid, "CONTRACTS §0 C1; "),
    TH_CASE(t_add_rules_empty_batch, "CONTRACTS §1.5 r5"),
    TH_CASE(t_add_variants_validation, "CONTRACTS §1.5 add_variants, §0 precedence, C5"),
    TH_CASE(t_config_variants_validation, "CONTRACTS §1.2 E_UNSUPPORTED / E_INVALID (variant seed), §1.5"),
    TH_CASE(t_add_rules_c1_before_not_found, "CONTRACTS §0 precedence, C1; §1.5"),
    TH_CASE(t_add_rules_no_memory, "CONTRACTS §0 C4 C5, §1.5, §4 GFXHOST_FAULT_ALLOC"),
    TH_CASE(t_add_variants_no_memory, "CONTRACTS §0 C4 C5, §1.5, §4 GFXHOST_FAULT_ALLOC"),
    TH_CASE(t_add_rules_unknown_stage, "CONTRACTS §1.5 r5 E_INVALID, §0 C5"),
    TH_CASE(t_config_rules_unknown_stage, "CONTRACTS §0 r5 unknown values, §1.2"),
    TH_CASE(t_add_rules_copied, "CONTRACTS §1.5; F6.9"),
    TH_CASE(t_config_rules_copied, "CONTRACTS §1.2 Post; N4.5; F6.9"),
    TH_CASE(t_config_rules_hash_zero, "CONTRACTS §1.2 E_HASH_ZERO; F6.3"),
    TH_CASE(t_config_rules_hash_version, "CONTRACTS §1.2 E_HASH_VERSION; F6.3"),
    TH_CASE(t_config_rules_glsl_abi, "CONTRACTS §1.2 E_GLSL_ABI"),
    TH_CASE(t_hash_v1_after_v2, "F6.3"),
    TH_CASE(t_add_rules_limit, "CONTRACTS §6 GFXHOST_MAX_RULES, §1.5"),
    TH_CASE(t_add_rules_all_or_nothing, "CONTRACTS §0 r8 precedence example; §1.5 all or nothing"),
    TH_CASE(t_add_rules_all_or_nothing_content, "CONTRACTS §1.5 all or nothing, §0 C5, §0 r8"),
    TH_CASE(t_config_glsl_total, "CONTRACTS §6 r8 GFXHOST_MAX_GLSL_BYTES (create); F6.2"),
    TH_CASE(t_add_rules_glsl_total, "CONTRACTS §1.5 r8, §6 r8 GFXHOST_MAX_GLSL_BYTES; F6.2"),
    TH_CASE(t_config_rules_limit, "CONTRACTS §6 GFXHOST_MAX_RULES (create)"),
    TH_CASE(t_add_rules_replacement_too_long, "CONTRACTS §6 bytes per replacement"),
    TH_CASE(t_rule_enable_generation, "CONTRACTS §1.6, §2.4"),
    TH_CASE(t_rule_enable_translation_rule, "CONTRACTS §2.4"),
    TH_CASE(t_rule_enable_unknown, "CONTRACTS §1.6 E_NOT_FOUND"),
    TH_CASE(t_rule_enable_any_plugins_rule, "CONTRACTS §1.6; F6.9"),
    TH_CASE(t_rules_survive_reset, "CONTRACTS §1.2 reset, §2.4"),
    TH_CASE(t_rule_hook_filter_per_owner, "F6.9 HOOK filtering (M1b)"),
    TH_CASE(t_util_rules_empty_and_comments, "gfxhost_util.h GFXHOST_RULES_FMT_V1"),
    TH_CASE(t_util_rules_notes, "CONTRACTS §1.11 r12 notes; "),
    TH_CASE(t_util_rules_strict, "CONTRACTS §1.11 r12 strict mode; "),
    TH_CASE(t_util_rules_note_limit, "CONTRACTS §1.11 r12, §6 GFXHOST_MAX_RULE_NOTE_BYTES"),
    TH_CASE(t_rules_note_copied_and_logged, "CONTRACTS §1.5 r12 note; "),
    TH_CASE(t_rules_note_limit, "CONTRACTS §6 r12 GFXHOST_MAX_RULE_NOTE_BYTES"),
    TH_CASE(t_util_rules_lines, "CONTRACTS §1.11; gfxhost_util.h"),
    TH_CASE(t_util_rules_errors, "CONTRACTS §1.11 results"),
    TH_CASE(t_util_rules_hex_case, "CONTRACTS §1.11 r6, §2.5 hex rule; gfxhost_util.h"),
    TH_CASE(t_util_rules_replace_join, "CONTRACTS §1.11 r6 replace= paths; gfxhost_util.h"),
    TH_CASE(t_util_rules_replace_refused, "CONTRACTS §1.11 r6 replace= paths"),
};
TH_MAIN(cases)
