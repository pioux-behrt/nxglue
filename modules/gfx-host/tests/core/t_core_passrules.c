// Named pass rules (src/nvn/pass_rules.c, include/gfxhost_passes.h): the rules file, globs, the player's choices, the
// archive name scan over a synthetic archive (no game data), signatures, the cache, the menu rows and live toggles.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "agl_archive.h"
#include "pass_rules.h"
#include "gfxhost_passes.h"
#include "private/gfxhost_entry_private.h"   // (the Effects page calls: library-internal)
#include "gfxhost_settings.h"
#include "menu.h"   // (gfxhost__sv_test_reset)

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint64_t fnv(const uint8_t *b, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}
static void w16(uint8_t *d, size_t o, uint16_t v) { memcpy(d + o, &v, 2); }
static void w32(uint8_t *d, size_t o, uint32_t v) { memcpy(d + o, &v, 4); }
static void w64(uint8_t *d, size_t o, uint64_t v) { memcpy(d + o, &v, 8); }
static void str(uint8_t *d, size_t o, const char *s) { w16(d, o, (uint16_t)strlen(s)); memcpy(d + o + 2, s, strlen(s) + 1); }
// one BNSH container at d[b..] with one variation whose pixel stage's code bytes are seed-filled; returns the hash
// exec.c's shader_stage_hash gives at draw time: FNV-1a over the code up to the end of its constants (control +0x700
// offset, +0x6FC size). The code is short (0x100 bytes, as AGL / small post passes): the 0x200 window does not fit.
static uint64_t bnsh(uint8_t *d, size_t b, uint8_t seed) {
    memcpy(d + b, "BNSH\0\0\0\0", 8);
    d[b + 0xC] = 0xff, d[b + 0xD] = 0xfe;
    w16(d, b + 0x16, 0x40);
    w32(d, b + 0x1C, 0x1000);
    memcpy(d + b + 0x40, "grsc", 4);
    w32(d, b + 0x50 + 0xC, 1);
    w64(d, b + 0x50 + 0x10, 0x80);       // variations
    w64(d, b + 0x80 + 0x10, 0xC0);       // variation 0: program
    w64(d, b + 0xC0 + 8 + 8 * 4, 0x100); // program: pixel stage
    w64(d, b + 0x100 + 8, 0x300);        // stage: control
    w64(d, b + 0x100 + 0x10, 0x200);     // stage: code
    w32(d, b + 0x100 + 0x18, 0x100);
    w32(d, b + 0x300 + 0x700, 0xE0), w32(d, b + 0x300 + 0x6FC, 0x20);   // control: constants at +0xE0, 0x20 bytes
    for (int i = 0; i < 0x100; i++) d[b + 0x200 + i] = (uint8_t)(seed + i * 7);
    return fnv(d + b + 0x200, 0x100);
}
static uint8_t arc[0x2400];
static uint64_t h_bloom, h_fxaa;
static void make_archive(void) {
    memset(arc, 0, sizeof arc);
    memcpy(arc + 0x10, "_STR", 4);
    str(arc, 0x20, "pfx_bloom_composite");
    str(arc, 0x40, "pfx_fxaa");
    w64(arc, 0x180, 0x20), w64(arc, 0x188, 0x400);    // record 0: name, container
    w64(arc, 0x200, 0x40), w64(arc, 0x208, 0x1400);   // record 1
    h_bloom = bnsh(arc, 0x400, 1);
    h_fxaa = bnsh(arc, 0x1400, 2);
}

static const char *RULES =
    "# port-like rules (test)\n"
    "bloom\tBloom\tname:pfx_bloom_*\tcopy\ton\n"
    "tilt\tTilt-shift blur\tsig:rt=full,tex>=2,full,tri,blend=off,t0=1/4,t1=full\tcopy\ton\n"
    "tilt\tTilt-shift blur\tname:postprocess/pfx_tiltshift_*\tcopy\ton\n"
    "fog\tFog layer\thash:00000000000000ab\tdrop\toff\n"
    "Bad Label\tx\tname:a\tcopy\ton\n"
    "short\tonly three\tname:a\n"
    "act\tbad action\tname:a\tblur\ton\n"
    "sig\tbad sig\tsig:rt=wide\tdrop\ton\n";

