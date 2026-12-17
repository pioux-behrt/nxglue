// B2: the game id (config id or fallback), its freeze, GFXHOST_FROZEN, and gfxhost_prep_add's results.
// (B2: config id folder at create, no per-game files without an id, prep_add(0, PREP_LAST)
// OPEN -> OFF; B3: the fallback id from code), F5.16; CONTRACTS §1.5 (prep_add), §1.12, §2.5 (game id state
// machine), §3 (id_name / game_dir / pipeline_file), §6;. prep_add with blobs is B3
// (CONTRACTS §1.12): those tests are kept and skipped.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"

static uint8_t g_code[4][256];
static GfxhostShaderBlob blob(unsigned which) {   // distinct synthetic stage blobs (no game data)
    CHECK(which < 4);
    for (unsigned i = 0; i < 256; i++) g_code[which][i] = (uint8_t)(i * (which + 3) + which);
    GfxhostShaderBlob b;
    memset(&b, 0, sizeof b);
    b.size = (uint32_t)sizeof b;
    b.stage = GFXHOST_STAGE_FS;
    b.code = g_code[which];
    b.len = 256;
    b.const_offset = 192;
    b.const_size = 64;
    return b;
}

static GfxhostCacheState cache_state(GfxhostInstance *inst) {
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    return cs;
}
static uint32_t background_depth(GfxhostInstance *inst) {
    GfxhostQueueStats qs[3];
    memset(qs, 0, sizeof qs);
    for (int i = 0; i < 3; i++) qs[i].size = (uint32_t)sizeof qs[i];
    CHECK_EQ(gfxhost_queue_stats(inst, qs, 3), 3);
    for (int i = 0; i < 3; i++)
        if (qs[i].job_class == GFXHOST_JOB_BACKGROUND) return qs[i].depth;
    CHECKF(0, "no BACKGROUND record in gfxhost_queue_stats");
    return 0;
}
static const GfxhostShaderBlob g_none;   // a non-NULL pointer for n = 0 (§1.5 r5: NULL or not)

static int ends_with(const char *s, const char *tail) {
    size_t a = strlen(s), b = strlen(tail);
    return a >= b && strcmp(s + a - b, tail) == 0;
}
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
// §2.5 / header r6: "id-" + the config id in lowercase hex, two digits per byte, in byte order
static void expect_config_id_name(const char *got, const uint8_t *id, uint32_t len) {
    char want[GFXHOST_CACHE_ID_NAME_MAX] = "id-";
    for (uint32_t i = 0; i < len; i++) snprintf(want + 3 + 2 * i, 3, "%02x", id[i]);
    CHECKF(strcmp(got, want) == 0, "id_name \"%s\", want \"%s\"", got, want);
}

static void t_id_open_after_create(void) {   // §2.5 (create, no id) -> OPEN, prewarm WAITING; F4.10
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs = cache_state(inst);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_OPEN);         // never GFXHOST_ID_NONE on a live instance (header r5)
    EXPECT_EQ(cs.prewarm_state, GFXHOST_PREWARM_WAITING);
    EXPECT_EQ(cs.id_frozen_serial, 0);
    EXPECT_EQ(cs.reserved0, 0);
    EXPECT_STR(cs.id_name, "");                    // §3: "" while OPEN / OFF
    EXPECT_EQ(cs.flags, 0);
    EXPECT_STR(cs.game_dir, "");
    EXPECT(cs.pipeline_file[0] == '/');            // absolute
    EXPECT(ends_with(cs.pipeline_file, "/pipelines-_noid.bin"));   // §2.5 OPEN; §3 "…-_noid.bin until a freeze"
    EXPECT(strncmp(cs.pipeline_file, e.root, strlen(e.root)) == 0);
    b2_destroy(&e);
}

