// B2: version constants, the NXGLUE_ABI and the ABI / API version checks at create.
// F5.9 (E_ABI), F1.8 (nvn_api); CONTRACTS §1.1, §1.2.
// SPDX-License-Identifier: MIT
#include "b2.h"

static void t_version_constants_defined(void) {   // N4.6: every format and contract has its own constant (header)
    // Values are 1 in this draft (version 1 of each); the check is that each exists and is nonzero.
    const uint32_t v[] = { NXGLUE_ABI, GFXHOST_PLUGIN_ABI, GFXHOST_GLSL_ABI, GFXHOST_CACHE_FORMAT, GFXHOST_HASH_V1,
                           GFXHOST_TEXKEY_V1, GFXHOST_VARIANTS_FMT_V1, GFXHOST_RULES_FMT_V1, GFXHOST_PACK_FORMAT_V1,
                           GFXHOST_DRIVER_ENV_V1 };
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) EXPECT(v[i] != 0);
}

static void t_abi_leaves_last_error(void) {   // §0 r5: calls that can't fail never touch the last error
    b2_leave_error();
    uint32_t before = gfxhost_last_error(NULL, NULL, 0);
    (void)gfxhost_version();
    (void)gfxhost_result_name(GFXHOST_OK);
    EXPECT_EQ(gfxhost_last_error(NULL, NULL, 0), before);
}

static void *abi_from_thread(void *arg) {
    uint32_t *out = arg;
    out[0] = NXGLUE_ABI;
    out[1] = gfxhost_version();
    return NULL;
}
static void t_abi_version_any_thread(void) {   // CONTRACTS §1.1: any lane, thread-safe, no instance needed
    uint32_t got[2] = { 0, 0 };
    pthread_t t;
    pthread_create(&t, NULL, abi_from_thread, got);
    pthread_join(t, NULL);
    EXPECT_EQ(got[0], NXGLUE_ABI);
    EXPECT(got[1] != 0 && got[1] == gfxhost_version());
}

static void t_create_host_abi_mismatch(void) {   // CONTRACTS §1.2 Pre / E_ABI; F5.9;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.host_abi = NXGLUE_ABI + 1;
    b2_create_fails(&e, GFXHOST_E_ABI);
    e.cfg.host_abi = 0;
    b2_create_fails(&e, GFXHOST_E_ABI);
    e.cfg.host_abi = 41u;   // a former per-library number: one library version now (S2L F2)
    b2_create_fails(&e, GFXHOST_E_ABI);
    b2_destroy(&e);
}

// S2L F2: host_abi is NXGLUE_ABI; that creates
static void t_create_host_abi_one_version(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.host_abi = NXGLUE_ABI;
    b2_create(&e);
    b2_destroy(&e);
}

static void t_create_plugin_abi_mismatch(void) {   // CONTRACTS §1.2 E_ABI; "Binary interface"; N4.3
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin a, b;
    b2_plugin(&a, "b2-good");
    b2_plugin(&b, "b2-old-abi");
    b.abi = GFXHOST_PLUGIN_ABI + 1;
    const GfxhostPlugin *pl[2] = { &a, &b };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 2;
    b2_create_fails(&e, GFXHOST_E_ABI);
    b.abi = GFXHOST_PLUGIN_ABI;
    GfxhostInstance *inst = b2_create(&e);      // the same config with matching versions works
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_create_effect_plugin_abi_mismatch(void) {   // §1.2 E_ABI: effect modules are plugins
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin mp;
    b2_plugin(&mp, "b2-effect");
    mp.abi = GFXHOST_PLUGIN_ABI + 7;
    GfxhostEffectModule m = { .size = sizeof m, .api = 1, .name = "b2fx", .plugin = &mp };
    const GfxhostEffectModule *em[1] = { &m };
    e.cfg.effects = em;
    e.cfg.effect_count = 1;
    b2_create_fails(&e, GFXHOST_E_ABI);
    b2_destroy(&e);
}

static void t_create_nvn_api(void) {   // CONTRACTS §1.2: E_UNSUPPORTED for nvn_api newer than known; 0 = 53.207
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.nvn_api = 0xFFFFu << 16 | 0xFFFFu;
    b2_create_fails(&e, GFXHOST_E_UNSUPPORTED);
    e.cfg.nvn_api = 0;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
    B2Env f;
    b2_env_init(&f, B2_SYNC);
    f.cfg.nvn_api = (53u << 16) | 207u;   // the version LAS Recomp's runtime answers (nvn_queries.tsv rows 0-1, la-value)
    inst = b2_create(&f);
    CHECK(inst != NULL);
    b2_destroy(&f);
}

static const th_case cases[] = {
    TH_CASE(t_version_constants_defined, "N4.6; "),
    TH_CASE(t_abi_leaves_last_error, "CONTRACTS §0 r5 last_error rule"),
    TH_CASE(t_abi_version_any_thread, "CONTRACTS §0 lanes, §1.1"),
    TH_CASE(t_create_host_abi_mismatch, "CONTRACTS §1.2 E_ABI; F5.9"),
    TH_CASE(t_create_host_abi_one_version, "S2L F2 (one library version, NXGLUE_ABI)"),
    TH_CASE(t_create_plugin_abi_mismatch, "CONTRACTS §1.2 E_ABI; F5.9; N4.3"),
    TH_CASE(t_create_effect_plugin_abi_mismatch, "CONTRACTS §1.2 E_ABI; F5.9"),
    TH_CASE(t_create_nvn_api, "CONTRACTS §1.2 E_UNSUPPORTED; F1.8, F5.9"),
};
TH_MAIN(cases)
