// tests/core/t_core_rt.c: ray-tracing hooks P1 (gfxhost_rt.h; research/rt-hooks-design-20261201.md): the vertex
// shader's capture variant (ShaderKey.rt_cap) on a hand-encoded program (tests/util/mx.h) - the positions buffer, the
// per-draw slot block, the store after the depth remap, nothing without the key -; the probe cache line and the scene
// table's line forms (rt.c); the public calls' argument checks and the hidden rows without a device. Where
// glslangValidator is on PATH, the variant compiles. No GPU, no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shader.h"
#include "rt.h"
#include "../util/mx.h"

static uint8_t blob[4096];
// position = (1, 1, 0, 1), with the key's depth remap
static ShaderInfo *vs(int rt_cap, int velocity) {
    uint64_t code[8];
    int n = 0;
    code[n++] = mx_mov32i(0, 0x3f800000u);
    code[n++] = mx_mov32i(1, 0x3f800000u);
    code[n++] = mx_mov32i(2, 0);
    code[n++] = mx_mov32i(3, 0x3f800000u);
    code[n++] = mx_ast(0, 0x70, 4);
    code[n++] = mx_exit();
    uint32_t sz = mx_stage_blob(blob, MX_VERTEX, code, n, 0);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = 1;
    k.flip_y = 1;
    k.depth_minus_one = 1;
    k.rt_cap = (uint8_t)rt_cap;
    k.velocity = (uint8_t)velocity;
    return maxwell_translate(blob, sz, STAGE_VERTEX, &k);
}

static void t_vs_off(void) {
    ShaderInfo *a = vs(0, 0);
    CHECK(a && a->msl);
    CHECK(!strstr(a->msl, "nh_rc") && !strstr(a->msl, "NhRtD"));
    maxwell_free(a);
}

static void t_vs_capture(void) {
    ShaderInfo *a = vs(1, 0);
    CHECKF(a && a->msl, "%s", a ? a->error : "null");
    CHECK(strstr(a->msl, "layout(std430, set = 0, binding = 26) writeonly buffer NhRtCap { vec4 nh_rc[]; };"));
    CHECK(strstr(a->msl, "layout(std140, set = 0, binding = 27) uniform NhRtD { ivec4 nh_rd; };"));
    const char *remap = strstr(a->msl, "gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5f;");
    const char *store = strstr(a->msl, "nh_rc[clamp(i_, 0, nh_rd.w)] = q_;");
    CHECK(remap && store && store > remap);   // (the final position: after the remap, as the depth buffer holds it)
    CHECK(strstr(a->msl, "vec4 q_ = gl_Position.xywz;"));
    CHECK(strstr(a->msl, "int i_ = nh_rd.x + gl_VertexIndex + (gl_InstanceIndex - nh_rd.z) * nh_rd.y;"));
    maxwell_free(a);
    ShaderInfo *b = vs(1, 1);   // with the velocity variant too: both
    CHECK(b && b->msl && strstr(b->msl, "nh_rc[") && strstr(b->msl, "nh_c ="));
    maxwell_free(b);
}

static bool have(const char *tool) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "command -v %s > /dev/null 2>&1", tool);
    return system(cmd) == 0;
}
static void t_glsl_compiles(void) {
    if (!have("glslangValidator")) { printf("  (no glslangValidator: GLSL not compiled)\n"); return; }
    ShaderInfo *a = vs(1, 0);
    CHECK(a && a->msl);
    char dir[] = "/tmp/t_core_rt.XXXXXX";
    CHECK(mkdtemp(dir));
    char src[96], cmd[512];
    snprintf(src, sizeof src, "%s/s.vert", dir);
    FILE *f = fopen(src, "w");
    CHECK(f);
    fputs(a->msl, f);
    fclose(f);
    snprintf(cmd, sizeof cmd, "glslangValidator -V --target-env vulkan1.2 -o %s/s.spv %s > %s/log 2>&1", dir, src, dir);
    CHECKF(system(cmd) == 0, "glslangValidator failed (%s/log)", dir);
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    CHECK(system(cmd) == 0);
    maxwell_free(a);
}

