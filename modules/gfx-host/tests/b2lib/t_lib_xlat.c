// White-box tests of the translator in the library (src/api/xlat.c keys): mx.h
// blobs through prep_add become READY with their SPIR-V entry in the shared store; a second run finds the entries
// instead of compiling; each plugin's non-empty edit is part of the key and an empty one is not; an edit that
// names a snippet the plugin doesn't have is ignored (budget error); code that can't be translated, and stages the
// translator doesn't have, are FAILED; vertex SPIR-V carries NoContraction (spv_post.c). The seen list's records
// (seen.c, D37): appended at destroy, not repeated, nothing while OPEN, torn lines and other formats, the kill point.
// Re-translation (D39): a translation rule's toggles rebuild its shader under a new key, applied at a present;
// a replacement that doesn't match the original's interface is REPLACE_MISMATCH and left out.
// PICA200 GLSL (G2): text from src/pica/sh_glsl.c through gfxhost__xlat_glsl, stored and found again.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"
#include "mx.h"
#include "../../src/pica/sh.h"

#include <sys/wait.h>

static uint8_t g_vs[0x1000], g_fs[0x1000], g_bad[0x400];
static GfxhostShaderBlob g_b[3];

static GfxhostShaderBlob stage_blob(uint8_t *buf, uint32_t stage, uint32_t off) {
    GfxhostShaderBlob b = { .size = sizeof b, .stage = stage, .code = buf, .len = off + 0x100, .const_offset = off,
                          .const_size = 0x100 };
    return b;
}
// the capture test's pair (emit-vs-passthrough with one add, emit-fs-texture0) and byte noise as a vertex shader
static void blobs(void) {
    memset(g_vs, 0, sizeof g_vs), memset(g_fs, 0, sizeof g_fs);
    // (with one FADD32I, r0 += 0.5, so the vertex SPIR-V has a float operation for NoContraction)
    uint64_t v[] = { mx_ald(0, 0x80, 4), mx_ald(4, 0x90, 4), mx_fadd32i(0, 0, 0x3f000000u),
                     mx_ast(0, 0x70, 4), mx_ast(4, 0x80, 4), mx_exit() };
    g_b[0] = stage_blob(g_vs, GFXHOST_STAGE_VS, mx_stage_blob(g_vs, MX_VERTEX, v, 6, 0));
    uint64_t f[] = { mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_texs_2d(0, 2, 4, 5, 8), mx_exit() };
    g_b[1] = stage_blob(g_fs, GFXHOST_STAGE_FS, mx_stage_blob(g_fs, MX_FRAGMENT, f, 4, 0xF));
    for (size_t i = 0; i < sizeof g_bad; i++) g_bad[i] = (uint8_t)(i * 37u + 0xA5u);
    g_b[2] = stage_blob(g_bad, GFXHOST_STAGE_VS, 0x300);
}
static GfxhostShader *find(GfxhostInstance *inst, const GfxhostShaderBlob *b) {
    return gfxhost__shader_find(inst, gfxhost__hash_v1(b->code, b->const_offset + b->const_size));
}
static uint32_t state_of(GfxhostInstance *inst, const GfxhostShaderBlob *b, uint8_t key[16]) {
    pthread_mutex_lock(&inst->lock);
    GfxhostShader *s = find(inst, b);
    uint32_t st = s ? s->state : 0;
    if (s && key) memcpy(key, s->key, 16);
    pthread_mutex_unlock(&inst->lock);
    return st;
}

static void t_lib_xlat_ready_and_stored(void) {
    blobs();
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, g_b, 2, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 2);
    uint8_t kv[16], kf[16];
    EXPECT_EQ(state_of(inst, &g_b[0], kv), GFXHOST__SH_READY);
    EXPECT_EQ(state_of(inst, &g_b[1], kf), GFXHOST__SH_READY);
    EXPECT(memcmp(kv, kf, 16) != 0);
    EXPECT_EQ(inst->spirv_built, 2);
    EXPECT_EQ(inst->spirv_cached, 0);
    pthread_mutex_lock(&inst->lock);
    EXPECT_EQ(find(inst, &g_b[1])->features & (1u << GFXHOST__XF_TEXTURE), 1u << GFXHOST__XF_TEXTURE);
    EXPECT_EQ(find(inst, &g_b[1])->out_mask, 0xfu);   // colour target 0's four components
    pthread_mutex_unlock(&inst->lock);
    void *spv = NULL;
    uint64_t len = 0;
    CHECK_EQ(gfxhost__spirv_get(inst, kv, &spv, &len), 0);
    CHECK(len >= 20 && len % 4 == 0);
    const uint32_t *w = spv;
    EXPECT_EQ(w[0], 0x07230203u);   // SPIR-V magic
    int noc = 0;   // OpDecorate <id> NoContraction: the vertex shader went through spv_post.c
    for (uint64_t i = 5; i < len / 4 && (w[i] >> 16);) {
        if ((w[i] & 0xffff) == 71 && (w[i] >> 16) >= 3 && w[i + 2] == 42) noc++;
        i += w[i] >> 16;
    }
    EXPECT(noc > 0);
    gfxhost__free(spv);
    b2_destroy(&e);
    // a second run on the same root finds both entries: translated, not compiled, the same keys
    char root[256];
    snprintf(root, sizeof root, "%s", e.root);
    b2_env_init(&e, B2_SYNC);
    snprintf(e.root, sizeof e.root, "%s", root);
    e.cfg.cache_root = e.root;
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, g_b, 2, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 2);
    uint8_t k2[16];
    EXPECT_EQ(state_of(inst, &g_b[0], k2), GFXHOST__SH_READY);
    EXPECT(memcmp(k2, kv, 16) == 0);
    EXPECT_EQ(inst->spirv_built, 0);
    EXPECT_EQ(inst->spirv_cached, 2);
    b2_destroy(&e);
}