// ---- a synthetic AGL archive (the layout of src/nvn/agl_archive.c; made up bytes, no game data): BAHS with three
// programs. "Bloom" (vertex + fragment, macros A {1,0} (stored in that order) and B {x,y,z}: 6 combinations, 12 records):
// one vertex code for all, a fragment code per value of B. "Fxaa" (no macros, 2 records): its own vertex code, and the
// fragment code of Bloom B=x (shared code, stored once). "Clear" (compute only, 1 record): raw code, no NVN header.
// Records 0 and 1 carry the control section, the rest point back at record 0's. Reflection tables (six pairs; blocks
// and buffers 16-byte entries): record 0 buffers, attributes, blocks, uniforms, samplers (that order, after its local
// control); record 1 a sampler; record 2 one attribute at P+0x5C (shared control, no block); record 13 sampler + block;
// record 14 one image.
static uint8_t bahs[0x8000];
static size_t bahs_n, bahs_pool, agl_rec[16];
static uint64_t agl_fs[3], agl_vs, agl_fs_code[3], agl_cs_code;
static size_t put_str(uint8_t *d, size_t o, const char *s) { memcpy(d + o, s, strlen(s) + 1); return o + strlen(s) + 1; }
static void agl_code(uint8_t *d, size_t o, uint32_t sph_type, uint8_t seed) {
    for (int i = 0; i < 0x300; i++) d[o + i] = (uint8_t)(seed * 31 + i * 13);
    if (!sph_type) return;   // (compute: raw instruction words)
    w32(d, o, 0x12345678);
    w32(d, o + 0x30, sph_type << 10);
}
static size_t macro(uint8_t *d, size_t o, const char *name, const char *const *vals, int nv) {
    size_t s = o + 0x10;
    s = put_str(d, s, name);
    for (int i = 0; i < nv; i++) s = put_str(d, s, vals[i]);
    s = put_str(d, s, "");
    w32(d, o, (uint32_t)(s - o)), w32(d, o + 4, (uint32_t)strlen(name) + 1), w32(d, o + 8, (uint32_t)nv), w32(d, o + 0xC, 1);
    return s;
}
static size_t program(uint8_t *d, size_t o, const char *name, uint32_t mask, uint32_t first, int with_macros) {
    size_t s = o + 0x10;
    s = put_str(d, s, name);
    size_t ms = s;
    s += 8;
    int nm = 0;
    if (with_macros) {
        static const char *const a[] = {"1", "0"}, *const b[] = {"x", "y", "z"};
        s = macro(d, s, "A", a, 2), s = macro(d, s, "B", b, 3), nm = 2;
    }
    w32(d, ms, (uint32_t)(s - ms)), w32(d, ms + 4, (uint32_t)nm);
    for (int k = 0; k < 2; k++) w32(d, s, 8), w32(d, s + 4, 0), s += 8;
    w32(d, o, (uint32_t)(s - o)), w32(d, o + 4, (uint32_t)strlen(name) + 1), w32(d, o + 8, mask), w32(d, o + 0xC, first);
    return s;
}
// reflection: a table t (AGL_* order) of n entries at P + at; returns the end offset (from P)
typedef struct { const char *name; int32_t binding; uint32_t value; } TEnt;
static size_t pool_at;
static uint32_t pool_str(const char *s) {   // a name in the pool; offset from 0x150
    size_t o = pool_at;
    pool_at = put_str(bahs, pool_at, s);
    return (uint32_t)(o - 0x150);
}
static size_t table(size_t P, size_t at, int t, const TEnt *e, int n) {
    static const size_t esz[6] = {16, 16, 12, 12, 12, 12};
    w32(bahs, P + 0x14 + 12 * (size_t)t, (uint32_t)n), w64(bahs, P + 0x18 + 12 * (size_t)t, at);
    for (int i = 0; i < n; i++) {
        size_t o = P + at + (size_t)i * esz[t];
        w64(bahs, o, pool_str(e[i].name)), w32(bahs, o + 8, t == 3 ? e[i].value : (uint32_t)e[i].binding);
        if (esz[t] == 16) w32(bahs, o + 12, e[i].value);
    }
    return at + (size_t)n * esz[t];
}
static void make_bahs(size_t pool) {
    memset(bahs, 0, sizeof bahs);
    memcpy(bahs, "BAHS", 4), w32(bahs, 4, 9), w32(bahs, 0xC, 5), w32(bahs, 0x14, (uint32_t)pool);
    pool_at = put_str(bahs, 0x150, "Test");
    bahs_pool = pool;
    size_t M = 0x150 + pool, r = M + 8, ctl0 = 0;
    // code slots in the binary region (0x100-aligned): 0 Bloom VS, 1..3 Bloom FS per B, 4 Fxaa VS, 5 Clear CS
    uint64_t slot_vs = 0x000, slot_fs[3] = {0x300, 0x600, 0x900}, slot_fxvs = 0xC00, slot_cs = 0xF00;
    struct { uint32_t stage; uint64_t code; } recs[15];
    int nr = 0;
    for (int combo = 0; combo < 6; combo++) {   // A is the first macro (most significant): combo = a * 3 + b
        int b = combo % 3;
        recs[nr++] = (typeof(recs[0])){0, slot_vs};
        recs[nr++] = (typeof(recs[0])){1, slot_fs[b]};
    }
    recs[nr++] = (typeof(recs[0])){0, slot_fxvs};
    recs[nr++] = (typeof(recs[0])){1, slot_fs[0]};
    recs[nr++] = (typeof(recs[0])){3, slot_cs};
    for (int i = 0; i < nr; i++) {
        size_t P = r + 0x10, end;
        agl_rec[i] = r;
        if (i < 2) {   // a local control section: magic, then the hashed length = 0x700 word + 0x6FC word
            size_t c = P + 0x60;
            w32(bahs, c, 0x98761234), w32(bahs, c + 0x700, 0x280), w32(bahs, c + 0x6FC, 0x40);
            if (!i) ctl0 = c;
            w32(bahs, P + 0xC, 0x60);
            end = 0x60 + 0x800;
        } else w32(bahs, P + 0xC, (uint32_t)(int32_t)((int64_t)ctl0 - (int64_t)P)), end = 0x5C;
        if (i == 0) {
            static const TEnt buf[] = {{"bufA", 3, 4}, {"bufB", 4, 2}}, att[] = {{"aPos", 0, 0}}, blk[] = {{"uBlk", 1, 0x90}},
                              uni[] = {{"uNear", -1, 8}}, smp[] = {{"uTex", 2, 0}};
            end = table(P, end, AGL_BUFFERS, buf, 2), end = table(P, end, AGL_ATTRIBS, att, 1);
            end = table(P, end, AGL_BLOCKS, blk, 1), end = table(P, end, AGL_UNIFORMS, uni, 1);
            end = table(P, end, AGL_SAMPLERS, smp, 1);
        } else if (i == 1) {
            static const TEnt smp[] = {{"uTex", 2, 0}};
            end = table(P, end, AGL_SAMPLERS, smp, 1);
        } else if (i == 2) {
            static const TEnt att[] = {{"aPos", 0, 0}};
            end = table(P, end, AGL_ATTRIBS, att, 1) + 4;   // (4 bytes of zero padding after the last table)
        } else if (i == 13) {
            static const TEnt smp[] = {{"uSrc", 30, 0}}, blk[] = {{"uFx", 0, 0x20}};
            end = table(P, end, AGL_SAMPLERS, smp, 1), end = table(P, end, AGL_BLOCKS, blk, 1);
        } else if (i == 14) {
            static const TEnt img[] = {{"uImg", 0, 0}};
            end = table(P, end, AGL_IMAGES, img, 1);
        }
        size_t sz = (0x10 + end + 3) & ~(size_t)3;
        w32(bahs, r, (uint32_t)sz), w32(bahs, r + 4, recs[i].stage), w32(bahs, r + 0xC, (uint32_t)sz - 0x10);
        w64(bahs, P, recs[i].code), w32(bahs, P + 8, 0x800);
        r += sz;
    }
    w32(bahs, M, (uint32_t)(r - M)), w32(bahs, M + 4, (uint32_t)nr);
    size_t T = r, q = T + 8;
    q = program(bahs, q, "Bloom", 3, 0, 1);
    q = program(bahs, q, "Fxaa", 3, 12, 0);
    q = program(bahs, q, "Clear", 8, 14, 0);
    w32(bahs, T, (uint32_t)(q - T)), w32(bahs, T + 4, 3);
    size_t bst = (q + 0xFFF) & ~(size_t)0xFFF;
    agl_code(bahs, bst + slot_vs, 1, 1), agl_code(bahs, bst + slot_fxvs, 1, 9), agl_code(bahs, bst + slot_cs, 0, 7);
    for (int b = 0; b < 3; b++) {
        agl_code(bahs, bst + slot_fs[b], 5, (uint8_t)(2 + b));
        agl_fs[b] = fnv(bahs + bst + slot_fs[b] + 0x30, 0x200);
        agl_fs_code[b] = fnv(bahs + bst + slot_fs[b], 0x2C0);
    }
    agl_vs = fnv(bahs + bst + slot_vs + 0x30, 0x200);
    agl_cs_code = fnv(bahs + bst + slot_cs, 0x2C0);
    bahs_n = bst + 0x1200;
    w32(bahs, 8, (uint32_t)bahs_n), w32(bahs, 0x18, 0x1200), w32(bahs, 0x1C, (uint32_t)bst);
}
// SARC with Test.sharc (a stub) and Test.sharcb
static uint8_t sarc[0x10000];
static size_t make_sarc(void) {
    memset(sarc, 0, sizeof sarc);
    memcpy(sarc, "SARC", 4), w16(sarc, 4, 0x14), sarc[6] = 0xFF, sarc[7] = 0xFE, w32(sarc, 0xC, 0x1000), w16(sarc, 0x10, 0x100);
    memcpy(sarc + 0x14, "SFAT", 4), w16(sarc, 0x18, 0xC), w16(sarc, 0x1A, 2), w32(sarc, 0x1C, 0x65);
    size_t nt = 0x20 + 32;
    memcpy(sarc + nt, "SFNT", 4), w16(sarc, nt + 4, 8);
    put_str(sarc, nt + 8, "Test.sharc");          // (offset 0)
    put_str(sarc, nt + 8 + 12, "Test.sharcb");    // (offset 12)
    w32(sarc, 0x20 + 4, 0x01000000 | 0), w32(sarc, 0x20 + 8, 0), w32(sarc, 0x20 + 12, 16);
    memcpy(sarc + 0x1000, "AAHS", 4);
    w32(sarc, 0x30 + 4, 0x01000000 | 3), w32(sarc, 0x30 + 8, 0x1000), w32(sarc, 0x30 + 12, (uint32_t)(0x1000 + bahs_n));
    memcpy(sarc + 0x2000, bahs, bahs_n);
    size_t n = 0x2000 + bahs_n;
    w32(sarc, 8, (uint32_t)n);
    return n;
}
// a small Yaz0 encoder (greedy, 4 KiB window): exercises literals, short and long back-references
static size_t yaz0(const uint8_t *in, size_t n, uint8_t *out) {
    memcpy(out, "Yaz0", 4);
    out[4] = (uint8_t)(n >> 24), out[5] = (uint8_t)(n >> 16), out[6] = (uint8_t)(n >> 8), out[7] = (uint8_t)n;
    memset(out + 8, 0, 8);
    size_t i = 0, o = 0x10;
    while (i < n) {
        size_t g = o++;
        out[g] = 0;
        for (int b = 7; b >= 0 && i < n; b--) {
            size_t best = 0, bd = 0;
            for (size_t dist = 1; dist <= 0x1000 && dist <= i; dist++) {
                size_t l = 0;
                while (l < 0x111 && i + l < n && in[i + l] == in[i + l - dist]) l++;
                if (l > best) best = l, bd = dist;
                if (best == 0x111) break;
            }
            if (best < 3) { out[g] |= (uint8_t)(1 << b); out[o++] = in[i++]; continue; }
            size_t d1 = bd - 1;
            if (best < 0x12) out[o++] = (uint8_t)((best - 2) << 4 | d1 >> 8), out[o++] = (uint8_t)d1;
            else out[o++] = (uint8_t)(d1 >> 8), out[o++] = (uint8_t)d1, out[o++] = (uint8_t)(best - 0x12);
            i += best;
        }
    }
    return o;
}
typedef struct { int n, fs, vs, cs, sharedctl; uint64_t fs_code[16], cs_code; char combo4[64]; AglSymbol r0[8], r2, r13[2], r14; int r0n; } VarSeen;
static void count_var(const AglVariation *v, void *ctx) {
    VarSeen *s = ctx;
    s->n++;
    if (v->sph_type == 5) s->fs_code[s->fs++ & 15] = v->code_hash;
    if (v->sph_type == 1) s->vs++;
    if (v->stage == 3 && !v->nvn_header) s->cs++, s->cs_code = v->code_hash;
    if (!strcmp(v->prog->name, "Bloom") && v->combo == 4 && v->stage == 1) agl_combo_text(v->prog, v->combo, s->combo4, sizeof s->combo4);
    if (v->index == 0)
        for (int t = 0; t < AGL_NREFL; t++)
            for (uint32_t i = 0; i < v->nrefl[t] && s->r0n < 8; i++) agl_refl(v, t, i, &s->r0[s->r0n++]);
    if (v->index == 2 && v->nrefl[AGL_ATTRIBS] == 1) agl_refl(v, AGL_ATTRIBS, 0, &s->r2);
    if (v->index == 13) agl_refl(v, AGL_BLOCKS, 0, &s->r13[0]), agl_refl(v, AGL_SAMPLERS, 0, &s->r13[1]);
    if (v->index == 14) agl_refl(v, AGL_IMAGES, 0, &s->r14);
}
static bool sym(const AglSymbol *y, const char *name, int32_t binding, uint32_t value) {
    return y->name && !strcmp(y->name, name) && y->binding == binding && y->value == value;
}
static uint8_t szs[0x18000], unz[0x10000];
static void sarc_seen(const char *name, const uint8_t *data, size_t size, void *ctx) {
    (void)data;
    if (!strcmp(name, "Test.sharcb") && size == bahs_n) ++*(int *)ctx;
}
static int bahs_rc(void) { return agl_bahs_each(bahs, bahs_n, NULL, NULL); }
static void first_prog(const AglVariation *v, void *ctx) { if (v->index == 0) *(AglProgram *)ctx = *v->prog; }
static void agl_tests(void) {
    make_bahs(0x1000);
    VarSeen vs = {0};
    CHECK(agl_bahs_each(bahs, bahs_n, count_var, &vs) == 15);
    CHECK(vs.n == 15 && vs.fs == 7 && vs.vs == 7 && vs.cs == 1);
    CHECK(vs.fs_code[0] == agl_fs_code[0] && vs.fs_code[1] == agl_fs_code[1] && vs.fs_code[6] == agl_fs_code[0]);
    CHECK(vs.cs_code == agl_cs_code);                           // (compute: the same rule over the raw code)
    CHECK(!strcmp(vs.combo4, "A=0,B=y"));                       // (combination 4 = A index 1, B index 1: first macro
                                                                //  major; values in stored order, A = {1,0})
    // the six reflection tables in AGL_* order, whatever their order in the record; buffers step 16 bytes
    CHECK(vs.r0n == 6 && sym(&vs.r0[0], "uBlk", 1, 0x90) && sym(&vs.r0[1], "bufA", 3, 4) && sym(&vs.r0[2], "bufB", 4, 2) &&
          sym(&vs.r0[3], "aPos", 0, 0) && sym(&vs.r0[4], "uNear", -1, 8) && sym(&vs.r0[5], "uTex", 2, 0));
    CHECK(sym(&vs.r2, "aPos", 0, 0));                           // (shared control, no block: first table at P+0x5C)
    CHECK(sym(&vs.r13[0], "uFx", 0, 0x20) && sym(&vs.r13[1], "uSrc", 30, 0) && sym(&vs.r14, "uImg", 0, 0));
    AglProgram bp = {0};
    agl_bahs_each(bahs, bahs_n, first_prog, &bp);
    CHECK(agl_combo_digit(&bp, 3, 0, true) == 1 && agl_combo_digit(&bp, 3, 1, true) == 0 && agl_combo_digit(&bp, 5, 1, true) == 2);
    CHECK(!strcmp(agl_macro_value(&bp, 0, 0), "1") && !strcmp(agl_macro_value(&bp, 0, 1), "0"));
    CHECK(agl_combo_match(&bp, 3, "A=0,B=x") && !agl_combo_match(&bp, 0, "A=0") && agl_combo_match(&bp, 2, "A=1,B=z"));
    // refusals: each a clean negative code, nothing past the end read
    CHECK(agl_bahs_each(bahs, 0x1160, NULL, NULL) == AGL_EBOUNDS);   // (truncated)
    uint8_t save = bahs[4];
    bahs[4] = 8; CHECK(bahs_rc() == AGL_EVERSION); bahs[4] = save;   // (another version)
    bahs[0xC] = 1; CHECK(bahs_rc() == AGL_ETARGET); bahs[0xC] = 5;  // (another target)
    w32(bahs, 0x14, 0x1800); CHECK(bahs_rc() == AGL_EPOOL); w32(bahs, 0x14, 0x1000);
    size_t P2 = agl_rec[2] + 0x10, P0 = agl_rec[0] + 0x10;
    w64(bahs, P2 + 0x24 + 0xC, 0x50); CHECK(bahs_rc() == AGL_ELAYOUT);   // (a table below P+0x5C: the older layout)
    w64(bahs, P2 + 0x24 + 0xC, 0x60); CHECK(bahs_rc() == AGL_ELAYOUT);   // (first table not at P+0x5C)
    w64(bahs, P2 + 0x24 + 0xC, 0x5C); CHECK(bahs_rc() == 15);
    w32(bahs, P0 + 0xC, 0x54); CHECK(bahs_rc() == AGL_ELAYOUT); w32(bahs, P0 + 0xC, 0x60);   // (a local control not at +0x60)
    w32(bahs, P0 + 0x20, 200); CHECK(bahs_rc() == AGL_EBOUNDS); w32(bahs, P0 + 0x20, 2);   // (a table past its record)
    w32(bahs, agl_rec[0] + 4, 1); CHECK(bahs_rc() == AGL_ELAYOUT); w32(bahs, agl_rec[0] + 4, 0);   // (stage order)
    CHECK(bahs_rc() == 15 && agl_error(AGL_ELAYOUT)[0] && agl_error(-99)[0]);
    // a reflection name outside the pool: that name is skipped, the record still parses
    uint64_t o = 0;
    memcpy(&o, bahs + P0 + 0x48, 8);                            // (record 0's sampler table offset)
    w64(bahs, P0 + o, bahs_pool);
    memset(&vs, 0, sizeof vs);
    CHECK(agl_bahs_each(bahs, bahs_n, count_var, &vs) == 15 && vs.r0n == 6 && !vs.r0[5].name && vs.r0[5].binding == 2);
    // a 0x2000 pool moves only the metadata block; names stay relative to 0x150
    make_bahs(0x2000);
    memset(&vs, 0, sizeof vs);
    CHECK(agl_bahs_each(bahs, bahs_n, count_var, &vs) == 15 && sym(&vs.r0[1], "bufA", 3, 4) && sym(&vs.r14, "uImg", 0, 0));
    make_bahs(0x1000);
    size_t sn = make_sarc(), zn = yaz0(sarc, sn, szs);
    CHECK(zn < sn && agl_yaz0_size(szs, zn) == sn && agl_yaz0_decode(szs, zn, unz, sn) && !memcmp(unz, sarc, sn));
    CHECK(!agl_yaz0_decode(szs, zn / 2, unz, sn));              // (truncated stream)
    int got = 0;
    CHECK(agl_sarc_each(unz, sn, sarc_seen, &got) == 2 && got == 1);
    puts("PASS agl archive: Yaz0 round trip, SARC entries, BAHS programs -> variations -> code hashes, macro digits, six "
         "reflection tables, layout test, version / target / pool refusals");

    // name rules over the .szs: a macro filter row first (first matching rule wins), then the whole program
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("glowz\tGlow (z)\tname:Bloom[B=z]\tdrop\ton\n"
                            "glow\tGlow\tname:Test/Bloom\tcopy\ton\n"
                            "none\tNone\tname:Other/*\tcopy\ton\n") == 3);
    gfxhost__pr_set_ready();
    CHECK(gfxhost__pr_scan_szs(szs, zn) == 3);
    CHECK(!strcmp(gfxhost__pass_label(agl_fs_code[2]), "glowz") && !strcmp(gfxhost__pass_label(agl_fs_code[0]), "glow") &&
          !strcmp(gfxhost__pass_label(agl_fs_code[1]), "glow"));
    CHECK(gfxhost__pass_label(agl_vs) == NULL);                 // (vertex stages are never mapped)
    CHECK(gfxhost__pr_agl_shared() == 1);                       // (Fxaa uses Bloom B=x's fragment code)
    GfxhostMenuRow r[4];
    CHECK(gfxhost_pass_rows(NULL, r, 4) == 3);
    r[0].set(NULL, 0, 0);
    PassDraw d0 = {0};
    CHECK(gfxhost__pass_action(agl_fs_code[2], &d0) == PR_DROP && gfxhost__pass_action(agl_fs_code[0], &d0) == PR_NONE);
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("x\tX\tname:Bloom[C=1]\tcopy\ton\n") == 1);   // (an unknown macro matches nothing)
    gfxhost__pr_set_ready();
    CHECK(gfxhost__pr_scan_szs(szs, zn) == 0 && gfxhost__pr_scan_agl(bahs, bahs_n) == 0);
    puts("PASS pass rules AGL names: .szs -> SARC -> .sharcb -> program (+ macro values) -> fragment hashes; shared code counted");
}

