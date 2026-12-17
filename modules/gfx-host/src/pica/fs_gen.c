// SPDX-License-Identifier: MIT
// gfx-host PICA200 fragment stages (pica-vk, G3): the Draw uniform words, the lookup tables, the fragment
// specialization constants, the depth / blend / stencil reading and the shader texts. No Vulkan here.
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs (the uniform words and pipeline key), lighting.rs,
// proctex.rs, fog.rs, blend.rs (MIT, (c) 2026 fearkov), re-implemented in C. PROVENANCE row "pica".
#include <math.h>
#include <string.h>

#include "fs.h"
#include "shaders/raster_frag.h"

static float f_bits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t bits_f(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// ---- depth -------------------------------------------------------------------------------------------------------
void pica_fs_depth_map(const uint32_t *regs, pica_depth_map *o)
{
    o->scale = pica_f24(regs[PICA_REG_DEPTH_RANGE]);
    o->offset = pica_f24(regs[PICA_REG_DEPTH_NEAR]);
    o->w_buffer = (regs[PICA_REG_DEPTHMAP_ENABLE] & 1) == 0;
}

void pica_fs_state_read(const uint32_t *r, int has_depth, int has_stencil, pica_fs_state *o)
{
    memset(o, 0, sizeof *o);
    uint32_t mask = r[PICA_REG_DEPTH_COLOR_MASK];
    o->color_mask = r[PICA_REG_COLOR_BUFFER_WRITE] ? (mask >> 8) & 0xF : 0;
    o->writable = r[PICA_REG_DEPTH_STENCIL_WRITE] != 0;
    int test = mask & 1, write = o->writable && (mask & (1u << 12));
    o->stencil_test = has_depth && has_stencil && (r[PICA_REG_STENCIL_TEST] & 1);
    // with the test off the PICA still writes depth, which Vulkan only does while testing: test "always"
    o->depth_func = test ? (uint8_t)((mask >> 4) & 7) : 1;
    o->depth_test = has_depth && (test || write);
    o->depth_write = has_depth && write;
    o->uses_depth = has_depth && (write || (test && o->depth_func != 1) || o->stencil_test);
    if (r[PICA_REG_COLOR_OPERATION] & 0x100) {
        uint32_t f = r[PICA_REG_BLEND_FUNC] & 0xFFFF0707u;
        // adding one of the fragment to none of the pixel is no blending: off
        o->blend = f != 0x01010000u;
        o->blend_func = f;
        o->logic_op = 3;
    } else {
        o->logic_op = (uint8_t)(r[PICA_REG_LOGIC_OP] & 0xF);
    }
    uint32_t cull = r[PICA_REG_FACE_CULLING] & 3;
    o->cull = cull == 1 ? 1 : cull ? 2 : 0;
    pica_depth_map dm;
    pica_fs_depth_map(r, &dm);
    float a = dm.offset, b = dm.offset - dm.scale;
    int uses_values = o->depth_write || (o->depth_test && o->depth_func != 1);
    if (dm.w_buffer) {
        o->writes_depth = uses_values;
        o->depth_min = 0.0f, o->depth_max = 1.0f;
    } else if (a >= 0.0f && a <= 1.0f && b >= 0.0f && b <= 1.0f) {
        // the depth map goes through the viewport where it fits; the GPU then skips what is hidden before shading
        o->depth_min = a, o->depth_max = b;
    } else {
        o->writes_depth = uses_values;
        o->depth_min = 0.0f, o->depth_max = 1.0f;
    }
}

uint32_t pica_fs_vk_logic_op(uint32_t op)
{
    // PICA: clear and andrev copy set copyinv noop invert nand or nor xor equiv andinv orrev orinv
    static const uint8_t vk[16] = {0, 1, 2, 3, 15, 12, 5, 10, 14, 7, 8, 6, 9, 4, 11, 13};
    return vk[op & 15];
}

// ---- lighting ----------------------------------------------------------------------------------------------------
enum { L_DIST0 = 0, L_DIST1 = 1, L_FRESNEL = 3, L_REFLECT_BLUE = 4, L_REFLECT_GREEN = 5, L_REFLECT_RED = 6,
       L_SPOT = 8 };

// a PICA float with the given mantissa and exponent widths, a zero exponent being the smallest one, not denormal
static float pica_float(uint32_t bits, uint32_t man, uint32_t exp)
{
    uint32_t width = man + exp + 1;
    uint32_t sign = ((bits >> (man + exp)) & 1) << 31;
    if ((bits & ((1u << (width - 1)) - 1)) == 0)
        return f_bits(sign);
    uint32_t biased = (bits >> man) & ((1u << exp) - 1);
    biased = biased == (1u << exp) - 1 ? 255 : biased + 128 - (1u << (exp - 1));
    return f_bits(sign | ((bits & ((1u << man) - 1)) << (23 - man)) | (biased << 23));
}

// a light colour: three 10-bit fields where 255 stands for one
static void light_color(uint32_t v, float o[3])
{
    o[0] = (float)((v >> 20) & 0x3FF) / 255.0f;
    o[1] = (float)((v >> 10) & 0x3FF) / 255.0f;
    o[2] = (float)(v & 0x3FF) / 255.0f;
}

// a spotlight direction component, signed 1.11 fixed point
static float fixed111(uint32_t v) { return (float)((int32_t)((v & 0x1FFF) << 19) >> 19) / 2047.0f; }

static int lut_supported(uint32_t config, int table)
{
    switch (table) {
    case L_DIST0: return config != 1;
    case L_DIST1: return !(config == 0 || config == 1 || config == 5);
    case L_SPOT: return !(config == 2 || config == 3);
    case L_FRESNEL: return !(config == 0 || config == 2 || config == 4);
    case L_REFLECT_RED: return config != 3;
    default: return config == 4 || config == 5 || config == 8;
    }
}

typedef struct lut_read { int on; uint32_t input, absolute; float scale; } lut_read;

static lut_read lut_field(const uint32_t *r, uint32_t field)
{
    static const float scales[8] = {1.0f, 2.0f, 4.0f, 8.0f, 0.0f, 0.0f, 0.25f, 0.5f};
    lut_read l = {1, (r[PICA_REG_LUT_INPUT] >> (field * 4)) & 7, ((r[PICA_REG_LUT_ABSOLUTE] >> (field * 4 + 1)) & 1) == 0,
                  scales[(r[PICA_REG_LUT_SCALE] >> (field * 4)) & 7]};
    return l;
}

static int lighting_on(const uint32_t *r)
{
    return (r[PICA_REG_LIGHTING_ENABLE] & 1) && !(r[PICA_REG_LIGHTING_DISABLE] & 1);
}

// the lighting part of the uniform words (328 of them) and, for the specialised pipelines, its shape
static void lighting_pack(const uint32_t *r, uint32_t *w, uint32_t shape[2])
{
    uint32_t c0 = r[PICA_REG_LIGHT_CONFIG0], c1 = r[PICA_REG_LIGHT_CONFIG1], config = (c0 >> 4) & 0xF;
    // the seven tables in the uniforms' order: distribution 0, 1, fresnel, reflection red, green, blue, spotlight
    static const int ids[6] = {L_DIST0, L_DIST1, L_FRESNEL, L_REFLECT_RED, L_REFLECT_GREEN, L_REFLECT_BLUE};
    static const uint32_t disabled[6] = {16, 17, 19, 20, 21, 22}, fields[6] = {0, 1, 3, 6, 5, 4};
    lut_read t[7];
    for (int i = 0; i < 6; i++) {
        t[i] = lut_field(r, fields[i]);
        t[i].on = !(c1 & (1u << disabled[i])) && lut_supported(config, ids[i]);
    }
    t[6] = lut_field(r, 2);
    uint32_t count = (r[PICA_REG_LIGHT_COUNT] & 7) + 1;
    int any_geo = 0, any_spot = 0;
    uint32_t lw[8][36];
    memset(lw, 0, sizeof lw);
    for (uint32_t s = 0; s < count; s++) {
        uint32_t n = (r[PICA_REG_LIGHT_SLOTS] >> (s * 4)) & 7;
        const uint32_t *b = r + PICA_REG_LIGHTS + n * 0x10;
        float v[7][3];
        light_color(b[0], v[0]);
        light_color(b[1], v[1]);
        light_color(b[2], v[2]);
        light_color(b[3], v[3]);
        v[4][0] = pica_float(b[4] & 0xFFFF, 10, 5);
        v[4][1] = pica_float((b[4] >> 16) & 0xFFFF, 10, 5);
        v[4][2] = pica_float(b[5] & 0xFFFF, 10, 5);
        float len = sqrtf(v[4][0] * v[4][0] + v[4][1] * v[4][1] + v[4][2] * v[4][2]);
        for (int k = 0; k < 3; k++)
            v[5][k] = len > 0.0f ? v[4][k] / len : v[4][k];
        v[6][0] = fixed111(b[6]);
        v[6][1] = fixed111(b[6] >> 16);
        v[6][2] = fixed111(b[7]);
        for (int k = 0; k < 7; k++)
            for (int c = 0; c < 3; c++)
                lw[s][k * 4 + c] = bits_f(v[k][c]);
        int dist = !(c1 & (1u << (24 + n))), spot = !(c1 & (1u << (8 + n))) && lut_supported(config, L_SPOT);
        int shadowed = !(c1 & (1u << n));
        if (dist) {
            lw[s][28] = bits_f(pica_float(b[10] & 0xFFFFF, 12, 7));
            lw[s][29] = bits_f(pica_float(b[11] & 0xFFFFF, 12, 7));
        }
        uint32_t fl = b[9];
        lw[s][32] = (fl & 1) | (fl & 2) | (fl & 4) | (fl & 8) | (uint32_t)dist << 4 | (uint32_t)spot << 5 |
                    (uint32_t)shadowed << 6;
        lw[s][33] = n;
        any_geo |= (fl & 12) != 0;
        any_spot |= spot;
    }
    int half_in = 0, view_in = 0;
    for (int i = 0; i < 7; i++) {
        if (i < 6 ? !t[i].on : !any_spot)
            continue;
        uint32_t in = t[i].input;
        half_in |= in == 0 || in == 1 || (in == 5 && config == 8);
        view_in |= in == 1 || in == 2;
    }
    int needs_half = any_geo || half_in, needs_view = needs_half || view_in;
    uint32_t bump_mode = (c0 >> 28) & 3, bump = 0;
    if (bump_mode == 1)
        bump = 1 | ((c0 >> 22) & 3) << 4 | (uint32_t)!(c0 & (1u << 30)) << 8;
    else if (bump_mode == 2)
        bump = 2 | ((c0 >> 22) & 3) << 4;
    else
        bump_mode = 0;
    uint32_t shadow = 0;
    if (c0 & 1)
        shadow = 1 | ((c0 >> 24) & 3) << 4 | ((c0 >> 18) & 1) << 8 | ((c0 >> 16) & 1) << 9 | ((c0 >> 17) & 1) << 10 |
                 ((c0 >> 19) & 1) << 11;
    int fp = (c0 >> 2) & 1, fs = (c0 >> 3) & 1, clamp_hl = (c0 >> 27) & 1;
    uint32_t *o = w;
    o[0] = config, o[1] = count, o[2] = bump, o[3] = shadow;
    o[4] = (uint32_t)fp, o[5] = (uint32_t)fs, o[6] = (uint32_t)clamp_hl,
    o[7] = (uint32_t)needs_half | (uint32_t)needs_view << 1;
    o += 8;
    uint32_t read = 0, absolute = 0, inputs = 0;
    for (int i = 0; i < 7; i++, o += 4) {
        if (!t[i].on) {
            o[0] = o[1] = o[2] = o[3] = 0;
            continue;
        }
        o[0] = 1, o[1] = t[i].input, o[2] = t[i].absolute, o[3] = bits_f(t[i].scale);
        read |= 1u << i, absolute |= t[i].absolute << i, inputs |= (t[i].input & 7) << (3 * i);
    }
    float ga[3];
    light_color(r[PICA_REG_GLOBAL_AMBIENT], ga);
    o[0] = bits_f(ga[0]), o[1] = bits_f(ga[1]), o[2] = bits_f(ga[2]), o[3] = 0;
    o += 4;
    memcpy(o, lw, sizeof lw);
    shape[0] = 1 | (count & 0xF) << 1 | read << 5 | absolute << 12 | (config & 0xF) << 19 |
               (uint32_t)needs_half << 23 | (uint32_t)needs_view << 24 | bump_mode << 25 | (c0 & 1) << 27 |
               (uint32_t)fp << 28 | (uint32_t)fs << 29 | (uint32_t)clamp_hl << 30;
    shape[1] = inputs;
}

// ---- uniforms and constants ------------------------------------------------------------------------------------
static const uint32_t k_stage[6] = {PICA_REG_TEV0, PICA_REG_TEV1, PICA_REG_TEV2, PICA_REG_TEV3, PICA_REG_TEV4,
                                    PICA_REG_TEV5};
static const uint32_t k_unit[3] = {PICA_REG_TEX_UNIT0, PICA_REG_TEX_UNIT1, PICA_REG_TEX_UNIT2};

static uint32_t texture_config(const uint32_t *r, uint32_t enabled)
{
    return (r[PICA_REG_TEXTURE_CONFIG] & ~7u) | (enabled & 7);
}

void pica_fs_ubo(const gfxhost_pica *p, const uint32_t *r, uint32_t enabled, uint32_t out[PICA_FS_UBO_WORDS])
{
    (void)p;
    memset(out, 0, PICA_FS_UBO_WORDS * 4);
    uint32_t *w = out;
    for (int s = 0; s < 6; s++, w += 8)
        for (int k = 0; k < 5; k++)
            w[k] = r[k_stage[s] + k];
    w[0] = r[PICA_REG_TEV_UPDATE], w[1] = r[PICA_REG_TEV_BUFFER_COLOR], w[2] = r[PICA_REG_ALPHA_TEST],
    w[3] = texture_config(r, enabled);
    w += 4;
    for (int u = 0; u < 3; u++, w += 4)
        w[0] = r[k_unit[u] + 2], w[1] = r[k_unit[u]];
    pica_depth_map dm;
    pica_fs_depth_map(r, &dm);
    int lit = lighting_on(r);
    // x: 1 a w-buffer, 2 depth from the fragment's z (every draw here is shaded on the GPU's side)
    w[0] = (uint32_t)dm.w_buffer | 2u, w[1] = (uint32_t)lit, w[2] = bits_f(dm.scale), w[3] = bits_f(dm.offset);
    w += 4;
    uint32_t shape[2];
    if (lit)
        lighting_pack(r, w, shape);
    w += 328;
    for (int k = 0; k < 6; k++)
        w[k] = r[PICA_REG_PROCTEX_CONFIG + k];
    w += 8;
    w[0] = r[PICA_REG_FOG_COLOR];
}

void pica_fs_constants(const uint32_t *r, uint32_t enabled, int writes_depth, uint32_t f[PICA_FS_CONSTANTS])
{
    memset(f, 0, PICA_FS_CONSTANTS * 4);
    for (int i = 0; i < 6; i++) {
        uint32_t b = k_stage[i];
        f[i] = r[b] & 0x0FFF0FFFu;
        f[6 + i] = r[b + 1] & 0x00777FFFu;
        f[12 + i] = r[b + 2] & 0x000F000Fu;
        f[18 + i] = r[b + 4] & 0x00030003u;
    }
    f[24] = r[PICA_REG_TEV_UPDATE] & 0xFF00u;
    f[25] = texture_config(r, enabled) & 0x2707u;
    f[26] = (uint32_t)lighting_on(r);
    if (f[26]) {
        uint32_t scratch[328], shape[2];
        lighting_pack(r, scratch, shape);
        f[30] = shape[0], f[31] = shape[1];
    }
    f[27] = r[PICA_REG_ALPHA_TEST] & 0x71u;
    pica_depth_map dm;
    pica_fs_depth_map(r, &dm);
    f[28] = (uint32_t)dm.w_buffer | 2u | (writes_depth ? PICA_FS_WRITES_DEPTH : 0);
}

void pica_fs_generic(const uint32_t in[PICA_FS_CONSTANTS], uint32_t out[PICA_FS_CONSTANTS])
{
    memset(out, 0, PICA_FS_CONSTANTS * 4);
    out[PICA_FS_DYNAMIC] = 1;
    out[25] = in[25] & 0x400;
    out[26] = in[26];
    out[28] = in[28] & PICA_FS_WRITES_DEPTH;
}

// ---- tables ------------------------------------------------------------------------------------------------------
void pica_fs_tables(const gfxhost_pica *p, float *o)
{
    // lighting: a 0.12 value and the step to the next entry, an 11-bit magnitude with the sign at bit 23
    for (int t = 0; t < PICA_LIGHT_TABLES; t++)
        for (int e = 0; e < 256; e++, o += 2) {
            uint32_t v = p->light[t][e];
            float step = (float)((v >> 12) & 0x7FF) / 2047.0f;
            o[0] = (float)(v & 0xFFF) / 4095.0f;
            o[1] = (v & (1u << 23)) ? -step : step;
        }
    // proctex noise (table 0), colour map (2), alpha map (3): 0.12 value, 12-bit signed step
    static const int maps[3] = {0, 2, 3};
    for (int m = 0; m < 3; m++)
        for (int e = 0; e < 128; e++, o += 2) {
            uint32_t v = p->proctex[maps[m]][e];
            o[0] = (float)(v & 0xFFF) / 4095.0f;
            o[1] = (float)((int32_t)(((v >> 12) & 0xFFF) << 20) >> 20) / 4095.0f;
        }
    // proctex colours (table 4): a byte a channel; their steps (table 5): halved, signed bytes
    for (int e = 0; e < 256; e++, o += 4)
        for (int c = 0; c < 4; c++)
            o[c] = (float)((p->proctex[4][e] >> (8 * c)) & 0xFF);
    for (int e = 0; e < 256; e++, o += 4)
        for (int c = 0; c < 4; c++)
            o[c] = (float)(int8_t)((p->proctex[5][e] >> (8 * c)) & 0xFF) * 2.0f;
    // fog: the factor in 0.11 above a 13-bit signed step
    for (int e = 0; e < PICA_FOG_ENTRIES; e++, o += 2) {
        uint32_t v = p->fog[e];
        o[0] = (float)((v >> 13) & 0x7FF) / 2048.0f;
        o[1] = (float)((int32_t)((v & 0x1FFF) << 19) >> 19) / 2048.0f;
    }
}

// ---- samplers ----------------------------------------------------------------------------------------------------
void pica_fs_sampler_read(const uint32_t *r, uint32_t unit, pica_fs_sampler *o)
{
    uint32_t c = r[k_unit[unit > 2 ? 0 : unit] + 2];
    static const uint8_t wrap[8] = {0, 1, 2, 3, 0, 1, 2, 2};
    o->wrap_t = wrap[(c >> 8) & 7];
    o->wrap_s = wrap[(c >> 12) & 7];
    o->mag_linear = (c >> 1) & 1;
    o->min_linear = (c >> 2) & 1;
}

// ---- shader texts ------------------------------------------------------------------------------------------------
const char *pica_fs_text(int writes_depth)
{
    static char writing[sizeof pica_raster_frag + 32];
    if (!writes_depth)
        return pica_raster_frag;
    if (!writing[0]) {
        const char *nl = strchr(pica_raster_frag, '\n');
        size_t head = (size_t)(nl - pica_raster_frag) + 1;
        memcpy(writing, pica_raster_frag, head);
        strcpy(writing + head, "#define WRITES_DEPTH\n");
        strcat(writing + head, pica_raster_frag + head);
    }
    return writing;
}

const char *pica_fs_passthrough_vs(void)
{
    return "#version 450\n"
           "// gfx-host PICA200: vertices the CPU shaded (sh_ref), the vertex form's end only (sh_glsl.c k_epilogue)\n"
           "layout(std140, set = 0, binding = 5) uniform PicaShUniforms {\n    vec4 floats[96];\n"
           "    ivec4 integers[4];\n    uvec4 flags;\n    vec4 pica_vp;\n    vec4 pica_dm;\n};\n"
           "layout(location = 0) in vec4 pica_in[6];\n"
           "layout(location = 0) out vec4 pica_sem[6];\n"
           "layout(location = 6) noperspective out float pica_depth;\n"
           "void main() {\n"
           "    for (int i = 0; i < 6; i++) {\n        pica_sem[i] = pica_in[i];\n    }\n"
           "    vec4 pica_pos = pica_sem[0];\n"
           "    if (pica_pos.w > 1e-5 && pica_vp.z > 0.0 && pica_vp.w > 0.0) {\n"
           "        vec2 win = pica_vp.xy + (pica_pos.xy / pica_pos.w * 0.5 + 0.5) * pica_vp.zw;\n"
           "        win = roundEven(win * 16.0) / 16.0;\n"
           "        pica_pos.xy = ((win - pica_vp.xy) / pica_vp.zw * 2.0 - 1.0) * pica_pos.w;\n"
           "    }\n"
           "    float pica_zw = pica_pos.z / pica_pos.w;\n"
           "    if (pica_zw > 0.0 && pica_zw < 1e-8) {\n        pica_pos.z = 0.0;\n"
           "    } else if (pica_zw < -1.0 && pica_zw > -1.00001) {\n        pica_pos.z = -pica_pos.w;\n    }\n"
           "    if (pica_dm.z > 0.0) {\n        pica_pos.y *= pica_dm.z;\n    }\n"
           "    gl_Position = vec4(pica_pos.xy, -pica_pos.z, pica_pos.w);\n"
           "    pica_depth = pica_pos.z / pica_pos.w * pica_dm.x + pica_dm.y;\n"
           "}\n";
}