static void t_lib_xlat_failed(void) {   // §1.5 / §2.7: not translatable code and untranslated stages are FAILED
    blobs();
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostShaderBlob gs = g_b[0];
    gs.stage = GFXHOST_STAGE_GS;
    uint8_t other[0x1000];
    memcpy(other, g_vs, sizeof other);
    other[0x4] ^= 1;   // (a different hash: the NVN header's bytes are hashed, not translated)
    gs.code = other;
    GfxhostShaderBlob small = g_b[0];
    small.const_offset = 0x40, small.const_size = 0, small.len = 0x40, small.stage = GFXHOST_STAGE_FS;
    GfxhostShaderBlob b[3] = { g_b[2], gs, small };
    CHECK_RES(gfxhost_prep_add(inst, b, 3, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 3);
    EXPECT_EQ(state_of(inst, &b[1], NULL), GFXHOST__SH_FAILED);   // no geometry translation
    EXPECT_EQ(state_of(inst, &b[2], NULL), GFXHOST__SH_FAILED);   // no room for the headers and code
    uint32_t noise = state_of(inst, &b[0], NULL);
    EXPECT(noise == GFXHOST__SH_FAILED || noise == GFXHOST__SH_READY);   // byte noise: whatever it decodes to
    EXPECT_EQ(inst->shaders_failed + inst->shaders_ready, 3);
    b2_destroy(&e);
}

// ---- edits in the key (M7)
typedef struct EditCtx {
    uint32_t mode;   // 0 empty edit, 1 out_transform snippet 1, 2 snippet 9 (not the plugin's)
} EditCtx;
static void on_shader_edit(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) {
    (void)s;
    const EditCtx *x = c->plugin_ctx;
    if (x->mode == 1) e->out_transform = 1;
    if (x->mode == 2) e->out_transform = 9;
}
static const char g_snip_text[] = "vec4 gfxhost_out(vec4 c, int rt) { return c.bgra; }";
static void key_with(uint32_t mode, const char *snip_text, uint8_t key[16], uint64_t *budget_errors) {
    blobs();
    static EditCtx x;
    x.mode = mode;
    GfxhostSnippet sn = { .size = sizeof sn, .kind = GFXHOST_SNIP_OUT_TRANSFORM, .glsl = snip_text,
                          .len = (uint32_t)strlen(snip_text) };
    GfxhostPlugin p;
    b2_plugin(&p, "b2-edit");
    p.interest = GFXHOST_WANT_SHADER;
    p.on_shader = on_shader_edit;
    p.plugin_ctx = &x;
    p.snippet_count = 1;
    p.snippets = &sn;
    const GfxhostPlugin *pl[1] = { &p };
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    if (mode != 3) e.cfg.plugins = pl, e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, &g_b[1], 1, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 1);
    CHECK_EQ(state_of(inst, &g_b[1], key), GFXHOST__SH_READY);
    if (budget_errors) *budget_errors = mode == 3 ? 0 : inst->plugs[0].hk[GFXHOST_HOOK_ON_SHADER].budget_errors;
    b2_destroy(&e);
}
static void t_lib_xlat_edit_in_key(void) {
    uint8_t none[16], empty[16], edit[16], edit2[16], bad[16];
    uint64_t be = 0;
    key_with(3, g_snip_text, none, NULL);       // no plugin
    key_with(0, g_snip_text, empty, &be);       // a plugin whose edit is empty: no part in the key
    EXPECT(memcmp(none, empty, 16) == 0);
    EXPECT_EQ(be, 0);
    key_with(1, g_snip_text, edit, &be);        // an out_transform: another key
    EXPECT(memcmp(none, edit, 16) != 0);
    key_with(1, "vec4 gfxhost_out(vec4 c, int rt) { return c; }", edit2, NULL);   // same id, other text: another key
    EXPECT(memcmp(edit, edit2, 16) != 0);
    key_with(2, g_snip_text, bad, &be);         // snippet 9 of a plugin with one: the edit is ignored
    EXPECT(memcmp(none, bad, 16) == 0);
    EXPECT_EQ(be, 1);
}

