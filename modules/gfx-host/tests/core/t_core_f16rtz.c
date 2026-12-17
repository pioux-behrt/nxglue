// tests/core/t_core_f16rtz.c: rt_kind 4 (NXGLUE_DEBUG_TEST=f16_rtz): shader.h MAXWELL_F16RTZ_FN, the helper the translator puts
// in fragment shaders writing a 16-bit float target, compiled here as C and compared against a reference built from
// the fp16 value table itself (every finite fp16 value decoded; the answer is the one of largest magnitude not past the
// input's), on edge values and a few million random float bit patterns; then the translator's GLSL for kind 4 (the
// helper once, colour written as for kind 0, rounded after everything else) and kinds 0 / 3 unchanged. No GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <math.h>
#include <string.h>
#include "shader.h"
#include "../util/mx.h"

typedef uint32_t uint;
static uint floatBitsToUint(float f) { uint u; memcpy(&u, &f, 4); return u; }
static float uintBitsToFloat(uint u) { float f; memcpy(&f, &u, 4); return f; }
MAXWELL_F16RTZ_FN  // f16rtz: the text the translator emits

// fp16 bits -> float (IEEE binary16: 1 sign, 5 exponent, 10 mantissa bits)
static float half_to_float(uint16_t h) {
    uint32_t e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : ldexpf((float)(m | 1024), (int)e - 25);
    return (h & 0x8000) ? -v : v;
}

static float pos[31744];  // the finite non-negative fp16 values, ascending (bits 0x0000..0x7BFF)
// the reference: Inf / NaN as they are; else the fp16 value of largest magnitude <= |v|, with v's sign
static uint32_t ref_rtz(float v) {
    uint32_t u = floatBitsToUint(v);
    if (isnan(v) || isinf(v)) return u;
    float a = fabsf(v);
    int lo = 0, hi = 31743;  // largest i with pos[i] <= a (pos[0] = 0 <= a always)
    while (lo < hi) { int mid = (lo + hi + 1) / 2; if (pos[mid] <= a) lo = mid; else hi = mid - 1; }
    return floatBitsToUint(pos[lo]) | (u & 0x80000000u);
}

static void t_helper_matches_reference(void) {
    for (int i = 0; i < 31744; i++) pos[i] = half_to_float((uint16_t)i);
    const float edges[] = {0.0f, -0.0f, 1.0f, -1.0f, 65504.0f, 65519.99f, 65520.0f, 65535.0f, 65536.0f, 1e30f, -1e30f,
                           6.103515625e-5f, 6.1035e-5f, 5.9604644775390625e-8f, 5.96e-8f, 2.9802322e-8f, 1e-10f,
                           1.0009765625f, 1.00097f, 1.0014648f, 0.1f, -0.1f, 3.14159265f, 1e-5f, 0.99999f,
                           INFINITY, -INFINITY, NAN};
    int bad = 0;
    for (size_t i = 0; i < sizeof edges / sizeof edges[0]; i++) {
        uint32_t got = floatBitsToUint(f16rtz(edges[i])), want = ref_rtz(edges[i]);
        if (got != want && bad++ < 8) fprintf(stderr, "edge %.9g: %08x want %08x\n", (double)edges[i], got, want);
    }
    const uint32_t nans[] = {0x7F800001u, 0x7FC00000u, 0xFF800001u, 0x7FFFFFFFu};  // NaNs whose low bits matter
    for (size_t i = 0; i < 4; i++) EXPECT_EQ(floatBitsToUint(f16rtz(uintBitsToFloat(nans[i]))), nans[i]);
    uint64_t x = 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 4000000; i++) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        uint32_t u = (uint32_t)(x >> 32);
        if (i & 1) u = (u & 0x80FFFFFFu) | ((uint32_t)(96 + (x >> 8) % 64) << 23);  // half of them in or near fp16 range
        float v = uintBitsToFloat(u);
        uint32_t got = floatBitsToUint(f16rtz(v)), want = ref_rtz(v);
        if (got != want && bad++ < 8) fprintf(stderr, "%08x: %08x want %08x\n", u, got, want);
    }
    EXPECT_EQ(bad, 0);
    // every finite fp16 value is its own answer (exactly representable: any later conversion of it is exact)
    for (int i = 0; i < 31744; i++) EXPECT_EQ(floatBitsToUint(f16rtz(pos[i])), floatBitsToUint(pos[i]));
}

static uint8_t blob[4096];
// a fragment program: r0..r3 = (1, 0.5, 0.25, 1), then EXIT (colour target 0 from r0..r3)
static ShaderInfo *fs(uint8_t kind0) {
    const uint64_t col4[] = { mx_mov32i(0, 0x3f800000u), mx_mov32i(1, 0x3f000000u), mx_mov32i(2, 0x3e800000u),
                              mx_mov32i(3, 0x3f800000u), mx_exit() };
    uint32_t sz = mx_stage_blob_sph(blob, MX_FRAGMENT, col4, 5, 0xF, 0, 0, 0, NULL, 0);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    k.rt_kind[0] = kind0;
    return maxwell_translate(blob, sz, STAGE_FRAGMENT, &k);
}

static void t_translator_kind4(void) {
    ShaderInfo *si = fs(4);
    CHECK(si && si->msl);
    const char *def = strstr(si->msl, "float f16rtz(float v)");
    CHECK(def && !strstr(def + 1, "float f16rtz(float v)") && !strstr(si->msl, "f16sat"));
    CHECK(strstr(si->msl, "layout(location = 0) out vec4 c0;"));
    const char *w0 = strstr(si->msl, "c0[0] = as_f(r0);"), *w3 = strstr(si->msl, "c0[3] = as_f(r3);");
    const char *z0 = strstr(si->msl, "c0[0] = f16rtz(c0[0]);"), *z3 = strstr(si->msl, "c0[3] = f16rtz(c0[3]);");
    CHECK(w0 && w3 && z0 && z3 && w3 < z0 && z0 < z3);
    maxwell_free(si);
    si = fs(3);  // kind 3: saturation only, as before
    CHECK(si && si->msl && strstr(si->msl, "c0[0] = f16sat(as_f(r0));") && !strstr(si->msl, "f16rtz"));
    maxwell_free(si);
    si = fs(0);
    CHECK(si && si->msl && strstr(si->msl, "c0[0] = as_f(r0);") && !strstr(si->msl, "f16rtz") && !strstr(si->msl, "f16sat"));
    maxwell_free(si);
}

static const th_case cases[] = {
    TH_CASE(t_helper_matches_reference, "NXGLUE_DEBUG_TEST=f16_rtz helper"),
    TH_CASE(t_translator_kind4, "NXGLUE_DEBUG_TEST=f16_rtz GLSL"),
};
TH_MAIN(cases)
