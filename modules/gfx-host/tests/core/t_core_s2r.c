// tests/core/t_core_s2r.c: the translator's special-register reads (S2R) that used to read 0: hand-encoded programs
// (tests/util/mx.h) that move one special register into r0, the GLSL and MSL text checked per stage and per the
// device's subgroup stages, each setting's =0 giving the old text. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <string.h>
#include "shader.h"
#include "../util/mx.h"
#include "../../src/nvn/nxglue_debug.h"

static uint8_t blob[4096];
static inline uint64_t mx_s2r(int d, int sr) { return 0xf0c8000000000000ull | (uint64_t)sr << 20 | MX_PT | (uint64_t)d; }

// r0 = SR, then colour target 0 from r0..r3 (fragment), position from r0..r3 (vertex) or a global store (compute)
static ShaderInfo *prog(int stage, int sr, bool glsl) {
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = glsl;
    uint32_t sz;
    if (stage == STAGE_COMPUTE) {
        const uint64_t code[] = { mx_s2r(0, sr), mx_mov32i(4, 0x100), mx_mov32i(5, 0), mx_stg32(0, 4, 0), mx_exit() };
        sz = mx_compute_blob(blob, code, 5);
    } else if (stage == STAGE_VERTEX) {
        const uint64_t code[] = { mx_s2r(0, sr), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u),
                                  mx_ast(0, 0x70, 4), mx_exit() };
        sz = mx_stage_blob(blob, MX_VERTEX, code, 6, 0);
    } else {
        const uint64_t code[] = { mx_s2r(0, sr), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u), mx_exit() };
        sz = mx_stage_blob(blob, MX_FRAGMENT, code, 5, 0xF);
    }
    return maxwell_translate(blob, sz, stage, &k);
}

// SR_LANEID: the lane in the 32-lane slice of the subgroup, in every stage with subgroups (default: all)
static void t_lane_subgroup(void) {
    static const int st[] = { STAGE_FRAGMENT, STAGE_COMPUTE, STAGE_VERTEX };
    for (int i = 0; i < 3; i++) {
        ShaderInfo *si = prog(st[i], 0x00, true);
        CHECK(si && si->msl);
        CHECK(strstr(si->msl, "r0 = (gl_SubgroupInvocationID & 31u);"));
        maxwell_free(si);
    }
}

// a stage without subgroups (Mali: fragment and compute only): lane 0 of a warp of its own
static void t_lane_no_subgroup(void) {
    maxwell_subgroup_lane_stages = 1u << STAGE_FRAGMENT | 1u << STAGE_COMPUTE;
    ShaderInfo *si = prog(STAGE_VERTEX, 0x00, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = 0u;") && !strstr(si->msl, "gl_SubgroupInvocationID"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 0x00, true);
    CHECK(si && si->msl && strstr(si->msl, "r0 = (gl_SubgroupInvocationID & 31u);"));
    maxwell_free(si);
}

// maxwell_glsl_quad_deriv (no fragment subgroup shuffles): the place in the 2x2 quad, the lanes the quad swaps use
static void t_lane_quad_deriv(void) {
    maxwell_subgroup_lane_stages = 1u << STAGE_COMPUTE;
    maxwell_glsl_quad_deriv = true;
    ShaderInfo *si = prog(STAGE_FRAGMENT, 0x00, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = (uint((int(gl_FragCoord.x) & 1) | ((int(gl_FragCoord.y) & 1) << 1)) & 31u);"));
    maxwell_free(si);
}

// MSL: thread_index_in_simdgroup in fragment and kernel functions; vertex functions have no SIMD-group: lane 0
static void t_lane_msl(void) {
    ShaderInfo *si = prog(STAGE_FRAGMENT, 0x00, false);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "uint lane [[thread_index_in_simdgroup]]") && strstr(si->msl, "r0 = (lane & 31u);"));
    maxwell_free(si);
    si = prog(STAGE_COMPUTE, 0x00, false);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "kernel void main0(") && strstr(si->msl, "uint lane [[thread_index_in_simdgroup]]"));
    maxwell_free(si);
    si = prog(STAGE_VERTEX, 0x00, false);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = 0u;") && !strstr(si->msl, "thread_index_in_simdgroup"));
    maxwell_free(si);
}