// ---- the seen list's records (D37)
static void env_on(B2Env *e, const char *root, uint8_t game) {
    b2_env_init(e, B2_SYNC | B2_KEEP_DIR);
    rmdir(e->root);
    snprintf(e->root, sizeof e->root, "%s", root);
    e->cfg.cache_root = e->root;
    if (game) e->cfg.game_id_len = 1, e->cfg.game_id[0] = game;
}
static int lines_of(const char *path, char first[64]) {   // lines in the file; its first line in first
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char l[256];
    int n = 0;
    first[0] = 0;
    while (fgets(l, sizeof l, f)) {
        if (!n) snprintf(first, 64, "%.63s", l);
        n++;
    }
    fclose(f);
    return n;
}
static void run_two(const char *root, uint8_t game, uint32_t *loaded) {   // one run: both blobs built, destroyed
    B2Env e;
    env_on(&e, root, game);
    GfxhostInstance *inst = b2_create(&e);
    if (loaded) *loaded = inst->seen_count;
    CHECK_RES(gfxhost_prep_add(inst, g_b, 2, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    b2_destroy(&e);
}
static void t_lib_seen_records(void) {   // §2.5: records appended at destroy's saves, not repeated by a later run
    blobs();
    char root[300], path[400], first[64];
    B2Env t;
    b2_env_init(&t, B2_SYNC | B2_KEEP_DIR);
    snprintf(root, sizeof root, "%s", t.root);
    snprintf(path, sizeof path, "%s/v%u/games/id-07/seen.txt", root, GFXHOST_CACHE_FORMAT);
    uint32_t loaded = 99;
    run_two(root, 7, &loaded);
    EXPECT_EQ(loaded, 0);
    EXPECT_EQ(lines_of(path, first), 3);
    EXPECT_STR(first, "gfxhost-seen 1\n");
    run_two(root, 7, &loaded);   // both known: nothing appended
    EXPECT_EQ(loaded, 2);
    EXPECT_EQ(lines_of(path, first), 3);
    // the records name the entries: the list's keys are what the shaders were built under
    B2Env e;
    env_on(&e, root, 7);
    GfxhostInstance *inst = b2_create(&e);
    CHECK_EQ(inst->seen_count, 2);
    for (uint32_t i = 0; i < 2; i++) {
        void *spv = NULL;
        uint64_t len = 0;
        EXPECT_EQ(gfxhost__spirv_get(inst, inst->seen[i].key, &spv, &len), 0);
        gfxhost__free(spv);
        EXPECT_EQ(inst->seen[i].variant, 0);
    }
    EXPECT_EQ(inst->seen[0].stage, GFXHOST_STAGE_VS);
    EXPECT_EQ(inst->seen[1].stage, GFXHOST_STAGE_FS);
    b2_destroy(&e);
}
static void t_lib_seen_open_until_freeze(void) {   // §2.5: nothing per-game while OPEN; written after the freeze
    blobs();
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, g_b, 2, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    CHECK_EQ(gfxhost__seen_flush(inst, 0), 0);   // OPEN: kept
    EXPECT_EQ(inst->seen_pend_n, 2);
    CHECK_RES(gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    char path[GFXHOST_CACHE_PATH_MAX + 16], first[64];
    snprintf(path, sizeof path, "%s/seen.txt", inst->cache.game_dir);
    EXPECT_EQ(lines_of(path, first), -1);   // (written at a flush, not at the freeze)
    b2_destroy(&e);
    EXPECT_EQ(lines_of(path, first), 3);
    b2_rmrf(e.root);
}
static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f);
    fputs(text, f);
    fclose(f);
}
static void t_lib_seen_torn_and_foreign(void) {   // §2.5: a torn last line stays one bad line; another format replaced
    blobs();
    char root[300], dir[400], path[420], first[64];
    B2Env t;
    b2_env_init(&t, B2_SYNC | B2_KEEP_DIR);
    snprintf(root, sizeof root, "%s", t.root);
    snprintf(dir, sizeof dir, "%s/v%u/games/id-08", root, GFXHOST_CACHE_FORMAT);
    snprintf(path, sizeof path, "%s/seen.txt", dir);
    CHECK(gfxhost__mkdir_p(dir) == 0);
    write_file(path, "gfxhost-seen 1\nfs 00000000000000aa 0x0 0123");   // a kill mid-flush
    run_two(root, 8, NULL);
    EXPECT_EQ(lines_of(path, first), 4);
    uint32_t loaded = 0;
    run_two(root, 8, &loaded);
    EXPECT_EQ(loaded, 2);   // the torn line ignored, both records read
    write_file(path, "gfxhost-seen 99\nvs 00000000000000aa 0x0 0123456789abcdef0123456789abcdef\n");
    run_two(root, 8, &loaded);
    EXPECT_EQ(loaded, 0);   // another format: read as empty ...
    EXPECT_EQ(lines_of(path, first), 3);   // ... and replaced by this format's list
    EXPECT_STR(first, "gfxhost-seen 1\n");
}
static void t_lib_seen_kill_mid_flush(void) {   // CONTRACTS §4: GFXHOST_KILL_MID_SEEN_FLUSH leaves a torn last line
    blobs();
    B2Env t;
    b2_env_init(&t, B2_SYNC | B2_KEEP_DIR);
    char root[300], path[420], first[64];
    snprintf(root, sizeof root, "%s", t.root);
    snprintf(path, sizeof path, "%s/v%u/games/id-09/seen.txt", root, GFXHOST_CACHE_FORMAT);
    fflush(NULL);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        B2Env e;
        env_on(&e, root, 9);
        GfxhostFault f = { .size = sizeof f, .point = GFXHOST_FAULT_KILL, .arg = GFXHOST_KILL_MID_SEEN_FLUSH, .count = 1 };
        e.test.faults = &f, e.test.fault_count = 1;
        GfxhostInstance *inst = NULL;
        if (gfxhost_create(&e.cfg, &inst) != GFXHOST_OK) _exit(2);
        gfxhost_prep_add(inst, g_b, 2, 0);
        gfxhost_run_jobs(inst, 0);
        gfxhost_destroy(inst, 0, 0);
        _exit(0);
    }
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    EXPECT(WIFEXITED(st) && WEXITSTATUS(st) == (int)GFXHOST_KILL_EXIT_CODE);
    EXPECT_EQ(lines_of(path, first), 2);   // the header and the first half of the records (cut mid-write)
    uint32_t loaded = 9;
    run_two(root, 9, &loaded);
    EXPECT(loaded < 2);     // what was complete before the cut
    run_two(root, 9, &loaded);
    EXPECT_EQ(loaded, 2);   // the next run appended the rest after the cut
}