static void t_id_config(void) {   // §2.5 (create, game_id_len > 0) -> CONFIG; §3 names; §1.12 prep_add(0, LAST)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = 16;
    for (int i = 0; i < 16; i++) e.cfg.game_id[i] = (uint8_t)(0xB2 ^ (i * 17));
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs = cache_state(inst);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_CONFIG);
    expect_config_id_name(cs.id_name, e.cfg.game_id, 16);
    EXPECT_EQ(cs.flags, 0);                        // header r6 GFXHOST_CACHE_F_*: the folder was made
    EXPECT_EQ(cs.reserved1, 0);
    char tail[GFXHOST_CACHE_ID_NAME_MAX + 16];
    snprintf(tail, sizeof tail, "/pipelines-%s.bin", cs.id_name);
    EXPECT(ends_with(cs.pipeline_file, tail));     // §2.5 "pipelines-id-<hex>.bin"
    // a config id ignores the freeze step (§1.12: OK)
    EXPECT_RES(gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_CONFIG);
    b2_destroy(&e);
}

static void t_id_config_prewarm_and_code(void) {   // §2.5 prewarm RUNNING -> DONE with CONFIG; prep_add with code
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = 16;
    for (int i = 0; i < 16; i++) e.cfg.game_id[i] = (uint8_t)(0xB2 ^ i);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs = cache_state(inst);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_CONFIG);
    EXPECT(cs.prewarm_state == GFXHOST_PREWARM_RUNNING || cs.prewarm_state == GFXHOST_PREWARM_DONE);
    gfxhost_run_jobs(inst, 0);
    cs = cache_state(inst);
    EXPECT_EQ(cs.prewarm_state, GFXHOST_PREWARM_DONE);
    EXPECT_EQ(cs.prewarm_done, cs.prewarm_total);
    // a config id ignores prep_add's id handling: no freeze, no GFXHOST_FROZEN (§1.5 Post)
    GfxhostShaderBlob b = blob(0);
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostShaderBlob b1 = blob(1);
    EXPECT_RES(gfxhost_prep_add(inst, &b1, 1, 0), GFXHOST_OK);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_CONFIG);
    b2_destroy(&e);
}

static void t_id_logged(void) {   // §2.5 r12: create's INFO line names the content id, or says there is none (G5)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = 4;
    memcpy(e.cfg.game_id, "\xb2\x05\x00\xff", 4);
    b2_create(&e);
    CHECKF(strstr(b2_last_log, "game id-b20500ff") != NULL, "log \"%s\"", b2_last_log);
    b2_destroy(&e);
    B2Env f;
    b2_env_init(&f, B2_SYNC);
    b2_create(&f);
    CHECKF(strstr(b2_last_log, "no content id") != NULL, "log \"%s\"", b2_last_log);
    b2_destroy(&f);
}

static void t_id_config_length(void) {   // §1.2 E_INVALID game_id_len > 32; §6 game id 32 bytes
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = GFXHOST_MAX_GAME_ID + 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    e.cfg.game_id_len = GFXHOST_MAX_GAME_ID;
    memset(e.cfg.game_id, 0x5A, sizeof e.cfg.game_id);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_CONFIG);
    b2_destroy(&e);
}

static void t_id_freeze_prep_last(void) {   // §2.5 OPEN -> FROZEN (id_frozen_by 1) on PREP_LAST with code; F4.10
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b[2] = { blob(0), blob(1) };
    CHECK_RES(gfxhost_prep_add(inst, &b[0], 1, 0), GFXHOST_OK);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN);     // still open without the flag
    CHECK_RES(gfxhost_prep_add(inst, &b[1], 1, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostCacheState cs = cache_state(inst);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_FROZEN);
    EXPECT_EQ(cs.id_frozen_by, 1);
    EXPECT_EQ(cs.id_frozen_serial, 0);                        // froze before any present (§3, header)
    EXPECT(cs.prewarm_state == GFXHOST_PREWARM_RUNNING || cs.prewarm_state == GFXHOST_PREWARM_DONE);
    b2_destroy(&e);
}

