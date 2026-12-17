// tests/core/t_core_sph.c: the translator against the shader program header (SPH) fields it reads besides the
// output map (and the depth output's value, fs_depth_fragz): hand-encoded fragment programs (tests/util/mx.h) with the header bits set per case, the GLSL and MSL
// text and ShaderInfo checked, each setting's =0 giving the old text. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <string.h>
#include "shader.h"
#include "../util/mx.h"
#include "../../src/nvn/nxglue_debug.h"

static uint8_t blob[4096];
// a fragment program: r0..r3 = (1, 0.5, 0.25, 1), then EXIT (colour target 0 from r0..r3)
static ShaderInfo *fs(uint32_t clear_w0, bool glsl, uint8_t rt1_kind) {
    const uint64_t col4[] = { mx_mov32i(0, 0x3f800000u), mx_mov32i(1, 0x3f000000u), mx_mov32i(2, 0x3e800000u),
                              mx_mov32i(3, 0x3f800000u), mx_exit() };
    uint32_t sz = mx_stage_blob_sph(blob, MX_FRAGMENT, col4, 5, 0xF, clear_w0, 0, 0, NULL, 0);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = glsl;
    k.rt_kind[1] = rt1_kind;
    return maxwell_translate(blob, sz, STAGE_FRAGMENT, &k);
}

// MRT enable set (the usual header): target 0 alone
static void t_mrt_on_target0(void) {
    ShaderInfo *si = fs(0, true, 0);
    CHECK(si && si->msl);
    EXPECT_EQ(si->out_mask, 0xFu);
    CHECK(strstr(si->msl, "layout(location = 0) out vec4 c0;") && !strstr(si->msl, "c1") && !si->mrt_bcast);
    maxwell_free(si);
}

// MRT enable clear: colour 0 goes to every target (r0..r3 into c1..c7 too, converted per the target's kind)
static void t_mrt_off_broadcast(void) {
    ShaderInfo *si = fs(1u << 14, true, 2);
    CHECK(si && si->msl);
    EXPECT_EQ(si->out_mask, 0xFFFFFFFFu);
    CHECK(strstr(si->msl, "layout(location = 7) out vec4 c7;"));
    CHECK(strstr(si->msl, "layout(location = 1) out uvec4 c1;"));
    CHECK(strstr(si->msl, "c1[0] = uint(r0);") && strstr(si->msl, "c1[3] = uint(r3);"));
    CHECK(strstr(si->msl, "c7[2] = as_f(r2);"));
    const char *c0 = strstr(si->msl, "c0[3] = as_f(r3);"), *c5 = strstr(si->msl, "c5[0] = as_f(r0);");
    CHECK(c0 && c5 && c0 < c5 && si->mrt_bcast);
    maxwell_free(si);
    si = fs(1u << 14, false, 0);   // MSL: the same targets
    CHECK(si && si->msl);
    EXPECT_EQ(si->out_mask, 0xFFFFFFFFu);
    CHECK(strstr(si->msl, "float4 c6 [[color(6)]];") && strstr(si->msl, "o.c6[1] = as_type<float>(r1);"));
    maxwell_free(si);
}

// NXGLUE_DEBUG_FEATURE=mrt_broadcast=0: target 0 alone even with MRT enable clear, as before
static void t_mrt_off_setting(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:mrt_broadcast", "0");
    ShaderInfo *si = fs(1u << 14, true, 0);
    CHECK(si && si->msl);
    EXPECT_EQ(si->out_mask, 0xFu);
    CHECK(!strstr(si->msl, "c1"));
    maxwell_free(si);
}