// ---- prewarm (D38)
// one run of game `game` on root with a plugin whose out_transform snippet has text `snip` (NULL: no plugin):
// prewarm runs, then both blobs are built; *key_fs the fragment shader's key
static void run_edit(const char *root, uint8_t game, const char *snip, uint8_t key_fs[16], uint32_t *prewarmed) {
    blobs();
    static EditCtx x;
    x.mode = 1;
    GfxhostSnippet sn = { .size = sizeof sn, .kind = GFXHOST_SNIP_OUT_TRANSFORM, .glsl = snip, .len = snip ? (uint32_t)strlen(snip) : 0 };
    GfxhostPlugin p;
    b2_plugin(&p, "b2-edit");
    p.interest = GFXHOST_WANT_SHADER;
    p.on_shader = on_shader_edit;
    p.plugin_ctx = &x;
    p.snippet_count = 1;
    p.snippets = &sn;
    const GfxhostPlugin *pl[1] = { &p };
    B2Env e;
    env_on(&e, root, game);
    if (snip) e.cfg.plugins = pl, e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    gfxhost_run_jobs(inst, 0);   // prewarm first: no code yet
    GfxhostCacheState cs = { .size = sizeof cs };
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    EXPECT_EQ(cs.prewarm_state, GFXHOST_PREWARM_DONE);
    EXPECT_EQ(cs.prewarm_done, cs.prewarm_total);
    if (prewarmed) *prewarmed = cs.prewarm_total;
    CHECK_RES(gfxhost_prep_add(inst, g_b, 2, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    CHECK_EQ(state_of(inst, &g_b[1], key_fs), GFXHOST__SH_READY);
    b2_destroy(&e);
}
static void t_lib_prewarm_every_edit(void) {   // F5.8: what a run prewarms is built with every plugin's edit
    B2Env t;
    b2_env_init(&t, B2_SYNC | B2_KEEP_DIR);
    char root[300], path[420], first[64];
    snprintf(root, sizeof root, "%s", t.root);
    snprintf(path, sizeof path, "%s/v%u/games/id-0a/seen.txt", root, GFXHOST_CACHE_FORMAT);
    uint8_t ka[16], kb[16], kn[16];
    uint32_t pw = 9;
    run_edit(root, 10, "vec4 gfxhost_out(vec4 c, int rt) { return c.bgra; }", ka, &pw);
    EXPECT_EQ(pw, 0);
    run_edit(root, 10, "vec4 gfxhost_out(vec4 c, int rt) { return c * 0.5; }", kb, &pw);   // the plugin changed
    EXPECT_EQ(pw, 2);   // the first run's two records prewarmed ...
    EXPECT(memcmp(ka, kb, 16) != 0);   // ... and the shader built under this run's edit, not the listed key
    EXPECT_EQ(lines_of(path, first), 5);   // the header, the first run's two records, this run's two (both edited)
    run_edit(root, 10, NULL, kn, &pw);   // no plugin: a third key, and the list holds all three runs' records
    EXPECT(memcmp(kn, ka, 16) != 0 && memcmp(kn, kb, 16) != 0);
    EXPECT_EQ(pw, 4);
}
static void t_lib_prewarm_verifies_entries(void) {   // D38: a damaged entry the list names is removed at prewarm
    B2Env t;
    b2_env_init(&t, B2_SYNC | B2_KEEP_DIR);
    char root[300];
    snprintf(root, sizeof root, "%s", t.root);
    uint8_t k[16];
    run_edit(root, 11, NULL, k, NULL);
    B2Env e;
    env_on(&e, root, 11);
    GfxhostInstance *inst = b2_create(&e);
    char path[GFXHOST_CACHE_PATH_MAX + 64], dir[GFXHOST_CACHE_PATH_MAX + 64];
    CHECK_EQ(gfxhost__spirv_path(inst, k, path, dir), 0);
    FILE *f = fopen(path, "r+b");
    CHECK(f);
    fseek(f, 60, SEEK_SET);
    fputc(0x5a, f);   // a payload byte: the checksum no longer matches
    fclose(f);
    gfxhost_run_jobs(inst, 0);
    struct stat st;
    EXPECT(stat(path, &st) != 0);   // removed: rebuilt when the code comes
    CHECK_RES(gfxhost_prep_add(inst, g_b, 2, 0), GFXHOST_OK);
    gfxhost_run_jobs(inst, 0);
    EXPECT_EQ(inst->spirv_built, 1);   // the fragment shader again; the vertex one was whole
    EXPECT(stat(path, &st) == 0);
    b2_destroy(&e);
}
static void t_lib_prewarm_seen_variants(void) {   // D38: a listed variant is built after its shader
    blobs();
    B2Env t;
    b2_env_init(&t, B2_SYNC | B2_KEEP_DIR);
    char root[300], dir[400], path[420], text[256], first[64];
    snprintf(root, sizeof root, "%s", t.root);
    snprintf(dir, sizeof dir, "%s/v%u/games/id-0c", root, GFXHOST_CACHE_FORMAT);
    snprintf(path, sizeof path, "%s/seen.txt", dir);
    CHECK(gfxhost__mkdir_p(dir) == 0);
    uint64_t h = gfxhost__hash_v1(g_b[1].code, g_b[1].const_offset + g_b[1].const_size);
    snprintf(text, sizeof text, "gfxhost-seen 1\nfs %016llx 0x5 0123456789abcdef0123456789abcdef\n", (unsigned long long)h);
    write_file(path, text);
    B2Env e;
    env_on(&e, root, 12);
    GfxhostInstance *inst = b2_create(&e);
    gfxhost_run_jobs(inst, 0);
    CHECK_RES(gfxhost_prep_add(inst, &g_b[1], 1, 0), GFXHOST_OK);
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 2);   // the shader, then its variant 5
    EXPECT_EQ(inst->spirv_built, 2);
    b2_destroy(&e);
    EXPECT_EQ(lines_of(path, first), 4);   // + variant 0 and variant 5 under the keys they were built with
    FILE *f = fopen(path, "r");
    CHECK(f);
    char l[256];
    int v5 = 0;
    while (fgets(l, sizeof l, f)) v5 += strstr(l, " 0x5 ") && !strstr(l, "0123456789abcdef0123456789abcdef");
    fclose(f);
    EXPECT_EQ(v5, 1);
}

// ---- re-translation (§2.4, D39)
static GfxhostEventQueue *g_rq;
static B2Env g_re;
static GfxhostInstance *rules_env(void) {   // a config game id (no freeze at a present), one plugin, both blobs READY
    blobs();
    static GfxhostPlugin p;
    static const GfxhostPlugin *pl[1];
    b2_plugin(&p, "b2-rules");
    pl[0] = &p;
    b2_env_init(&g_re, B2_SYNC);
    g_re.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    g_re.cfg.game_id_len = 1, g_re.cfg.game_id[0] = 41;
    g_re.cfg.plugins = pl, g_re.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&g_re);
    CHECK_RES(gfxhost_prep_add(inst, g_b, 2, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 2);
    CHECK_RES(gfxhost_events_open(inst, GFXHOST_EV_RETRANSLATED, 16, 0, &g_rq), GFXHOST_OK);
    return inst;
}
static GfxhostRuleState rstate(GfxhostInstance *inst, uint32_t id) {
    GfxhostRuleState s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)sizeof s;
    CHECK_RES(gfxhost_rule_state(inst, id, &s), GFXHOST_OK);
    return s;
}
static uint32_t retrans_events(uint32_t id) {   // EV_RETRANSLATED events for rule id since the last call
    GfxhostEvent ev[16];
    memset(ev, 0, sizeof ev);
    uint32_t n = gfxhost_events_poll(g_rq, ev, 16), k = 0;
    for (uint32_t i = 0; i < n; i++) k += ev[i].kind == 6 && ev[i].a == id;
    return k;
}
static uint64_t fs_hash(void) { return gfxhost__hash_v1(g_b[1].code, g_b[1].const_offset + g_b[1].const_size); }

