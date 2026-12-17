// tests/core/t_core_velocity.c: the velocity variant (ShaderKey.velocity) on hand-encoded programs (tests/util/mx.h): the previous run over last frame's blocks (pcb<k>, promoted
// words too), the two clip-position varyings before the jitter and the depth remap, the zero-motion form for a
// program with side effects, the fragment output; the text without the key is the text of before. Where
// glslangValidator is on PATH, both stages compile. The jitter and convention maths (temporal_math.h) against hand
// values. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "shader.h"
#include "temporal_math.h"
#include "../util/mx.h"

// FMUL Rd, Ra, c[bank][off] (0x4c68: the constant-buffer form)
static uint64_t mx_fmul_c(int d, int a, int bank, uint32_t off) {
    return 0x4c68000000000000ull | (uint64_t)bank << 34 | (uint64_t)(off / 4) << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}

static uint8_t blob[4096];
// position = (c3[0] * 1, c3[4] * 1, 0, c3[12] * 1): reads a game block; with stg a storage store (a side effect)
static ShaderInfo *vs(int velocity, bool flip, bool stg) {
    uint64_t code[16];
    int n = 0;
    code[n++] = mx_mov32i(4, 0x3f800000u);
    code[n++] = mx_fmul_c(0, 4, 3, 0);
    code[n++] = mx_fmul_c(1, 4, 3, 4);
    code[n++] = mx_mov32i(2, 0);
    code[n++] = mx_fmul_c(3, 4, 3, 12);
    if (stg) code[n++] = mx_stg32(4, 2, 0);
    code[n++] = mx_ast(0, 0x70, 4);
    code[n++] = mx_exit();
    uint32_t sz = mx_stage_blob(blob, MX_VERTEX, code, n, 0);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = 1;
    k.flip_y = flip;
    k.depth_minus_one = 1;
    k.velocity = (uint8_t)velocity;
    return maxwell_translate(blob, sz, STAGE_VERTEX, &k);
}
// colour 0 = (1, 0.5, 0.25, 0.75)
static ShaderInfo *fs(int velocity) {
    const uint64_t code[] = {mx_mov32i(0, 0x3f800000u), mx_mov32i(1, 0x3f000000u), mx_mov32i(2, 0x3e800000u),
                             mx_mov32i(3, 0x3f400000u), mx_exit()};
    uint32_t sz = mx_stage_blob(blob, MX_FRAGMENT, code, (int)(sizeof code / sizeof code[0]), 0xF);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = 1;
    k.velocity = (uint8_t)velocity;
    return maxwell_translate(blob, sz, STAGE_FRAGMENT, &k);
}

static void t_vs_off(void) {
    ShaderInfo *a = vs(0, true, false);
    CHECK(a && a->msl);
    CHECK(!strstr(a->msl, "nh_") && !strstr(a->msl, "pcb") && !a->vel);
    maxwell_free(a);
}