// ---- the depth output (SPH 0x4C bit 1) that only holds gl_FragCoord.z (translate.c fs_depth_fragz): left out
// colour target 0 from r0..r3, the depth register is r5 (after the colour registers, + 1)
static uint64_t fsd_mov(int d, int b) { return 0x5c98000000000000ull | (uint64_t)b << 20 | 0xfull << 39 | MX_PT | (uint64_t)d; }
static uint64_t fsd_ipa_pass(int d, uint32_t addr) { return mx_ipa(d, addr) & ~(3ull << 54); }  // (mode 0: pass)
static ShaderInfo *fsd(const uint64_t *pre, int npre, uint8_t keep) {
    uint64_t insn[16];
    int n = 0;
    for (int i = 0; i < 4; i++) insn[n++] = mx_mov32i(i, 0x3f800000u);
    for (int i = 0; i < npre; i++) insn[n++] = pre[i];
    insn[n++] = mx_exit();
    const uint32_t depth = 2;  // (SPH 0x4C: bit 1, a depth output)
    uint32_t sz = mx_stage_blob_sph(blob, MX_FRAGMENT, insn, n, 0xF, 0, 0, 0x4C, (const uint8_t *)&depth, 4);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    k.depth_keep = keep;
    return maxwell_translate(blob, sz, STAGE_FRAGMENT, &k);
}
static void fsd_expect(const uint64_t *pre, int npre, uint8_t keep, bool dropped, int cls) {
    ShaderInfo *si = fsd(pre, npre, keep);
    CHECK(si && si->msl);
    if (!si || !si->msl) return;
    EXPECT_EQ(si->depth_class, cls);
    EXPECT_EQ(si->writes_depth, !dropped);
    CHECK(!strstr(si->msl, "gl_FragDepth") == dropped);
    maxwell_free(si);
}
static void t_depth_fragz(void) {
    const uint64_t z[] = {fsd_ipa_pass(5, 0x78)};
    fsd_expect(z, 1, 0, true, 1);                                    // IPA r5 = position z: left out
    const uint64_t sc[] = {mx_ipa(5, 0x78)};
    fsd_expect(sc, 1, 0, true, 1);                                   // (mode 3, no multiply: the same value)
    const uint64_t tmp[] = {mx_mov32i(5, 0x3f000000u), fsd_ipa_pass(5, 0x78)};
    fsd_expect(tmp, 2, 0, true, 1);                                  // a temporary first, then z: left out
    const uint64_t bias[] = {fsd_ipa_pass(5, 0x78), mx_fadd32i(5, 5, 0x38000000u)};
    fsd_expect(bias, 2, 0, false, 2);                                // z + something: kept
    const uint64_t other[] = {fsd_ipa_pass(5, 0x74)};
    fsd_expect(other, 1, 0, false, 2);                               // position y: kept
    const uint64_t cp[] = {fsd_ipa_pass(6, 0x78), fsd_mov(5, 6)};
    fsd_expect(cp, 2, 0, true, 1);                                   // z through a MOV: left out
    const uint64_t cpx[] = {fsd_ipa_pass(6, 0x78), fsd_mov(5, 6), mx_mov32i(6, 0)};
    fsd_expect(cpx, 3, 0, true, 1);                                  // (the source changed after the copy: still z)
    const uint64_t cpb[] = {fsd_ipa_pass(6, 0x78), mx_mov32i(6, 0), fsd_mov(5, 6)};
    fsd_expect(cpb, 3, 0, false, 2);                                 // the source changed before the copy: kept
    const uint64_t kil[] = {0xe33000000007000full /* KIL */, mx_mov32i(5, 0)};
    fsd_expect(kil, 2, 0, true, 1);                                  // after an unconditional KIL: nothing is written
    fsd_expect(z, 1, 1, false, 1);                                   // the key's depth_keep (depth bias, MSAA): kept
    maxwell_glsl_depth_fragz = false;
    fsd_expect(z, 1, 0, false, 1);                                   // NXGLUE_DEBUG_FEATURE=fs_depth_fragz=0: kept
    maxwell_glsl_depth_fragz = true;
}

static const th_case cases[] = {
    TH_CASE(t_mrt_on_target0, "SPH MRT enable"),
    TH_CASE(t_mrt_off_broadcast, "SPH MRT enable"),
    TH_CASE(t_mrt_off_setting, "NXGLUE_DEBUG_FEATURE:mrt_broadcast"),
    TH_CASE(t_depth_fragz, "depth output = gl_FragCoord.z"),
};
TH_MAIN(cases)