static void t_lib_retranslate(void) {   // §2.4: a translation rule re-translates, then applies at the next present
    GfxhostInstance *inst = rules_env();
    uint8_t k0[16], k1[16], k2[16];
    CHECK_EQ(state_of(inst, &g_b[1], k0), GFXHOST__SH_READY);
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, fs_hash(), GFXHOST_Q_PRECISE);
    r.enabled = 0;
    r.note = "b2 precise note";
    uint32_t id = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &id), GFXHOST_OK);
    GfxhostRuleState s = rstate(inst, id);   // added after create: PENDING; off, so nothing to re-translate
    EXPECT_EQ(s.kind & GFXHOST_RULE_TRANSLATION, GFXHOST_RULE_TRANSLATION);
    EXPECT_EQ(s.generation, 2);
    EXPECT_EQ(s.applied_generation, 1);
    EXPECT_EQ(s.pending, 0);
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 0);
    gfxhost__frame_recorded(inst);
    s = rstate(inst, id);
    EXPECT_EQ(s.applied_generation, 2);
    EXPECT_EQ(retrans_events(id), 1);
    // on: one re-translation job; the new key is used after it, the rule APPLIED at the next present
    CHECK_RES(gfxhost_rule_enable(inst, id, 1), GFXHOST_OK);
    s = rstate(inst, id);
    EXPECT_EQ(s.generation, 3);
    EXPECT_EQ(s.pending, 1);
    gfxhost__frame_recorded(inst);   // (not done yet: still PENDING)
    EXPECT_EQ(rstate(inst, id).applied_generation, 2);
    EXPECT_EQ(retrans_events(id), 0);
    uint32_t built = inst->spirv_built;
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 1);
    EXPECT_EQ(inst->spirv_built, built + 1);
    EXPECT_EQ(state_of(inst, &g_b[1], k1), GFXHOST__SH_READY);
    EXPECT(memcmp(k0, k1, 16) != 0);
    s = rstate(inst, id);
    EXPECT_EQ(s.pending, 0);
    EXPECT_EQ(s.applied_generation, 2);
    gfxhost__frame_recorded(inst);
    s = rstate(inst, id);
    EXPECT_EQ(s.applied_generation, 3);
    EXPECT_EQ(s.applied_serial, inst->present_serial);
    EXPECT_EQ(retrans_events(id), 1);
    EXPECT(strstr(b2_last_log, "re-translated") != NULL);
    EXPECT(strstr(b2_last_log, "b2 precise note") != NULL);
    // off again: back to the first key, found in the store
    CHECK_RES(gfxhost_rule_enable(inst, id, 0), GFXHOST_OK);
    uint32_t cached = inst->spirv_cached;
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 1);
    EXPECT_EQ(inst->spirv_cached, cached + 1);
    EXPECT_EQ(state_of(inst, &g_b[1], k2), GFXHOST__SH_READY);
    EXPECT(memcmp(k0, k2, 16) == 0);
    // on and off before the jobs run: the first job is stale and builds nothing
    CHECK_RES(gfxhost_rule_enable(inst, id, 1), GFXHOST_OK);
    CHECK_RES(gfxhost_rule_enable(inst, id, 0), GFXHOST_OK);
    built = inst->spirv_built, cached = inst->spirv_cached;
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 2);
    EXPECT_EQ(inst->spirv_built + inst->spirv_cached, built + cached + 1);
    EXPECT_EQ(state_of(inst, &g_b[1], k2), GFXHOST__SH_READY);
    EXPECT(memcmp(k0, k2, 16) == 0);
    EXPECT_EQ(rstate(inst, id).pending, 0);
    gfxhost__frame_recorded(inst);
    EXPECT_EQ(rstate(inst, id).applied_generation, rstate(inst, id).generation);
    // a rule for a hash no shader has: nothing to re-translate, APPLIED at the next present
    b2_rule(&r, GFXHOST_STAGE_VS, b2_hash(77), GFXHOST_Q_NO_OPT);
    uint32_t id2 = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &id2), GFXHOST_OK);
    EXPECT_EQ(rstate(inst, id2).pending, 0);
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 0);
    gfxhost__frame_recorded(inst);
    EXPECT_EQ(rstate(inst, id2).applied_generation, 2);
    EXPECT_EQ(retrans_events(id2), 1);
    gfxhost_events_close(g_rq);
    b2_destroy(&g_re);
}

