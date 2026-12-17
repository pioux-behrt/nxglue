// SPDX-License-Identifier: MIT
// The shader index over compressed game files (shader_prep.c idx_build, zstd_dec.c): zstd frames alone (*.zst) and
// behind their 4-byte decoded size (*.cmp) are decoded; of them only the wanted shaders' code is kept; model archives
// (*.bfres) are searched only while a wanted shader is missing; the game's id does not depend on the lists. The
// frames are written by hand (raw and RLE blocks): no encoder. Synthetic BNSH containers, no game data.
#include "../../src/nvn/shader_prep.c"
#include <assert.h>
#include "../../src/nvn/nxglue_debug.h"

bool renderer_prepare_begin(void) { return false; }
bool renderer_prepare_ex(const ShaderRec *r, const ShaderBlob *v, const ShaderBlob *f, bool p) { (void)r, (void)v, (void)f, (void)p; return false; }
int renderer_prepare_pending(void) { return 0; }
void renderer_prepare_end(void) {}
uint64_t renderer_prepare_worker_ns(void) { return 0; }
uint8_t renderer_record_flags(void) { return 2; }
bool renderer_driver_key(char *out, size_t n) { snprintf(out, n, "tag"); return true; }
uint64_t renderer_cache_bytes(void) { return 0; }
void renderer_prepare_save(void) {}
int renderer_prepare_builders(bool on, int want) { (void)on; return want > 0 ? want : 1; }
uint64_t renderer_present_count(void) { return 0; }
bool shader_seen_on(void) { return false; }
void shader_seen_note(const ShaderRec *r) { (void)r; }
bool shader_seen_shipped(const char *l) { (void)l; return false; }
char *shader_seen_read(uint64_t *g) { *g = 0; return NULL; }
void shader_seen_prep_done(uint64_t g, const char *k) { (void)g, (void)k; }
bool shader_code_has(uint64_t h) { (void)h; return false; }
uint8_t *shader_code_get(uint64_t h, ShaderBlob *b) { (void)h, (void)b; return NULL; }
void shader_code_release(void) {}

static void w32(uint8_t *d, size_t o, uint32_t v) { memcpy(d + o, &v, 4); }
static void w64(uint8_t *d, size_t o, uint64_t v) { memcpy(d + o, &v, 8); }

// One BNSH container (the fields idx_bnsh reads) with one variation of two stages (VS, FS); code bytes from seed.
// Returns its size; *hv / *hf: the stages' code hashes.
#define BN_SIZE 0x2000
static size_t bnsh(uint8_t *d, int seed, uint64_t *hv, uint64_t *hf) {
    memset(d, 0, BN_SIZE);
    memcpy(d, "BNSH\0\0\0\0", 8);
    d[0xC] = 0xff, d[0xD] = 0xfe;
    d[0x16] = 0x40;                           // first section: grsc at 0x40
    w32(d, 0x1C, BN_SIZE);
    memcpy(d + 0x40, "grsc", 4);
    w32(d, 0x50 + 0xC, 1), w64(d, 0x50 + 0x10, 0x100);   // one variation at 0x100
    w64(d, 0x100 + 0x10, 0x200);              // its program at 0x200
    for (int s = 0; s < 2; s++) {             // stages: VS (0), FS (1) at 0x300 / 0x340
        size_t pc = 0x300 + 0x40 * (size_t)s, ctl = 0x400 + 0x800 * (size_t)s, code = 0x1000 + 0x400 * (size_t)s;
        w64(d, 0x200 + 8 + 8 * (size_t)s, pc);
        w64(d, pc + 8, ctl), w64(d, pc + 0x10, code), w32(d, pc + 0x18, 0x200);
        w32(d, ctl + 0x700, 0x80), w32(d, ctl + 0x6FC, 0x40);  // code 0x80 bytes then 0x40 bytes of constants
        for (int i = 0; i < 0xC0; i++) d[code + (size_t)i] = (uint8_t)(seed * 31 + s * 7 + i * 13);
        *(s ? hf : hv) = shader_code_hash(d + code, 0xC0);
    }
    return BN_SIZE;
}