static void t_probe_line(void) {
    float m = -1;
    CHECK(gfxhost__rt_probe_line("1002 743f 6802007 1234.5\n", 0x1002, 0x743f, 0x6802007, &m) && m > 1234 && m < 1235);
    CHECK(!gfxhost__rt_probe_line("1002 743f 6802006 1234.5\n", 0x1002, 0x743f, 0x6802007, &m));   // (another driver)
    CHECK(!gfxhost__rt_probe_line("1002 743f\n", 0x1002, 0x743f, 0x6802007, &m));
    CHECK(!gfxhost__rt_probe_line("1002 743f 6802007 nan\n", 0x1002, 0x743f, 0x6802007, &m));
}

static void t_scene_lines(void) {
    CHECK(gfxhost__rt_scene_line("unit 0.01"));
    CHECK(!gfxhost__rt_scene_line("unit 0"));
    CHECK(gfxhost__rt_scene_line("camera vs 3 0 112 row"));
    CHECK(!gfxhost__rt_scene_line("camera gs 3 0 112 row"));
    CHECK(!gfxhost__rt_scene_line("camera vs 31 0 112 row"));
    CHECK(!gfxhost__rt_scene_line("camera vs 3 0 112"));
    CHECK(gfxhost__rt_scene_line("gbuffer normal 3 rgba8"));
    CHECK(!gfxhost__rt_scene_line("sun 1 2 3"));
    EXPECT_EQ(gfxhost_rt_set_scene(NULL, "# a comment\nunit 1\ncamera fs 2 0 64 col\nbogus\n"), 2u);
}

static void t_calls(void) {
    GfxhostRtCaps c = {.size = sizeof c};
    EXPECT_EQ(gfxhost_rt_caps(NULL, &c), 0u);
    EXPECT_EQ(c.level, GFXHOST_RT_NONE);   // (no device here)
    EXPECT_EQ(c.active, 0u);
    EXPECT_EQ(gfxhost_rt_caps(NULL, NULL), GFXHOST_E_INVALID);
    GfxhostMenuRow rows[2];
    EXPECT_EQ(gfxhost_rt_rows(NULL, rows, 2), 0u);   // (hidden: level NONE)
    gfxhost__rt_set_caps(GFXHOST_RT_SLOW, 50, false);
    EXPECT_EQ(gfxhost_rt_rows(NULL, rows, 2), 0u);   // (hidden: too slow)
    CHECK(!gfxhost__rt_offered());
    gfxhost__rt_set_caps(GFXHOST_RT_OK, 2000, false);
    EXPECT_EQ(gfxhost_rt_rows(NULL, rows, 2), 1u);
    CHECK(gfxhost__rt_offered());
    CHECK(rows[0].type == GFXHOST_MENU_TOGGLE && (rows[0].flags & GFXHOST_MENU_RESTART) && !strcmp(rows[0].label, "Ray tracing"));
    EXPECT_EQ(rows[0].get(NULL, 0), 0);   // (off by default)
    GfxhostRtParams p = {.size = sizeof p};
    EXPECT_EQ(gfxhost_rt_get(NULL, &p), 0u);
    EXPECT_EQ(p.enabled, 0u);
    p.enabled = 1, p.view = 2;
    EXPECT_EQ(gfxhost_rt_set(NULL, &p), 0u);
    EXPECT_EQ(gfxhost__rt_mode(), 1);
    EXPECT_EQ(gfxhost__rt_view(), 2);
    p.enabled = 0, p.view = 0;
    gfxhost_rt_set(NULL, &p);
    EXPECT_EQ(gfxhost__rt_mode(), 0);
    gfxhost__rt_set_caps(GFXHOST_RT_NONE, 0, false);
    GfxhostRtStats s = {.size = sizeof s};
    EXPECT_EQ(gfxhost_rt_stats(NULL, &s), 0u);
    EXPECT_EQ(s.meshes, 0u);
    EXPECT_EQ(gfxhost__rt_mem_mb(), 256u);
}

static const th_case cases[] = {
    TH_CASE(t_vs_off, "rt"),
    TH_CASE(t_vs_capture, "rt"),
    TH_CASE(t_glsl_compiles, "rt"),
    TH_CASE(t_probe_line, "rt"),
    TH_CASE(t_scene_lines, "rt"),
    TH_CASE(t_calls, "rt"),
};
TH_MAIN(cases)