static void t_lib_replace_mismatch(void) {   // §2.4: a replacement is checked against the interface
    GfxhostInstance *inst = rules_env();
    uint8_t k0[16], ka[16], kb[16];
    CHECK_EQ(state_of(inst, &g_b[1], k0), GFXHOST__SH_READY);
    // writes colour target 0, reads nothing: matches; part of the key
    GfxhostShaderRule r;
    b2_rule(&r, GFXHOST_STAGE_FS, fs_hash(), 0);
    static const char ok[] = "layout(location = 0) out vec4 b2o;\nvoid main() { b2o = vec4(1.0); }\n";
    r.replace = ok, r.replace_len = (uint32_t)strlen(ok);
    uint32_t a = 0, b = 0;
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &a), GFXHOST_OK);
    EXPECT_EQ(rstate(inst, a).pending, 1);
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 1);
    EXPECT_EQ(state_of(inst, &g_b[1], ka), GFXHOST__SH_READY);
    EXPECT(memcmp(k0, ka, 16) != 0);
    EXPECT_EQ(rstate(inst, a).kind & GFXHOST_RULE_REPLACE_MISMATCH, 0);
    CHECK_RES(gfxhost_rule_enable(inst, a, 0), GFXHOST_OK);
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 1);
    // writes only colour target 1: the original's target 0 is missing, REPLACE_MISMATCH, the original kept
    static const char bad[] = "layout(location = 1) out vec4 b2o;\nvoid main() { b2o = vec4(1.0); }\n";
    r.replace = bad, r.replace_len = (uint32_t)strlen(bad);
    r.note = "b2 mismatch note";
    unsigned warns = b2_log_count[GFXHOST_LOG_WARN];
    CHECK_RES(gfxhost_add_shader_rules(inst, 1, &r, 1, GFXHOST_HASH_V1, &b), GFXHOST_OK);
    EXPECT_EQ(gfxhost_run_jobs(inst, 0), 1);
    EXPECT_EQ(state_of(inst, &g_b[1], kb), GFXHOST__SH_READY);
    EXPECT(memcmp(k0, kb, 16) == 0);
    EXPECT_EQ(rstate(inst, b).kind & GFXHOST_RULE_REPLACE_MISMATCH, GFXHOST_RULE_REPLACE_MISMATCH);
    EXPECT_EQ(b2_log_count[GFXHOST_LOG_WARN], warns + 1);
    gfxhost__frame_recorded(inst);
    EXPECT_EQ(rstate(inst, b).applied_generation, 2);
    EXPECT_EQ(retrans_events(b), 1);
    gfxhost_events_close(g_rq);
    b2_destroy(&g_re);
}