static void t_vs_prev_run(void) {
    ShaderInfo *si = vs(1, true, false);
    CHECKF(si && si->msl, "%s", si ? si->error : "null");
    const char *m = si->msl;
    EXPECT_EQ(si->vel, 1);
    CHECK(strstr(m, "uniform PCB3 { uvec4 pcb3["));
    CHECK(strstr(m, "binding = 123) uniform PCB3"));
    CHECK(strstr(m, "layout(location = 28) out vec4 nh_c;") && strstr(m, "layout(location = 29) out vec4 nh_p;"));
    CHECK(strstr(m, "binding = 25) uniform NhT { vec4 nh_jit; };"));
    const char *fn = strstr(m, "void nh_prev_run() {"), *mn = strstr(m, "void main() {");
    CHECK(fn && mn && fn < mn);
    // the previous run reads pcb3 only; main reads cb3 only
    char *prev = strndup(fn, (size_t)(mn - fn));
    CHECK(strstr(prev, "pcb3[") && !strstr(prev, " cb3[") && !strstr(prev, "(cb3["));
    CHECK(strstr(mn, "cb3[") && !strstr(mn, "pcb3["));
    free(prev);
    // order in main: the previous run first, the flips, the varyings, the jitter, then the depth remap
    const char *call = strstr(mn, "nh_prev_run();"), *flip = strstr(mn, "gl_Position.y = -gl_Position.y;");
    const char *pflip = strstr(mn, "nh_pp.y = -nh_pp.y;"), *vc = strstr(mn, "nh_c = vec4(gl_Position.xyw, nh_jit.z);");
    const char *vp = strstr(mn, "nh_p = vec4(nh_pp.xyw, nh_jit.w);"), *jit = strstr(mn, "gl_Position.xy += nh_jit.xy * gl_Position.w;");
    const char *dep = strstr(mn, "gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5f;");
    CHECK(call && flip && pflip && vc && vp && jit && dep);
    CHECK(call < flip && flip < vc && pflip < vc && vc < vp && vp < jit && jit < dep);
    maxwell_free(si);
}

static void t_vs_side_effects_zero(void) {
    ShaderInfo *si = vs(1, false, true);
    CHECKF(si && si->msl, "%s", si ? si->error : "null");
    EXPECT_EQ(si->vel, 2);
    CHECK(!strstr(si->msl, "nh_prev_run") && !strstr(si->msl, "pcb"));
    CHECK(strstr(si->msl, "nh_c = vec4(gl_Position.xyw, 0.25f);") && strstr(si->msl, "nh_p = vec4(gl_Position.xyw, 0.0f);"));
    maxwell_free(si);
}

static void t_fs(void) {
    ShaderInfo *a = fs(0);
    CHECK(a && a->msl && !strstr(a->msl, "nh_") && !a->vel);
    maxwell_free(a);
    ShaderInfo *si = fs(2);
    CHECKF(si && si->msl, "%s", si ? si->error : "null");
    EXPECT_EQ(si->vel, 1);
    CHECK(strstr(si->msl, "layout(location = 1) out vec4 nh_mv;"));
    CHECK(strstr(si->msl, "nh_mv = vec4((nh_p.xy / nh_p.z - nh_c.xy / nh_c.z) * vec2(0.5f, 0.5f * nh_p.w), clamp(c0.a, 0.0f, 1.0f), nh_c.w);"));
    maxwell_free(si);
}

static bool have(const char *tool) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "command -v %s > /dev/null 2>&1", tool);
    return system(cmd) == 0;
}
static void compiles(const char *glsl, const char *ext) {
    char dir[] = "/tmp/t_core_velocity.XXXXXX";
    CHECK(mkdtemp(dir));
    char src[96], cmd[512];
    snprintf(src, sizeof src, "%s/s.%s", dir, ext);
    FILE *f = fopen(src, "w");
    CHECK(f);
    fputs(glsl, f);
    fclose(f);
    snprintf(cmd, sizeof cmd, "glslangValidator -V --target-env vulkan1.2 -o %s/s.spv %s > %s/log 2>&1", dir, src, dir);
    CHECKF(system(cmd) == 0, "glslangValidator failed (%s/log)", dir);
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    CHECK(system(cmd) == 0);
}
static void t_glsl_compiles(void) {
    if (!have("glslangValidator")) { printf("  (no glslangValidator: GLSL not compiled)\n"); return; }
    ShaderInfo *a = vs(1, true, false), *b = vs(1, false, true), *c = fs(2);
    CHECK(a && a->msl && b && b->msl && c && c->msl);
    compiles(a->msl, "vert");
    compiles(b->msl, "vert");
    compiles(c->msl, "frag");
    maxwell_free(a); maxwell_free(b); maxwell_free(c);
}