// NXGLUE_DEBUG_FEATURE=s2r_lane=0: lane 0 everywhere, as before
static void t_lane_setting(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:s2r_lane", "0");
    ShaderInfo *si = prog(STAGE_FRAGMENT, 0x00, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = 0u;") && !strstr(si->msl, "gl_SubgroupInvocationID & 31u"));
    maxwell_free(si);
}

// SR_EQMASK .. GEMASK: from the lane, as the text the translator emits (the same expressions in C below)
static void t_lanemask_text(void) {
    static const char *const want[] = {
        "r0 = (1u << (gl_SubgroupInvocationID & 31u));", "r0 = ((1u << (gl_SubgroupInvocationID & 31u)) - 1u);",
        "r0 = ((2u << (gl_SubgroupInvocationID & 31u)) - 1u);", "r0 = (~((2u << (gl_SubgroupInvocationID & 31u)) - 1u));",
        "r0 = (~((1u << (gl_SubgroupInvocationID & 31u)) - 1u));"};
    for (int i = 0; i < 5; i++) {
        ShaderInfo *si = prog(STAGE_FRAGMENT, 0x38 + i, true);
        CHECK(si && si->msl);
        CHECK(strstr(si->msl, want[i]));
        maxwell_free(si);
    }
}

// the masks' values for every lane against their definition (bit j set for lanes j == / < / <= / > / >= the lane)
static void t_lanemask_values(void) {
    for (uint32_t l = 0; l < 32; l++) {
        uint32_t eq = 0, lt = 0, le = 0, gt = 0, ge = 0;
        for (uint32_t j = 0; j < 32; j++) {
            uint32_t b = 1u << j;
            if (j == l) eq |= b;
            if (j < l) lt |= b;
            if (j <= l) le |= b;
            if (j > l) gt |= b;
            if (j >= l) ge |= b;
        }
        EXPECT_EQ(1u << l, eq);
        EXPECT_EQ((1u << l) - 1u, lt);
        EXPECT_EQ((uint32_t)(2ull << l) - 1u, le);       // (GLSL's 2u << 31 is 0: uint32 wraps the same way)
        EXPECT_EQ((uint32_t)(2u << l) - 1u, le);
        EXPECT_EQ(~((uint32_t)(2u << l) - 1u), gt);
        EXPECT_EQ(~((1u << l) - 1u), ge);
    }
}

// no subgroups in the stage: lane 0's masks
static void t_lanemask_no_subgroup(void) {
    maxwell_subgroup_lane_stages = 1u << STAGE_FRAGMENT | 1u << STAGE_COMPUTE;
    static const char *const want[] = {"r0 = 1u;", "r0 = 0u;", "r0 = 1u;", "r0 = 0xfffffffeu;", "r0 = 0xffffffffu;"};
    for (int i = 0; i < 5; i++) {
        ShaderInfo *si = prog(STAGE_VERTEX, 0x38 + i, true);
        CHECK(si && si->msl);
        CHECK(strstr(si->msl, want[i]) && !strstr(si->msl, "gl_SubgroupInvocationID"));
        maxwell_free(si);
    }
}

// NXGLUE_DEBUG_FEATURE=s2r_lanemask=0: 0, as before
static void t_lanemask_setting(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:s2r_lanemask", "0");
    ShaderInfo *si = prog(STAGE_FRAGMENT, 0x39, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = 0u;") && !strstr(si->msl, "gl_SubgroupInvocationID"));
    maxwell_free(si);
}

// SR_THREAD_KILL: the helper-invocation flag in fragment shaders (GLSL and MSL), 0 in other stages
static void t_thread_kill(void) {
    ShaderInfo *si = prog(STAGE_FRAGMENT, 0x13, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = (gl_HelperInvocation ? 1u : 0u);"));
    maxwell_free(si);
    si = prog(STAGE_FRAGMENT, 0x13, false);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = (simd_is_helper_thread() ? 1u : 0u);"));
    maxwell_free(si);
    si = prog(STAGE_COMPUTE, 0x13, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = 0u;") && !strstr(si->msl, "gl_HelperInvocation"));
    maxwell_free(si);
}

// NXGLUE_DEBUG_FEATURE=s2r_thread_kill=0: 0, as before
static void t_thread_kill_setting(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:s2r_thread_kill", "0");
    ShaderInfo *si = prog(STAGE_FRAGMENT, 0x13, true);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "r0 = 0u;") && !strstr(si->msl, "gl_HelperInvocation"));
    maxwell_free(si);
}

// SR_WSCALEFACTOR_XY / _Z: 0 by decision (the VOTE.VTG cull test the translator drops), no "unknown register" note
static void t_wscale_zero(void) {
    for (int sr = 0x1e; sr <= 0x1f; sr++) {
        ShaderInfo *si = prog(STAGE_VERTEX, sr, true);
        CHECK(si && si->msl);
        CHECK(strstr(si->msl, "r0 = 0u;") && !strstr(si->msl, "/* sr"));
        maxwell_free(si);
    }
}

static const th_case cases[] = {
    TH_CASE(t_lane_subgroup, "S2R SR_LANEID"),
    TH_CASE(t_lane_no_subgroup, "S2R SR_LANEID"),
    TH_CASE(t_lane_quad_deriv, "S2R SR_LANEID"),
    TH_CASE(t_lane_msl, "S2R SR_LANEID"),
    TH_CASE(t_lane_setting, "NXGLUE_DEBUG_FEATURE:s2r_lane"),
    TH_CASE(t_lanemask_text, "S2R SR_EQMASK-GEMASK"),
    TH_CASE(t_lanemask_values, "S2R SR_EQMASK-GEMASK"),
    TH_CASE(t_lanemask_no_subgroup, "S2R SR_EQMASK-GEMASK"),
    TH_CASE(t_lanemask_setting, "NXGLUE_DEBUG_FEATURE:s2r_lanemask"),
    TH_CASE(t_thread_kill, "S2R SR_THREAD_KILL"),
    TH_CASE(t_thread_kill_setting, "NXGLUE_DEBUG_FEATURE:s2r_thread_kill"),
    TH_CASE(t_wscale_zero, "S2R SR_WSCALEFACTOR"),
};
TH_MAIN(cases)