// ---- the usage manifest's xlat rows (CONTRACTS §3 r12)
static void t_lib_usage_xlat_rows(void) {
    blobs();
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    char path[400];
    snprintf(path, sizeof path, "%s/b2.usage.tsv", e.root);
    e.cfg.usage_manifest = path;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, g_b, 3, 0), GFXHOST_OK);   // the noise one is FAILED: not counted
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 3);
    uint32_t want[GFXHOST__XF_COUNT] = { 0 };
    pthread_mutex_lock(&inst->lock);
    for (int i = 0; i < 2; i++)
        for (uint32_t b = 0; b < GFXHOST__XF_COUNT; b++) want[b] += (find(inst, &g_b[i])->features >> b) & 1u;
    pthread_mutex_unlock(&inst->lock);
    EXPECT_EQ(want[GFXHOST__XF_TEXTURE], 1);
    b2_destroy(&e);
    FILE *f = fopen(path, "r");
    CHECK(f);
    char l[512];
    int subs_shader = 0, rows = 0, last = -1, order_ok = 1, match = 1;
    while (fgets(l, sizeof l, f)) {
        if (!strncmp(l, "subsystems\t", 11)) subs_shader = strstr(l, "shader") != NULL;
        if (strncmp(l, "xlat\t", 5)) continue;
        rows++;
        char name[64];
        unsigned n = 0;
        CHECK(sscanf(l + 5, "%63[^\t]\t%u", name, &n) == 2);
        int b = -1;
        for (uint32_t k = 0; k < GFXHOST__XF_COUNT; k++)
            if (!strcmp(gfxhost__xlat_feature_name(k), name)) b = (int)k;
        CHECK(b >= 0);
        if (b <= last) order_ok = 0;
        last = b;
        if (want[b] != n) match = 0;
    }
    fclose(f);
    uint32_t nwant = 0;
    for (uint32_t b = 0; b < GFXHOST__XF_COUNT; b++) nwant += want[b] != 0;
    EXPECT_EQ(rows, (int)nwant);
    EXPECT(order_ok);
    EXPECT(match);
    EXPECT(subs_shader);
    b2_rmrf(e.root);
}

// ---- CONTRACTS §8's emit-vs-fullscreen (mx.h, nvnscript's named blob) through the library: READY
static void t_lib_xlat_vs_fullscreen(void) {
    static uint8_t buf[0x1000];
    uint32_t off = mx_vs_fullscreen(buf);   // (nvnscript.h names it emit-vs-fullscreen)
    CHECK(off > 0);
    GfxhostShaderBlob b = stage_blob(buf, GFXHOST_STAGE_VS, off);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 1);
    EXPECT_EQ(state_of(inst, &b, NULL), GFXHOST__SH_READY);
    pthread_mutex_lock(&inst->lock);
    EXPECT_EQ(find(inst, &b)->attr_mask, 0);   // no vertex input
    pthread_mutex_unlock(&inst->lock);
    b2_destroy(&e);
}


