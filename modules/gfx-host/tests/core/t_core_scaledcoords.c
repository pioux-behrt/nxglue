// tests/core/t_core_scaledcoords.c: compute stores that address a resolution-scaled image directly (translate.c
// sust_per_pixel, ShaderImage.scaled; research/scaled-coords-20261202.md). Only stores whose coordinate is the
// invocation's own pixel (x from the x ids, y from the y ids, integer arithmetic on them and constants) go straight
// into the scaled image; anything else - data-dependent or cross-axis coordinates, a predicated or label-crossing
// writer, shared-memory tiles and barriers - keeps the game-size side copy (IMGROW (1, 1): stores as written). Plus the
// direct store's texel rule: game texel c writes the host texels whose owner floor((h + 0.5) / s) is c. Hand-encoded
// programs (tests/util/mx.h), no GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <math.h>
#include <string.h>
#include "shader.h"
#include "../util/mx.h"

static uint8_t blob[8192];
static inline uint64_t s2r(int d, int sr) { return 0xf0c8000000000000ull | (uint64_t)sr << 20 | MX_PT | (uint64_t)d; }
enum { TID_X = 0x21, TID_Y = 0x22, CTA_X = 0x25, CTA_Y = 0x26 };
static inline uint64_t iadd(int d, int a, int b) { return 0x5c10000000000000ull | (uint64_t)b << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
static inline uint64_t pred(uint64_t w, int p) { return (w & ~(0xfull << 16)) | (uint64_t)p << 16; }  // @Pp
// SUST.B bound image slot 0 (c[2][0x120]), 2D, rgba: data d..d+3, coordinates a, a + 1 (translate.c emit_sust)
static inline uint64_t sust2d(int d, int a) {
    return 0xeb28000000000000ull | (uint64_t)(0x120 / 4) << 36 | 3ull << 33 | 15ull << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}
static inline uint64_t sts32(int s, int a, int32_t off) {  // STS.32 [Ra + off], Rs
    return 0xef58000000000000ull | 4ull << 48 | ((uint64_t)(uint32_t)off & 0xFFFFFF) << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)s;
}
static inline uint64_t bar(void) { return 0xf0a8000000000000ull | MX_PT; }

// translate n words as a compute shader; *scaled: image 0's flag (-1: no image)
static ShaderInfo *cs(const uint64_t *code, int n, int *scaled) {
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    uint32_t sz = mx_compute_blob(blob, code, n);
    ShaderInfo *si = maxwell_translate(blob, sz, STAGE_COMPUTE, &k);
    *scaled = si && si->msl && si->nimg ? si->img[0].scaled : -1;
    return si;
}
#define PIX_XY \
    s2r(8, CTA_X), s2r(30, TID_X), s2r(9, CTA_Y), s2r(4, TID_Y), mx_shl(8, 8, 4), iadd(8, 8, 30), mx_shl(9, 9, 4), iadd(9, 9, 4)
#define DATA4 mx_mov32i(12, 0x3f800000u), mx_mov32i(13, 0), mx_mov32i(14, 0), mx_mov32i(15, 0x3f800000u)

// the deferred-light shape (one game's light pass, 16x16 groups): pixel = WorkGroupID * 16 + LocalInvocationID,
// two stores at it: direct, IMGROW from the image's rscale row
static void t_per_pixel(void) {
    const uint64_t code[] = { PIX_XY, DATA4, sust2d(12, 8), sust2d(12, 8), mx_exit() };
    int sc;
    ShaderInfo *si = cs(code, sizeof code / 8, &sc);
    CHECK(si && si->msl);
    if (sc != 1 && si && si->msl) fprintf(stderr, "%s\n", si->msl);   // the translated text on a failure
    CHECK(sc == 1);
    CHECK(si && si->uses_rscale);
    CHECK(si && si->msl && strstr(si->msl, "#define IMGROW0 rscale[64]"));
    maxwell_free(si);
    // gl_GlobalInvocationID-like: the id alone
    const uint64_t c2[] = { s2r(8, TID_X), s2r(9, TID_Y), DATA4, sust2d(12, 8), mx_exit() };
    si = cs(c2, sizeof c2 / 8, &sc);
    CHECK(sc == 1);
    maxwell_free(si);
}

