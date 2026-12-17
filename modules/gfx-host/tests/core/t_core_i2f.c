// tests/core/t_core_i2f.c: the translator's 32-bit I2F with maxwell_glsl_i2f_rne (drivers whose int -> float
// truncates): the split GLSL text when on, the plain float() when off, and the split formula's value against C's
// (float) conversion (round to nearest even) on edge and random inputs. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <string.h>
#include "shader.h"
#include "../util/mx.h"

static uint8_t blob[4096];
// I2F (register form) d <- b: 32-bit source (sz 2), F32 result, sgn: signed source
static inline uint64_t mx_i2f(int d, int b, int sgn) {
    return 0x5cb8000000000000ull | (uint64_t)b << 20 | (uint64_t)sgn << 13 | 2ull << 10 | 2ull << 8 | MX_PT | (uint64_t)d;
}
static ShaderInfo *prog(int sgn) {
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    const uint64_t code[] = { mx_mov32i(1, 0x01000003u), mx_i2f(0, 1, sgn), mx_mov32i(4, 0x100), mx_mov32i(5, 0), mx_stg32(0, 4, 0), mx_exit() };
    uint32_t sz = mx_compute_blob(blob, code, 6);
    return maxwell_translate(blob, sz, STAGE_COMPUTE, &k);
}
static void t_text(void) {
    for (int sgn = 0; sgn < 2; sgn++) {
        maxwell_glsl_i2f_rne = false;
        ShaderInfo *si = prog(sgn);
        CHECK(si && si->msl && !strstr(si->msl, "* 256.0f + float("));
        maxwell_free(si);
        maxwell_glsl_i2f_rne = true;
        si = prog(sgn);
        CHECK(si && si->msl && strstr(si->msl, sgn ? ") >> 8) * 256.0f + float(int(" : ") >> 8u) * 256.0f + float(("));
        maxwell_free(si);
    }
    maxwell_glsl_i2f_rne = false;
}
static float split_i(int32_t x) { return (float)(x >> 8) * 256.0f + (float)(x & 0xFF); }
static float split_u(uint32_t x) { return (float)(x >> 8) * 256.0f + (float)(x & 0xFFu); }
static void t_value(void) {
    static const uint32_t edge[] = { 0, 1, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x01000001u, 0x01000003u, 0xFFFFFF7Fu, 0xFFFFFF80u,
                                     0xFFFFFF81u, 0x7FFFFFC0u, 0x7FFFFFC1u, 0xFEFFFFFFu, 0x00FFFFFFu };
    int bad = 0;
    for (unsigned i = 0; i < sizeof edge / sizeof edge[0]; i++) {
        bad += split_u(edge[i]) != (float)edge[i];
        bad += split_i((int32_t)edge[i]) != (float)(int32_t)edge[i];
    }
    uint32_t r = 12345;
    for (int i = 0; i < 4000000; i++) {
        r = r * 1664525u + 1013904223u;
        bad += split_u(r) != (float)r;
        bad += split_i((int32_t)r) != (float)(int32_t)r;
    }
    CHECK(bad == 0);
}
static const th_case cases[] = {
    TH_CASE(t_text, "I2F GFXHOST_I2F_RNE"),
    TH_CASE(t_value, "I2F GFXHOST_I2F_RNE"),
};
TH_MAIN(cases)