// (pica-shader G2, CONTRACTS §1.48) a PICA program's GLSL (src/pica/sh_glsl.c) through gfxhost__xlat_glsl: compiled
// with the library's settings (the vertex SPIR-V with NoContraction), stored, found again under the same key; another
// text has another key; no text and text that doesn't compile fail with the reason
static void t_lib_xlat_pica_glsl(void) {
    static pica_unit u;
    pica_sh_prog *p = malloc(sizeof *p);
    CHECK(p != NULL);
    for (uint32_t i = 0; i < PICA_PROGRAM_WORDS; i++) u.code[i] = (uint32_t)PICA_SH_END << 26;
    u.desc[0] = 0xFu | 0x1Bu << 5 | 0x1Bu << 14 | 0x1Bu << 23;           // xyzw everywhere, all four written
    u.code[0] = (uint32_t)PICA_SH_DP4 << 26 | 0x20u << 12;                // dp4 o0, c0, v0
    u.code[1] = (uint32_t)PICA_SH_MOV << 26 | 1u << 21 | 1u << 12;        // mov o1, v1
    pica_sh_decode(u.code, u.desc, p);
    pica_outmap om;
    memset(&om, 0xFF, sizeof om);
    for (uint32_t s = 0; s < 4; s++) om.slot[s] = (uint8_t)s, om.slot[8 + s] = (uint8_t)(4 + s);
    pica_sh_glsl_cfg cfg = { .mode = PICA_SH_GLSL_VS, .set = 0, .binding = 0, .outmap = &om };
    char *glsl = NULL, err[160];
    CHECK_EQ(pica_sh_glsl(p, 0, &cfg, &glsl, NULL, err, sizeof err), 0);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostXlatOut o, o2;
    EXPECT_EQ(gfxhost__xlat_glsl(inst, glsl, GFXHOST_STAGE_VS, 0, &o), 0);
    EXPECT_EQ(o.cached, 0);
    void *spv = NULL;
    uint64_t len = 0;
    CHECK_EQ(gfxhost__spirv_get(inst, o.key, &spv, &len), 0);
    const uint32_t *w = spv;
    EXPECT(len >= 20 && w[0] == 0x07230203u);
    int noc = 0;
    for (uint64_t i = 5; i < len / 4 && (w[i] >> 16);) {
        if ((w[i] & 0xffff) == 71 && (w[i] >> 16) >= 3 && w[i + 2] == 42) noc++;
        i += w[i] >> 16;
    }
    EXPECT(noc > 0);
    gfxhost__free(spv);
    EXPECT_EQ(gfxhost__xlat_glsl(inst, glsl, GFXHOST_STAGE_VS, 0, &o2), 0);
    EXPECT_EQ(o2.cached, 1);
    EXPECT(memcmp(o.key, o2.key, 16) == 0);
    free(glsl);
    u.code[1] = (uint32_t)PICA_SH_MOV << 26 | 1u << 21 | 2u << 12;        // mov o1, v2: another text
    pica_sh_decode(u.code, u.desc, p);
    CHECK_EQ(pica_sh_glsl(p, 0, &cfg, &glsl, NULL, err, sizeof err), 0);
    EXPECT_EQ(gfxhost__xlat_glsl(inst, glsl, GFXHOST_STAGE_VS, 0, &o2), 0);
    EXPECT(memcmp(o.key, o2.key, 16) != 0);
    free(glsl);
    EXPECT_EQ(gfxhost__xlat_glsl(inst, NULL, GFXHOST_STAGE_VS, 0, &o2), -1);
    EXPECT_EQ(gfxhost__xlat_glsl(inst, "#version 450\nvoid main( {\n", GFXHOST_STAGE_VS, 0, &o2), -1);
    EXPECT(strstr(o2.error, "GLSL compile failed") != NULL);
    EXPECT_EQ(gfxhost__xlat_glsl(inst, "#version 450\nvoid main() {}\n", GFXHOST_STAGE_GS, 0, &o2), -1);
    b2_destroy(&e);
    free(p);
}
static const th_case cases[] = {
    TH_CASE(t_lib_xlat_ready_and_stored, " SPIR-V entries; D36 (white-box)"),
    TH_CASE(t_lib_xlat_failed, "CONTRACTS §1.5 Post, §2.7 FAILED; D36 (white-box)"),
    TH_CASE(t_lib_xlat_edit_in_key, " key (M7: each plugin's edit); D36 (white-box)"),
    TH_CASE(t_lib_seen_records, "CONTRACTS §2.5 seen list records; D37 (white-box)"),
    TH_CASE(t_lib_seen_open_until_freeze, "CONTRACTS §2.5 OPEN writes nothing per-game; D37 (white-box)"),
    TH_CASE(t_lib_seen_torn_and_foreign, "CONTRACTS §2.5 torn line, other header; D37 (white-box)"),
    TH_CASE(t_lib_seen_kill_mid_flush, "CONTRACTS §4 GFXHOST_KILL_MID_SEEN_FLUSH; D37 (white-box)"),
    TH_CASE(t_lib_prewarm_every_edit, " prewarm with every plugin's edit; D38 (white-box)"),
    TH_CASE(t_lib_prewarm_verifies_entries, "CONTRACTS §2.5 prewarm; damaged entries; D38 (white-box)"),
    TH_CASE(t_lib_prewarm_seen_variants, "CONTRACTS §2.5 seen variants; D38 (white-box)"),
    TH_CASE(t_lib_retranslate, "CONTRACTS §2.4 re-translation, EV_RETRANSLATED; D39 (white-box)"),
    TH_CASE(t_lib_replace_mismatch, "CONTRACTS §2.4 REPLACE_MISMATCH; D39 (white-box)"),
    TH_CASE(t_lib_usage_xlat_rows, "CONTRACTS §3 r12 usage manifest xlat rows; X1 (white-box)"),
    TH_CASE(t_lib_xlat_vs_fullscreen, "CONTRACTS §8 emit-vs-fullscreen (mx.h) translates (white-box)"),
    TH_CASE(t_lib_xlat_pica_glsl, "CONTRACTS §1.48 PICA GLSL through gfxhost__xlat_glsl (G2, white-box)"),
};
TH_MAIN(cases)
