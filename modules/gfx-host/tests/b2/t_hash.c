// B2: the hash vectors of tests/data/hash_vectors.tsv. First the vectors themselves against the definitions in
// CONTRACTS §5.2 (an oracle self-check: these pass against any library), then the library's GFXHOST_HASH_V1 as a
// plugin sees it, and rule matching by that hash. The library-side tests need prep_add with code and on_shader
// calls, both B3 (CONTRACTS §1.12); they are kept and skipped.
// CONTRACTS §5.2, §1.5 (prep_add, keyed by HASH_V1), §4 (SYNC_WORKERS),
// F6.20, F6.21, F4.10.
// SPDX-License-Identifier: MIT
#include "b2.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

static uint64_t fnv1a64(const uint8_t *p, size_t n) {   // §5.2: offset 0xcbf29ce484222325, prime 0x100000001b3
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static B2Vec g_vec[64];
static unsigned g_nvec;
static void load(void) {
    g_nvec = b2_load_vectors(g_vec, 64);
    CHECKF(g_nvec >= 3, "only %u vectors loaded", g_nvec);
}

static void t_vectors_hash_v1_definition(void) {   // §5.2 GFXHOST_HASH_V1 (incl. h-trailing-ignored); generators: CONTRACTS §5.2 r5
    load();
    unsigned rows = 0;
    for (unsigned i = 0; i < g_nvec; i++) {
        B2Vec *v = &g_vec[i];
        if (strcmp(v->kind, "hash") != 0) continue;
        CHECK(v->nn >= 3);
        uint64_t n = v->n[0], co = v->n[1], cs = v->n[2];
        CHECK(n >= co + cs && n <= 65536);
        uint8_t *buf = malloc((size_t)n);
        CHECK(buf && b2_gen(v->spec, buf, (size_t)n) == n);
        uint64_t want = strtoull(v->value, NULL, 16);
        uint64_t got = fnv1a64(buf, (size_t)(co + cs));
        EXPECT_EQ(got, want);
        EXPECT(want != 0);
        free(buf);
        rows++;
    }
    CHECK(rows >= 7);
}

static void t_vectors_texkey_definition(void) {   // §5.2 GFXHOST_TEXKEY_V1; F6.21; generators: CONTRACTS §5.2 r5
    load();
    unsigned rows = 0;
    for (unsigned i = 0; i < g_nvec; i++) {
        B2Vec *v = &g_vec[i];
        if (strcmp(v->kind, "texkey") != 0) continue;
        CHECK(v->nn >= 9);
        uint32_t hdr[10] = { 1u };
        for (int k = 0; k < 9; k++) hdr[1 + k] = (uint32_t)v->n[k];
        uint32_t bytes = hdr[9];
        uint8_t *buf = malloc(40u + bytes);
        CHECK(buf != NULL);
        for (int k = 0; k < 10; k++)
            for (int b = 0; b < 4; b++) buf[k * 4 + b] = (uint8_t)(hdr[k] >> (8 * b));
        CHECK(b2_gen(v->spec, buf + 40, bytes) == bytes);
        uint64_t got = XXH3_64bits(buf, 40u + bytes);
        if (got == 0) got = 1;
        EXPECT_EQ(got, strtoull(v->value, NULL, 16));
        free(buf);
        rows++;
    }
    CHECK(rows >= 7);
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
// §5.2: XXH3-128 over the sorted distinct HASH_V1 values (u64 LE), "fb-" + canonical 32 hex
static void fallback_id(const uint64_t *in, unsigned n, char out[40]) {
    uint64_t h[64];
    CHECK(n <= 64);
    memcpy(h, in, n * sizeof *h);
    qsort(h, n, sizeof *h, cmp_u64);
    unsigned m = 0;
    for (unsigned i = 0; i < n; i++)
        if (m == 0 || h[m - 1] != h[i]) h[m++] = h[i];
    uint8_t buf[64 * 8];
    for (unsigned i = 0; i < m; i++)
        for (int b = 0; b < 8; b++) buf[i * 8 + b] = (uint8_t)(h[i] >> (8 * b));
    XXH128_hash_t x = XXH3_128bits(buf, (size_t)m * 8);
    XXH128_canonical_t c;
    XXH128_canonicalFromHash(&c, x);
    char *o = out + 3;
    memcpy(out, "fb-", 3);
    for (int i = 0; i < 16; i++) o += sprintf(o, "%02x", c.digest[i]);
}
static unsigned parse_hashes(const char *spec, uint64_t *out) {
    CHECK(strncmp(spec, "hashes:", 7) == 0);
    unsigned n = 0;
    for (const char *s = spec + 7; *s && n < 64;) {
        char *end;
        out[n++] = strtoull(s, &end, 16);
        s = *end == ',' ? end + 1 : end;
    }
    return n;
}

static void t_vectors_fallback_definition(void) {   // §5.2 fallback id; (order, duplicates); F4.10
    load();
    unsigned rows = 0;
    for (unsigned i = 0; i < g_nvec; i++) {
        B2Vec *v = &g_vec[i];
        if (strcmp(v->kind, "fallback") != 0) continue;
        uint64_t h[64];
        unsigned n = parse_hashes(v->spec, h);
        char id[40];
        fallback_id(h, n, id);
        EXPECT_STR(id, v->value);
        rows++;
    }
    CHECK(rows >= 3);
}

// ---- the library's GFXHOST_HASH_V1, seen by a worker-lane on_shader (prep_add -> BACKGROUND job -> run_jobs)

typedef struct Seen {
    unsigned n;
    uint64_t hash[64];
    uint32_t version[64], stage[64], rule_id[64];
} Seen;
static void on_shader_record(GfxhostWorkerCtx *c, const GfxhostShaderInfo *s, GfxhostShaderEdit *e) {
    (void)e;
    Seen *seen = c->plugin_ctx;
    if (seen->n < 64) {
        seen->hash[seen->n] = s->hash;
        seen->version[seen->n] = s->hash_version;
        seen->stage[seen->n] = s->stage;
        seen->rule_id[seen->n] = s->rule_id;
        seen->n++;
    }
}

typedef struct Blobs {
    unsigned n;
    GfxhostShaderBlob b[16];
    uint8_t *mem[16];
    uint64_t want[16];
} Blobs;
static void hash_blobs(Blobs *bl) {
    load();
    memset(bl, 0, sizeof *bl);
    for (unsigned i = 0; i < g_nvec && bl->n < 16; i++) {
        B2Vec *v = &g_vec[i];
        if (strcmp(v->kind, "hash") != 0) continue;
        unsigned k = bl->n++;
        bl->mem[k] = malloc((size_t)v->n[0]);
        CHECK(bl->mem[k] != NULL);
        b2_gen(v->spec, bl->mem[k], (size_t)v->n[0]);
        GfxhostShaderBlob *b = &bl->b[k];
        b->size = (uint32_t)sizeof *b;
        b->stage = GFXHOST_STAGE_VS;
        b->code = bl->mem[k];
        b->len = v->n[0];
        b->const_offset = v->n[1];
        b->const_size = v->n[2];
        bl->want[k] = strtoull(v->value, NULL, 16);
    }
}

static void t_hash_v1_library(void) {   // §5.2 HASH_V1 vectors through the library; §1.5 prep_add; F6.3; Q22
    Blobs bl;
    hash_blobs(&bl);
    static Seen seen;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-hash-observer");
    p.interest = GFXHOST_WANT_SHADER;
    p.on_shader = on_shader_record;
    p.plugin_ctx = &seen;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_SUCCEEDED(gfxhost_prep_add(inst, bl.b, bl.n, 0));
    CHECK(gfxhost_run_jobs(inst, 0) >= bl.n);
    for (unsigned k = 0; k < bl.n; k++) {
        int found = 0;
        for (unsigned j = 0; j < seen.n; j++)
            if (seen.hash[j] == bl.want[k]) {
                found = 1;
                EXPECT_EQ(seen.version[j], GFXHOST_HASH_V1);
                EXPECT_EQ(seen.stage[j], GFXHOST_STAGE_VS);
            }
        EXPECT(found);
        if (!found) printf("    vector %u: hash %016" PRIx64 " never reached on_shader\n", k, bl.want[k]);
    }
    for (unsigned j = 0; j < seen.n; j++) EXPECT(seen.hash[j] != 0);   // 0 is never a valid hash
    b2_destroy(&e);
    for (unsigned k = 0; k < bl.n; k++) free(bl.mem[k]);
}

static void t_hash_v1_rule_match(void) {   //  / : a rule matches by (stage, HASH_V1); GfxhostShaderInfo
    Blobs bl;
    hash_blobs(&bl);
    static Seen seen;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostPlugin p;
    b2_plugin(&p, "b2-hash-rules");
    p.interest = GFXHOST_WANT_SHADER;
    p.on_shader = on_shader_record;
    p.plugin_ctx = &seen;
    GfxhostShaderRule r[16];
    for (unsigned k = 0; k < bl.n; k++) b2_rule(&r[k], GFXHOST_STAGE_VS, bl.want[k], GFXHOST_Q_PRECISE);
    p.rules = r;
    p.rule_count = bl.n;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_SUCCEEDED(gfxhost_prep_add(inst, bl.b, bl.n, 0));
    gfxhost_run_jobs(inst, 0);
    for (unsigned k = 0; k < bl.n; k++) {
        uint32_t id = gfxhost_plugin_rule_id(inst, 1, k);
        CHECK(id != 0);
        int found = 0;
        for (unsigned j = 0; j < seen.n; j++)
            if (seen.hash[j] == bl.want[k]) { found = 1; EXPECT_EQ(seen.rule_id[j], id); }
        EXPECT(found);
    }
    b2_destroy(&e);
    for (unsigned k = 0; k < bl.n; k++) free(bl.mem[k]);
}

static void t_texkey_library(void) {   // F6.21 texkey rows through the library
    B3_TEST("needs texture uploads and on_texture (M1b) through the scripted guest (B3)");
}

// §5.2 fallback id through the library: id_name after the freeze = "fb-" + XXH3-128 of the blobs' sorted distinct
// HASH_V1 values (§3 r5: "the fallback id's value is id_name without its prefix"); game_dir exists at the freeze
static void t_fallback_vectors_library(void) {
    Blobs bl;
    hash_blobs(&bl);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_SUCCEEDED(gfxhost_prep_add(inst, bl.b, bl.n, 0));
    CHECK_SUCCEEDED(gfxhost_prep_add(inst, bl.b, 1, GFXHOST_PREP_LAST));   // a duplicate adds nothing
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = (uint32_t)sizeof cs;
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    CHECK_EQ(cs.id_state, GFXHOST_ID_FROZEN);
    char want[40];
    fallback_id(bl.want, bl.n, want);
    EXPECT_STR(cs.id_name, want);
    struct stat st;
    EXPECT(stat(cs.game_dir, &st) == 0 && S_ISDIR(st.st_mode));
    b2_destroy(&e);
    for (unsigned k = 0; k < bl.n; k++) free(bl.mem[k]);
}

static const th_case cases[] = {
    TH_CASE(t_vectors_hash_v1_definition, "CONTRACTS §5.2 HASH_V1 (oracle self-check); F6.20"),
    TH_CASE(t_vectors_texkey_definition, "CONTRACTS §5.2 TEXKEY_V1 (oracle self-check); F6.21"),
    TH_CASE(t_vectors_fallback_definition, "CONTRACTS §5.2 fallback (oracle self-check); "),
    TH_CASE(t_hash_v1_library, "CONTRACTS §5.2, §1.5; F6.3 (B3)"),
    TH_CASE(t_hash_v1_rule_match, "; CONTRACTS §1.5; F6.3, F6.9 (B3)"),
    TH_CASE(t_texkey_library, "CONTRACTS §5.2; F6.21 (M1b)"),
    TH_CASE(t_fallback_vectors_library, "CONTRACTS §5.2, §3 id_name; F4.10 (B3)"),
};
TH_MAIN(cases)
