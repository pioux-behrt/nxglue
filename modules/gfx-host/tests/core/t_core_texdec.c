// SPDX-License-Identifier: MIT
// make test-core: the CPU block decode (src/nvn/texdec.c: bcdec for BC1-BC7) against a BC-capable GPU's decode of the
// same synthetic blocks (tests/data/bc_ref.bin, made by tools/bc_ref_gen.c on RADV) and, for BC1-5, against the
// format's exact definition computed here in floating point. CONTRACTS §5.5's tolerances: BC1-5 max abs error <= 1
// per channel vs the exact decode, BC7 bit-exact, BC6H <= 1 ULP of half (both vs the GPU). RADV's own BC1-5 decode
// is up to 2 away from the exact values (its interpolation weights), so BC1-5 vs the GPU is held to <= 2. Also: edge
// blocks of an image that isn't a multiple of 4, sRGB twins, the format table, and the ASTC route through the same call.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "texdec.h"
#include "astc.h"
#include "bc_blocks.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int tolerance(uint32_t nvn) { return nvn == 0x4D ? 0 : 2; }  // (vs the GPU)

// ---- the exact BC1-5 decode (Khronos Data Format Specification, S3TC / RGTC chapters), float, rounded to 8 bits
static uint8_t rnd(double v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : (int)(v + 0.5)); }
static void ref_color(const uint8_t *b, bool four_only, uint8_t out[16][4]) {
    uint32_t c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8, ix = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
    double e[2][3];
    for (int k = 0; k < 2; k++) {
        uint32_t c = k ? c1 : c0;
        e[k][0] = ((c >> 11) & 31) * 255.0 / 31, e[k][1] = ((c >> 5) & 63) * 255.0 / 63, e[k][2] = (c & 31) * 255.0 / 31;
    }
    double p[4][4];
    bool four = four_only || c0 > c1;
    for (int ch = 0; ch < 3; ch++) {
        p[0][ch] = e[0][ch], p[1][ch] = e[1][ch];
        p[2][ch] = four ? (2 * e[0][ch] + e[1][ch]) / 3 : (e[0][ch] + e[1][ch]) / 2;
        p[3][ch] = four ? (e[0][ch] + 2 * e[1][ch]) / 3 : 0;
    }
    for (int i = 0; i < 4; i++) p[i][3] = !four && i == 3 ? 0 : 255;
    for (int t = 0; t < 16; t++) for (int ch = 0; ch < 4; ch++) out[t][ch] = rnd(p[(ix >> (2 * t)) & 3][ch]);
}
static void ref_alpha(const uint8_t *b, bool sgn, int out[16]) {  // one BC4 channel: 0..255, or -127..127 signed
    double a0 = sgn ? (int8_t)b[0] : b[0], a1 = sgn ? (int8_t)b[1] : b[1], lo = sgn ? -127 : 0, hi = sgn ? 127 : 255;
    if (a0 < lo) a0 = lo;
    if (a1 < lo) a1 = lo;
    double p[8] = {a0, a1};
    if (a0 > a1) for (int i = 1; i < 7; i++) p[i + 1] = ((7 - i) * a0 + i * a1) / 7;
    else { for (int i = 1; i < 5; i++) p[i + 1] = ((5 - i) * a0 + i * a1) / 5; p[6] = lo, p[7] = hi; }
    uint64_t ix = 0;
    for (int i = 2; i < 8; i++) ix |= (uint64_t)b[i] << (8 * (i - 2));
    for (int t = 0; t < 16; t++) { double v = p[(ix >> (3 * t)) & 7]; out[t] = (int)(v < 0 ? v - 0.5 : v + 0.5); }
}
// the whole image (W x H, blocks row-major) in texdec's layout; false: not a BC1-5 case
static bool ref_exact(const BcCase *c, const uint8_t *blocks, uint8_t *out) {
    uint32_t bpr = BC_REF_W / 4;
    for (uint32_t j = 0; j < BC_REF_H / 4; j++)
        for (uint32_t i = 0; i < bpr; i++) {
            const uint8_t *b = blocks + (j * bpr + i) * c->bpb;
            uint8_t col[16][4];
            int a[16], g[16];
            switch (c->nvn) {
            case 0x42: ref_color(b, false, col); break;
            case 0x43: ref_color(b + 8, true, col); for (int t = 0; t < 16; t++) col[t][3] = (uint8_t)(((b[t / 2] >> (4 * (t & 1))) & 15) * 17); break;
            case 0x44: ref_color(b + 8, true, col); ref_alpha(b, false, a); for (int t = 0; t < 16; t++) col[t][3] = (uint8_t)a[t]; break;
            case 0x49: case 0x4A: ref_alpha(b, c->nvn == 0x4A, a); break;
            case 0x4B: case 0x4C: ref_alpha(b, c->nvn == 0x4C, a); ref_alpha(b + 8, c->nvn == 0x4C, g); break;
            default: return false;
            }
            for (int t = 0; t < 16; t++) {
                uint8_t *o = out + (((size_t)j * 4 + t / 4) * BC_REF_W + i * 4 + t % 4) * c->out_bpp;
                if (c->out_bpp == 4) memcpy(o, col[t], 4);
                else { o[0] = (uint8_t)a[t]; if (c->out_bpp == 2) o[1] = (uint8_t)g[t]; }
            }
        }
    return true;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "tests/data/bc_ref.bin";
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL: %s missing\n", path); return 1; }
    char magic[8];
    uint32_t hdr[2];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "NHBCREF1", 8) || fread(hdr, 4, 2, f) != 2 || hdr[0] != BC_NCASES) {
        printf("FAIL: %s: bad header\n", path);
        return 1;
    }
    static uint8_t blocks[BC_REF_W * BC_REF_H], ref[BC_REF_W * BC_REF_H * 8], got[BC_REF_W * BC_REF_H * 8], edge[BC_REF_W * BC_REF_H * 8];
    for (size_t k = 0; k < BC_NCASES; k++) {
        const BcCase *c = &bc_cases[k];
        uint32_t rec[4];
        if (fread(rec, 4, 4, f) != 4 || rec[0] != c->nvn || rec[1] != BC_REF_W || rec[2] != BC_REF_H || rec[3] != c->out_bpp) {
            printf("FAIL: %s: record %zu does not match %s\n", path, k, c->name);
            return 1;
        }
        size_t n = (size_t)BC_REF_W * BC_REF_H * c->out_bpp;
        if (fread(ref, 1, n, f) != n) { printf("FAIL: %s: short record %s\n", path, c->name); return 1; }
        TexDec d;
        CHECK(texdec_bc_for(c->nvn, false, &d), "%s: no decode", c->name);
        CHECK(d.bpb == c->bpb && d.out_bpp == c->out_bpp, "%s: bpb %u out %u", c->name, d.bpb, d.out_bpp);
        bc_make_blocks(c, blocks);
        memset(got, 0xCD, sizeof got);
        texdec_decode(&d, blocks, BC_REF_W, BC_REF_H, got);
        int maxd = 0;
        uint32_t bad = 0;
        if (c->out_bpp == 8) {  // halves: ULP distance (same sign; +0 / -0 equal)
            for (size_t i = 0; i < n / 2; i++) {
                uint16_t a, b;
                memcpy(&a, ref + i * 2, 2), memcpy(&b, got + i * 2, 2);
                int ia = a & 0x8000 ? -(int)(a & 0x7FFF) : (int)a, ib = b & 0x8000 ? -(int)(b & 0x7FFF) : (int)b;
                int dd = abs(ia - ib);
                if (dd > maxd) maxd = dd;
                if (dd > 1) { if (bad < 3) printf("  %s texel %zu ch %zu: gpu %04x cpu %04x\n", c->name, i / 4, i % 4, a, b); bad++; }
            }
        } else {
            bool sgn = d.sgn;
            for (size_t i = 0; i < n; i++) {
                int a = sgn ? (int8_t)ref[i] : ref[i], b = sgn ? (int8_t)got[i] : got[i];
                int dd = abs(a - b);
                if (dd > maxd) maxd = dd;
                if (dd > tolerance(c->nvn)) {
                    if (bad < 3) printf("  %s texel %zu ch %zu (block %zu): gpu %d cpu %d\n", c->name, i / c->out_bpp, i % c->out_bpp,
                                        (i / c->out_bpp % BC_REF_W) / 4 + (i / c->out_bpp / BC_REF_W) / 4 * (BC_REF_W / 4), a, b);
                    bad++;
                }
            }
        }
        CHECK(!bad, "%s: %u channels over the tolerance vs the GPU (max diff %d)", c->name, bad, maxd);
        static uint8_t exact[BC_REF_W * BC_REF_H * 4];
        int maxe = -1;
        if (ref_exact(c, blocks, exact)) {
            maxe = 0;
            for (size_t i = 0; i < n; i++) {
                int x = d.sgn ? (int8_t)exact[i] : exact[i], y = d.sgn ? (int8_t)got[i] : got[i];
                if (abs(x - y) > maxe) maxe = abs(x - y);
            }
            CHECK(maxe <= 1, "%s: max diff %d vs the exact decode", c->name, maxe);
        }
        if (maxe >= 0) printf("%s %s: max diff %d vs the exact decode, %d vs GPU\n", bad || maxe > 1 ? "    " : "ok  ", c->name, maxe, maxd);
        else printf("%s %s: max diff %d%s vs GPU\n", bad ? "    " : "ok  ", c->name, maxd, c->out_bpp == 8 ? " ULP" : "");
        // edge blocks: a 29 x 30 image of the same blocks is the top-left part of the full decode
        const uint32_t ew = 29, eh = 30;
        static uint8_t eblocks[BC_REF_W * BC_REF_H];
        uint32_t ewb = (ew + 3) / 4, ehb = (eh + 3) / 4;
        for (uint32_t y = 0; y < ehb; y++) memcpy(eblocks + (size_t)y * ewb * c->bpb, blocks + (size_t)y * (BC_REF_W / 4) * c->bpb, (size_t)ewb * c->bpb);
        texdec_decode(&d, eblocks, ew, eh, edge);
        bool same = true;
        for (uint32_t y = 0; y < eh; y++)
            same &= !memcmp(edge + (size_t)y * ew * c->out_bpp, got + (size_t)y * BC_REF_W * c->out_bpp, (size_t)ew * c->out_bpp);
        CHECK(same, "%s: the 29x30 edge decode differs from the full one", c->name);
    }
    fclose(f);

    // sRGB twins decode to the same bytes, flagged sRGB; signed variants; the BC5_UNORM override; non-BC formats
    TexDec a, b;
    CHECK(texdec_bc_for(0x46, false, &a) && a.kind == TEXDEC_BC1 && a.srgb && a.bpb == 8, "BC1 sRGB");
    CHECK(texdec_bc_for(0x45, false, &a) && a.srgb, "BC1 RGB sRGB");
    CHECK(texdec_bc_for(0x4E, false, &a) && a.kind == TEXDEC_BC7 && a.srgb, "BC7 sRGB");
    CHECK(texdec_bc_for(0x48, false, &a) && a.kind == TEXDEC_BC3 && a.srgb, "BC3 sRGB");
    CHECK(texdec_bc_for(0x4C, true, &a) && a.kind == TEXDEC_BC5 && !a.sgn, "BC5 SNORM with NXGLUE_DEBUG_TEST=bc5_unorm");
    CHECK(texdec_bc_for(0x4F, false, &a) && a.kind == TEXDEC_BC6H && a.sgn && a.out_bpp == 8, "BC6H SF");
    CHECK(!texdec_bc_for(0x25, false, &a) && !texdec_bc_for(0x79, false, &a) && !texdec_bc_for(0x40, false, &a), "non-BC");
    {
        static uint8_t x[BC_REF_W * BC_REF_H * 4], y[BC_REF_W * BC_REF_H * 4];
        bc_make_blocks(&bc_cases[0], blocks);
        texdec_bc_for(0x42, false, &a), texdec_bc_for(0x46, false, &b);
        texdec_decode(&a, blocks, BC_REF_W, BC_REF_H, x);
        texdec_decode(&b, blocks, BC_REF_W, BC_REF_H, y);
        CHECK(!memcmp(x, y, sizeof x), "BC1 sRGB bytes differ from UNORM");
        // BC1 punch-through: block 2 has c0 == c1 (3-colour mode); its index-3 texels are transparent black
        bool trans = false;
        for (uint32_t t = 0; t < 16; t++) { uint8_t *p = x + ((t / 4) * BC_REF_W + 8 + t % 4) * 4; trans |= p[3] == 0 && !p[0] && !p[1] && !p[2]; }
        uint32_t idx = blocks[20] | blocks[21] << 8 | blocks[22] << 16 | (uint32_t)blocks[23] << 24;
        bool has3 = false;
        for (int t = 0; t < 16; t++) has3 |= ((idx >> (t * 2)) & 3) == 3;
        CHECK(trans == has3, "BC1 punch-through alpha");
    }
    {   // ASTC through the same call = astc.c's own decode
        uint8_t blk[16 * 4];
        uint64_t s = 77;
        for (int i = 0; i < 64; i += 8) { uint64_t v = bc_rng(&s); memcpy(blk + i, &v, 8); }
        static uint8_t x[10 * 10 * 4], y[10 * 10 * 4];
        TexDec as = texdec_astc(5, 5, false);
        texdec_decode(&as, blk, 10, 10, x);
        astc_decode_ldr(blk, 10, 10, 5, 5, false, y);
        CHECK(as.kind == TEXDEC_ASTC && as.out_bpp == 4 && !memcmp(x, y, sizeof x), "ASTC route");
    }
    {   // BC1 / BC3 -> ASTC 4x4 (texdec_set_astc4): every block path, decoded by astc.c, against bcdec's decode
        enum { NB = 4096, W = 256, H = 256 };  // (NB blocks: W/4 x H/4)
        static uint8_t bc[NB * 16], ab[NB * 16], dec[W * H * 4], part[NB * 16];
        // per path: max colour diff, max alpha diff, blocks; tolerances (strategy §2.1 / §2.2): BC1 colour 2 (alpha
        // exact; colour under alpha 0 not compared: ASTC keeps endpoint 0's colour there, BC1 black), BC3 alpha
        // constant colour 2 / alpha exact, BC3 alpha varying colour 6 / alpha 48 (4 levels)
        static const int tol_c[5] = {2, 2, 2, 2, 6}, tol_a[5] = {0, 0, 0, 0, 48};
        for (int fmt = 0; fmt < 2; fmt++) {
            TexDec d;
            texdec_bc_for(fmt ? 0x44 : 0x42, false, &d);
            CHECK(texdec_can_astc4(&d), "BC%d can go to ASTC 4x4", fmt ? 3 : 1);
            uint32_t bpb = d.bpb;
            uint64_t s = 1234 + fmt;
            for (uint32_t i = 0; i < NB; i++) {  // a quarter each: 4-colour / 3-colour / punch-through / all index 3
                uint8_t *b = bc + i * bpb, *c = b + (fmt ? 8 : 0);
                uint64_t v = bc_rng(&s), v2 = bc_rng(&s);
                memcpy(b, &v, 8);
                if (fmt) memcpy(c, &v2, 8);
                uint16_t c0 = (uint16_t)(c[0] | c[1] << 8), c1 = (uint16_t)(c[2] | c[3] << 8);
                int q = fmt ? 0 : i % 4;
                if (c0 == c1) c1 ^= 1;
                if ((q == 0) != (c0 > c1)) { uint16_t t = c0; c0 = c1, c1 = t; }  // (4-colour: c0 > c1; else c0 < c1)
                c[0] = (uint8_t)c0, c[1] = (uint8_t)(c0 >> 8), c[2] = (uint8_t)c1, c[3] = (uint8_t)(c1 >> 8);
                if (q == 1) for (int t = 0; t < 16; t++) if (((c[4 + t / 4] >> (2 * (t % 4))) & 3) == 3) c[4 + t / 4] &= (uint8_t)~(1 << (2 * (t % 4)));
                if (q == 3) memset(c + 4, 0xFF, 4);
                if (fmt && i % 4 == 1) b[0] = b[1], memset(b + 2, 0, 6);     // alpha constant (a0 = a1, every index 0)
                if (fmt && i % 4 == 2) b[0] = b[1] = 255, memset(b + 2, 0, 6);  // alpha 255
                if (fmt && i % 8 == 3) b[0] = 0, b[1] = 255;                  // 6-value alpha with 0 and 255
            }
            for (uint64_t k = 0; k < 5; k++) texdec_astc4_paths[k] = 0;
            TexDec ta = d;
            texdec_set_astc4(&ta);
            CHECK(ta.astc4 && texdec_out_size(&ta, W, H) == NB * 16 && texdec_out_size(&ta, 13, 9) == 4 * 3 * 16 &&
                  texdec_out_offset(&ta, 13, 8) == 2 * 4 * 16 && texdec_row_len(&ta, 13) == 16 && texdec_img_h(&ta, 9) == 12,
                  "ASTC 4x4 layout helpers");
            texdec_decode(&d, bc, W, H, dec);
            texdec_decode(&ta, bc, W, H, ab);
            // strips (the decode pool's split): two halves of block rows are the same bytes
            texdec_decode_part(&ta, bc, W, H / 2, part);
            texdec_decode_part(&ta, bc + (size_t)(W / 4) * (H / 8) * bpb, W, H / 2, part + texdec_out_offset(&ta, W, H / 2));
            CHECK(!memcmp(part, ab, NB * 16), "BC%d -> ASTC 4x4: strips differ from one call", fmt ? 3 : 1);
            int maxc[5] = {0}, maxa[5] = {0}, nblk[5] = {0}, errblk = 0;
            for (uint32_t i = 0; i < NB; i++) {
                uint8_t px[16 * 4];
                errblk += !astc_decode_block(ab + i * 16, 4, 4, false, px);
                // the path this block took: rerun it alone
                uint64_t before[5];
                memcpy(before, texdec_astc4_paths, sizeof before);
                uint8_t one[16];
                texdec_decode_part(&ta, bc + i * bpb, 4, 4, one);
                int path = 0;
                for (int k = 0; k < 5; k++) if (texdec_astc4_paths[k] != before[k]) path = k;
                CHECK(!memcmp(one, ab + i * 16, 16), "block %u alone differs", i);
                nblk[path]++;
                uint32_t bx = i % (W / 4), by = i / (W / 4);
                for (int t = 0; t < 16; t++) {
                    const uint8_t *r = dec + ((by * 4 + t / 4) * W + bx * 4 + t % 4) * 4, *g = px + t * 4;
                    int da = abs(r[3] - g[3]);
                    if (da > maxa[path]) maxa[path] = da;
                    if (!fmt && r[3] == 0) continue;
                    for (int ch = 0; ch < 3; ch++) if (abs(r[ch] - g[ch]) > maxc[path]) maxc[path] = abs(r[ch] - g[ch]);
                }
            }
            CHECK(!errblk, "BC%d -> ASTC 4x4: %d error blocks", fmt ? 3 : 1, errblk);
            static const char *pn[5] = {"BC1 4-colour", "BC1 3-colour", "BC1 punch-through", "BC3 alpha constant", "BC3 alpha varies"};
            for (int k = fmt ? 3 : 0; k < (fmt ? 5 : 3); k++) {
                CHECK(nblk[k] > 100, "%s: only %d blocks took the path", pn[k], nblk[k]);
                CHECK(maxc[k] <= tol_c[k] && maxa[k] <= tol_a[k], "%s -> ASTC 4x4: max diff colour %d alpha %d (tolerance %d / %d)",
                      pn[k], maxc[k], maxa[k], tol_c[k], tol_a[k]);
                printf("%s %s -> ASTC 4x4: %d blocks, max diff colour %d alpha %d vs bcdec\n",
                       maxc[k] <= tol_c[k] && maxa[k] <= tol_a[k] ? "ok  " : "    ", pn[k], nblk[k], maxc[k], maxa[k]);
            }
            CHECK(!strcmp(texdec_name(&ta), fmt ? "BC3>ASTC4x4" : "BC1>ASTC4x4"), "name %s", texdec_name(&ta));
        }
    }
    CHECK(texdec_stats[TEXDEC_BC1].uploads >= 3 && texdec_stats[TEXDEC_BC1].texels > 0, "statistics");
    if (fails) { printf("t_core_texdec: %d FAILED\n", fails); return 1; }
    printf("PASS t_core_texdec (%zu BC cases vs GPU reference, edges, sRGB, table, ASTC route, BC1 / BC3 -> ASTC 4x4)\n", BC_NCASES);
    return 0;
}