int main(void) {
    // globs
    CHECK(gfxhost__pr_glob("pfx_*", "pfx_dof"));
    CHECK(gfxhost__pr_glob("*dof*", "pfx_tiltshift_dof_composite"));
    CHECK(gfxhost__pr_glob("a?c", "abc") && !gfxhost__pr_glob("a?c", "abbc"));
    CHECK(!gfxhost__pr_glob("pfx_*", "xpfx_a") && gfxhost__pr_glob("*", ""));

    // no rules: nothing changes, no rows
    gfxhost__pr_reset();
    gfxhost__pr_set_ready();
    PassDraw d0 = {0};
    CHECK(gfxhost__pass_action(0x1234, &d0) == PR_NONE);
    GfxhostMenuRow rows[8];
    CHECK(gfxhost_pass_rows(NULL, rows, 8) == 0);
    CHECK(!strcmp(gfxhost_pass_effects(NULL), ""));
    puts("PASS pass rules default: no rules, no action, no rows");

    // the rules file
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse(RULES) == 4);
    gfxhost__pr_set_ready();
    uint32_t n = gfxhost_pass_rows(NULL, rows, 8);
    CHECK(n == 3);
    CHECK(n == 3 && !strcmp(rows[0].label, "Bloom") && !strcmp(rows[1].label, "Tilt-shift blur") && !strcmp(rows[2].label, "Fog layer"));
    CHECK(rows[0].type == GFXHOST_MENU_TOGGLE && rows[0].get(NULL, 0) == 1 && rows[2].get(NULL, 2) == 0);
    puts("PASS pass rules file: 4 rules, 3 rows (labels grouped), bad lines skipped");

    // the hash rule (default off = the pass is skipped)
    CHECK(gfxhost__pass_action(0xab, &d0) == PR_DROP);
    // names over a synthetic archive: the bloom program maps, the fxaa one has no rule; the tilt rule needs archive "postprocess"
    make_archive();
    CHECK(gfxhost__pr_scan_buf(arc, sizeof arc, "other") == 1);
    CHECK(gfxhost__pass_action(h_bloom, &d0) == PR_NONE);   // (on by default: drawn)
    CHECK(!strcmp(gfxhost__pass_label(h_bloom), "bloom") && gfxhost__pass_label(h_fxaa) == NULL);
    uint32_t g0 = gfxhost__pass_gen();
    rows[0].set(NULL, 0, 0);                                  // the player turns bloom off (live)
    CHECK(gfxhost__pass_gen() != g0);
    CHECK(gfxhost__pass_action(h_bloom, &d0) == PR_COPY);
    CHECK(!strcmp(gfxhost_pass_effects(NULL), "bloom=off"));   // (fog is at its default: not listed)
    puts("PASS pass rules names: archive record -> program name -> pixel-stage hashes; live toggle; effects string");

    // signatures: the first draw a shader is seen in decides, once
    PassDraw post = {.rt_w = 1920, .rt_h = 1080, .main_w = 1920, .main_h = 1080, .fmt = 0x3f, .ntex = 3, .vcount = 3, .blend = 0,
                     .full = true, .tex_w = {480, 1920}, .tex_h = {270, 1080}};
    PassDraw wrongtex = post;
    wrongtex.tex_w[0] = 240, wrongtex.tex_h[0] = 135;
    CHECK(gfxhost__pass_action(0x76, &wrongtex) == PR_NONE && gfxhost__pass_label(0x76) == NULL);   // (t0 is 1/8, not 1/4)
    PassDraw half = post;
    half.rt_w = 960, half.rt_h = 540;
    CHECK(gfxhost__pass_action(0x77, &half) == PR_NONE);     // (not full size: no match, and not tried again)
    CHECK(gfxhost__pass_action(0x77, &post) == PR_NONE && gfxhost__pass_label(0x77) == NULL);
    CHECK(gfxhost__pass_action(0x78, &post) == PR_NONE && !strcmp(gfxhost__pass_label(0x78), "tilt"));
    rows[1].set(NULL, 1, 0);
    CHECK(gfxhost__pass_action(0x78, &post) == PR_COPY);
    PassDraw add = post;
    add.blend = 1;
    CHECK(gfxhost__pass_action(0x79, &add) == PR_NONE && gfxhost__pass_label(0x79) == NULL);
    puts("PASS pass rules signatures: size class, textures, fullscreen triangle, blend, input sizes; decided at first sight");

    // the player's saved choices
    CHECK(gfxhost__pr_effects("bloom=on,tilt=off,nosuch=off,fog=maybe") == 2);
    CHECK(rows[0].get(NULL, 0) == 1 && rows[1].get(NULL, 1) == 0);
    CHECK(!strcmp(gfxhost_pass_effects(NULL), "tilt=off"));
    puts("PASS pass rules effects: saved string applied, unknown labels and values ignored");

    // the cache: same key loads the names and signatures (not the hash rules), another key does not
    char path[] = "/tmp/t_core_passrules_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    CHECK(gfxhost__pr_cache_save(path, 0x1111));
    int mapped = gfxhost__pr_mapped();
    gfxhost__pr_reset();
    gfxhost__pr_parse(RULES);
    gfxhost__pr_set_ready();
    CHECK(!gfxhost__pr_cache_load(path, 0x2222) && gfxhost__pass_label(h_bloom) == NULL);
    CHECK(gfxhost__pr_cache_load(path, 0x1111));
    CHECK(gfxhost__pr_mapped() == mapped);
    CHECK(!strcmp(gfxhost__pass_label(h_bloom), "bloom") && !strcmp(gfxhost__pass_label(0x78), "tilt"));
    unlink(path);
    gfxhost__pr_reset();
    gfxhost__pr_parse(RULES);
    uint64_t k1 = gfxhost__pr_key(NULL);
    gfxhost__pr_reset();
    gfxhost__pr_parse("bloom\tBloom\tname:pfx_bloom_*\tdrop\ton\n");
    CHECK(gfxhost__pr_key(NULL) != k1);
    puts("PASS pass rules cache: key = rules + archives; names and signatures reload, hash rules stay in the file");

    // the input upscale actions (scene / UI split L3): upin, upin:noaa; other variants are not understood
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("a\tA\thash:00000000000000c1\tupin\toff\n"
                            "b\tB\thash:00000000000000c2\tupin:noaa\toff\n"
                            "c\tC\thash:00000000000000c3\tupin:x\toff\n"
                            "d\tD\thash:00000000000000c4\tup\toff\n") == 3);
    gfxhost__pr_set_ready();
    CHECK(gfxhost__pass_action(0xc1, &d0) == PR_UPIN && gfxhost__pass_action(0xc2, &d0) == PR_UPIN_NOAA);
    CHECK(gfxhost__pass_action(0xc3, &d0) == PR_NONE && gfxhost__pass_action(0xc4, &d0) == PR_UP);
    puts("PASS pass rules upin: upin and upin:noaa parsed, a bad variant skipped, up unchanged");

    // the port's table through the API, its saved choices, rows
    gfxhost__pr_reset();
    CHECK(gfxhost_pass_set_rules(NULL, RULES) == 4);
    CHECK(gfxhost_pass_set_effects(NULL, "tilt=off") == 1);
    CHECK(gfxhost_pass_rows(NULL, rows, 2) == 2 && rows[1].get(NULL, 1) == 0 && rows[0].get(NULL, 0) == 1);
    CHECK(gfxhost_pass_set_rules(NULL, "x\tX\tname:a\tdrop\ton\n") == 0);   // (once only)
    puts("PASS pass rules API: the port's table, its saved choices, rows capped");

    // ao (generic ambient occlusion): an added effect, so it acts while its row is ON; off by default
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("ao\tAmbient occlusion\tsig:rt=full,fmt=0x3f,blend=alpha\tao\toff\n") == 1);
    gfxhost__pr_set_ready();
    PassDraw trans = {.rt_w = 1536, .rt_h = 864, .main_w = 1536, .main_h = 864, .fmt = 0x3f, .ntex = 2, .vcount = 36, .blend = 2};
    CHECK(gfxhost__pass_action(0x90, &trans) == PR_NONE && !strcmp(gfxhost__pass_label(0x90), "ao"));   // (off: not added)
    CHECK(gfxhost_pass_rows(NULL, rows, 8) == 1 && rows[0].get(NULL, 0) == 0);
    rows[0].set(NULL, 0, 1);
    CHECK(gfxhost__pass_action(0x90, &trans) == PR_AO);
    CHECK(!strcmp(gfxhost_pass_effects(NULL), "ao=on"));
    CHECK(gfxhost__pr_effects("ao=off") == 1 && gfxhost__pass_action(0x90, &trans) == PR_NONE);
    puts("PASS pass rules ao: an added effect, acting while its row is on (default off)");

    // the [video] ambient_occlusion item (settings_video.c) is the ao rows' switch: bound when the rules are read, a value
    // stored before (ini) starts the rows, a menu change flips them, a row change shows in the item (Quality preset Ultra)
    {
        gfxhost__sv_test_reset();
        const SetdescList *ls[1] = {0};
        uint32_t nl = 0, aoid = 0;
        CHECK(gfxhost_settings_lists(NULL, ls, 1, &nl) == 0 && nl == 1);
        for (uint32_t i = 0; ls[0] && i < ls[0]->count; i++)
            if (!strcmp(SETDESC_ITEM_AT(ls[0], i)->key, "ambient_occlusion")) aoid = SETDESC_ITEM_AT(ls[0], i)->id;
        CHECK(aoid && ls[0]->set_text(ls[0]->ctx, aoid, "native", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        gfxhost__pr_reset();
        CHECK(gfxhost_pass_set_rules(NULL, "ao\tAmbient occlusion\tsig:rt=full,fmt=0x3f,blend=alpha\tao\toff\n") == 1);
        gfxhost__pr_set_ready();
        CHECK(gfxhost_pass_rows(NULL, rows, 8) == 1 && rows[0].get(NULL, 0) == 1);
        CHECK(gfxhost__pass_action(0x91, &trans) == PR_AO);
        CHECK(ls[0]->set_text(ls[0]->ctx, aoid, "off", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && rows[0].get(NULL, 0) == 0);
        CHECK(gfxhost__pass_action(0x91, &trans) == PR_NONE);
        rows[0].set(NULL, 0, 1);
        int32_t v = -1;
        CHECK(ls[0]->get(ls[0]->ctx, aoid, &v) == SETDESC_OK && v == 1);
        gfxhost__sv_test_reset();
        puts("PASS pass rules ao item: the [video] ambient_occlusion row switches the ao rows (stored value at bind, live both ways)");
    }

    // the in-frame upscale actions (scene / UI split S3): up, up:noaa (without our AA); an unknown variant is a bad line
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("upa\tUp\thash:00000000000000c1\tup\toff\n"
                            "upb\tUp, no AA\thash:00000000000000c2\tup:noaa\toff\n"
                            "upc\tBad\thash:00000000000000c3\tup:aa\toff\n") == 2);
    gfxhost__pr_set_ready();
    CHECK(gfxhost__pass_action(0xc1, &d0) == PR_UP && gfxhost__pass_action(0xc2, &d0) == PR_UP_NOAA && gfxhost__pass_action(0xc3, &d0) == PR_NONE);
    puts("PASS pass rules up actions: up, up:noaa, bad variant skipped");
    // r84 effect classes: the master row, class rows, info rules, auto action, the saved string, a plain label kept
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("bl\tBloom A\thash:a1\tauto\ton\tbloom\n"
                            "bl2\tBloom B\thash:a2\tcopy\ton\tbloom\n"
                            "hurt\tHurt edge\thash:b1\tdrop\ton\tvignette,info\n"
                            "vig\tVignette\thash:b2\tdrop\ton\tvignette\n"
                            "lut\tGrade\thash:c1\tcopy\ton\tcolor_grading\n"
                            "fog\tFog layer\thash:d1\tdrop\ton\n"
                            "bad\tBad\thash:e1\tdrop\ton\tnosuch\n"
                            "bad2\tBad\thash:e2\tdrop\ton\tbloom,wrong\n"
                            "fx_x\tBad\thash:e3\tdrop\ton\n"
                            "fl\tFlare\thash:f1\tzero\ton\tlens_flare\n"
                            "ao\tAO\thash:f2\tone\ton\tssao\n") == 8);
    gfxhost__pr_set_ready();
    CHECK(gfxhost_pass_class_mask(NULL) == (1u << GFXHOST_PASS_CLASS_BLOOM | 1u << GFXHOST_PASS_CLASS_VIGNETTE |
                                            1u << GFXHOST_PASS_CLASS_LENS_FLARE | 1u << GFXHOST_PASS_CLASS_SSAO |
                                            1u << GFXHOST_PASS_CLASS_COLOR_GRADING));
    n = gfxhost_pass_rows(NULL, rows, 8);
    CHECK(n == 7 && rows[0].type == GFXHOST_MENU_CHOICE && rows[0].choice_count == 3 && !strcmp(rows[0].label, "Effects"));
    CHECK(n == 7 && !strcmp(rows[1].label, "Bloom") && !strcmp(rows[2].label, "Vignette") && !strcmp(rows[3].label, "Lens flare") &&
          !strcmp(rows[4].label, "Ambient occlusion") && !strcmp(rows[5].label, "Colour grading") && !strcmp(rows[6].label, "Fog layer"));
    { GfxhostMenuRow t = rows[4]; rows[4] = rows[6]; rows[6] = t; }   // (below: rows[4] = the plain label row, as before)
    PassDraw addd = {.blend = 1}, offd = {.blend = 0};
    // Game (the default): nothing changes
    CHECK(rows[0].get(NULL, rows[0].id) == GFXHOST_PASS_FX_GAME && rows[1].get(NULL, rows[1].id) == 1);
    CHECK(gfxhost__pass_action(0xa1, &addd) == PR_NONE && gfxhost__pass_action(0xb1, &offd) == PR_NONE &&
          gfxhost__pass_action(0xc1, &offd) == PR_NONE && !strcmp(gfxhost_pass_effects(NULL), ""));
    // Off: every classified effect off; auto drops a blended draw and copies an opaque one; info and colour grading stay
    CHECK(gfxhost_pass_fx(NULL, GFXHOST_PASS_FX_OFF) == GFXHOST_PASS_FX_OFF);
    CHECK(gfxhost__pass_action(0xa1, &addd) == PR_DROP && gfxhost__pass_action(0xa1, &offd) == PR_COPY);
    CHECK(gfxhost__pass_action(0xa2, &offd) == PR_COPY && gfxhost__pass_action(0xb2, &offd) == PR_DROP);
    CHECK(gfxhost__pass_action(0xb1, &offd) == PR_NONE && gfxhost__pass_action(0xc1, &offd) == PR_NONE);
    CHECK(gfxhost__pass_action(0xd1, &offd) == PR_NONE);   // (the plain label row is not the master's)
    CHECK(gfxhost__pass_action(0xf1, &offd) == PR_ZERO && gfxhost__pass_action(0xf2, &addd) == PR_ONE);
    CHECK(rows[1].get(NULL, rows[1].id) == 0 && rows[2].get(NULL, rows[2].id) == 1 && !strcmp(gfxhost_pass_effects(NULL), "fx=off"));
    // a class row changed under Off: Custom, seeded from what is drawn; then the class rows decide
    rows[2].set(NULL, rows[2].id, 0);
    CHECK(gfxhost_pass_fx(NULL, -1) == GFXHOST_PASS_FX_CUSTOM);
    CHECK(rows[1].get(NULL, rows[1].id) == 0 && rows[3].get(NULL, rows[3].id) == 0 && rows[5].get(NULL, rows[5].id) == 1);
    CHECK(gfxhost__pass_action(0xb1, &offd) == PR_DROP && gfxhost__pass_action(0xa2, &offd) == PR_COPY);
    CHECK(!strcmp(gfxhost_pass_effects(NULL), "fx=custom,fx_bloom=off,fx_vignette=off,fx_lens_flare=off,fx_ssao=off"));
    // back to Game: the custom values are kept in the string; a plain label still saves as before
    rows[0].set(NULL, rows[0].id, GFXHOST_PASS_FX_GAME);
    rows[4].set(NULL, rows[4].id, 0);
    CHECK(gfxhost__pass_action(0xb1, &offd) == PR_NONE && gfxhost__pass_action(0xd1, &offd) == PR_DROP);
    CHECK(!strcmp(gfxhost_pass_effects(NULL), "fx_bloom=off,fx_vignette=off,fx_lens_flare=off,fx_ssao=off,fog=off"));
    // the saved string read back; a label saved before its rule had a class moves to its class (Custom)
    CHECK(gfxhost__pr_effects("fx=off,fx_bloom=on,fx_nosuch=off,fx=maybe") == 2 && gfxhost_pass_fx(NULL, -1) == GFXHOST_PASS_FX_OFF);
    gfxhost_pass_fx(NULL, GFXHOST_PASS_FX_GAME);
    CHECK(gfxhost__pr_effects("vig=off") == 1 && gfxhost_pass_fx(NULL, -1) == GFXHOST_PASS_FX_CUSTOM &&
          gfxhost__pass_action(0xb2, &offd) == PR_DROP);
    // no classes: no master, gfxhost_pass_fx stays Game
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse(RULES) == 4);
    gfxhost__pr_set_ready();
    CHECK(gfxhost_pass_class_mask(NULL) == 0 && gfxhost_pass_fx(NULL, GFXHOST_PASS_FX_OFF) == GFXHOST_PASS_FX_GAME &&
          gfxhost_pass_rows(NULL, rows, 8) == 3 && !strcmp(gfxhost_pass_effects(NULL), ""));
    puts("PASS pass rules classes: master Game / Custom / Off, class rows, info and keep classes, auto / zero / one, saved string");
    // r88 Native: a ",native" rule is the library's replacement (up / upin / ao only) and acts while its class is Native;
    // the class row is a CHOICE of the values the rules make possible (Off / Game / Native, Game / Native, Off / Native)
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("bl\tBloom\thash:4a\tauto\ton\tbloom\n"
                            "aon\tOur AO\thash:2a\tao\ton\tssao,native\n"
                            "aog\tGame AO\thash:2b\tone\ton\tssao\n"
                            "aa\tGame AA\thash:7a\tup:noaa\ton\tgame_aa,native,info\n"
                            "up\tGame upscale\thash:1a\tup\ton\tgame_upscale,native\n"
                            "aox\tAdded\thash:3a\tao\ton\tother,native\n"
                            "bad\tBad\thash:5a\tdrop\ton\tbloom,native\n"
                            "bad2\tBad\thash:5b\tup\ton\tbloom,native,native\n"
                            "bad3\tBad\thash:5c\tup\ton\tbloom,nativ\n") == 6);
    gfxhost__pr_set_ready();
    n = gfxhost_pass_rows(NULL, rows, 8);
    CHECK(n == 6 && !strcmp(rows[1].label, "Bloom") && !strcmp(rows[2].label, "Ambient occlusion") &&
          !strcmp(rows[3].label, "Game anti-aliasing") && !strcmp(rows[4].label, "Game upscaling") && !strcmp(rows[5].label, "Other effects"));
    CHECK(rows[1].type == GFXHOST_MENU_TOGGLE && rows[2].type == GFXHOST_MENU_CHOICE && rows[2].choice_count == 3 &&
          !strcmp(rows[2].choices[2], "Native") && rows[3].choice_count == 2 && !strcmp(rows[3].choices[0], "Game") &&
          rows[4].choice_count == 2 && rows[5].choice_count == 2 && !strcmp(rows[5].choices[0], "Off") && !strcmp(rows[5].choices[1], "Native"));
    // Game (the default): nothing changes; the rows show Game (Off where the class has no game pass)
    CHECK(rows[1].get(NULL, rows[1].id) == 1 && rows[2].get(NULL, rows[2].id) == 1 && rows[3].get(NULL, rows[3].id) == 0 &&
          rows[4].get(NULL, rows[4].id) == 0 && rows[5].get(NULL, rows[5].id) == 0);
    CHECK(gfxhost__pass_action(0x1a, &offd) == PR_NONE && gfxhost__pass_action(0x2a, &offd) == PR_NONE &&
          gfxhost__pass_action(0x2b, &offd) == PR_NONE && gfxhost__pass_action(0x3a, &offd) == PR_NONE && !strcmp(gfxhost_pass_effects(NULL), ""));
    // Native on the upscale class: Custom, our upscaler replaces the game's draw
    rows[4].set(NULL, rows[4].id, 1);
    CHECK(gfxhost_pass_fx(NULL, -1) == GFXHOST_PASS_FX_CUSTOM && rows[4].get(NULL, rows[4].id) == 1);
    CHECK(gfxhost__pass_action(0x1a, &offd) == PR_UP && !strcmp(gfxhost_pass_effects(NULL), "fx=custom,fx_game_upscale=native"));
    // Native AO: ours added and the game's removed (not doubled); Off: only the game's removed
    rows[2].set(NULL, rows[2].id, 2);
    CHECK(gfxhost__pass_action(0x2a, &offd) == PR_AO && gfxhost__pass_action(0x2b, &offd) == PR_ONE);
    rows[2].set(NULL, rows[2].id, 0);
    CHECK(gfxhost__pass_action(0x2a, &offd) == PR_NONE && gfxhost__pass_action(0x2b, &offd) == PR_ONE);
    rows[2].set(NULL, rows[2].id, 7);   // (no such choice: ignored)
    CHECK(rows[2].get(NULL, rows[2].id) == 0);
    // master Off: removable classes off; a class that cannot be removed keeps its value (upscale Native, AA Game)
    rows[0].set(NULL, rows[0].id, GFXHOST_PASS_FX_OFF);
    CHECK(gfxhost__pass_action(0x4a, &addd) == PR_DROP && gfxhost__pass_action(0x1a, &offd) == PR_UP &&
          gfxhost__pass_action(0x7a, &offd) == PR_NONE && gfxhost__pass_action(0x3a, &offd) == PR_NONE &&
          rows[4].get(NULL, rows[4].id) == 1 && rows[3].get(NULL, rows[3].id) == 0);
    // the saved string read back: native kept where offered, a native on a class without one = Game (on)
    rows[0].set(NULL, rows[0].id, GFXHOST_PASS_FX_GAME);
    CHECK(gfxhost__pr_effects("fx=custom,fx_other=native,fx_bloom=native,fx_game_upscale=off") == 4);
    CHECK(gfxhost__pass_action(0x3a, &offd) == PR_AO && gfxhost__pass_action(0x4a, &addd) == PR_NONE &&
          gfxhost__pass_action(0x1a, &offd) == PR_NONE && rows[4].get(NULL, rows[4].id) == 0);
    CHECK(!strcmp(gfxhost_pass_effects(NULL), "fx=custom,fx_ssao=off,fx_other=native"));
    // a native rule whose default column is off: the class default is Native (nothing saved)
    gfxhost__pr_reset();
    CHECK(gfxhost__pr_parse("u2\tUp\thash:8a\tup\toff\tgame_upscale,native\n") == 1);
    gfxhost__pr_set_ready();
    CHECK(gfxhost_pass_rows(NULL, rows, 8) == 2 && rows[1].get(NULL, rows[1].id) == 1 && gfxhost__pass_action(0x8a, &offd) == PR_UP &&
          !strcmp(gfxhost_pass_effects(NULL), ""));
    // the [video] ambient_occlusion item drives a class's native ao rule: native = the class Native, off = back to Game
    {
        gfxhost__sv_test_reset();
        const SetdescList *ls[1] = {0};
        uint32_t nl = 0, aoid = 0;
        CHECK(gfxhost_settings_lists(NULL, ls, 1, &nl) == 0 && nl == 1);
        for (uint32_t i = 0; ls[0] && i < ls[0]->count; i++)
            if (!strcmp(SETDESC_ITEM_AT(ls[0], i)->key, "ambient_occlusion")) aoid = SETDESC_ITEM_AT(ls[0], i)->id;
        CHECK(aoid && ls[0]->set_text(ls[0]->ctx, aoid, "native", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        gfxhost__pr_reset();
        CHECK(gfxhost_pass_set_rules(NULL, "aon\tOur AO\thash:2a\tao\ton\tssao,native\naog\tGame AO\thash:2b\tone\ton\tssao\n") == 2);
        gfxhost__pr_set_ready();
        CHECK(gfxhost_pass_rows(NULL, rows, 8) == 2 && rows[1].get(NULL, rows[1].id) == 2 && gfxhost__pass_action(0x2a, &offd) == PR_AO);
        CHECK(ls[0]->set_text(ls[0]->ctx, aoid, "off", SETDESC_ORIGIN_MENU) == SETDESC_PENDING && rows[1].get(NULL, rows[1].id) == 1);
        CHECK(gfxhost__pass_action(0x2a, &offd) == PR_NONE && gfxhost__pass_action(0x2b, &offd) == PR_NONE);
        gfxhost__sv_test_reset();
    }
    puts("PASS pass rules native: ,native rules, Off / Game / Native rows per class, master Off keeps unremovable classes, saved native");

    // r90: the draw classes particles / weather and the vfx: match over VFXB effect archives (a loose .ptcl, and a VFXB
    // member of a plain SARC .szs); the first matching vfx rule takes a file's shaders, a shared shader keeps the earliest rule
    {
        static uint8_t vb[0x3000], ve[0x3000], sz[0x5000];
        memset(vb, 0, sizeof vb), memset(ve, 0, sizeof ve), memset(sz, 0, sizeof sz);
        memcpy(vb, "VFXB    ", 8), memcpy(ve, "VFXB    ", 8);
        uint64_t h_snow = bnsh(vb, 0x400, 11);                    // Bg.ptcl: one container (the weather rule's file)
        uint64_t h_spark = bnsh(ve, 0x400, 12), h_shared = bnsh(ve, 0x1800, 11);   // Enemy (in the .szs): two, one shared
        CHECK(h_shared == h_snow);
        // the .szs: a plain SARC with one member, Enemy.ptcl (data at 0x1000)
        memcpy(sz, "SARC", 4), w16(sz, 4, 0x14), sz[6] = 0xFF, sz[7] = 0xFE, w32(sz, 0xC, 0x1000), w16(sz, 0x10, 0x100);
        memcpy(sz + 0x14, "SFAT", 4), w16(sz, 0x18, 0xC), w16(sz, 0x1A, 1), w32(sz, 0x1C, 0x65);
        w32(sz, 0x20 + 4, 0x01000000), w32(sz, 0x20 + 8, 0), w32(sz, 0x20 + 12, (uint32_t)sizeof ve);
        memcpy(sz + 0x30, "SFNT", 4), w16(sz, 0x34, 8);
        put_str(sz, 0x38, "Effect/Enemy.ptcl");
        memcpy(sz + 0x1000, ve, sizeof ve);
        w32(sz, 8, (uint32_t)(0x1000 + sizeof ve));
        char dir[] = "/tmp/t_core_pr_vfx.XXXXXX", p1[256], p2[256], p3[256];
        CHECK(mkdtemp(dir) != NULL);
        snprintf(p1, sizeof p1, "%s/Bg.ptcl", dir), snprintf(p2, sizeof p2, "%s/AllEffect.szs", dir);
        snprintf(p3, sizeof p3, "%s/NotFx.ptcl", dir);
        FILE *f = fopen(p1, "wb");
        CHECK(f && fwrite(vb, 1, sizeof vb, f) == sizeof vb);
        if (f) fclose(f);
        f = fopen(p2, "wb");
        CHECK(f && fwrite(sz, 1, 0x1000 + sizeof ve, f) == 0x1000 + sizeof ve);
        if (f) fclose(f);
        f = fopen(p3, "wb");   // (no VFXB magic: skipped)
        CHECK(f && fwrite(ve + 8, 1, 0x2000, f) == 0x2000);
        if (f) fclose(f);
        gfxhost__pr_reset();
        CHECK(gfxhost__pr_parse("snow\tSnow\tvfx:Bg\tdrop\ton\tweather\n"
                                "sparks\tSparks\tvfx:AllEffect/*\tdrop\ton\tparticles\n"
                                "bad\tBad\tvfx:\tdrop\ton\tparticles\n"
                                "bad2\tBad\tname:x\tdrop\ton\tparticle\n") == 2);
        gfxhost__pr_set_ready();
        CHECK(gfxhost__pr_scan_dir(dir) == 3);
        CHECK(gfxhost__pass_label(h_snow) && !strcmp(gfxhost__pass_label(h_snow), "snow") &&
              gfxhost__pass_label(h_spark) && !strcmp(gfxhost__pass_label(h_spark), "sparks"));
        // the cache keeps the vfx kind (saved, reset, loaded back)
        char cp[300];
        snprintf(cp, sizeof cp, "%s/pass_rules.map", dir);
        CHECK(gfxhost__pr_cache_save(cp, 0x86));
        gfxhost__pr_reset();
        CHECK(gfxhost__pr_parse("snow\tSnow\tvfx:Bg\tdrop\ton\tweather\nsparks\tSparks\tvfx:AllEffect/*\tdrop\ton\tparticles\n") == 2);
        gfxhost__pr_set_ready();
        CHECK(gfxhost__pr_cache_load(cp, 0x86) && gfxhost__pr_mapped() == 2 && !strcmp(gfxhost__pass_label(h_spark), "sparks"));
        // rows: the master, then Particles before Weather effects (the menu order); Game: nothing changes
        n = gfxhost_pass_rows(NULL, rows, 8);
        CHECK(n == 3 && !strcmp(rows[1].label, "Particles") && !strcmp(rows[2].label, "Weather effects") &&
              rows[1].type == GFXHOST_MENU_TOGGLE && rows[2].type == GFXHOST_MENU_TOGGLE);
        CHECK(gfxhost_pass_class_mask(NULL) == (1u << GFXHOST_PASS_CLASS_PARTICLES | 1u << GFXHOST_PASS_CLASS_WEATHER));
        CHECK(gfxhost__pass_action(h_snow, &addd) == PR_NONE && gfxhost__pass_action(h_spark, &addd) == PR_NONE);
        rows[2].set(NULL, rows[2].id, 0);   // weather off: snow dropped, sparks drawn
        CHECK(gfxhost__pass_action(h_snow, &addd) == PR_DROP && gfxhost__pass_action(h_spark, &addd) == PR_NONE &&
              !strcmp(gfxhost_pass_effects(NULL), "fx=custom,fx_weather=off"));
        rows[0].set(NULL, rows[0].id, GFXHOST_PASS_FX_OFF);   // master Off: both dropped
        CHECK(gfxhost__pass_action(h_snow, &addd) == PR_DROP && gfxhost__pass_action(h_spark, &addd) == PR_DROP);
        remove(p1), remove(p2), remove(p3), remove(cp);
        CHECK(rmdir(dir) == 0);
    }
    puts("PASS pass rules particles: vfx: rules over .ptcl and .szs effect archives, first rule keeps a shared shader, "
         "cache kind vfx, Particles / Weather effects rows");

    agl_tests();

    if (fails) { fprintf(stderr, "%d failures\n", fails); return 1; }
    return 0;
}