// a zstd frame holding src: single segment, 4-byte content size, raw blocks (and one RLE block of zero padding);
// prefix: put the decoded size in 4 bytes before it (the *.cmp form)
static size_t zframe(uint8_t *out, const uint8_t *src, size_t n, size_t pad, bool prefix) {
    size_t o = 0;
    if (prefix) w32(out, 0, (uint32_t)(n + pad)), o = 4;
    out[o++] = 0x28, out[o++] = 0xB5, out[o++] = 0x2F, out[o++] = 0xFD;
    out[o++] = 0xA0;  // FCS 4 bytes, single segment
    w32(out, o, (uint32_t)(n + pad)), o += 4;
    for (size_t at = 0; at < n;) {
        size_t k = n - at > 0x1000 ? 0x1000 : n - at;
        uint32_t last = at + k == n && !pad;
        uint32_t h = last | 0u << 1 | (uint32_t)k << 3;  // raw block
        out[o++] = (uint8_t)h, out[o++] = (uint8_t)(h >> 8), out[o++] = (uint8_t)(h >> 16);
        memcpy(out + o, src + at, k), o += k, at += k;
    }
    if (pad) {
        uint32_t h = 1u | 1u << 1 | (uint32_t)pad << 3;  // last, RLE
        out[o++] = (uint8_t)h, out[o++] = (uint8_t)(h >> 8), out[o++] = (uint8_t)(h >> 16);
        out[o++] = 0;
    }
    return o;
}

static char root[600];
static void put(const char *rel, const uint8_t *d, size_t n) {
    char p[900], dir[900];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    snprintf(dir, sizeof dir, "%s", p);
    for (char *s = dir + strlen(root) + 1; (s = strchr(s, '/')); s++) { *s = 0; mkdir(dir, 0755); *s = '/'; }
    FILE *f = fopen(p, "wb");
    assert(f && fwrite(d, 1, n, f) == n);
    fclose(f);
}
static void rm(const char *rel) { char p[900]; snprintf(p, sizeof p, "%s/%s", root, rel); unlink(p); }

static void rec(char *out, size_t n, uint64_t vs, uint64_t fs) {
    ShaderRec r = {0};
    r.kind = 'G', r.vs = vs, r.fs = fs, r.flags = 2, r.nattrib = 1, r.attrib[0] = 0x16, r.nstream = 1, r.stream[0][0] = 8;
    r.ncolor = 1, r.color[0] = 0x25, r.depth = 0x34, r.samples = 1, r.channel_mask = 0xff, r.topo = 2, r.poly_fill = 1;
    char one[2048];
    shader_rec_format(&r, one, sizeof one);
    snprintf(out + strlen(out), n - strlen(out), "%s\n", one);
}

static bool code_is(uint64_t h, const uint8_t *bn) {  // the index gives back the stage's bytes
    const IdxEnt *e = idx_code(h);
    if (!e) return false;
    ShaderBlob b;
    FILE *files[64] = {0};
    uint8_t *d = blob_read(e, &b, files);
    bool same = false;
    for (size_t off = 0x1000; d && off <= 0x1400; off += 0x400) same |= b.size == 0xC0 && !memcmp(d, bn + off, 0xC0);
    for (int i = 0; i < 64; i++) if (files[i]) fclose(files[i]);
    free(d);
    return same && b.const_offset == 0x80 && b.const_size == 0x40;
}

