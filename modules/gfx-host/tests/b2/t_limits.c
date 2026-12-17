// B2: the documented limits (CONTRACTS §6, header GFXHOST_MAX_*) and the result each one gives: the value at the limit
// is accepted, one more is refused with the stated code, and the refusal leaves no instance (§0 C5, §1.2 Post).
// Settings, placements, event queues, game id, blob size and prep batch are in t_settings, t_threads, t_events and
// t_gameid; rule counts in t_rules.
// SPDX-License-Identifier: MIT
#include "b2.h"

static void t_limit_macros_match_table(void) {   // §6 table values = header macros (stub-pass: compile-time data)
    EXPECT_EQ(GFXHOST_MAX_PLUGINS, 16u);
    EXPECT_EQ(GFXHOST_MAX_RULES, 262144u);
    EXPECT_EQ(GFXHOST_MAX_TARGET_RULES, 1024u);
    EXPECT_EQ(GFXHOST_MAX_TEXTURE_RULES, 65536u);
    EXPECT_EQ(GFXHOST_MAX_SNIPPETS, 256u);
    EXPECT_EQ(GFXHOST_MAX_SNIPPET_BYTES, 65536u);
    EXPECT_EQ(GFXHOST_MAX_GLSL_BYTES, 67108864u);                        // r8: 64 MiB
    EXPECT_EQ(GFXHOST_MAX_INSERTS, 64u);
    EXPECT_EQ(GFXHOST_MAX_PASSES, 16u);
    EXPECT_EQ(GFXHOST_MAX_SPLITS, 16u);
    EXPECT_EQ(GFXHOST_MAX_TEX_SUBST, 32u);
    EXPECT_EQ(GFXHOST_MAX_CB_COPY, 65536u);
    EXPECT_EQ(GFXHOST_MAX_MARKERS_PER_DRAW, 64u);
    EXPECT_EQ(GFXHOST_MAX_REGIONS, 16u);
    EXPECT_EQ(GFXHOST_MAX_SETTINGS, 1024u);
    EXPECT_EQ(GFXHOST_MAX_SETTING_KEY, 64u);
    EXPECT_EQ(GFXHOST_MAX_SETTING_VALUE, 4096u);
    EXPECT_EQ(GFXHOST_THREAD_ROLE_COUNT, 6u);                              // §6 r6: one placement per role
    EXPECT_EQ(GFXHOST_MAX_THREAD_PLACEMENTS, GFXHOST_THREAD_ROLE_COUNT);
    EXPECT_EQ(GFXHOST_MAX_EVENT_QUEUES, 8u);
    EXPECT_EQ(GFXHOST_MAX_EVENT_DEPTH, 4096u);
    EXPECT_EQ(GFXHOST_MAX_TICKETS, 4096u);
    EXPECT_EQ(GFXHOST_MAX_READBACKS, 4u);
    EXPECT_EQ(GFXHOST_MAX_PACKS, 16u);
    EXPECT_EQ(GFXHOST_MAX_BLOB_BYTES, 4u << 20);
    EXPECT_EQ(GFXHOST_MAX_PREP_BATCH, 65536u);
    EXPECT_EQ(GFXHOST_MAX_VARIANT_TEXT, 64u << 20);
    EXPECT_EQ(GFXHOST_MAX_INSTANCES, 1u);
    EXPECT_EQ(GFXHOST_MAX_GAME_ID, 32u);
    EXPECT_EQ(GFXHOST_MAX_LOG_LINES, 256u);
    EXPECT_EQ(GFXHOST_MAX_FAULTS, 64u);
    EXPECT_EQ(GFXHOST_MAX_CACHE_ROOT_BYTES, 512u);
    EXPECT_EQ(GFXHOST_CACHE_ID_NAME_MAX, 72u);
    EXPECT_EQ(GFXHOST_CACHE_PATH_MAX, 1024u);
    EXPECT_EQ(GFXHOST_STATS_HISTORY, 64u);
    EXPECT_EQ(GFXHOST_KILL_EXIT_CODE, 86u);
}

