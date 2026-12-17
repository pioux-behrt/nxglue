// tests/core/t_core_shfl.c: SHFL (IDX / UP / DOWN / BFLY) with Maxwell's segment mask, clamp and predicate
// (translate.c shfl_segment). Hand-encoded programs (tests/util/mx.h) whose GLSL and MSL text is checked per stage and
// per the device's shuffle stages, NXGLUE_DEBUG_FEATURE=shfl_segment=0 giving the old text, the fragment quad swaps; and the prelude helper nvx_shfl itself
// (shader.h MAXWELL_SHFL_FN, compiled here as C) against a reference model of Maxwell SHFL, written from the PTX
// shfl pseudo-code (lane, bval, cval, segmask, minLane / maxLane, pval), for every mode, b, c and host lane of
// emulated subgroups of 8, 16, 32, 64 and 128 lanes. No GPU, no game data. tests/core/shfl_gpu.c runs the same helper
// on a Vulkan device against the same model.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <stdbool.h>
#include <string.h>
#include "shader.h"
#include "../util/mx.h"
#include "shfl_ref.h"
#include "../../src/nvn/nxglue_debug.h"

typedef uint32_t uint;
MAXWELL_SHFL_FN  // nvx_shfl_j, nvx_shfl_ok, nvx_shfl: the text the translator puts in the prelude

static uint8_t blob[4096];

// r1 = 0x1234, SHFL.mode p0, r0 = r1 (b, c immediate or r2 / r3), r0 to colour 0 / position / a global store
static ShaderInfo *prog(int stage, int mode, int b, int c, int pd, bool glsl) {
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = glsl;
    uint64_t sh = mx_shfl(0, 1, mode, b, c, pd);
    uint32_t sz;
    if (stage == STAGE_COMPUTE) {
        const uint64_t code[] = { mx_mov32i(1, 0x1234), mx_mov32i(2, 3), mx_mov32i(3, 0x1c1f), sh, mx_mov32i(4, 0x100),
                                  mx_mov32i(5, 0), mx_stg32(0, 4, 0), mx_exit() };
        sz = mx_compute_blob(blob, code, 8);
    } else if (stage == STAGE_VERTEX) {
        const uint64_t code[] = { mx_mov32i(1, 0x1234), mx_mov32i(2, 3), mx_mov32i(3, 0x1c1f), sh, mx_mov32i(1, 0),
                                  mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u), mx_ast(0, 0x70, 4), mx_exit() };
        sz = mx_stage_blob(blob, MX_VERTEX, code, 9, 0);
    } else {
        const uint64_t code[] = { mx_mov32i(1, 0x1234), mx_mov32i(2, 3), mx_mov32i(3, 0x1c1f), sh, mx_mov32i(1, 0),
                                  mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u), mx_exit() };
        sz = mx_stage_blob(blob, MX_FRAGMENT, code, 8, 0xF);
    }
    return maxwell_translate(blob, sz, stage, &k);
}

// the four modes, immediate b and c: the helper call with the mode, the slice lane source, the predicate
static void t_shfl_text_modes(void) {
    for (int m = 0; m < 4; m++) {
        ShaderInfo *si = prog(STAGE_COMPUTE, m, 5, 0x1c03, 0, true);
        CHECK(si && si->msl);
        char want[160], want2[160];
        snprintf(want, sizeof want, "uint shp = nvx_shfl_ok(%du, (gl_SubgroupInvocationID & 31u), 5u, 0x1c03u);", m);
        snprintf(want2, sizeof want2, "r0 = subgroupShuffle(r1, nvx_shfl(%du, gl_SubgroupInvocationID, 5u, 0x1c03u, gl_SubgroupSize));", m);
        CHECKF(strstr(si->msl, want), "mode %d: %s missing", m, want);
        CHECKF(strstr(si->msl, want2), "mode %d: %s missing", m, want2);
        CHECK(strstr(si->msl, "p0 = shp != 0u;"));
        CHECK(strstr(si->msl, "uint nvx_shfl(uint m, uint h, uint b, uint c, uint n) {"));  // (the prelude helpers)
        CHECK(strstr(si->msl, "uint nvx_shfl_ok(uint m, uint l, uint b, uint c) {"));
        CHECK(!strstr(si->msl, "subgroupShuffleUp") && !strstr(si->msl, "subgroupShuffleDown") &&
              !strstr(si->msl, "subgroupShuffleXor"));
        maxwell_free(si);
    }
}