static void t_id_off_empty(void) {   // §2.5 OPEN -> OFF on PREP_LAST with an empty set; prewarm OFF; §1.12
    for (int with_ptr = 0; with_ptr < 2; with_ptr++) {   // §1.5 r5: blobs NULL or not with n 0
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostInstance *inst = b2_create(&e);
        b2_leave_error();
        CHECK_RES(gfxhost_prep_add(inst, with_ptr ? &g_none : NULL, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
        EXPECT_EQ(b2_err_len(inst), 0);
        GfxhostCacheState cs = cache_state(inst);
        EXPECT_EQ(cs.id_state, GFXHOST_ID_OFF);
        EXPECT_EQ(cs.prewarm_state, GFXHOST_PREWARM_OFF);
        EXPECT_EQ(cs.id_frozen_by, 0);
        EXPECT_STR(cs.id_name, "");
        EXPECT_STR(cs.game_dir, "");
        EXPECT(ends_with(cs.pipeline_file, "/pipelines-_noid.bin"));   // §2.5 OFF: the pipeline cache is _noid
        // OFF + the freeze step again: OK, still OFF (§2.5 "OFF | prep_add | OFF | OK")
        EXPECT_RES(gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
        EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OFF);
        b2_destroy(&e);
    }
}

static void t_id_off_prep_add_code(void) {   // §2.5 OFF + prep_add with code: OK, not FROZEN; §1.5 n 0 no flag
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_RES(gfxhost_prep_add(inst, NULL, 0, 0), GFXHOST_OK);          // n 0 without PREP_LAST: a no-op
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    // OFF + prep_add: OK, not FROZEN (FROZEN is only for a frozen id); the id stays OFF
    GfxhostShaderBlob b = blob(2);
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_OK);
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_OK);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OFF);
    b2_destroy(&e);
}

static void t_frozen_result(void) {   // §1.5 GFXHOST_FROZEN (success) when frozen and a blob is new; §2.5 FROZEN
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b[3] = { blob(0), blob(1), blob(2) };
    CHECK_RES(gfxhost_prep_add(inst, &b[0], 1, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostResult r = gfxhost_prep_add(inst, &b[1], 1, 0);
    CHECK_RES(r, GFXHOST_FROZEN);
    CHECK(GFXHOST_SUCCEEDED(r));
    EXPECT_RES(gfxhost_prep_add(inst, &b[0], 1, 0), GFXHOST_OK);          // a duplicate: nothing new to the id set
    EXPECT_RES(gfxhost_prep_add(inst, &b[1], 1, 0), GFXHOST_OK);          // also already seen
    GfxhostShaderBlob mix[2] = { b[0], b[2] };                          // one known, one new
    EXPECT_RES(gfxhost_prep_add(inst, mix, 2, 0), GFXHOST_FROZEN);
    EXPECT_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    GfxhostCacheState cs = cache_state(inst);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_FROZEN);
    EXPECT_EQ(cs.id_frozen_by, 1);
    b2_destroy(&e);
}

static void t_id_reset_unchanged(void) {   // §2.5 FROZEN / CONFIG / OFF: gfxhost_reset leaves the id
    {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostInstance *inst = b2_create(&e);
        GfxhostShaderBlob b = blob(0);
        CHECK_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_OK);
        gfxhost_reset(inst);
        EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_FROZEN);
        GfxhostShaderBlob b1 = blob(1);
        EXPECT_RES(gfxhost_prep_add(inst, &b1, 1, 0), GFXHOST_FROZEN);   // still frozen after the reset
        b2_destroy(&e);
    }
    {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostInstance *inst = b2_create(&e);
        CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
        gfxhost_reset(inst);
        EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OFF);
        b2_destroy(&e);
    }
    {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        e.cfg.game_id_len = 8;
        GfxhostInstance *inst = b2_create(&e);
        gfxhost_reset(inst);
        EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_CONFIG);
        b2_destroy(&e);
    }
}

static void t_id_reset_off_config(void) {   // §2.5 CONFIG / OFF; §1.12 r6: in B2 reset leaves ids unchanged
    {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostInstance *inst = b2_create(&e);
        CHECK_RES(gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
        gfxhost_reset(inst);
        EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OFF);
        b2_destroy(&e);
    }
    {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        e.cfg.game_id_len = 8;
        memset(e.cfg.game_id, 0x42, 8);
        GfxhostInstance *inst = b2_create(&e);
        char before[GFXHOST_CACHE_ID_NAME_MAX];
        snprintf(before, sizeof before, "%s", cache_state(inst).id_name);
        gfxhost_reset(inst);
        GfxhostCacheState cs = cache_state(inst);
        EXPECT_EQ(cs.id_state, GFXHOST_ID_CONFIG);
        EXPECT_STR(cs.id_name, before);
        b2_destroy(&e);
    }
}