int main(void) {
    snprintf(root, sizeof root, "%s/t_zstdindex.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    assert(mkdtemp(root));
    static uint8_t a[BN_SIZE], b[BN_SIZE], c[BN_SIZE], m[BN_SIZE], z[2 * BN_SIZE + 64];
    uint64_t av, af, bv, bf, cv, cf, mv, mf;
    bnsh(a, 1, &av, &af), bnsh(b, 2, &bv, &bf), bnsh(c, 3, &cv, &cf), bnsh(m, 4, &mv, &mf);

    // the decoder: content size, raw + RLE blocks, a wrong size refused, not a frame
    size_t zn = zframe(z, a, BN_SIZE, 100, false);
    assert(gfxhost__zstd_size(z, zn) == BN_SIZE + 100);
    static uint8_t out[BN_SIZE + 100];
    assert(gfxhost__zstd_decode(z, zn, out, BN_SIZE + 100) && !memcmp(out, a, BN_SIZE) && !out[BN_SIZE + 99]);
    assert(!gfxhost__zstd_decode(z, zn, out, BN_SIZE));
    assert(gfxhost__zstd_size(a, BN_SIZE) == 0);

    // game files: a plain archive (a), a zstd one (b), a size-prefixed zstd effect file (c), a model with m
    put("shader/a.bfsha", a, BN_SIZE);
    put("shader/b.bfsha.zst", z, zframe(z, b, BN_SIZE, 0, false));
    put("effect/c.ptcl.cmp", z, zframe(z, c, BN_SIZE, 0, true));
    put("model/m.bfres.cmp", z, zframe(z, m, BN_SIZE, 0, true));
    put("model/junk.bfres", (const uint8_t *)"\x28\xb5\x2f\xfd\xa0\xff", 6);  // (a broken frame: skipped)

    // 1. the list wants a and b: found, code from the file / from the decoded copy; c listed without code; no model search
    char list[8192] = "";
    rec(list, sizeof list, av, af), rec(list, sizeof list, bv, bf);
    const char *l1[1] = {list};
    idx_build(root, l1, 1, false, NULL);
    assert(code_is(av, a) && code_is(af, a) && code_is(bv, b) && code_is(bf, b));
    assert(idx_find(cv) && !idx_code(cv) && !have_code(cv));    // (in the game, code not kept)
    assert(!idx_find(mv) && idx_models == 0 && want_missing == 0);
    assert(idx_zfiles == 2 && idx_zkept == 2);
    assert(!strcmp(rec_archive(bv), "b.bfsha.zst"));
    uint64_t gid = idx_game_id();
    idx_free();

    // 2. the list wants c and m: c's code kept; m only in the model archive, which is searched (and stops when found)
    list[0] = 0;
    rec(list, sizeof list, cv, cf), rec(list, sizeof list, mv, mf);
    idx_build(root, l1, 1, false, NULL);
    assert(code_is(cv, c) && code_is(cf, c) && code_is(mv, m) && code_is(mf, m));
    assert(idx_find(bv) && !idx_code(bv));
    assert(idx_models >= 1 && want_missing == 0);
    assert(idx_game_id() == gid);  // (the same game whatever the lists want)
    idx_free();

    // 3. a wanted shader in no file: every model archive searched, one stage left
    list[0] = 0;
    rec(list, sizeof list, mv, 0x1234567890abcdefull);
    idx_build(root, l1, 1, false, NULL);
    assert(code_is(mv, m) && want_missing == 1 && idx_models == 2);
    idx_free();

    // 4. the asset prewarm wants everything: all code kept, no model search
    idx_build(root, NULL, 0, true, NULL);
    assert(code_is(bv, b) && code_is(cv, c) && !idx_find(mv) && idx_models == 0);
    idx_free();

    rm("shader/a.bfsha"), rm("shader/b.bfsha.zst"), rm("effect/c.ptcl.cmp"), rm("model/m.bfres.cmp"), rm("model/junk.bfres");
    char p[900];
    const char *dirs[] = {"shader", "effect", "model"};
    for (int i = 0; i < 3; i++) snprintf(p, sizeof p, "%s/%s", root, dirs[i]), rmdir(p);
    rmdir(root);
    printf("t_core_zstdindex: ok\n");
    return 0;
}