// b and c from registers; PT as the predicate output writes no predicate
static void t_shfl_text_regs(void) {
    ShaderInfo *si = prog(STAGE_FRAGMENT, 0, -2, -3, 7, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = subgroupShuffle(r1, nvx_shfl(0u, gl_SubgroupInvocationID, r2, r3, gl_SubgroupSize));"));
    CHECK(!strstr(si->msl, "shp"));
    maxwell_free(si);
}

// a stage without subgroup shuffles (Mali: vertex): lane 0 of a one-lane warp, its own value, Maxwell's predicate
static void t_shfl_no_subgroup(void) {
    maxwell_subgroup_shuffle_stages = 1u << STAGE_FRAGMENT | 1u << STAGE_COMPUTE;
    ShaderInfo *si = prog(STAGE_VERTEX, 2, 1, 0x1f, 0, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "uint shp = nvx_shfl_ok(2u, 0u, 1u, 0x1fu);") && strstr(si->msl, "r0 = r1;"));
    CHECK(strstr(si->msl, "p0 = shp != 0u;") && !strstr(si->msl, "subgroupShuffle"));
    maxwell_free(si);
    si = prog(STAGE_VERTEX, 2, 1, 0x1f, 7, true);  // (no predicate: nothing to compute)
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = r1;") && !strstr(si->msl, "nvx_shfl"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 2, 1, 0x1f, 0, true);
    CHECK(si && si->msl && strstr(si->msl, "r0 = subgroupShuffle(r1, nvx_shfl(2u, gl_SubgroupInvocationID, 1u, 0x1fu, gl_SubgroupSize));"));
    maxwell_free(si);
    maxwell_subgroup_shuffle_stages = 0;  // (a device without the shuffle operation)
    si = prog(STAGE_COMPUTE, 2, 1, 0x1f, 0, true);
    CHECK(si && si->msl && strstr(si->msl, "nvx_shfl_ok(2u, 0u, 1u, 0x1fu)") && !strstr(si->msl, "subgroupShuffle"));
    maxwell_free(si);
}

// MSL: simd_shuffle within Apple's 32-wide SIMD-group (fragment, kernel); vertex functions: lane 0
static void t_shfl_msl(void) {
    ShaderInfo *si = prog(STAGE_FRAGMENT, 1, 2, 0, 0, false);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "uint nvx_shfl(uint m, uint h, uint b, uint c, uint n) {"));
    CHECK(strstr(si->msl, "uint shp = nvx_shfl_ok(1u, (lane & 31u), 2u, 0x0u);"));
    CHECK(strstr(si->msl, "r0 = simd_shuffle(r1, ushort(nvx_shfl(1u, lane, 2u, 0x0u, 32u)));"));
    CHECK(strstr(si->msl, "uint lane [[thread_index_in_simdgroup]]"));
    maxwell_free(si);
    si = prog(STAGE_VERTEX, 1, 2, 0, 0, false);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "nvx_shfl_ok(1u, 0u, 2u, 0x0u)") && !strstr(si->msl, "simd_shuffle"));
    maxwell_free(si);
}

// maxwell_glsl_quad_deriv (no fragment subgroup shuffles): the quad swaps through derivatives, as before
static void t_shfl_quad_deriv(void) {
    maxwell_glsl_quad_deriv = true;
    ShaderInfo *si = prog(STAGE_FRAGMENT, 3, 1, 0x1f, 0, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "nvq_xor1(") && strstr(si->msl, "p0 = true;") && !strstr(si->msl, "nvx_shfl"));
    maxwell_free(si);
}