// C1: blobs is an array, so every element's size must be sizeof(GfxhostShaderBlob): smaller and
// larger are both E_INVALID (a larger size is accepted only for single structs). C1 comes before the B3
// E_UNSUPPORTED of prep_add with code, so B2 runs it.
static void t_prep_add_element_size(void) {   // §0 C1 array elements; §1.5; §1.12
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b = blob(0);
    b.size = (uint32_t)sizeof b + 8;
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_E_INVALID);
    b.size = (uint32_t)sizeof b - 8;
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_E_INVALID);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN);   // C5: no freeze
    b2_destroy(&e);
}

// ---- gfxhost_prep_add results with code (§1.5): B3 (CONTRACTS §1.12)

static void t_prep_add_const_offset_zero(void) {   // §1.5 E_INVALID: const_offset 0 (no code); C5: no freeze
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b = blob(0);
    b.const_offset = 0;
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, GFXHOST_PREP_LAST), GFXHOST_E_INVALID);
    CHECK(b2_err_len(inst) > 0);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN);
    EXPECT_EQ(background_depth(inst), 0);
    b2_destroy(&e);
}

static void t_prep_add_len_short(void) {   // §1.5 E_INVALID: len < const_offset + const_size;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b = blob(0);
    b.len = b.const_offset + b.const_size - 1;
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_E_INVALID);
    b.len = b.const_offset + b.const_size;               // exactly enough: accepted
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_OK);
    b2_destroy(&e);
}

static void t_prep_add_blob_size_limit(void) {   // §1.5 / §6: const_offset + const_size > GFXHOST_MAX_BLOB_BYTES
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint8_t *big = calloc(1, (size_t)GFXHOST_MAX_BLOB_BYTES + 1);
    CHECK(big != NULL);
    for (uint32_t i = 0; i < 4096; i++) big[i] = (uint8_t)(i * 7);
    GfxhostShaderBlob b = { .size = sizeof b, .stage = GFXHOST_STAGE_FS, .code = big,
                          .len = (uint64_t)GFXHOST_MAX_BLOB_BYTES + 1, .const_offset = GFXHOST_MAX_BLOB_BYTES - 4096,
                          .const_size = 4097 };
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_E_INVALID);
    b.const_size = 4096;                                  // exactly the limit
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_OK);
    free(big);
    b2_destroy(&e);
}

static void t_prep_add_batch_all_or_nothing(void) {   // §1.5 "the whole batch is rejected (C5)"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b[3] = { blob(0), blob(1), blob(2) };
    b[2].const_offset = 0;
    EXPECT_RES(gfxhost_prep_add(inst, b, 3, GFXHOST_PREP_LAST), GFXHOST_E_INVALID);
    EXPECT_EQ(background_depth(inst), 0);                // no blob of the batch was queued
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN); // and PREP_LAST did not freeze
    b2_destroy(&e);
}

static void t_prep_add_queues_background(void) {   // §1.5 Post: copied and queued as BACKGROUND jobs; duplicates
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b[3] = { blob(0), blob(1), blob(0) };    // the third repeats the first
    CHECK_RES(gfxhost_prep_add(inst, b, 3, 0), GFXHOST_OK);
    memset(g_code, 0xEE, sizeof g_code);                     // copied at the call
    EXPECT_EQ(background_depth(inst), 2);
    GfxhostShaderBlob again = blob(1);                         // same bytes as b[1]: a duplicate of an earlier batch
    CHECK_RES(gfxhost_prep_add(inst, &again, 1, 0), GFXHOST_OK);
    EXPECT_EQ(background_depth(inst), 2);
    CHECK(gfxhost_run_jobs(inst, 0) >= 2);
    EXPECT_EQ(background_depth(inst), 0);
    b2_destroy(&e);
}

static void t_prep_add_invalid_args(void) {   // C1: element size, NULL blobs with n > 0
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    // the C1 half is B2 too: §0 puts C1 before every row code (E_UNSUPPORTED for code in a B2 build, §1.12)
    GfxhostShaderBlob b[2] = { blob(0), blob(1) };
    b[1].size = (uint32_t)sizeof b[1] + 8;
    EXPECT_RES(gfxhost_prep_add(inst, b, 2, 0), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_prep_add(inst, NULL, 1, 0), GFXHOST_E_INVALID);
    GfxhostShaderBlob c = blob(0);
    c.code = NULL;
    EXPECT_RES(gfxhost_prep_add(inst, &c, 1, 0), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_prep_add(inst, &c, 1, GFXHOST_PREP_LAST), GFXHOST_E_INVALID);
    GfxhostCacheState cs = { .size = sizeof cs };          // C5: the C1 failure with PREP_LAST froze nothing
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_OPEN);
    EXPECT_EQ(background_depth(inst), 0);                 // and queued nothing
    b2_destroy(&e);
}