// ---- plugins + effect modules
static char g_names[GFXHOST_MAX_PLUGINS + 2][24];
static GfxhostPlugin g_pl[GFXHOST_MAX_PLUGINS + 2];
static const GfxhostPlugin *g_plp[GFXHOST_MAX_PLUGINS + 2];
static void plugins(B2Env *e, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        snprintf(g_names[i], sizeof g_names[i], "b2-lim-%u", i);
        b2_plugin(&g_pl[i], g_names[i]);
        g_plp[i] = &g_pl[i];
    }
    e->cfg.plugins = g_plp;
    e->cfg.plugin_count = n;
}
static void t_limit_plugins(void) {   // §6 plugins + effect modules 16; E_LIMIT at create
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    plugins(&e, GFXHOST_MAX_PLUGINS);
    b2_create(&e);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    plugins(&e, GFXHOST_MAX_PLUGINS + 1);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
}
static void t_limit_plugins_with_effects(void) {   // §6 "plugins + effect modules": 15 plugins + 2 modules = 17
    static GfxhostPlugin mp[2];
    static GfxhostEffectModule m[2];
    static const GfxhostEffectModule *em[2];
    static const char *mn[2] = { "b2fxa", "b2fxb" };
    for (int k = 0; k < 2; k++) {
        b2_plugin(&mp[k], mn[k]);
        m[k].size = (uint32_t)sizeof m[k];
        m[k].api = 1;
        m[k].name = mn[k];
        m[k].plugin = &mp[k];
        em[k] = &m[k];
    }
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    plugins(&e, GFXHOST_MAX_PLUGINS - 2);
    e.cfg.effects = em;
    e.cfg.effect_count = 2;
    b2_create(&e);                                        // 14 + 2 = 16
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    plugins(&e, GFXHOST_MAX_PLUGINS - 1);
    e.cfg.effects = em;
    e.cfg.effect_count = 2;
    b2_create_fails(&e, GFXHOST_E_LIMIT);                   // 15 + 2 = 17
    b2_destroy(&e);
}

// ---- per-plugin arrays
static void one_plugin(B2Env *e, GfxhostPlugin *p) {
    static const GfxhostPlugin *pl[1];
    b2_env_init(e, B2_SYNC);
    pl[0] = p;
    e->cfg.plugins = pl;
    e->cfg.plugin_count = 1;
}
static void at_and_over(GfxhostPlugin *p, uint32_t *count, uint32_t max) {
    B2Env e;
    *count = max;
    one_plugin(&e, p);
    b2_create(&e);
    b2_destroy(&e);
    *count = max + 1;
    one_plugin(&e, p);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
}

static void t_limit_target_rules(void) {   // §6 target rules per plugin 1,024
    static GfxhostTargetRule tr[GFXHOST_MAX_TARGET_RULES + 1];
    for (uint32_t i = 0; i <= GFXHOST_MAX_TARGET_RULES; i++) {
        tr[i].size = (uint32_t)sizeof tr[i];
        tr[i].min_w = i + 1;
        tr[i].max_w = i + 1;
        tr[i].max_h = 0xFFFFu;
        tr[i].max_aspect = 100.0f;
    }
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-target");
    // no interest bits: target rules without on_target_create; WANT_TARGET without its hook is E_INVALID (§1.2 r5)
    p.target_rules = tr;
    at_and_over(&p, &p.target_rule_count, GFXHOST_MAX_TARGET_RULES);
}

static void t_limit_texture_rules(void) {   // §6 texture rules per plugin 65,536
    static GfxhostTextureRule xr[GFXHOST_MAX_TEXTURE_RULES + 1];
    for (uint32_t i = 0; i <= GFXHOST_MAX_TEXTURE_RULES; i++) {
        xr[i].size = (uint32_t)sizeof xr[i];
        xr[i].key_version = GFXHOST_TEXKEY_V1;
        xr[i].key = b2_hash(i);
        xr[i].tag = 1;
    }
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-texture");
    p.texture_rules = xr;
    at_and_over(&p, &p.texture_rule_count, GFXHOST_MAX_TEXTURE_RULES);
}

