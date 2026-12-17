// tests/core/t_core_xfb.c: transform feedback. The control-section decode (xfb.c nvn_xfb_decode) on hand-made control
// sections in the one layout seen so far, and the translator's capture outputs (translate.c xfb_declare / xfb_store)
// on a hand-encoded vertex program (tests/util/mx.h): the GLSL's XfbBuffer / Offset / Stride layout, the stores
// before the clip-space fixups, and the old text without key.xfb. Where glslangValidator and spirv-dis are on PATH,
// the GLSL is also compiled and the SPIR-V's Xfb execution mode and decorations checked. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "shader.h"
#include "xfb.h"
#include "../util/mx.h"

static uint8_t ctl[0x838];
static void ctl_set(uint32_t n, uint32_t stride, const uint8_t *slot, const uint8_t *comps) {
    memset(ctl, 0, sizeof ctl);
    memcpy(ctl + 0x6E8, &n, 4);
    memcpy(ctl + 0x6DC, &stride, 4);
    for (uint32_t i = 0; i < n; i++) ctl[0xDC + i] = slot[i], ctl[0x4DC + i] = comps[i], ctl[0x6EC + i] = 1;
}

// two xyz varyings (outputs 0 and 1) into buffer 0 at 24 bytes a vertex: words v0.xyz, v1.xyz
static void t_decode_two_vec3(void) {
    const uint8_t slot[] = {0x20, 0x21}, comps[] = {3, 3};
    ctl_set(2, 24, slot, comps);
    MaxwellXfb x;
    CHECK(nvn_xfb_decode(ctl, &x));
    EXPECT_EQ(x.stride[0], 24);
    EXPECT_EQ(x.count[0], 6);
    const uint8_t want[] = {0x20, 0x21, 0x22, 0x24, 0x25, 0x26};
    for (int i = 0; i < 6; i++) EXPECT_EQ(x.loc[0][i], want[i]);
    EXPECT_EQ(x.loc[0][6], MAXWELL_XFB_SKIP);
    for (int b = 1; b < 4; b++) { EXPECT_EQ(x.count[b], 0); EXPECT_EQ(x.stride[b], 0); }
}

// what isn't the seen layout captures nothing: no varyings, a builtin slot, 5 components, a flag of 2, past the stride
static void t_decode_refuses(void) {
    MaxwellXfb x;
    memset(ctl, 0, sizeof ctl);
    CHECK(!nvn_xfb_decode(ctl, &x));
    const uint8_t s1[] = {0x07}, c1[] = {4};
    ctl_set(1, 16, s1, c1);
    CHECK(!nvn_xfb_decode(ctl, &x));
    const uint8_t s2[] = {0x20}, c2[] = {5};
    ctl_set(1, 32, s2, c2);
    CHECK(!nvn_xfb_decode(ctl, &x));
    const uint8_t s3[] = {0x20}, c3[] = {4};
    ctl_set(1, 16, s3, c3);
    ctl[0x6EC] = 2;
    CHECK(!nvn_xfb_decode(ctl, &x));
    const uint8_t s4[] = {0x20, 0x21}, c4[] = {4, 4};
    ctl_set(2, 24, s4, c4);
    CHECK(!nvn_xfb_decode(ctl, &x));
    ctl_set(2, 32, s4, c4);
    CHECK(nvn_xfb_decode(ctl, &x) && x.count[0] == 8);
}

static uint8_t blob[4096];
// position (r0..r3), generic 0.xyz (r4..r6), generic 1.xyz (r8..r10)
static ShaderInfo *vs(const MaxwellXfb *x, bool flip) {
    const uint64_t code[] = {
        mx_mov32i(0, 0x3f800000u), mx_mov32i(1, 0x40000000u), mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u),
        mx_mov32i(4, 0x3e800000u), mx_mov32i(5, 0x3f000000u), mx_mov32i(6, 0x3f400000u),
        mx_mov32i(8, 0x40400000u), mx_mov32i(9, 0x40800000u), mx_mov32i(10, 0x40a00000u),
        mx_ast(0, 0x70, 4), mx_ast(4, 0x80, 3), mx_ast(8, 0x90, 3), mx_exit()};
    uint32_t sz = mx_stage_blob(blob, MX_VERTEX, code, (int)(sizeof code / sizeof code[0]), 0);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = 1;
    k.flip_y = flip;
    k.xfb = x != NULL;
    maxwell_xfb = x;
    ShaderInfo *si = maxwell_translate(blob, sz, STAGE_VERTEX, &k);
    maxwell_xfb = NULL;
    return si;
}

static void xfb_two_vec3(MaxwellXfb *x) {
    const uint8_t slot[] = {0x20, 0x21}, comps[] = {3, 3};
    ctl_set(2, 24, slot, comps);
    CHECK(nvn_xfb_decode(ctl, x));
}