static void t_prep_add_batch_limit(void) {   // §1.5 Pre, §6: n over GFXHOST_MAX_PREP_BATCH -> E_LIMIT
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob *b = malloc(((size_t)GFXHOST_MAX_PREP_BATCH + 1) * sizeof *b);
    CHECK(b != NULL);
    GfxhostShaderBlob one = blob(3);
    for (uint32_t i = 0; i <= GFXHOST_MAX_PREP_BATCH; i++) b[i] = one;   // duplicates: cheap, and valid
    EXPECT_RES(gfxhost_prep_add(inst, b, GFXHOST_MAX_PREP_BATCH + 1, GFXHOST_PREP_LAST), GFXHOST_E_LIMIT);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN);
    EXPECT_RES(gfxhost_prep_add(inst, b, GFXHOST_MAX_PREP_BATCH, 0), GFXHOST_OK);
    free(b);
    b2_destroy(&e);
}

static void t_prep_add_unknown_flag(void) {   // §0: unknown flag bits are ignored (no freeze without PREP_LAST)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b = blob(0);
    EXPECT_RES(gfxhost_prep_add(inst, &b, 1, 1u << 9), GFXHOST_OK);
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN);
    b2_destroy(&e);
}

static void t_prep_add_unknown_stage(void) {   // §1.5 r5 E_INVALID: a stage other than 0 and VS..CS (ANY included)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    const uint32_t bad[] = { GFXHOST_STAGE_CS + 1, GFXHOST_STAGE_ANY, 99 };
    for (int i = 0; i < 3; i++) {
        GfxhostShaderBlob b = blob(0);
        b.stage = bad[i];
        EXPECT_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_E_INVALID);
    }
    GfxhostShaderBlob z = blob(1);
    z.stage = 0;                                          // 0 = decode the header: accepted
    EXPECT_RES(gfxhost_prep_add(inst, &z, 1, 0), GFXHOST_OK);
    EXPECT_EQ(background_depth(inst), 1);
    b2_destroy(&e);
}

// ---- per-game files

// §2.5 names: per-game folders and pipeline files start "fb-" / "id-" (games/fb-..., pipelines-fb-...). A driver
// folder is "<uuid hex>-<env hash hex>" and may contain "fb-" anywhere but at its start, so match the prefix.
static void no_per_game_files(const char *root) {
    EXPECT_EQ(b2_tree_find_prefix(root, "fb-"), 0);
    EXPECT_EQ(b2_tree_find_prefix(root, "id-"), 0);
    EXPECT_EQ(b2_tree_find_prefix(root, "pipelines-fb-"), 0);
    EXPECT_EQ(b2_tree_find_prefix(root, "pipelines-id-"), 0);
    EXPECT_EQ(b2_tree_find(root, "seen.txt"), 0);
    EXPECT_EQ(b2_tree_find(root, "gmem_chunks"), 0);
}

static void t_no_id_no_code_no_files(void) {   // F4.10 check; §2.5 OFF: per-game layers stay off
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.opts |= B2_KEEP_DIR;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, &g_none, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    b2_destroy(&e);                                       // a full destroy saves the caches
    no_per_game_files(e.root);
    b2_rmrf(e.root);
}

static void t_no_id_open_at_destroy_no_files(void) {   // §2.5 OPEN: nothing per game, even when the id never froze
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.opts |= B2_KEEP_DIR;
    b2_create(&e);
    b2_destroy(&e);
    no_per_game_files(e.root);
    b2_rmrf(e.root);
}