static void t_limit_snippets(void) {   // §6 snippets per plugin 256
    static GfxhostSnippet sn[GFXHOST_MAX_SNIPPETS + 1];
    static const char body[] = "{ }";
    for (uint32_t i = 0; i <= GFXHOST_MAX_SNIPPETS; i++) {
        sn[i].size = (uint32_t)sizeof sn[i];
        sn[i].kind = GFXHOST_SNIP_INSERT;
        sn[i].glsl = body;
        sn[i].len = (uint32_t)strlen(body);
    }
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-snippets");
    p.snippets = sn;
    at_and_over(&p, &p.snippet_count, GFXHOST_MAX_SNIPPETS);
}

static uint32_t pass_enabled(GfxhostInlineCtx *c, const GfxhostFrameInfo *fi) { (void)c; (void)fi; return 0; }
static void pass_record(GfxhostInlineCtx *c, GfxhostRec *r, const GfxhostPassCtx *p) { (void)c; (void)r; (void)p; }
static void t_limit_passes(void) {   // §6 passes per plugin 16
    static GfxhostPassDesc pd[GFXHOST_MAX_PASSES + 1];
    for (uint32_t i = 0; i <= GFXHOST_MAX_PASSES; i++) {
        pd[i].size = (uint32_t)sizeof pd[i];
        pd[i].when = GFXHOST_AT_AFTER_SCENE_COMPOSITE;
        pd[i].name = "b2-pass";
        pd[i].enabled = pass_enabled;
        pd[i].record = pass_record;
    }
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-passes");
    p.passes = pd;
    at_and_over(&p, &p.pass_count, GFXHOST_MAX_PASSES);
}

static void t_limit_snippet_bytes(void) {   // §6 bytes per snippet 65,536: E_LIMIT; §5.4 r5 "size is not content"
    static char text[GFXHOST_MAX_SNIPPET_BYTES + 2];
    memset(text, ' ', sizeof text - 1);               // whitespace, then "{ }": valid INSERT statements
    GfxhostSnippet sn;
    memset(&sn, 0, sizeof sn);
    sn.size = (uint32_t)sizeof sn;
    sn.kind = GFXHOST_SNIP_INSERT;
    sn.glsl = text;
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-snippet-bytes");
    p.snippets = &sn;
    p.snippet_count = 1;
    B2Env e;
    memcpy(text + GFXHOST_MAX_SNIPPET_BYTES - 3, "{ }", 3);   // exactly the limit
    sn.len = GFXHOST_MAX_SNIPPET_BYTES;
    one_plugin(&e, &p);
    b2_create(&e);
    b2_destroy(&e);
    memcpy(text + GFXHOST_MAX_SNIPPET_BYTES - 2, "{ }", 3);   // one byte more
    sn.len = GFXHOST_MAX_SNIPPET_BYTES + 1;
    one_plugin(&e, &p);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
    memcpy(text, "#version 450\n", 13);              // over the limit and outside the GLSL ABI: E_LIMIT first (§0)
    one_plugin(&e, &p);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
}

static void t_limit_replacement_bytes(void) {   // §6 bytes per replacement 65,536; E_LIMIT (config rule)
    static char text[GFXHOST_MAX_SNIPPET_BYTES + 2];
    memset(text, ' ', sizeof text - 1);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, b2_hash(3), 0);
    r.replace = text;
    r.replace_len = GFXHOST_MAX_SNIPPET_BYTES + 1;
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-replace");
    p.rules = &r;
    p.rule_count = 1;
    B2Env e;
    one_plugin(&e, &p);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
    memcpy(text, "#extension GL_EXT_foo : enable\n", 31);   // bad content too: size first (§0 precedence)
    one_plugin(&e, &p);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
}

// ---- regions
static GfxhostGuestRegion g_reg[GFXHOST_MAX_REGIONS + 1];
static void t_limit_regions(void) {   // §6 guest regions 16; E_LIMIT at create
    const uint64_t len = 2ull << 20;
    for (uint32_t i = 0; i <= GFXHOST_MAX_REGIONS; i++) b2_region(&g_reg[i], i + 1, 0x80000000ull + i * (4ull << 20), len);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.regions = g_reg;
    e.cfg.region_count = GFXHOST_MAX_REGIONS;
    b2_create(&e);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    e.cfg.regions = g_reg;
    e.cfg.region_count = GFXHOST_MAX_REGIONS + 1;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
}