// the capture outputs: one per run, flat uint at locations the shader doesn't use, stored before the y flip
static void t_translate_layout(void) {
    MaxwellXfb x;
    xfb_two_vec3(&x);
    ShaderInfo *si = vs(&x, true);
    CHECK(si && si->msl);
    EXPECT_EQ(si->xfb_mask, 1);
    const char *m = si->msl;
    CHECK(strstr(m, "layout(xfb_buffer = 0, xfb_stride = 24) out;"));
    CHECK(strstr(m, "layout(location = 31, xfb_buffer = 0, xfb_offset = 0) flat out uvec3 xfb0;"));
    CHECK(strstr(m, "layout(location = 30, xfb_buffer = 0, xfb_offset = 12) flat out uvec3 xfb1;"));
    const char *s0 = strstr(m, "xfb0 = floatBitsToUint(v0.xyz);"), *s1 = strstr(m, "xfb1 = floatBitsToUint(v1.xyz);");
    const char *fl = strstr(m, "gl_Position.y = -gl_Position.y;");
    CHECK(s0 && s1 && fl && s0 < fl && s1 < fl);
    maxwell_free(si);
}

// position and a gap: gl_Position.xyzw at 0, generic 0.w at 20 (word 4 skipped: left as it was)
static void t_translate_position_gap(void) {
    MaxwellXfb x;
    memset(&x, 0, sizeof x);
    memset(x.loc, MAXWELL_XFB_SKIP, sizeof x.loc);
    x.stride[0] = 24, x.count[0] = 6;
    const uint8_t w[] = {0x1C, 0x1D, 0x1E, 0x1F, MAXWELL_XFB_SKIP, 0x23};
    memcpy(x.loc[0], w, sizeof w);
    ShaderInfo *si = vs(&x, false);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "xfb_offset = 0) flat out uvec4 xfb0;") && strstr(si->msl, "xfb0 = floatBitsToUint(gl_Position.xyzw);"));
    CHECK(strstr(si->msl, "xfb_offset = 20) flat out uint xfb1;") && strstr(si->msl, "xfb1 = floatBitsToUint(v0.w);"));
    CHECK(!strstr(si->msl, "xfb2"));
    maxwell_free(si);
}

// no key.xfb: the text of before (no capture outputs)
static void t_translate_off(void) {
    ShaderInfo *a = vs(NULL, true);
    CHECK(a && a->msl && !strstr(a->msl, "xfb") && !a->xfb_mask);
    maxwell_free(a);
}

// the SPIR-V (glslangValidator + spirv-dis where installed): Xfb mode, XfbBuffer / XfbStride / Offset per output
static bool have(const char *tool) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "command -v %s > /dev/null 2>&1", tool);
    return system(cmd) == 0;
}
static void t_spirv_decorations(void) {
    if (!have("glslangValidator") || !have("spirv-dis")) { printf("  (no glslangValidator / spirv-dis: SPIR-V not checked)\n"); return; }
    MaxwellXfb x;
    xfb_two_vec3(&x);
    ShaderInfo *si = vs(&x, true);
    CHECK(si && si->msl);
    char dir[] = "/tmp/t_core_xfb.XXXXXX";
    CHECK(mkdtemp(dir));
    char src[96], spv[96], cmd[512];
    snprintf(src, sizeof src, "%s/vs.vert", dir);
    snprintf(spv, sizeof spv, "%s/vs.spv", dir);
    FILE *f = fopen(src, "w");
    CHECK(f);
    fputs(si->msl, f);
    fclose(f);
    snprintf(cmd, sizeof cmd, "glslangValidator -V --target-env vulkan1.2 -o %s %s > %s/log 2>&1", spv, src, dir);
    CHECKF(system(cmd) == 0, "glslangValidator failed (%s/log)", dir);
    snprintf(cmd, sizeof cmd, "spirv-dis %s", spv);
    FILE *p = popen(cmd, "r");
    CHECK(p);
    static char dis[1 << 20];
    size_t n = fread(dis, 1, sizeof dis - 1, p);
    dis[n] = 0;
    pclose(p);
    CHECK(strstr(dis, "OpCapability TransformFeedback"));
    CHECK(strstr(dis, "OpExecutionMode %main Xfb"));
    CHECK(strstr(dis, "OpDecorate %xfb0 XfbBuffer 0") && strstr(dis, "OpDecorate %xfb0 XfbStride 24") && strstr(dis, "OpDecorate %xfb0 Offset 0"));
    CHECK(strstr(dis, "OpDecorate %xfb1 XfbBuffer 0") && strstr(dis, "OpDecorate %xfb1 XfbStride 24") && strstr(dis, "OpDecorate %xfb1 Offset 12"));
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    CHECK(system(cmd) == 0);
    maxwell_free(si);
}

static const th_case cases[] = {
    TH_CASE(t_decode_two_vec3, "transform feedback"),
    TH_CASE(t_decode_refuses, "transform feedback"),
    TH_CASE(t_translate_layout, "transform feedback"),
    TH_CASE(t_translate_position_gap, "transform feedback"),
    TH_CASE(t_translate_off, "transform feedback"),
    TH_CASE(t_spirv_decorations, "transform feedback"),
};
TH_MAIN(cases)