static bool near(float a, float b) { return fabsf(a - b) < 1e-6f; }
static void t_jitter_math(void) {
    // Halton(2) 1/2, 1/4, 3/4, 1/8; Halton(3) 1/3, 2/3, 1/9
    CHECK(near(gfxhost__halton(1, 2), 0.5f) && near(gfxhost__halton(2, 2), 0.25f) && near(gfxhost__halton(3, 2), 0.75f) &&
          near(gfxhost__halton(4, 2), 0.125f));
    CHECK(near(gfxhost__halton(1, 3), 1.0f / 3) && near(gfxhost__halton(2, 3), 2.0f / 3) && near(gfxhost__halton(3, 3), 1.0f / 9));
    EXPECT_EQ(gfxhost__jitter_phases(1920, 1920), 8);
    EXPECT_EQ(gfxhost__jitter_phases(1280, 1920), 18);   // (8 * 1.5^2)
    EXPECT_EQ(gfxhost__jitter_phases(960, 1920), 32);
    float jx, jy, c[2];
    gfxhost__jitter_px(0, 8, &jx, &jy);   // phase 1
    CHECK(near(jx, 0.0f) && near(jy, 1.0f / 3 - 0.5f));
    gfxhost__jitter_px(8, 8, &jx, &jy);   // wraps to phase 1
    CHECK(near(jx, 0.0f));
    for (uint64_t f = 0; f < 64; f++) { gfxhost__jitter_px(f, 16, &jx, &jy); CHECK(jx >= -0.5f && jx < 0.5f && jy >= -0.5f && jy < 0.5f); }
    gfxhost__jitter_clip(0.25f, -0.5f, 1280, 720, 1.0f, c);    // +x right, +y down; clip y down the rows (ysign +1)
    CHECK(near(c[0], 0.5f / 1280) && near(c[1], -1.0f / 720));
    gfxhost__jitter_clip(0.25f, -0.5f, 1280, 720, -1.0f, c);   // negative-height viewport: clip y up (ASR's -2 jy / h)
    CHECK(near(c[0], 0.5f / 1280) && near(c[1], 1.0f / 720));
}
// a quad that moved 16 pixels right and 8 down since last frame (1280 x 720): the vector points back, UV units,
// and a backend scale of the render size gives pixels
static void t_mv_convention(void) {
    float w = 2.0f;   // (perspective: the divide cancels)
    float cur[3] = {0.25f * w, 0.1f * w, w};
    float prev[3] = {(0.25f - 32.0f / 1280) * w, (0.1f - 16.0f / 720) * w, w};   // clip y down the rows (ysign +1)
    float mv[2], s[2];
    gfxhost__mv_from_clip(cur, prev, 1.0f, mv);
    CHECK(near(mv[0], -16.0f / 1280) && near(mv[1], -8.0f / 720));
    float prev_up[3] = {prev[0], (0.1f + 16.0f / 720) * w, w};   // set_viewport's negative height: 8 px down = clip y lower
    gfxhost__mv_from_clip(cur, prev_up, -1.0f, mv);
    CHECK(near(mv[0], -16.0f / 1280) && near(mv[1], -8.0f / 720));
    gfxhost__mv_backend_scale(1280, 720, s);
    CHECK(fabsf(mv[0] * s[0] + 16.0f) < 1e-3f && fabsf(mv[1] * s[1] + 8.0f) < 1e-3f);
    float same[3] = {cur[0], cur[1], cur[2]};
    gfxhost__mv_from_clip(cur, same, -1.0f, mv);
    CHECK(near(mv[0], 0) && near(mv[1], 0));
}

static const th_case cases[] = {
    TH_CASE(t_vs_off, "velocity"),
    TH_CASE(t_vs_prev_run, "velocity"),
    TH_CASE(t_vs_side_effects_zero, "velocity"),
    TH_CASE(t_fs, "velocity"),
    TH_CASE(t_glsl_compiles, "velocity"),
    TH_CASE(t_jitter_math, "velocity"),
    TH_CASE(t_mv_convention, "velocity"),
};
TH_MAIN(cases)