// BFLY with immediate b and c that stays in bounds: a subgroup xor (b < 4: the old text), else the helpers
static void t_shfl_xor_fast(void) {
    ShaderInfo *si = prog(STAGE_FRAGMENT, 3, 1, 0x1c03, 0, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = subgroupShuffleXor(r1, uint(1u));") && strstr(si->msl, "p0 = true;") && !strstr(si->msl, "nvx_shfl"));
    maxwell_free(si);
    si = prog(STAGE_COMPUTE, 3, 16, 0x1f, 0, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = (gl_SubgroupSize > 16u ? subgroupShuffleXor(r1, 16u) : r1);") && !strstr(si->msl, "nvx_shfl"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 3, 4, 0x1c03, 0, true);  // (leaves the quad: lanes out of bounds)
    CHECK(si && si->msl && strstr(si->msl, "nvx_shfl(3u, gl_SubgroupInvocationID, 4u, 0x1c03u, gl_SubgroupSize)"));
    maxwell_free(si);
    maxwell_subgroup_shuffle_stages = 1u << STAGE_FRAGMENT | 1u << STAGE_COMPUTE;  // (Mali)
    si = prog(STAGE_VERTEX, 3, 1, 0x1c03, 0, true);  // (vertex without subgroups: lane 0, its own value)
    CHECK(si && si->msl && strstr(si->msl, "r0 = r1;") && strstr(si->msl, "p0 = true;") && !strstr(si->msl, "Shuffle"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 3, 2, 0x1c03, 0, false);
    CHECK(si && si->msl && strstr(si->msl, "r0 = quad_shuffle_xor(r1, ushort(2u));"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 3, 8, 0x1f, 0, false);
    CHECK(si && si->msl && strstr(si->msl, "r0 = simd_shuffle_xor(r1, ushort(8u));"));
    maxwell_free(si);
    // which form for every b and a spread of c, and that form against the model on subgroups of 4-128 lanes
    static const uint32_t cs[] = {0x1f, 0x1e, 0x0f, 0x07, 0x03, 0x00, 0x1c03, 0x1c00, 0x181f, 0x1807, 0x1007, 0x1f1f,
                                  0x1f00, 0x101f, 0x1e1f, 0x0c13, 0x0313, 0x1c1f};
    int fast = 0, slow = 0;
    for (size_t k = 0; k < sizeof cs / sizeof *cs; k++)
        for (int b = 0; b < 32; b++) {
            si = prog(STAGE_COMPUTE, 3, b, (int)cs[k], 0, true);
            CHECK(si && si->msl);
            bool f = !strstr(si->msl, "nvx_shfl");
            maxwell_free(si);
            if (!f) { slow++; continue; }
            fast++;
            for (uint32_t n = 4; n <= 128; n *= 2)
                for (uint32_t h = 0; h < n; h++) {
                    uint32_t src, want = b < 4 || n > (uint32_t)b ? h ^ (uint32_t)b : h;
                    CHECKF(shfl_ref_host(3, h, b, cs[k], n, &src) && src == want, "BFLY %d c %#x n %u lane %u: model %u, xor form %u",
                           b, cs[k], n, h, src, want);
                }
        }
    printf("  %d (b, c) pairs as a subgroup xor, %d through the helpers\n", fast, slow);
    CHECK(fast > 0 && slow > 0);
}

// a device with fragment quad operations: the fragment quad xors (lane mask 1 / 2 / 3, in the quad) as subgroup quad
// swaps with GL_KHR_shader_subgroup_quad; lane mask 0 / 4+, other stages, MSL and quad_deriv keep the earlier text
// (LAS Recomp #925's fix, re-implemented)
static const char *const quad_fn[] = {NULL, "subgroupQuadSwapHorizontal", "subgroupQuadSwapVertical", "subgroupQuadSwapDiagonal"};
static void t_shfl_quad_swap(void) {
    ShaderInfo *si = prog(STAGE_FRAGMENT, 3, 1, 0x1c03, 0, true);  // (no quad stages, the default: as before)
    CHECK(si && si->msl && strstr(si->msl, "r0 = subgroupShuffleXor(r1, uint(1u));") && !strstr(si->msl, "subgroup_quad"));
    maxwell_free(si);
    maxwell_subgroup_quad_stages = 1u << STAGE_FRAGMENT | 1u << STAGE_COMPUTE;
    for (int b = 1; b <= 3; b++) {
        char want[96];
        snprintf(want, sizeof want, "r0 = %s(r1);", quad_fn[b]);
        si = prog(STAGE_FRAGMENT, 3, b, 0x1c03, 0, true);
        CHECK(si && si->msl);
        CHECKF(strstr(si->msl, want), "b %d: %s missing", b, want);
        CHECK(strstr(si->msl, "#extension GL_KHR_shader_subgroup_quad : require") && strstr(si->msl, "p0 = true;"));
        CHECK(!strstr(si->msl, "subgroupShuffleXor") && !strstr(si->msl, "nvx_shfl"));
        maxwell_free(si);
        si = prog(STAGE_FRAGMENT, 3, b, 0x1f, 7, true);  // (whole-warp c: in bounds too)
        CHECK(si && si->msl && strstr(si->msl, want));
        maxwell_free(si);
        si = prog(STAGE_COMPUTE, 3, b, 0x1c03, 0, true);  // (compute: no helpers, the subgroup xor)
        CHECK(si && si->msl && strstr(si->msl, "subgroupShuffleXor(r1") && !strstr(si->msl, "QuadSwap"));
        maxwell_free(si);
        si = prog(STAGE_FRAGMENT, 3, b, 0x1c03, 0, false);  // (MSL: quad_shuffle_xor, unchanged)
        CHECK(si && si->msl && strstr(si->msl, "quad_shuffle_xor(r1") && !strstr(si->msl, "QuadSwap"));
        maxwell_free(si);
    }
    si = prog(STAGE_FRAGMENT, 3, 0, 0x1c03, 0, true);  // (lane mask 0: its own lane, the old text)
    CHECK(si && si->msl && strstr(si->msl, "subgroupShuffleXor(r1, uint(0u))") && !strstr(si->msl, "QuadSwap"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 3, 4, 0x1c03, 0, true);  // (leaves the quad: the helpers, no quad swap)
    CHECK(si && si->msl && strstr(si->msl, "nvx_shfl(") && !strstr(si->msl, "QuadSwap") && !strstr(si->msl, "subgroup_quad"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 3, 8, 0x1f, 0, true);  // (wider than the quad, in bounds: the subgroup xor)
    CHECK(si && si->msl && strstr(si->msl, "subgroupShuffleXor(r1, 8u)") && !strstr(si->msl, "QuadSwap"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 0, 1, 0x1c03, 0, true);  // (IDX: not a xor)
    CHECK(si && si->msl && !strstr(si->msl, "QuadSwap"));
    maxwell_free(si);
    maxwell_subgroup_quad_stages = 1u << STAGE_COMPUTE;  // (quad operations, not in the fragment stage)
    si = prog(STAGE_FRAGMENT, 3, 1, 0x1c03, 0, true);
    CHECK(si && si->msl && strstr(si->msl, "subgroupShuffleXor(r1, uint(1u))") && !strstr(si->msl, "QuadSwap"));
    maxwell_free(si);
    maxwell_subgroup_quad_stages = ~0u;
    maxwell_glsl_quad_deriv = true;  // (Turnip: through derivatives, as before)
    si = prog(STAGE_FRAGMENT, 3, 1, 0x1c03, 0, true);
    CHECK(si && si->msl && strstr(si->msl, "nvq_xor1(") && !strstr(si->msl, "QuadSwap") && !strstr(si->msl, "subgroup_quad"));
    maxwell_free(si);
}

// NXGLUE_DEBUG_FEATURE=shfl_segment=0 (the old SHFL text): the fragment quad xors as quad swaps there too
static void t_shfl_quad_swap_old(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:shfl_segment", "0");
    maxwell_subgroup_quad_stages = ~0u;
    ShaderInfo *si = prog(STAGE_FRAGMENT, 3, 2, 0x1f, 0, true);
    CHECK(si && si->msl && strstr(si->msl, "r0 = subgroupQuadSwapVertical(r1);") && strstr(si->msl, "subgroup_quad"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 3, 5, 0x1f, 0, true);
    CHECK(si && si->msl && strstr(si->msl, "r0 = subgroupShuffleXor(r1, uint(5u));") && !strstr(si->msl, "QuadSwap"));
    maxwell_free(si);
}

// GFXHOST_QUAD_SWAP=0: subgroupShuffleXor, as before, on a device with fragment quad operations
static void t_shfl_quad_swap_off(void) {
    setenv("GFXHOST_QUAD_SWAP", "0", 1);
    maxwell_subgroup_quad_stages = ~0u;
    ShaderInfo *si = prog(STAGE_FRAGMENT, 3, 1, 0x1c03, 0, true);
    CHECK(si && si->msl && strstr(si->msl, "r0 = subgroupShuffleXor(r1, uint(1u));") && !strstr(si->msl, "QuadSwap") &&
          !strstr(si->msl, "subgroup_quad"));
    maxwell_free(si);
}

// NXGLUE_DEBUG_FEATURE=shfl_segment=0: absolute-lane subgroup shuffles and a true predicate, as before
static void t_shfl_setting(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:shfl_segment", "0");
    static const char *const want[] = {"r0 = subgroupShuffle(r1, uint(5u));", "r0 = subgroupShuffleUp(r1, uint(5u));",
                                       "r0 = subgroupShuffleDown(r1, uint(5u));", "r0 = subgroupShuffleXor(r1, uint(5u));"};
    for (int m = 0; m < 4; m++) {
        ShaderInfo *si = prog(STAGE_COMPUTE, m, 5, 0x1f, 0, true);
        CHECK(si && si->msl);
        CHECK(strstr(si->msl, want[m]) && strstr(si->msl, "p0 = true;") && !strstr(si->msl, "nvx_shfl"));
        maxwell_free(si);
    }
}

// the helper against the reference: every mode, b 0-31 (and high bits), every 13-bit c (and high bits), every lane
// of subgroups of 8, 16, 32, 64, 128; the host source never at or past the subgroup size
static void t_shfl_model(void) {
    static const uint32_t sizes[] = {8, 16, 32, 64, 128};
    uint64_t n_checked = 0, n_in = 0, n_past = 0;
    for (size_t si = 0; si < sizeof sizes / sizeof *sizes; si++) {
        uint32_t n = sizes[si];
        for (uint32_t m = 0; m < 4; m++)
            for (uint32_t b = 0; b < 32; b++)
                for (uint32_t c = 0; c < 0x2000; c++)
                    for (uint32_t h = 0; h < n; h++) {
                        uint32_t bb = b | (c & 1 ? 0xffffffe0u : 0u), cc = c | (b & 1 ? 0xffffe000u : 0u);  // (ignored bits)
                        uint32_t r = nvx_shfl(m, h, bb, cc, n), rp = nvx_shfl_ok(m, h & 31u, bb, cc);
                        uint32_t src;
                        bool p = shfl_ref_host(m, h, b, c, n, &src);
                        if (r != src || rp != (uint32_t)p)
                            CHECKF(0, "n %u mode %u b %u c %#x lane %u: helper src %u p %u, reference src %u p %d", n, m,
                                   b, c, h, r, rp, src, p);
                        CHECKF(src < n, "src %u past the subgroup (%u)", src, n);
                        n_checked++;
                        n_in += p;
                        n_past += p && src == h && shfl_ref_lane(m, h & 31u, b, c, NULL) != (h & 31u);
                    }
    }
    printf("  %llu cases, %llu in bounds, %llu in bounds with the source past a narrow subgroup\n",
           (unsigned long long)n_checked, (unsigned long long)n_in, (unsigned long long)n_past);
    CHECK(n_past > 0);  // (the narrow subgroups do reach that case)
}

// the cases the games' code uses, spelled out: CUDA-style full-warp and segmented reductions and broadcasts
static void t_shfl_known(void) {
    uint32_t src;
    // BFLY 16, c 0x1f (the whole warp): lane 3 reads lane 19; in a 16-lane subgroup lane 19 is absent: its own, p true
    CHECK(shfl_ref_host(3, 3, 16, 0x1f, 64, &src) && src == 19);
    CHECK(shfl_ref_host(3, 35, 16, 0x1f, 64, &src) && src == 51);  // (the second warp of a 64-lane subgroup)
    CHECK(shfl_ref_host(3, 3, 16, 0x1f, 16, &src) && src == 3);
    CHECK_EQ(nvx_shfl(3, 35, 16, 0x1f, 64), 51u);
    CHECK_EQ(nvx_shfl_ok(3, 3, 16, 0x1f), 1u);
    // DOWN 4 in 8-lane segments (c = (32 - 8) << 8 | 0x1f = 0x181f): lane 5 is past its segment's end (7)
    CHECK(!shfl_ref_host(2, 5, 4, 0x181f, 32, &src) && src == 5);
    CHECK(shfl_ref_host(2, 10, 4, 0x181f, 32, &src) && src == 14);
    CHECK_EQ(nvx_shfl(2, 42, 4, 0x181f, 64), 46u);
    CHECK_EQ(nvx_shfl_ok(2, 5, 4, 0x181f), 0u);
    // UP 1 in 8-lane segments (c = 0x1800): the first lane of each segment keeps its value, p false
    CHECK(!shfl_ref_host(1, 8, 1, 0x1800, 32, &src) && src == 8);
    CHECK(shfl_ref_host(1, 9, 1, 0x1800, 32, &src) && src == 8);
    CHECK_EQ(nvx_shfl(1, 72, 1, 0x1800, 128), 72u);
    CHECK_EQ(nvx_shfl_ok(1, 8, 1, 0x1800), 0u);
    // IDX 2 in 8-lane segments (c = 0x181f): each segment's lane 2; idx 9 in a 16-lane warp's segment wraps to 1
    CHECK(shfl_ref_host(0, 13, 2, 0x181f, 32, &src) && src == 10);
    CHECK(shfl_ref_host(0, 13, 9, 0x181f, 32, &src) && src == 9);
    CHECK_EQ(nvx_shfl(0, 77, 2, 0x181f, 128), 74u);  // (the third warp: 64 + 8 + 2)
    // IDX 20 over the whole warp: past a 16-lane subgroup (p stays true, the own value), lane 20 in a 32-lane one
    CHECK(shfl_ref_host(0, 1, 20, 0x1f, 16, &src) && src == 1);
    CHECK_EQ(nvx_shfl(0, 1, 20, 0x1f, 16), 1u);
    CHECK_EQ(nvx_shfl_ok(0, 1, 20, 0x1f), 1u);
    CHECK_EQ(nvx_shfl(0, 1, 20, 0x1f, 32), 20u);
    // IDX with clamp 7 and no segment: lanes 8-31 out of bounds
    CHECK(!shfl_ref_host(0, 0, 9, 0x07, 32, &src) && src == 0);
}

static const th_case cases[] = {
    TH_CASE(t_shfl_text_modes, "SHFL"),
    TH_CASE(t_shfl_text_regs, "SHFL"),
    TH_CASE(t_shfl_no_subgroup, "SHFL"),
    TH_CASE(t_shfl_msl, "SHFL"),
    TH_CASE(t_shfl_quad_deriv, "SHFL"),
    TH_CASE(t_shfl_xor_fast, "SHFL"),
    TH_CASE(t_shfl_quad_swap, "SHFL quad swap"),
    TH_CASE(t_shfl_quad_swap_old, "SHFL quad swap"),
    TH_CASE(t_shfl_quad_swap_off, "GFXHOST_QUAD_SWAP"),
    TH_CASE(t_shfl_setting, "NXGLUE_DEBUG_FEATURE:shfl_segment"),
    TH_CASE(t_shfl_model, "SHFL"),
    TH_CASE(t_shfl_known, "SHFL"),
};
TH_MAIN(cases)
