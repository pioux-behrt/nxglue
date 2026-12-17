// White-box tests of the per-game store (src/api/store.c, CONTRACTS §2.5 r6 / r7): reading the
// seen list (header, bad and torn lines, hex case) into prewarm's work, GFXHOST_CACHE_RESET at the freeze for a
// fallback id, and the root lock's GFXHOST_FAULT_LOCK_BUSY point. The config-id reset is tests/b2/t_settings.c.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static GfxhostCacheState state(GfxhostInstance *inst) {
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    return cs;
}
static void config_id(B2Env *e) {
    e->cfg.game_id_len = 2;
    e->cfg.game_id[0] = 0x5e, e->cfg.game_id[1] = 0xe7;
}
static void game_dir_of(B2Env *e, char *out, size_t n) {   // a first create gives the folder
    GfxhostInstance *inst = b2_create(e);
    snprintf(out, n, "%s", state(inst).game_dir);
    b2_destroy(e);
}

static void t_lib_seen_list_read(void) {   // §2.5 r7: header, records, ignored lines; prewarm's work list
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    config_id(&e);
    char dir[GFXHOST_CACHE_PATH_MAX], p[GFXHOST_CACHE_PATH_MAX + 16];
    game_dir_of(&e, dir, sizeof dir);
    snprintf(p, sizeof p, "%s/seen.txt", dir);
    char text[1024];
    snprintf(text, sizeof text,
             "gfxhost-seen %u\n"
             "fs 3f2a9c0011d4e5b6 0x5 0123456789abcdef0123456789abcdef\n"
             "VS 3F2A9C0011D4E5B7 0X0 0123456789ABCDEF0123456789ABCDEF\n"   // stage token is lowercase only: ignored
             "vs 3F2A9C0011D4E5B7 0X1f 0123456789ABCDEF0123456789ABCDEF\n"  // hex in either case
             "gs 00000000000000 0x0 0123456789abcdef0123456789abcdef\n"     // short hash: ignored
             "cs 0000000000000000 0x0 0123456789abcdef0123456789abcdef\n"   // hash 0: ignored
             "\n"
             "tes 1111111111111111 0x2 0123456789abcdef01234567",          // torn last line: ignored
             GFXHOST_CACHE_FORMAT);
    b2_write_file(p, text);
    GfxhostInstance *inst = b2_create(&e);
    pthread_mutex_lock(&inst->lock);
    CHECK_EQ(inst->seen_count, 2);
    EXPECT_EQ(inst->seen[0].stage, GFXHOST_STAGE_FS);
    EXPECT_EQ(inst->seen[0].hash, 0x3f2a9c0011d4e5b6ull);
    EXPECT_EQ(inst->seen[0].variant, 5);
    EXPECT_EQ(inst->seen[0].key[0], 0x01);
    EXPECT_EQ(inst->seen[0].key[15], 0xef);
    EXPECT_EQ(inst->seen[1].stage, GFXHOST_STAGE_VS);
    EXPECT_EQ(inst->seen[1].variant, 0x1f);
    pthread_mutex_unlock(&inst->lock);
    GfxhostCacheState cs = state(inst);
    EXPECT_EQ(cs.prewarm_state, GFXHOST_PREWARM_RUNNING);
    EXPECT_EQ(cs.prewarm_total, 2);
    gfxhost_run_jobs(inst, 0);
    cs = state(inst);
    EXPECT_EQ(cs.prewarm_state, GFXHOST_PREWARM_DONE);
    EXPECT_EQ(cs.prewarm_done, 2);
    b2_destroy(&e);
    // another header: the whole list is ignored
    snprintf(text, sizeof text, "gfxhost-seen %u\nfs 3f2a9c0011d4e5b6 0x5 0123456789abcdef0123456789abcdef\n",
             GFXHOST_CACHE_FORMAT + 1);
    b2_write_file(p, text);
    inst = b2_create(&e);
    EXPECT_EQ(state(inst).prewarm_total, 0);
    b2_destroy(&e);
    b2_rmrf(e.root);
}

static uint8_t g_code[256];
static GfxhostShaderBlob blob(void) {
    for (unsigned i = 0; i < 256; i++) g_code[i] = (uint8_t)(i * 29 + 3);
    GfxhostShaderBlob b = { .size = sizeof b, .stage = GFXHOST_STAGE_VS, .code = g_code, .len = 256, .const_offset = 192,
                          .const_size = 64 };
    return b;
}
static void freeze(GfxhostInstance *inst) {
    GfxhostShaderBlob b = blob();
    CHECK_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_OK);
}