// coordinates that aren't the invocation's pixel: the side copy (as written)
static void t_not_per_pixel(void) {
    int sc;
    // y from the x ids (a transposed or 1D-mapped store)
    const uint64_t a[] = { s2r(8, TID_X), s2r(9, TID_X), DATA4, sust2d(12, 8), mx_exit() };
    ShaderInfo *si = cs(a, sizeof a / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    CHECK(si && si->msl && strstr(si->msl, "#define IMGROW0 vec4(1.0f, 1.0f, 0.0f, 0.0f)") && !strstr(si->msl, "IMGROW0 rscale"));
    maxwell_free(si);
    // a coordinate from a texture result (scatter: data-dependent)
    const uint64_t b[] = { s2r(0, TID_X), s2r(1, TID_Y), mx_texs_2d(8, 10, 0, 1, 0x28), DATA4, sust2d(12, 8), mx_exit() };
    si = cs(b, sizeof b / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    maxwell_free(si);
    // a float on the way (I2F of the id)
    const uint64_t f[] = { PIX_XY, mx_i2f_u32(8, 8), DATA4, sust2d(12, 8), mx_exit() };
    si = cs(f, sizeof f / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    maxwell_free(si);
    // a constant coordinate (one texel: a 1-texel splat below 1x could vanish)
    const uint64_t k0[] = { mx_mov32i(8, 3), mx_mov32i(9, 5), DATA4, sust2d(12, 8), mx_exit() };
    si = cs(k0, sizeof k0 / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    maxwell_free(si);
    // a predicated writer of x (@P0 IADD: the other path keeps the old value)
    const uint64_t p[] = { s2r(8, CTA_X), s2r(30, TID_X), s2r(9, TID_Y), pred(iadd(8, 8, 30), 0), DATA4, sust2d(12, 8), mx_exit() };
    si = cs(p, sizeof p / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    maxwell_free(si);
    // one per-pixel store and one not, same image: the image keeps the side copy
    const uint64_t m[] = { PIX_XY, DATA4, sust2d(12, 8), mx_mov32i(8, 0), sust2d(12, 8), mx_exit() };
    si = cs(m, sizeof m / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    maxwell_free(si);
}

// a shared-memory tile and a barrier (one game's blur / culling shape): per-pixel store or not, the side copy
static void t_shared_tile(void) {
    int sc;
    const uint64_t a[] = { PIX_XY, sts32(8, 30, 0), bar(), DATA4, sust2d(12, 8), mx_exit() };
    ShaderInfo *si = cs(a, sizeof a / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    maxwell_free(si);
    const uint64_t b[] = { PIX_XY, bar(), DATA4, sust2d(12, 8), mx_exit() };
    si = cs(b, sizeof b / 8, &sc);
    CHECK(si && si->msl && sc == 0);
    maxwell_free(si);
}

// gfxhost__mx_no_scaled_stores (a runtime with no scaled image path): never direct
static void t_switch_off(void) {
    gfxhost__mx_no_scaled_stores = true;
    const uint64_t code[] = { PIX_XY, DATA4, sust2d(12, 8), mx_exit() };
    int sc;
    ShaderInfo *si = cs(code, sizeof code / 8, &sc);
    CHECK(si && si->msl && sc == 0 && !strstr(si->msl, "IMGROW"));
    maxwell_free(si);
    gfxhost__mx_no_scaled_stores = false;
}

// the text test itself: blocks, nesting, loops
static void t_text(void) {
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n    r9 = ((ctaid.y << 4u) + tid.y);\n", 8) == 1);
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n    r9 = ((ctaid.y << 4u) + tid.y);\n", 9) == 2);
    CHECK(gfxhost__mx_sust_reg_class("    r1 = cb3[5][0];\n    r8 = (tid.x + r1);\n", 8) == 1);           // + a uniform
    CHECK(gfxhost__mx_sust_reg_class("    r8 = (tid.x + cbr(cb3, (r2) + 4u));\n", 8) & 8);           // dynamic offset
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n  case 16u:\n    r9 = r8;\n", 9) & 8);         // over a label
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n  if (p0) {\n    r8 = 7u;\n  }\n", 8) & 8);      // conditional write
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n  if (p0) {\n    r2 = r8;\n  }\n", 8) == 1);    // a read only
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n    do {\n    r2 = 1u;\n", 8) & 8);              // a loop
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n    r8 += 1u;\n", 8) & 8);                      // compound write
    CHECK(gfxhost__mx_sust_reg_class("    r8 = (tid.x / 2u);\n", 8) & 8);                              // division
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n    { uint lo; r9 = umulExtended(r8, 3u, r8, lo); }\n", 8) & 8);
    CHECK(gfxhost__mx_sust_reg_class("", 8) & 8);                                                      // no writer
    // the whole-body test: the pixel in one block, the store after a label (a light pass seen in one game: case 8u -> case 1048u)
    const char *two = "  uint r8 = 0u;\n  case 8u:\n    r8 = ctaid.x;\n    r30 = tid.x;\n    r8 = ((r8 << 4u) + r30);\n"
                      "    r9 = ((ctaid.y << 4u) + tid.y);\n    continue;\n  case 1048u:\n    r2 = 1u;\n";
    CHECK(gfxhost__mx_sust_reg_class(two, 8) & 8);
    CHECK(gfxhost__mx_sust_reg_class_global(two, 8) == 1);
    CHECK(gfxhost__mx_sust_reg_class_global(two, 9) == 2);
    CHECK(gfxhost__mx_sust_reg_class_global("  case 8u:\n    r8 = tid.x;\n  case 9u:\n    r8 = as_u(t[0]);\n", 8) & 8);   // any data write
    CHECK(gfxhost__mx_sust_reg_class_global("  case 8u:\n    r8 = tid.x;\n    if (p0) r8 = 3u;\n", 8) & 8);              // a one-line if
    CHECK(gfxhost__mx_sust_reg_class_global("    r8 = tid.x;\n  if (p0) {\n    r8 = (r8 + 1u);\n  }\n", 8) & 8);     // a conditional write
    // register reuse: r4 = tid.y feeds r9, later r4 is a memory word; at the store (case 1048u) r9 is still y
    const char *reuse = "  case 8u:\n    r9 = ctaid.y;\n    r4 = tid.y;\n    r9 = ((r9 << 4u) + r4);\n    r8 = tid.x;\n    continue;\n"
                        "  case 1048u:\n    r4 = gfast_.w[3];\n    r2 = 1u;\n";
    CHECK(gfxhost__mx_sust_reg_class_at(reuse, strlen(reuse), 9) == 2);
    CHECK(gfxhost__mx_sust_reg_class_at(reuse, strlen(reuse), 8) == 1);
    CHECK(gfxhost__mx_sust_reg_class_at(reuse, strlen(reuse), 4) & 8);
    CHECK(gfxhost__mx_sust_reg_class_global(reuse, 4) & 8);
    // a coordinate register reused for data AFTER the store (cs ff75c753e33e7251: r1 = WorkGroupID.x, later a
    // multiply-add word): forward-only jumps, so the later write can't reach; a back edge over it can
    const char *late = "  case 8u:\n    r1 = ctaid.x;\n    r8 = tid.y;\n    pc = 64u; continue;\n  case 64u:\n    r16 = tid.x;\n"
                       "    r16 = ((r1 << 4u) + r16);\n";
    char buf[512];
    snprintf(buf, sizeof buf, "%s    r1 = gfast_.w[2];\n  case 128u:\n    pc = 128u; continue;\n", late);
    CHECK(gfxhost__mx_sust_reg_class_at(buf, strlen(late), 16) == 1);
    snprintf(buf, sizeof buf, "%s    r1 = gfast_.w[2];\n    pc = 64u; continue;\n", late);
    CHECK(gfxhost__mx_sust_reg_class_at(buf, strlen(late), 16) & 8);
    snprintf(buf, sizeof buf, "%s    r1 = gfast_.w[2];\n    pc = r3; continue;\n", late);
    CHECK(gfxhost__mx_sust_reg_class_at(buf, strlen(late), 16) & 8);
    CHECK(gfxhost__mx_sust_reg_class_global("    r8 = tid.x;\n    r9 = r8;\n", 9) == 1);                               // x into the y slot
    CHECK(gfxhost__mx_sust_reg_class_global("    r8 = 3u;\n", 8) == 0);                                                  // constant only
    // the translator's constant shift guard; an earlier store's own texel loop (a block that closes before this one)
    CHECK(gfxhost__mx_sust_reg_class("    r8 = ctaid.x;\n    r8 = ((0x00000004u) >= 32u ? 0u : (r8 << (0x00000004u)));\n", 8) == 1);
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n    {\n      for (int hy = 0; hy < 2; hy++) imageStore(img0, ivec2(r8, hy), sv);\n    }\n", 8) == 1);
    CHECK(gfxhost__mx_sust_reg_class("    r8 = tid.x;\n    {\n      for (int hy = 0; hy < 2; hy++) r8 = 1u;\n    }\n", 8) & 8);  // written in it
}

// the direct store's texel span (mirror of emit_sust's GLSL: h0 = ceil(c*s - 0.5), h1 = min(ceil((c+1)*s - 0.5), hs,
// h0 + 4), hs = max(round(G*s), 1)): every host texel h < hs written by exactly one game texel, its owner
// floor((h + 0.5) / s) (so texelFetch's rsc(c) = floor((c + 0.5) * s) reads a texel c's own store wrote, when c owns one)
static void t_span(void) {
    static const float sc[] = { 0.667f, 1.0f, 1.5f, 2.0f, 0.5f, 0.75f };
    for (unsigned i = 0; i < sizeof sc / sizeof sc[0]; i++) {
        float s = sc[i];
        int G = 1600, hs = (int)lroundf((float)G * s);
        if (hs < 1) hs = 1;
        static int by[4096];
        for (int h = 0; h < hs; h++) by[h] = -1;
        int dup = 0, wide = 0;
        for (int c = 0; c < G; c++) {
            int h0 = (int)ceilf((float)c * s - 0.5f), h1 = (int)ceilf((float)(c + 1) * s - 0.5f);
            if (h1 > hs) h1 = hs;
            if (h1 > h0 + 4) h1 = h0 + 4, wide++;
            for (int h = h0; h < h1; h++) { if (by[h] >= 0) dup++; by[h] = c; }
        }
        int miss = 0, wrong = 0, back = 0;
        for (int h = 0; h < hs; h++) {
            if (by[h] < 0) { miss++; continue; }
            if (by[h] != (int)floorf(((float)h + 0.5f) / s)) wrong++;
        }
        for (int c = 0; c < G; c++) {  // rsc(c) lands on a texel c wrote, whenever c owns any
            int h = (int)floorf(((float)c + 0.5f) * s);
            int h0 = (int)ceilf((float)c * s - 0.5f), h1 = (int)ceilf((float)(c + 1) * s - 0.5f);
            if (h1 > h0 && h < hs && by[h] != c) back++;
        }
        CHECK(dup == 0 && miss == 0 && wrong == 0 && wide == 0 && back == 0);
        if (dup || miss || wrong || wide || back) printf("  scale %.3f: dup %d miss %d wrong %d wide %d back %d\n", s, dup, miss, wrong, wide, back);
    }
}

static const th_case cases[] = {
    TH_CASE(t_per_pixel, "research/scaled-coords-20261202.md"), TH_CASE(t_not_per_pixel, "unknown = side copy"),
    TH_CASE(t_shared_tile, "tiles keep the side copy"), TH_CASE(t_switch_off, "gfxhost__mx_no_scaled_stores"),
    TH_CASE(t_text, "sust_per_pixel"), TH_CASE(t_span, "inverse of rsc"),
};
TH_MAIN(cases)