static void t_no_per_game_files_before_freeze(void) {   // §2.5 OPEN: "nothing is written to any per-game file"
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.opts |= B2_KEEP_DIR;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob b[2] = { blob(0), blob(1) };
    CHECK_RES(gfxhost_prep_add(inst, b, 2, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    no_per_game_files(e.root);                            // still OPEN: nothing per game yet
    EXPECT_EQ(cache_state(inst).id_state, GFXHOST_ID_OPEN);
    b2_destroy(&e);
    b2_rmrf(e.root);
}

static void t_config_id_folder(void) {   // §1.2 Post, §2.5 r5: games/id-<hex> exists when create returns; §3
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.opts |= B2_KEEP_DIR;
    e.cfg.game_id_len = 4;
    const uint8_t id[4] = { 0x00, 0xAB, 0x0C, 0xFF };
    memcpy(e.cfg.game_id, id, 4);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCacheState cs = cache_state(inst);
    EXPECT_STR(cs.id_name, "id-00ab0cff");               // lowercase, byte order (§2.5 hex rule r6)
    EXPECT_EQ(cs.flags, 0);
    char want[GFXHOST_CACHE_PATH_MAX];                      //  cache layout: <root>/v<N>/games/id-<hex>
    snprintf(want, sizeof want, "%s/v%u/games/id-00ab0cff", e.root, GFXHOST_CACHE_FORMAT);
    EXPECT_STR(cs.game_dir, want);
    EXPECT(is_dir(cs.game_dir));                          // exists from the moment it is set
    EXPECT_EQ(b2_tree_find(e.root, "fb-"), 0);
    char dir[GFXHOST_CACHE_PATH_MAX];
    snprintf(dir, sizeof dir, "%s", cs.game_dir);
    b2_destroy(&e);
    EXPECT(is_dir(dir));                                  // destroy keeps it
    b2_rmrf(e.root);
}

static void t_config_id_failed_create_no_folder(void) {   // §1.2 Post (error): nothing written to the cache root
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.game_id_len = 4;
    memset(e.cfg.game_id, 0x11, 4);
    GfxhostSetting bad = { .size = sizeof bad, .key = "NOT_GFXHOST", .value = "1" };
    e.cfg.settings = &bad;
    e.cfg.setting_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    EXPECT_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}
static void t_freeze_first_present(void) {   // §2.5 OPEN -> FROZEN (id_frozen_by 2) at the first recorded present
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostShaderBlob b = blob(0);
    CHECK_RES(gfxhost_prep_add(e.inst, &b, 1, 0), GFXHOST_OK);   // code, no PREP_LAST: the id stays OPEN
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    CHECK_RES(gfxhost_cache_state(e.inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_OPEN);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(e.inst, GFXHOST_EV_CACHE | GFXHOST_EV_FRAME, 8, 0, &q), GFXHOST_OK);
    nvs_present(s, 1);
    CHECK_RES(gfxhost_cache_state(e.inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.id_state, GFXHOST_ID_FROZEN);   // at the recording, before the frame runs
    EXPECT_EQ(cs.id_frozen_by, 2);
    EXPECT_EQ(cs.id_frozen_serial, 1);
    EXPECT(strncmp(cs.id_name, "fb-", 3) == 0);
    EXPECT(cs.game_dir[0] != 0 && access(cs.game_dir, F_OK) == 0);   // the folder exists before that EV_FRAME
    EXPECT_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    GfxhostEvent ev[8];
    uint32_t n = gfxhost_events_poll(q, ev, 8), cache_at = 99, frame_at = 99;
    for (uint32_t i = 0; i < n; i++) {
        if (ev[i].kind == 7u && cache_at == 99) cache_at = i;
        if (ev[i].kind == 0u) { frame_at = i; EXPECT_EQ(ev[i].a, 1); }
    }
    EXPECT(cache_at < frame_at && frame_at < n);   // EV_CACHE (the freeze), then that present's EV_FRAME
    nvs_present(s, 1);   // later presents change nothing
    CHECK_RES(gfxhost_cache_state(e.inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.id_frozen_serial, 1);
    gfxhost_events_close(q);
    nvs_close(s);
    b2_destroy(&e);
}
static void t_same_id_random_scan_timing(void) {   // F4.10 check: 10 runs, random scan timing, same id_name (§3)
    char first[GFXHOST_CACHE_ID_NAME_MAX] = "";
    srand(0xB2);
    for (int run = 0; run < 10; run++) {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostInstance *inst = b2_create(&e);
        GfxhostShaderBlob b[4] = { blob(0), blob(1), blob(2), blob(3) };
        for (int i = 3; i > 0; i--) {                     // a random order, in random batches
            int j = rand() % (i + 1);
            GfxhostShaderBlob t = b[i]; b[i] = b[j]; b[j] = t;
        }
        uint32_t at = 0;
        while (at < 4) {
            uint32_t n = 1 + (uint32_t)(rand() % (int)(4 - at));
            CHECK_SUCCEEDED(gfxhost_prep_add(inst, b + at, n, 0));
            at += n;
        }
        CHECK_RES(gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
        GfxhostCacheState cs = cache_state(inst);
        CHECK_EQ(cs.id_state, GFXHOST_ID_FROZEN);
        CHECK(strncmp(cs.id_name, "fb-", 3) == 0 && strlen(cs.id_name) == 35);
        if (run == 0) snprintf(first, sizeof first, "%s", cs.id_name);
        else EXPECT_STR(cs.id_name, first);
        b2_destroy(&e);
    }
}

static const th_case cases[] = {
    TH_CASE(t_id_open_after_create, "CONTRACTS §2.5; F4.10"),
    TH_CASE(t_id_config, "CONTRACTS §2.5, §3, §1.12; F4.10"),
    TH_CASE(t_id_config_prewarm_and_code, "CONTRACTS §2.5 prewarm, §1.5 (B3)"),
    TH_CASE(t_id_logged, "CONTRACTS §2.5 r12 one id per instance, logged; "),
    TH_CASE(t_id_config_length, "CONTRACTS §1.2, §6 game id; F4.10"),
    TH_CASE(t_id_freeze_prep_last, "CONTRACTS §2.5, §3; F4.10 (B3)"),
    TH_CASE(t_id_off_empty, "CONTRACTS §2.5, §1.5 r5, §1.12, §3; F4.10"),
    TH_CASE(t_id_off_prep_add_code, "CONTRACTS §2.5, §1.5 (B3)"),
    TH_CASE(t_frozen_result, "CONTRACTS §1.5 GFXHOST_FROZEN, §2.5; F4.10 (B3)"),
    TH_CASE(t_id_reset_unchanged, "CONTRACTS §2.5 (B3)"),
    TH_CASE(t_id_reset_off_config, "CONTRACTS §2.5, §1.2 reset, §1.12 r6"),
    TH_CASE(t_prep_add_element_size, "CONTRACTS §0 C1 (array elements), §1.5, §1.12"),
    TH_CASE(t_prep_add_const_offset_zero, "CONTRACTS §1.5 E_INVALID, §0 C5 (B3)"),
    TH_CASE(t_prep_add_len_short, "CONTRACTS §1.5; (B3)"),
    TH_CASE(t_prep_add_blob_size_limit, "CONTRACTS §1.5, §6 blob size (B3)"),
    TH_CASE(t_prep_add_batch_all_or_nothing, "CONTRACTS §1.5, §0 C5 (B3)"),
    TH_CASE(t_prep_add_queues_background, "CONTRACTS §1.5 Post; (B3)"),
    TH_CASE(t_prep_add_invalid_args, "CONTRACTS §0 C1 (B3)"),
    TH_CASE(t_prep_add_batch_limit, "CONTRACTS §1.5, §6 blobs per prep_add (B3)"),
    TH_CASE(t_prep_add_unknown_flag, "CONTRACTS §0 unknown bits (B3)"),
    TH_CASE(t_prep_add_unknown_stage, "CONTRACTS §1.5 r5 (B3)"),
    TH_CASE(t_no_id_no_code_no_files, "F4.10 check; CONTRACTS §2.5"),
    TH_CASE(t_no_id_open_at_destroy_no_files, "F4.10 check; CONTRACTS §2.5 OPEN"),
    TH_CASE(t_no_per_game_files_before_freeze, "CONTRACTS §2.5; F4.10 (B3)"),
    TH_CASE(t_config_id_folder, "CONTRACTS §1.2 Post, §2.5 r5, §3; F4.10"),
    TH_CASE(t_config_id_failed_create_no_folder, "CONTRACTS §1.2 Post; F5.8"),
    TH_CASE(t_freeze_first_present, "CONTRACTS §2.5 (B3)"),
    TH_CASE(t_same_id_random_scan_timing, "F4.10 check; CONTRACTS §3 id_name (B3)"),
};
TH_MAIN(cases)