static void t_lib_reset_at_freeze(void) {   // §2.5 r6: a fallback id's reset runs at the freeze
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    GfxhostInstance *inst = b2_create(&e);
    freeze(inst);
    GfxhostCacheState cs = state(inst);
    char dir[GFXHOST_CACHE_PATH_MAX], pso[GFXHOST_CACHE_PATH_MAX], p[GFXHOST_CACHE_PATH_MAX + 64];
    snprintf(dir, sizeof dir, "%s", cs.game_dir);
    snprintf(pso, sizeof pso, "%s", cs.pipeline_file);
    b2_destroy(&e);
    static const char key[] = "ab000000000000000000000000000042";
    char spv[GFXHOST_CACHE_PATH_MAX + 64], text[256];
    snprintf(spv, sizeof spv, "%s/v%u/spirv/ab/%s.spv", e.root, GFXHOST_CACHE_FORMAT, key);
    b2_write_file(spv, "spv");
    snprintf(p, sizeof p, "%s/seen.txt", dir);
    snprintf(text, sizeof text, "gfxhost-seen %u\nvs 0123456789abcdef 0x0 %s\n", GFXHOST_CACHE_FORMAT, key);
    b2_write_file(p, text);
    snprintf(p, sizeof p, "%s/sub/file", dir);
    b2_write_file(p, "x");
    b2_write_file(pso, "pso");
    // without the reset the list is prewarm's work
    inst = b2_create(&e);
    freeze(inst);
    EXPECT_EQ(state(inst).prewarm_total, 1);
    b2_destroy(&e);
    // with it, the same freeze clears this game's caches first
    GfxhostSetting s = { .size = sizeof s, .key = "GFXHOST_CACHE_RESET", .value = "1" };
    e.cfg.settings = &s;
    e.cfg.setting_count = 1;
    inst = b2_create(&e);
    snprintf(p, sizeof p, "%s/seen.txt", dir);
    EXPECT(b2_exists(p));                                   // OPEN: nothing touched before the freeze
    freeze(inst);
    cs = state(inst);
    EXPECT_STR(cs.game_dir, dir);
    EXPECT(b2_exists(dir));                                  // the folder stays, empty
    EXPECT_EQ(b2_tree_count(dir), 0);
    EXPECT(!b2_exists(pso));
    EXPECT(!b2_exists(spv));
    EXPECT_EQ(cs.prewarm_total, 0);
    EXPECT_EQ(cs.io_errors, 0);
    b2_destroy(&e);
    b2_rmrf(e.root);
}

static void t_lib_reset_off_values(void) {   // only "1" resets
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    config_id(&e);
    char dir[GFXHOST_CACHE_PATH_MAX], p[GFXHOST_CACHE_PATH_MAX + 16];
    game_dir_of(&e, dir, sizeof dir);
    snprintf(p, sizeof p, "%s/keep", dir);
    static const char *vals[] = { "0", "yes", "true" };
    for (int i = 0; i < 3; i++) {
        b2_write_file(p, "x");
        GfxhostSetting s = { .size = sizeof s, .key = "GFXHOST_CACHE_RESET", .value = vals[i] };
        e.cfg.settings = &s;
        e.cfg.setting_count = 1;
        b2_create(&e);
        EXPECT(b2_exists(p));
        b2_destroy(&e);
    }
    b2_rmrf(e.root);
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
static void t_lib_root_lock_busy(void) {   // GFXHOST_FAULT_LOCK_BUSY: the reset waits for the root lock
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    config_id(&e);
    GfxhostSetting s = { .size = sizeof s, .key = "GFXHOST_CACHE_RESET", .value = "1" };
    e.cfg.settings = &s;
    e.cfg.setting_count = 1;
    GfxhostFault f = { .size = sizeof f, .point = GFXHOST_FAULT_LOCK_BUSY, .after_n = 0, .count = 1, .arg = 150 };
    e.test.faults = &f;
    e.test.fault_count = 1;
    uint64_t t0 = now_ms();
    GfxhostInstance *inst = b2_create(&e);
    EXPECT(now_ms() - t0 >= 150);
    uint64_t reached = 0, fired = 0;
    CHECK_RES(gfxhost_test_fault_counts(inst, GFXHOST_FAULT_LOCK_BUSY, &reached, &fired), GFXHOST_OK);
    EXPECT_EQ(reached, 1);
    EXPECT_EQ(fired, 1);
    char lock[GFXHOST_CACHE_PATH_MAX + 8];
    snprintf(lock, sizeof lock, "%s/.lock", e.root);
    EXPECT(b2_exists(lock));
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_seen_list_read, "CONTRACTS §2.5 r7 seen list; prewarm (white-box)"),
    TH_CASE(t_lib_reset_at_freeze, "CONTRACTS §2.5 r6 GFXHOST_CACHE_RESET, fallback id (white-box)"),
    TH_CASE(t_lib_reset_off_values, "CONTRACTS §2.5 r6 (white-box)"),
    TH_CASE(t_lib_root_lock_busy, "CONTRACTS §2.5 Locks, §4 GFXHOST_FAULT_LOCK_BUSY (white-box)"),
};
TH_MAIN(cases)