// ---- faults (gfxhost_testing.h)
static void t_limit_faults(void) {   // testing.h GFXHOST_MAX_FAULTS 64: more = E_LIMIT at create
    static GfxhostFault f[GFXHOST_MAX_FAULTS + 1];
    for (uint32_t i = 0; i <= GFXHOST_MAX_FAULTS; i++) {
        f[i].size = (uint32_t)sizeof f[i];
        f[i].point = GFXHOST_FAULT_CACHE_CORRUPT;            // harmless here: no cache entry is read
        f[i].after_n = 1000000u;
        f[i].count = 1;
    }
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.test.faults = f;
    e.test.fault_count = GFXHOST_MAX_FAULTS;
    b2_create(&e);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    e.test.faults = f;
    e.test.fault_count = GFXHOST_MAX_FAULTS + 1;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
}

// ---- variant text
static void t_limit_variant_text(void) {   // §6 variant text 64 MiB: E_LIMIT (config seed)
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-variants");
    p.variants_format = GFXHOST_VARIANTS_FMT_V1;
    uint64_t n = (uint64_t)GFXHOST_MAX_VARIANT_TEXT + 1;
    char *text = malloc((size_t)n);
    CHECK(text != NULL);
    memset(text, '\n', (size_t)n);                         // §0 precedence r5: E_LIMIT whatever the content
    p.variants = text;
    p.variants_len = n;
    B2Env e;
    one_plugin(&e, &p);
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    b2_destroy(&e);
    p.variants_len = GFXHOST_MAX_VARIANT_TEXT;               // exactly the limit: accepted (blank lines, §1.5 V1)
    one_plugin(&e, &p);
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
    free(text);
}

static void t_limit_variant_text_add(void) {   // §6 variant text via gfxhost_add_variants
    B2Env e;
    GfxhostPlugin p;
    b2_plugin(&p, "b2-lim-variants-add");
    one_plugin(&e, &p);
    GfxhostInstance *inst = b2_create(&e);
    uint64_t n = (uint64_t)GFXHOST_MAX_VARIANT_TEXT + 1;
    char *text = malloc((size_t)n);
    CHECK(text != NULL);
    memset(text, '\n', (size_t)n);
    EXPECT_RES(gfxhost_add_variants(inst, 1, text, n, GFXHOST_VARIANTS_FMT_V1), GFXHOST_E_LIMIT);
    // §1.5 Pre: len <= GFXHOST_MAX_VARIANT_TEXT, so exactly the limit is accepted (on a plugin with no text yet)
    EXPECT_RES(gfxhost_add_variants(inst, 1, text, GFXHOST_MAX_VARIANT_TEXT, GFXHOST_VARIANTS_FMT_V1), GFXHOST_OK);
    // and the plugin's text is then full: one byte more is over the limit
    EXPECT_RES(gfxhost_add_variants(inst, 1, text, 1, GFXHOST_VARIANTS_FMT_V1), GFXHOST_E_LIMIT);
    free(text);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_limit_macros_match_table, "CONTRACTS §6; header GFXHOST_MAX_*; testing.h"),
    TH_CASE(t_limit_plugins, "CONTRACTS §6 plugins; §1.2 E_LIMIT"),
    TH_CASE(t_limit_plugins_with_effects, "CONTRACTS §6 plugins + effect modules"),
    TH_CASE(t_limit_target_rules, "CONTRACTS §6 target rules"),
    TH_CASE(t_limit_texture_rules, "CONTRACTS §6 texture rules"),
    TH_CASE(t_limit_snippets, "CONTRACTS §6 snippets"),
    TH_CASE(t_limit_passes, "CONTRACTS §6 passes"),
    TH_CASE(t_limit_snippet_bytes, "CONTRACTS §6, §5.4 r5, §0 precedence"),
    TH_CASE(t_limit_replacement_bytes, "CONTRACTS §6 bytes per replacement, §0 precedence"),
    TH_CASE(t_limit_regions, "CONTRACTS §6 guest regions (B3)"),
    TH_CASE(t_limit_faults, "gfxhost_testing.h GFXHOST_MAX_FAULTS"),
    TH_CASE(t_limit_variant_text, "CONTRACTS §6 variant text (config)"),
    TH_CASE(t_limit_variant_text_add, "CONTRACTS §6 variant text; §1.5 add_variants"),
};
TH_MAIN(cases)
