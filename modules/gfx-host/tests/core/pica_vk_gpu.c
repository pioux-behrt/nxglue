// SPDX-License-Identifier: MIT
// tests/core/pica_vk_gpu.c: the PICA200 Vulkan raster (src/pica/vulkan/, fs_gen.c, the carried raster.frag) on a
// Vulkan device (default lavapipe). Synthetic fixtures only (hand-built register state, no recorded lists, nothing
// game-derived): each draws into guest memory through the renderer, reads it back with gfxhost_pica_sync and checks
// every pixel against a C model of what the fragment stages give. Unscaled 2-D cases are exact; a model value that
// lies within 1e-3 of a rounding step of the byte may come out either side (counted as "ties", reported).
// Cases: fill + flat colour, TEV ops / sources / scales / buffer, texture orientation and render-to-texture, alpha
// test, blend, logic op, depth test + D24S8 bytes, stencil, fog, fragment lighting (one light, LUTs off and a LUT
// read), strip / fan, the CPU vertex path, scale 2x (same bytes as 1x), the D32F_S8 fallback (same bytes as D24S8).
// G4: a display transfer on the GPU (flip; a 2x2 downscale into RGB565) against the CPU path's bytes; both screens
// (the GPU-drawn top buffer, a CPU-written RGB565 bottom buffer, no buffer = black) against the panel's readout of
// memory at 1x and 2x; a scale change between frames keeps what was drawn.
// usage: pica_vk_gpu   (make test-pica-vk-gpu; VK_ICD_FILENAMES picks the driver). No device: prints SKIP, exits 0.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shaderc/shaderc.h>
#include <vulkan/vulkan.h>

#include "pica_sh_asm.h"
#include "../../src/pica/fs.h"
#include "../../src/pica/vulkan/vk_int.h"   // (G4: the screen images and their read-back use the internals)
#include "../../src/nvn/vulkan/spv_post.h"

static int fails, checks, ties;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "pica_vk_gpu: FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

#define PVD_WHO "pica_vk_gpu"
#include "pica_vk_dev.h"   // the device (inst, phys, dev, queue, qfam, sc), setup() and compile()

// ---- guest memory: VRAM 0x18000000 (6 MB) and FCRAM 0x20000000 (4 MB) ------------------------------------------------
enum { VRAM = 0x18000000u, VRAM_SIZE = 6u << 20, FCRAM = 0x20000000u, FCRAM_SIZE = 4u << 20 };
static uint8_t *vram, *fcram;
static uint8_t *G(uint32_t a)
{
    if (a >= VRAM && a < VRAM + VRAM_SIZE)
        return vram + (a - VRAM);
    if (a >= FCRAM && a < FCRAM + FCRAM_SIZE)
        return fcram + (a - FCRAM);
    return NULL;
}
static uint8_t *m_span(void *u, uint32_t a, uint32_t len)
{
    (void)u;
    uint8_t *p = G(a);
    return p && G(a + len - 1) == p + len - 1 ? p : NULL;
}
static void m_read(void *u, uint32_t a, void *dst, uint32_t len)
{
    (void)u;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t *p = G(a + i);
        ((uint8_t *)dst)[i] = p ? *p : 0;
    }
}
static void m_write(void *u, uint32_t a, const void *src, uint32_t len)
{
    (void)u;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t *p = G(a + i);
        if (p)
            *p = ((const uint8_t *)src)[i];
    }
}

// ---- a scene -----------------------------------------------------------------------------------------------------
enum { W = 64, H = 64, COLOR = VRAM, DEPTH = VRAM + 0x100000, TEX = VRAM + 0x200000, COLOR2 = VRAM + 0x300000,
       ARR = FCRAM + 0x10000 };

typedef struct ctx {
    gfxhost_pica *p;
    pica_vk *v;
} ctx;

static void R(ctx *c, uint32_t reg, uint32_t v) { pica_write_reg(c->p, reg, v, 0xF); }

static ctx make(uint32_t scale, int d32, int spec)
{
    ctx c;
    gfxhost_pica_desc d = {.size = sizeof d, .mem = {.size = sizeof d.mem, .span = m_span, .read = m_read,
                                                     .write = m_write}};
    c.p = gfxhost_pica_create(&d);
    pica_vk_cfg cfg = {.phys = phys, .dev = dev, .queue = queue, .qfam = qfam, .scale = scale, .spec_constants = spec,
                       .force_d32s8 = d32, .compile = compile};
    c.v = pica_vk_create(&cfg);
    if (!c.p || !c.v) {
        fprintf(stderr, "pica_vk_gpu: create failed\n");
        exit(2);
    }
    pica_vk_attach(c.p, c.v);
    return c;
}
static void unmake(ctx *c)
{
    pica_vk_destroy(c->v);
    gfxhost_pica_destroy(c->p);
}

// the vertex program: o0..o4 = v0..v4 (position, quaternion, colour, texcoords, view); inputs v0, v2, v3 from one
// array of float x4 (position, colour, texcoords), the rest (0, 0, 0, 1). cpu: a long program the translator
// refuses (over 1024 reachable instructions), the CPU path shades it.
static void program(ctx *c, int cpu)
{
    uint32_t code[1200], n = 0;
    if (cpu)
        for (; n < 1100; n++)
            code[n] = sh_op(PICA_SH_MOV, 0x10, 0x00, 0, 0, 0);
    for (uint32_t o = 0; o < 5; o++)
        code[n++] = sh_op(PICA_SH_MOV, o, o, 0, 0, 0);
    code[n++] = SH_END;
    R(c, PICA_REG_VS_BLOCK + PICA_SH_PROGRAM_INDEX, 0);
    for (uint32_t i = 0; i < n; i++)
        R(c, PICA_REG_VS_BLOCK + PICA_SH_PROGRAM_DATA, code[i]);
    R(c, PICA_REG_VS_BLOCK + PICA_SH_DESC_INDEX, 0);
    R(c, PICA_REG_VS_BLOCK + PICA_SH_DESC_DATA, sh_desc(0xF, SW_XYZW, 0, SW_XYZW, 0, SW_XYZW, 0));
    R(c, PICA_REG_VS_BLOCK + PICA_SH_ENTRY, 0);
    // outputs: o0 position, o1 quaternion, o2 colour, o3 texcoord0 uv + texcoord1 uv, o4 view xyz
    R(c, PICA_REG_SH_OUTPUT_TOTAL, 5);
    R(c, PICA_REG_SH_OUTPUT_MAP + 0, 0x03020100);
    R(c, PICA_REG_SH_OUTPUT_MAP + 1, 0x07060504);
    R(c, PICA_REG_SH_OUTPUT_MAP + 2, 0x0B0A0908);
    R(c, PICA_REG_SH_OUTPUT_MAP + 3, 0x0F0E0D0C);
    R(c, PICA_REG_SH_OUTPUT_MAP + 4, 0x1F141312);
    // inputs: attribute 0 -> v0, 1 -> v2, 2 -> v3
    R(c, PICA_REG_VS_BLOCK + PICA_SH_INPUT_CONFIG, 2);
    R(c, PICA_REG_VS_NUM_ATTR, 2);
    R(c, PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_LO, 0 | 2u << 4 | 3u << 8);
    R(c, PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_HI, 0);
    R(c, PICA_REG_ATTR_BASE, FCRAM >> 3);
    R(c, PICA_REG_ATTR_FORMAT_LO, 0xFFF);           // three float x4
    R(c, PICA_REG_ATTR_FORMAT_HI, 2u << 28);
    R(c, PICA_REG_ATTR_LOADER + 0, ARR - FCRAM);
    R(c, PICA_REG_ATTR_LOADER + 1, 0 | 1u << 4 | 2u << 8);
    R(c, PICA_REG_ATTR_LOADER + 2, 48u << 16 | 3u << 28);
}

// target: W x H RGBA8 at COLOR (or at), D24S8 at DEPTH, viewport the whole buffer, depth map z/w * -1 + 0
static void target(ctx *c, uint32_t at)
{
    R(c, PICA_REG_COLOR_BUFFER_FORMAT, 0u << 16 | 2);
    R(c, PICA_REG_COLOR_BUFFER_ADDR, at >> 3);
    R(c, PICA_REG_DEPTH_BUFFER_FORMAT, 3);
    R(c, PICA_REG_DEPTH_BUFFER_ADDR, DEPTH >> 3);
    R(c, PICA_REG_FB_DIMENSIONS, W | (H - 1) << 12);
    R(c, PICA_REG_VIEWPORT_WIDTH, pica_to_f24(W / 2.0f));
    R(c, PICA_REG_VIEWPORT_HEIGHT, pica_to_f24(H / 2.0f));
    R(c, PICA_REG_VIEWPORT_XY, 0);
    R(c, PICA_REG_DEPTH_RANGE, pica_to_f24(-1.0f));
    R(c, PICA_REG_DEPTH_NEAR, pica_to_f24(0.0f));
    R(c, PICA_REG_DEPTHMAP_ENABLE, 1);
    R(c, PICA_REG_FACE_CULLING, 0);
    R(c, PICA_REG_COLOR_BUFFER_WRITE, 0xF);
    R(c, PICA_REG_DEPTH_STENCIL_WRITE, 0x3);
    R(c, PICA_REG_DEPTH_COLOR_MASK, 0xF00);         // colour writes, no depth test / write
    R(c, PICA_REG_COLOR_OPERATION, 0x00E40100);     // blend mode
    R(c, PICA_REG_BLEND_FUNC, 0x01010000);          // one, zero: no blending
    R(c, PICA_REG_TEXTURE_CONFIG, 0);
    R(c, PICA_REG_ALPHA_TEST, 0);
    R(c, PICA_REG_STENCIL_TEST, 0);
    R(c, PICA_REG_LIGHTING_ENABLE, 0);
    R(c, PICA_REG_TEV_UPDATE, 0);
    // every stage hands the previous colour on, stage 0 takes the primary colour
    static const uint32_t st[6] = {PICA_REG_TEV0, PICA_REG_TEV1, PICA_REG_TEV2, PICA_REG_TEV3, PICA_REG_TEV4,
                                   PICA_REG_TEV5};
    for (int s = 0; s < 6; s++) {
        R(c, st[s] + 0, s ? 0x000F000F : 0);
        R(c, st[s] + 1, 0);
        R(c, st[s] + 2, 0);
        R(c, st[s] + 3, 0);
        R(c, st[s] + 4, 0);
    }
}

typedef struct vtx { float pos[4], col[4], tex[4]; } vtx;

// a window-aligned rectangle (pixels x0..x1, y0..y1 from the bottom) at depth z (PICA clip z), colour col
static void quad(vtx q[6], float x0, float y0, float x1, float y1, float z, const float col[4], float u0, float v0,
                 float u1, float v1)
{
    float X0 = x0 / W * 2 - 1, X1 = x1 / W * 2 - 1, Y0 = y0 / H * 2 - 1, Y1 = y1 / H * 2 - 1;
    const float cs[4][6] = {{X0, Y0, u0, v0}, {X1, Y0, u1, v0}, {X1, Y1, u1, v1}, {X0, Y1, u0, v1}};
    static const int order[6] = {0, 1, 2, 0, 2, 3};
    for (int i = 0; i < 6; i++) {
        const float *k = cs[order[i]];
        vtx x = {{k[0], k[1], z, 1}, {col[0], col[1], col[2], col[3]}, {k[2], k[3], k[2], k[3]}};
        q[i] = x;
    }
}

static void draw(ctx *c, const vtx *vs, uint32_t n, uint32_t topology)
{
    memcpy(G(ARR), vs, n * sizeof *vs);
    R(c, PICA_REG_VERTEX_OFFSET, 0);
    R(c, PICA_REG_VERTEX_COUNT, n);
    R(c, PICA_REG_PRIMITIVE_CONFIG, topology << 8);
    R(c, PICA_REG_DRAW_ARRAYS, 1);
}

static void fill(ctx *c, uint32_t at, uint32_t bytes, uint32_t value, uint32_t width)
{
    gfxhost_pica_memory_fill(c->p, at, at + bytes, value, width);
}

// pixel (x, y from the bottom) of an RGBA8 buffer, after the GPU's work went back to memory
static void px(ctx *c, uint32_t at, int x, int y, uint8_t o[4])
{
    gfxhost_pica_sync(c->p, at, W * H * 4, 0);
    pica_cf_decode(PICA_CF_RGBA8, G(at) + pica_tiled_offset((uint32_t)x, (uint32_t)(H - 1 - y), W, 4), o);
}

// byte from a model value in 0..1 (floor(v * 255) as raster.frag leaves the colour), tie-aware compare
static int byte_ok(double model, int got)
{
    double s = model * 255.0;
    if (s < 0) s = 0;
    if (s > 255) s = 255;
    int f = (int)floor(s);
    if (got == f)
        return 1;
    if (fabs(s - round(s)) < 1e-3 && (got == (int)round(s) || got == (int)round(s) - 1)) {
        ties++;
        return 1;
    }
    return 0;
}

static double k(int b) { return (b + 0.5) / 255.0; }   // a colour input that floors back to b

// ---- cases -------------------------------------------------------------------------------------------------------
static void t_flat(uint32_t scale, int cpu, uint32_t topo, int spec, uint8_t *out_bytes)
{
    ctx c = make(scale, 0, spec);
    program(&c, cpu);
    target(&c, COLOR);
    fill(&c, COLOR, W * H * 4, 0x11223344, 4);
    float col[4] = {(float)k(200), (float)k(100), (float)k(50), (float)k(255)};
    vtx q[6];
    quad(q, 8, 16, 40, 48, -0.5f, col, 0, 0, 1, 1);
    if (topo == 0) {
        draw(&c, q, 6, 0);
    } else {   // the same rectangle as a strip (0 1 3 2) or a fan (0 1 2 3)
        vtx s[4] = {q[0], q[1], topo == 1 ? q[5] : q[2], topo == 1 ? q[2] : q[5]};
        draw(&c, s, 4, topo);
    }
    uint8_t bg[4], o[4];
    pica_cf_decode(PICA_CF_RGBA8, (const uint8_t[]){0x44, 0x33, 0x22, 0x11}, bg);
    int bad = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            px(&c, COLOR, x, y, o);
            int in = x >= 8 && x < 40 && y >= 16 && y < 48;
            if (in ? (o[0] != 200 || o[1] != 100 || o[2] != 50 || o[3] != 255) : memcmp(o, bg, 4))
                bad++;
        }
    CHECK(bad == 0);
    if (bad)
        fprintf(stderr, "  flat scale %u cpu %d topo %d spec %d: %d pixels wrong\n", scale, cpu, topo, spec, bad);
    if (out_bytes)
        memcpy(out_bytes, G(COLOR), W * H * 4);
    pica_vk_stats s;
    pica_vk_get_stats(c.v, &s);
    if (cpu)
        CHECK(s.draws_cpu_vs == 1);
    unmake(&c);
}

// the TEV model: raster.frag's combine for one stage over sources a, b, c (already through their operands)
static double tev_rgb(uint32_t op, double a, double b, double cc)
{
    switch (op) {
    case 0: return a;
    case 1: return a * b;
    case 2: return fmin(a + b, 1);
    case 3: return fmin(fmax(a + b - 0.5, 0), 1);
    case 4: return a * cc + b * (1 - cc);
    case 5: return fmax(a - b, 0);
    case 8: return fmin(a * b + cc, 1);
    default: return fmin(a + b, 1) * cc;
    }
}

static void t_tev(void)
{
    ctx c = make(1, 0, 0);
    program(&c, 0);
    target(&c, COLOR);
    static const uint32_t ops[] = {0, 1, 2, 3, 4, 5, 8, 9};
    static const uint32_t scales[] = {0, 1, 2};
    const int pc[4] = {180, 60, 120, 200}, cc[4] = {90, 210, 30, 77};
    int bad = 0, n = 0;
    for (size_t i = 0; i < sizeof ops / sizeof *ops; i++)
        for (size_t s = 0; s < 3; s++) {
            // stage 0: rgb = op(primary, constant, primary.aaa via operand 2); alpha = op over alphas
            R(&c, PICA_REG_TEV0 + 0, 0x0 | 0xE << 4 | 0x0 << 8 | (0x0 | 0xE << 4 | 0x0 << 8) << 16);
            R(&c, PICA_REG_TEV0 + 1, 0x0 | 0x0 << 4 | 0x2 << 8);
            R(&c, PICA_REG_TEV0 + 2, ops[i] | ops[i] << 16);
            R(&c, PICA_REG_TEV0 + 3, (uint32_t)cc[0] | (uint32_t)cc[1] << 8 | (uint32_t)cc[2] << 16 | (uint32_t)cc[3] << 24);
            R(&c, PICA_REG_TEV0 + 4, scales[s] | scales[s] << 16);
            float col[4] = {(float)k(pc[0]), (float)k(pc[1]), (float)k(pc[2]), (float)k(pc[3])};
            vtx q[6];
            quad(q, 0, 0, W, H, -0.5f, col, 0, 0, 1, 1);
            draw(&c, q, 6, 0);
            uint8_t o[4];
            px(&c, COLOR, 5, 7, o);
            double sf = s == 0 ? 1 : s == 1 ? 2 : 4;
            double pa = k(pc[3]);
            for (int ch = 0; ch < 4; ch++) {
                double a = k(pc[ch]), b = cc[ch] / 255.0, third = ch < 3 ? pa : pa;
                double m = fmin(fmax(tev_rgb(ops[i], a, b, third) * sf, 0), 1);
                n++;
                if (!byte_ok(m, o[ch])) {
                    bad++;
                    fprintf(stderr, "  tev op %u scale %zu ch %d: got %d model %.4f\n", ops[i], s, ch, o[ch], m * 255);
                }
            }
        }
    CHECK(bad == 0);
    // the combiner buffer: stage 0 writes constant into the buffer (update bit 8), stage 1 reads primary,
    // stage 2 reads the buffer (source 0xD): the output is stage 0's colour
    R(&c, PICA_REG_TEV0 + 0, 0xE | 0xE << 16);
    R(&c, PICA_REG_TEV0 + 1, 0);
    R(&c, PICA_REG_TEV0 + 2, 0);
    R(&c, PICA_REG_TEV0 + 4, 0);
    R(&c, PICA_REG_TEV1 + 0, 0x0 | 0x0 << 16);
    R(&c, PICA_REG_TEV2 + 0, 0xD | 0xD << 16);
    R(&c, PICA_REG_TEV_UPDATE, 0x100 | 0x1000);
    float col[4] = {0.1f, 0.1f, 0.1f, 0.1f};
    vtx q[6];
    quad(q, 0, 0, W, H, -0.5f, col, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    uint8_t o[4];
    px(&c, COLOR, 30, 30, o);
    CHECK(o[0] == cc[0] && o[1] == cc[1] && o[2] == cc[2] && o[3] == cc[3]);
    printf("pica_vk_gpu: tev %d channel results, %d wrong\n", n, bad);
    unmake(&c);
}

// an 8x8 RGBA8 texture: texel (x, row) = (32 x, 32 row, 7, 255) in decode order (row 0 = first stored row)
static void make_texture(uint32_t at)
{
    uint8_t rgba[4];
    for (uint32_t row = 0; row < 8; row++)
        for (uint32_t x = 0; x < 8; x++) {
            rgba[0] = (uint8_t)(32 * x), rgba[1] = (uint8_t)(32 * row), rgba[2] = 7, rgba[3] = 255;
            pica_cf_encode(PICA_CF_RGBA8, rgba, G(at) + pica_tiled_offset(x, row, 8, 4));
        }
}

static void t_texture(void)
{
    ctx c = make(1, 0, 0);
    program(&c, 0);
    target(&c, COLOR);
    make_texture(TEX);
    uint8_t dec[8 * 8 * 4];
    CHECK(pica_tf_decode(PICA_TF_RGBA8, G(TEX), 256, 8, 8, dec) == 0);
    R(&c, PICA_REG_TEXTURE_CONFIG, 1);
    R(&c, PICA_REG_TEX_UNIT0 + 1, 8u << 16 | 8u);           // width << 16 | height
    R(&c, PICA_REG_TEX_UNIT0 + 2, 0);                       // nearest, clamp to edge
    R(&c, PICA_REG_TEX_UNIT0 + 4, TEX >> 3);
    R(&c, 0x08E, PICA_TF_RGBA8);
    R(&c, PICA_REG_TEV0 + 0, 0x3 | 0x3 << 16);              // texture 0
    float col[4] = {1, 1, 1, 1};
    vtx q[6];
    quad(q, 0, 0, W, H, -0.5f, col, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    int bad = 0;
    uint8_t o[4];
    for (int y = 0; y < H; y += 3)
        for (int x = 0; x < W; x += 3) {
            px(&c, COLOR, x, y, o);
            // v = 0 at the bottom; the texture's first stored row is v = 1 (the top)
            const uint8_t *e = dec + ((7 - y / 8) * 8 + x / 8) * 4;
            if (memcmp(o, e, 4))
                bad++;
        }
    CHECK(bad == 0);
    // render to texture: draw the textured quad's result (COLOR, 64x64) as a texture into COLOR2
    target(&c, COLOR2);
    R(&c, PICA_REG_TEXTURE_CONFIG, 1);
    R(&c, PICA_REG_TEX_UNIT0 + 1, (uint32_t)W << 16 | H);
    R(&c, PICA_REG_TEX_UNIT0 + 4, COLOR >> 3);
    R(&c, PICA_REG_TEV0 + 0, 0x3 | 0x3 << 16);
    draw(&c, q, 6, 0);
    int bad2 = 0;
    uint8_t a[4], b[4];
    for (int y = 0; y < H; y += 5)
        for (int x = 0; x < W; x += 5) {
            px(&c, COLOR, x, y, a);
            px(&c, COLOR2, x, y, b);
            if (memcmp(a, b, 4))
                bad2++;
        }
    CHECK(bad2 == 0);
    printf("pica_vk_gpu: texture %d wrong, render-to-texture %d wrong\n", bad, bad2);
    unmake(&c);
}

static void t_alpha_blend_logic(void)
{
    ctx c = make(1, 0, 0);
    program(&c, 0);
    target(&c, COLOR);
    // alpha test: greater than 128; left half alpha 100 (dropped), right half alpha 200 (drawn)
    fill(&c, COLOR, W * H * 4, 0x000000FF, 4);
    R(&c, PICA_REG_ALPHA_TEST, 1 | 6u << 4 | 128u << 8);
    float lo[4] = {(float)k(250), 0, 0, (float)k(100)}, hi[4] = {0, (float)k(250), 0, (float)k(200)};
    vtx q[6];
    quad(q, 0, 0, 32, H, -0.5f, lo, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    quad(q, 32, 0, W, H, -0.5f, hi, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    uint8_t o[4], bg[4];
    pica_cf_decode(PICA_CF_RGBA8, (const uint8_t[]){0xFF, 0, 0, 0}, bg);
    px(&c, COLOR, 10, 10, o);
    CHECK(!memcmp(o, bg, 4));
    px(&c, COLOR, 50, 10, o);
    CHECK(o[1] == 250 && o[3] == 200);
    R(&c, PICA_REG_ALPHA_TEST, 0);
    // blend: src alpha, one minus src alpha, add, over a fill of (0, 0, 200, 255) (bytes A B G R)
    fill(&c, COLOR, W * H * 4, 0xFFC80000u >> 0, 4);
    uint8_t dst[4];
    px(&c, COLOR, 1, 1, dst);
    R(&c, PICA_REG_BLEND_FUNC, 0 | 0 << 8 | 6u << 16 | 7u << 20 | 6u << 24 | 7u << 28);
    float col[4] = {(float)k(240), (float)k(40), 0, (float)k(64)};
    quad(q, 0, 0, W, H, -0.5f, col, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    px(&c, COLOR, 20, 20, o);
    double sa = 64 / 255.0;
    int good = 1;
    const int src[4] = {240, 40, 0, 64};
    for (int ch = 0; ch < 4; ch++) {
        double m = (src[ch] / 255.0) * sa + (dst[ch] / 255.0) * (1 - sa);
        if (abs((int)lrint(m * 255) - o[ch]) > 1) {
            good = 0;
            fprintf(stderr, "  blend ch %d got %d model %.3f\n", ch, o[ch], m * 255);
        }
    }
    CHECK(good);
    // logic op XOR against the fill (where the device has logic ops)
    VkPhysicalDeviceFeatures f;
    vkGetPhysicalDeviceFeatures(phys, &f);
    if (f.logicOp) {
        fill(&c, COLOR, W * H * 4, 0x0F0F0F0F, 4);
        R(&c, PICA_REG_COLOR_OPERATION, 0x00E40000);
        R(&c, PICA_REG_LOGIC_OP, 11);                       // xor
        float x[4] = {(float)k(0xF0), (float)k(0x33), (float)k(0x0F), (float)k(0xFF)};
        quad(q, 0, 0, W, H, -0.5f, x, 0, 0, 1, 1);
        draw(&c, q, 6, 0);
        px(&c, COLOR, 9, 9, o);
        CHECK(o[0] == (0xF0 ^ 0x0F) && o[1] == (0x33 ^ 0x0F) && o[2] == 0 && o[3] == (0xFF ^ 0x0F));
    }
    unmake(&c);
}

// depth: A at depth 0.5 everywhere, then B at 0.75 with LESS (hidden), then C at 0.25 on the left half (drawn);
// the depth buffer's D24 bytes; stencil REPLACE 0x5A where C drew. Returns the depth buffer bytes.
static void t_depth(int d32, uint8_t *depth_out)
{
    ctx c = make(1, d32, 0);
    program(&c, 0);
    target(&c, COLOR);
    fill(&c, DEPTH, W * H * 4, 0x00FFFFFF, 4);   // far, stencil 0
    R(&c, PICA_REG_DEPTH_COLOR_MASK, 0xF00 | 1 | 4u << 4 | 1u << 12);   // test LESS, write
    float a[4] = {(float)k(255), 0, 0, 1}, b[4] = {0, (float)k(255), 0, 1}, cc[4] = {0, 0, (float)k(255), 1};
    vtx q[6];
    quad(q, 0, 0, W, H, -0.5f, a, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    quad(q, 0, 0, W, H, -0.75f, b, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    R(&c, PICA_REG_STENCIL_TEST, 1 | 1u << 4 | 0xFFu << 8 | 0x5Au << 16 | 0xFFu << 24);   // always, ref 0x5A
    R(&c, PICA_REG_STENCIL_OP, 2u << 8 | 0 << 4 | 0);                                    // pass: replace
    quad(q, 0, 0, 32, H, -0.25f, cc, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    uint8_t o[4];
    px(&c, COLOR, 10, 10, o);
    CHECK(o[2] == 255 && o[0] == 0);
    px(&c, COLOR, 50, 10, o);
    CHECK(o[0] == 255 && o[1] == 0);
    gfxhost_pica_sync(c.p, DEPTH, W * H * 4, 0);
    const uint8_t *l = G(DEPTH) + pica_tiled_offset(10, H - 1 - 10, W, 4);
    const uint8_t *rr = G(DEPTH) + pica_tiled_offset(50, H - 1 - 10, W, 4);
    uint32_t dl = l[0] | l[1] << 8 | l[2] << 16, dr = rr[0] | rr[1] << 8 | rr[2] << 16;
    CHECK(abs((int)dl - (int)(0.25 * 16777215)) <= 2 && l[3] == 0x5A);
    CHECK(abs((int)dr - (int)(0.5 * 16777215)) <= 2 && rr[3] == 0);
    if (depth_out)
        memcpy(depth_out, G(DEPTH), W * H * 4);
    printf("pica_vk_gpu: depth (%s) left %06x right %06x stencil %02x/%02x\n",
           pica_vk_depth_format(c.v) == VK_FORMAT_D32_SFLOAT_S8_UINT ? "D32F_S8" : "D24S8", dl, dr, l[3], rr[3]);
    unmake(&c);
}

static void t_fog(void)
{
    ctx c = make(1, 0, 0);
    program(&c, 0);
    target(&c, COLOR);
    // fog on (mode 5), every entry factor 0.5 (1024 / 2048), step 0; fog colour (40, 80, 120)
    R(&c, PICA_REG_TEV_UPDATE, 5);
    R(&c, PICA_REG_FOG_COLOR, 40 | 80u << 8 | 120u << 16);
    R(&c, PICA_REG_FOG_INDEX, 0);
    for (int e = 0; e < 128; e++)
        R(&c, PICA_REG_FOG_DATA, 1024u << 13);
    float col[4] = {(float)k(200), (float)k(100), (float)k(20), (float)k(255)};
    vtx q[6];
    quad(q, 0, 0, W, H, -0.5f, col, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    uint8_t o[4];
    px(&c, COLOR, 33, 33, o);
    CHECK(o[0] == (int)floor(0.5 * 200 + 0.5 * 40) && o[1] == (int)floor(0.5 * 100 + 0.5 * 80) &&
          o[2] == (int)floor(0.5 * 20 + 0.5 * 120) && o[3] == 255);
    unmake(&c);
}

// fragment lighting, one directional light toward +z, the surface facing +z (quaternion (0,0,0,1)): diffuse D +
// ambient A + global G; then the same with distribution 0 read at N.H through a table of 0.5 into specular 0
static void t_lighting(int spec)
{
    ctx c = make(1, 0, spec);
    program(&c, 0);
    target(&c, COLOR);
    R(&c, PICA_REG_LIGHTING_ENABLE, 1);
    R(&c, PICA_REG_LIGHTING_DISABLE, 0);
    R(&c, PICA_REG_LIGHT_COUNT, 0);                    // one light
    R(&c, PICA_REG_LIGHT_SLOTS, 0);                    // slot 0 = light 0
    R(&c, PICA_REG_LIGHT_CONFIG0, 0);                  // config 0, no shadow, no bump
    // every table off (distribution 0 1, fresnel, reflections), spotlight and distance off for light 0
    R(&c, PICA_REG_LIGHT_CONFIG1, 0xFFu << 16 | 1u << 8 | 1u << 24 | 1u);
    R(&c, PICA_REG_GLOBAL_AMBIENT, 10u << 20 | 20u << 10 | 30u);
    const uint32_t L = PICA_REG_LIGHTS;
    R(&c, L + 0, 0);                                   // specular 0
    R(&c, L + 1, 0);                                   // specular 1
    R(&c, L + 2, 100u << 20 | 60u << 10 | 20u);        // diffuse
    R(&c, L + 3, 5u << 20 | 5u << 10 | 5u);            // ambient
    R(&c, L + 4, 0);
    R(&c, L + 5, 0x3C00);                              // z = 1.0
    R(&c, L + 9, 1);                                   // directional
    R(&c, PICA_REG_TEV0 + 0, 0x1 | 0x1 << 16);         // fragment primary colour
    float col[4] = {1, 1, 1, 1};
    vtx q[6];
    quad(q, 0, 0, W, H, -0.5f, col, 0, 0, 1, 1);
    draw(&c, q, 6, 0);
    uint8_t o[4];
    px(&c, COLOR, 12, 50, o);
    // quantize: floor(clamp(v) * 255) / 255, then the output floor(x * 255)
    const int want[3] = {100 + 5 + 10, 60 + 5 + 20, 20 + 5 + 30};
    int good = 1;
    for (int ch = 0; ch < 3; ch++)
        if (!byte_ok(want[ch] / 255.0, o[ch]))
            good = 0, fprintf(stderr, "  lighting ch %d got %d want %d\n", ch, o[ch], want[ch]);
    CHECK(good);
    // distribution 0 on, input L.N (3), absolute, scale 1, table 0 all 0.5 (2048 / 4095 ~ 0.5001), specular 0 =
    // (200, 100, 50); output the fragment secondary colour
    R(&c, PICA_REG_LIGHT_CONFIG1, (0xFFu & ~1u) << 16 | 1u << 8 | 1u << 24 | 1u);
    R(&c, PICA_REG_LUT_INPUT, 3);                     // L.N (= 1 here: the last entry)
    R(&c, PICA_REG_LUT_ABSOLUTE, 0);
    R(&c, PICA_REG_LUT_SCALE, 0);
    R(&c, L + 0, 200u << 20 | 100u << 10 | 50u);
    R(&c, PICA_REG_LIGHT_INDEX, 0 << 8);
    for (int e = 0; e < 256; e++)
        R(&c, PICA_REG_LIGHT_DATA, 2048);
    R(&c, PICA_REG_TEV0 + 0, 0x2 | 0x2 << 16);
    draw(&c, q, 6, 0);
    px(&c, COLOR, 12, 50, o);
    double d0 = 2048 / 4095.0;
    const int sp[3] = {200, 100, 50};
    good = 1;
    for (int ch = 0; ch < 3; ch++) {
        double m = floor(fmin(sp[ch] / 255.0 * d0, 1) * 255) / 255;
        if (!byte_ok(m, o[ch]))
            good = 0, fprintf(stderr, "  lighting lut ch %d got %d model %.3f\n", ch, o[ch], m * 255);
    }
    CHECK(good);
    unmake(&c);
}

// ---- G4: display transfer on the GPU, the screens, a scale change ---------------------------------------------------
enum { FB_TOP = VRAM + 0x400000, FB_BOT = VRAM + 0x480000, FB_SMALL = VRAM + 0x500000, REF = FCRAM + 0x100000,
       REF_SMALL = FCRAM + 0x200000, TOP_LEN = 240 * 400 * 4, BOT_LEN = 240 * 320 * 2, SMALL_LEN = 32 * 32 * 2 };

// the CPU path's display transfer (a pica without a renderer) from memory at in into memory at out
static void cpu_transfer(uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags)
{
    gfxhost_pica_desc d = {.size = sizeof d, .mem = {.size = sizeof d.mem, .span = m_span, .read = m_read,
                                                     .write = m_write}};
    gfxhost_pica *q = gfxhost_pica_create(&d);
    gfxhost_pica_display_transfer(q, in, out, in_dims, out_dims, flags);
    gfxhost_pica_destroy(q);
}

// an RGBA8 image's pixels (the renderer's own batch: a copy into its ring, flushed)
static int read_image(ctx *c, const pvk_image *im, uint8_t *out)
{
    pica_vk *v = c->v;
    VkDeviceSize at, n = (VkDeviceSize)im->w * im->h * 4;
    pvk_end_rendering(v);
    if (pvk_ring(v, n, 16, &at))
        return -1;
    VkBufferImageCopy r = {.bufferOffset = at, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                           .imageExtent = {im->w, im->h, 1}};
    vkCmdCopyImageToBuffer(v->cmd, im->img, VK_IMAGE_LAYOUT_GENERAL, v->ring.buf, 1, &r);
    if (pica_vk_flush(v))
        return -1;
    memcpy(out, v->ring.map + at, n);
    return 0;
}

// what the panel shows at (x, y) of a buffer in memory (zakuro-core's screen read: column-major, bottom to top)
static void panel(uint32_t fb, uint32_t cf, uint32_t stride, uint32_t x, uint32_t y, uint8_t o[4])
{
    pica_cf_decode(cf, G(fb + x * stride + (239 - y) * pica_cf_bpp(cf)), o);
    o[3] = 255;
}

// screen i of the LCD state through pica_vk_screen at the current scale, every pixel against the panel's read of
// memory (fb 0: black); returns the wrong pixels
static int check_screen(ctx *c, uint32_t i, uint32_t fb, uint32_t cf, uint32_t stride)
{
    uint32_t w, h, s = pica_vk_scale(c->v);
    pica_vk_screen_size(c->v, i, &w, &h);
    pvk_image im;
    uint8_t *got = malloc((size_t)w * h * 4);
    if (!got || pvk_image_make(c->v, &im, VK_FORMAT_R8G8B8A8_UNORM, w, h,
                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) {
        free(got);
        return -1;
    }
    int bad = pica_vk_screen(c->v, i, im.view) || read_image(c, &im, got) ? -1 : 0;
    if (fb)
        gfxhost_pica_sync(c->p, fb, stride * (i ? 320 : 400), 0);   // (memory up to date for the model)
    for (uint32_t y = 0; !bad && y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t e[4] = {0, 0, 0, 255};
            if (fb)
                panel(fb, cf, stride, x / s, y / s, e);
            if (memcmp(got + ((size_t)y * w + x) * 4, e, 4)) {
                if (bad++ < 3)
                    fprintf(stderr, "  screen %u scale %u (%u,%u): got %d %d %d %d, want %d %d %d %d\n", i, s, x, y,
                            got[(y * w + x) * 4], got[(y * w + x) * 4 + 1], got[(y * w + x) * 4 + 2],
                            got[(y * w + x) * 4 + 3], e[0], e[1], e[2], e[3]);
            }
        }
    pvk_image_free(c->v, &im);
    free(got);
    return bad;
}

static void t_screens(uint32_t scale)
{
    ctx c = make(scale, 0, 0);
    program(&c, 0);
    target(&c, COLOR);
    fill(&c, COLOR, W * H * 4, 0x11223344, 4);
    float a[4] = {(float)k(200), (float)k(100), (float)k(50), (float)k(255)};
    float b[4] = {(float)k(20), (float)k(220), (float)k(90), (float)k(255)};
    vtx q[12];
    quad(q, 8, 16, 40, 48, -0.5f, a, 0, 0, 1, 1);
    quad(q + 6, 48, 2, 60, 10, -0.5f, b, 0, 0, 1, 1);   // (off-centre: a wrong flip or turn moves it)
    draw(&c, q, 12, 0);
    // a flipped transfer into a 240 x 400 linear buffer (the 64 x 64 corner; the rest keeps memory)
    const uint32_t dims = W | H << 16, top_dims = 240 | 400u << 16, flags = 1;
    memset(G(FB_TOP), 0x5A, TOP_LEN);
    memset(G(REF), 0x5A, TOP_LEN);
    gfxhost_pica_display_transfer(c.p, COLOR, FB_TOP, dims, top_dims, flags);
    // a 2x2 downscale into RGB565 (32 x 32)
    const uint32_t sflags = 2u << 24 | (uint32_t)PICA_CF_RGB565 << 12;
    gfxhost_pica_display_transfer(c.p, COLOR, FB_SMALL, dims, dims, sflags);
    pica_vk_stats st;
    pica_vk_get_stats(c.v, &st);
    CHECK(st.gpu_transfers == 2);
    // the CPU path's bytes from the same colour buffer
    gfxhost_pica_sync(c.p, COLOR, W * H * 4, 0);
    cpu_transfer(COLOR, REF, dims, top_dims, flags);
    cpu_transfer(COLOR, REF_SMALL, dims, dims, sflags);
    gfxhost_pica_sync(c.p, FB_TOP, TOP_LEN, 0);
    gfxhost_pica_sync(c.p, FB_SMALL, SMALL_LEN, 0);
    CHECK(!memcmp(G(FB_TOP), G(REF), TOP_LEN));
    int sbad = 0;
    for (uint32_t i = 0; i < SMALL_LEN; i += 2) {   // (the box filter's rounding may differ by one RGB565 step)
        uint8_t g4[4], r4[4];
        pica_cf_decode(PICA_CF_RGB565, G(FB_SMALL + i), g4);
        pica_cf_decode(PICA_CF_RGB565, G(REF_SMALL + i), r4);
        for (int ch = 0; ch < 3; ch++)
            sbad += abs(g4[ch] - r4[ch]) > (ch == 1 ? 4 : 8);
    }
    CHECK(sbad == 0);
    if (sbad)
        fprintf(stderr, "  transfer downscale scale %u: %d channels off by more than one step\n", scale, sbad);
    // the screens: top = the transfer's buffer (on the GPU), bottom = an RGB565 buffer the CPU wrote
    for (uint32_t x = 0; x < 320; x++)
        for (uint32_t y = 0; y < 240; y++) {
            uint16_t v = (uint16_t)(x * 7 + y * 3 + (x >> 4) * 1031);
            G(FB_BOT + x * 480 + y * 2)[0] = (uint8_t)v, G(FB_BOT + x * 480 + y * 2)[1] = (uint8_t)(v >> 8);
        }
    gfxhost_pica_set_framebuffer(c.p, 0, 0, FB_TOP, FB_TOP, 240 * 4, PICA_CF_RGBA8);
    gfxhost_pica_set_framebuffer(c.p, 1, 0, FB_BOT, FB_BOT, 240 * 2, PICA_CF_RGB565);
    int t = check_screen(&c, 0, FB_TOP, PICA_CF_RGBA8, 240 * 4), u = check_screen(&c, 1, FB_BOT, PICA_CF_RGB565, 480);
    CHECK(t == 0);
    CHECK(u == 0);
    gfxhost_pica_set_framebuffer(c.p, 1, 0, 0, 0, 0, 0);
    CHECK(check_screen(&c, 1, 0, 0, 0) == 0);   // (no buffer: black)
    if (scale == 1) {   // a scale change keeps what was drawn: the top screen again at 2x
        CHECK(pica_vk_set_scale(c.v, 2) == 0 && pica_vk_scale(c.v) == 2);
        CHECK(check_screen(&c, 0, FB_TOP, PICA_CF_RGBA8, 240 * 4) == 0);
        pica_vk_get_stats(c.v, &st);
        CHECK(st.rescales == 1);
    }
    pica_vk_get_stats(c.v, &st);
    fprintf(stderr, "pica_vk_gpu: screens scale %u: transfers on the GPU %llu, screen images %llu\n", scale,
            (unsigned long long)st.gpu_transfers, (unsigned long long)st.screens);
    unmake(&c);
}

// ---- widescreen: the top screen's render target with side margins -------------------------------------------------
enum { WCOL = VRAM + 0x520000, WLEN = 240 * 400 * 4, WROWS = 426, WM = (WROWS - 400) / 2 };

// a rectangle of window pixels x0..x1, y0..y1 (from the bottom) of a 240 x 400 buffer at clip w (w = 1: orthographic)
static void wquad(vtx q[6], float x0, float y0, float x1, float y1, float w, const float col[4])
{
    float X0 = x0 / 240 * 2 - 1, X1 = x1 / 240 * 2 - 1, Y0 = y0 / 400 * 2 - 1, Y1 = y1 / 400 * 2 - 1;
    const float cs[4][2] = {{X0, Y0}, {X1, Y0}, {X1, Y1}, {X0, Y1}};
    static const int order[6] = {0, 1, 2, 0, 2, 3};
    for (int i = 0; i < 6; i++) {
        const float *k = cs[order[i]];
        vtx x = {{k[0] * w, k[1] * w, -0.5f * w, w}, {col[0], col[1], col[2], col[3]}, {0, 0, 0, 1}};
        q[i] = x;
    }
}

static const float wa[4] = {(float)(200.5 / 255), (float)(100.5 / 255), (float)(50.5 / 255), 1.0f};
static const float wb[4] = {(float)(20.5 / 255), (float)(220.5 / 255), (float)(90.5 / 255), 1.0f};

// the scene: a fill, an orthographic quad inside, a perspective one (w 2) from 10 pixels below the window's bottom,
// a quad through a viewport over the lower half (not widened); then a transfer into linear rows at FB_TOP
static void wide_scene(ctx *c, int cpu, uint32_t rows)
{
    CHECK(pica_vk_set_wide(c->v, rows) == 0 && pica_vk_wide(c->v) == rows);
    program(c, cpu);
    target(c, WCOL);
    R(c, PICA_REG_FB_DIMENSIONS, 240 | (400 - 1) << 12);
    R(c, PICA_REG_VIEWPORT_WIDTH, pica_to_f24(120.0f));
    R(c, PICA_REG_VIEWPORT_HEIGHT, pica_to_f24(200.0f));
    for (int f = 0; f < 2; f++) {   // (two frames: the second fill clears the margins on the GPU, as a game's each frame)
        R(c, PICA_REG_VIEWPORT_HEIGHT, pica_to_f24(200.0f));
        fill(c, WCOL, WLEN, 0x11223344, 4);
        vtx q[12];
        wquad(q, 40, 100, 80, 140, 1.0f, wa);
        wquad(q + 6, 100, -10, 140, 20, 2.0f, wb);
        draw(c, q, 12, 0);
        R(c, PICA_REG_VIEWPORT_HEIGHT, pica_to_f24(100.0f));   // (a viewport over rows 0..199 only)
        wquad(q, 160, 20, 200, 60, 2.0f, wa);                   // (in its own 400-row clip space: window rows 10..30)
        draw(c, q, 6, 0);
        gfxhost_pica_display_transfer(c->p, WCOL, FB_TOP, 240 | 400u << 16, 240 | 400u << 16, 0);
    }
}

static void t_wide(uint32_t scale, int cpu)
{
    static uint8_t off_mem[WLEN], off_fb[WLEN];
    ctx c = make(scale, 0, 0);
    CHECK(pica_vk_set_wide(c.v, 400) == -1 && pica_vk_set_wide(c.v, 427) == -1 && pica_vk_set_wide(c.v, 1026) == -1);
    wide_scene(&c, cpu, 0);
    gfxhost_pica_sync(c.p, WCOL, WLEN, 0);
    gfxhost_pica_sync(c.p, FB_TOP, WLEN, 0);
    memcpy(off_mem, G(WCOL), WLEN);
    memcpy(off_fb, G(FB_TOP), WLEN);
    pica_vk_stats st0;
    pica_vk_get_stats(c.v, &st0);
    CHECK(st0.wide_draws == 0);
    memset(G(WCOL), 0, WLEN);
    memset(G(FB_TOP), 0, WLEN);
    wide_scene(&c, cpu, WROWS);
    pica_vk_stats st;
    pica_vk_get_stats(c.v, &st);
    CHECK(st.wide_draws == 2);                             // (the full viewport's draws; the half ones only moved)
    CHECK(st.gpu_transfers == st0.gpu_transfers + 2);
    uint32_t w, h, s = scale;
    pica_vk_screen_size(c.v, 0, &w, &h);
    CHECK(w == WROWS * s && h == 240 * s);
    // the screen: the transfer's linear rows with their margins
    gfxhost_pica_set_framebuffer(c.p, 0, 0, FB_TOP, FB_TOP, 240 * 4, PICA_CF_RGBA8);
    pvk_image im;
    uint8_t *got = malloc((size_t)w * h * 4);
    int bad = !got || pvk_image_make(c.v, &im, VK_FORMAT_R8G8B8A8_UNORM, w, h,
                                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                     VK_IMAGE_ASPECT_COLOR_BIT);
    if (!bad)
        bad = pica_vk_screen(c.v, 0, im.view) || read_image(&c, &im, got);
    CHECK(!bad);
    // memory: what the CPU reads back is the same as without widescreen (orthographic, perspective and the half
    // viewport's quad at the same pixels; the margins never reach memory)
    gfxhost_pica_sync(c.p, WCOL, WLEN, 0);
    gfxhost_pica_sync(c.p, FB_TOP, WLEN, 0);
    CHECK(!memcmp(G(WCOL), off_mem, WLEN));
    CHECK(!memcmp(G(FB_TOP), off_fb, WLEN));
    uint8_t bg[4], e[4];
    pica_cf_decode(PICA_CF_RGBA8, (const uint8_t[]){0x44, 0x33, 0x22, 0x11}, bg);
    bg[3] = 255;
    int cbad = 0, mbad = 0, mb = 0;
    for (uint32_t y = 0; !bad && y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t xs = x / s, ys = y / s;
            const uint8_t *g = got + ((size_t)y * w + x) * 4;
            if (xs >= WM && xs < WM + 400) {   // the centre: the panel's read of memory
                panel(FB_TOP, PICA_CF_RGBA8, 240 * 4, xs - WM, ys, e);
                cbad += memcmp(g, e, 4) != 0;
                continue;
            }
            // the margins: the fill, and the perspective quad's 10 rows below the window (screen x 413..422,
            // buffer columns 100..139 = screen y 100..139); edges left out
            int in_b = xs >= WM + 401 && xs <= WM + 408 && ys >= 102 && ys <= 137;
            int near_b = xs >= WM + 399 && xs <= WM + 410 && ys >= 98 && ys <= 141;
            if (in_b) {
                const uint8_t want[4] = {20, 220, 90, 255};
                mbad += memcmp(g, want, 4) != 0, mb++;
            } else if (!near_b) {
                mbad += memcmp(g, bg, 4) != 0;
            }
        }
    CHECK(cbad == 0);
    CHECK(mbad == 0 && mb > 0);
    if (cbad || mbad)
        fprintf(stderr, "  wide scale %u cpu %d: centre %d wrong, margins %d wrong (%d of the quad)\n", scale, cpu, cbad,
                mbad, mb);
    // a buffer the CPU wrote (no margins): the centre, black sides
    memcpy(G(REF), G(FB_TOP), WLEN);
    gfxhost_pica_set_framebuffer(c.p, 0, 0, REF, REF, 240 * 4, PICA_CF_RGBA8);
    bad = pica_vk_screen(c.v, 0, im.view) || read_image(&c, &im, got);
    int sbad = 0;
    for (uint32_t y = 0; !bad && y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t xs = x / s;
            uint8_t blk[4] = {0, 0, 0, 255};
            if (xs >= WM && xs < WM + 400)
                panel(REF, PICA_CF_RGBA8, 240 * 4, xs - WM, y / s, blk);
            sbad += memcmp(got + ((size_t)y * w + x) * 4, blk, 4) != 0;
        }
    CHECK(!bad && sbad == 0);
    pvk_image_free(c.v, &im);
    free(got);
    // off again: the screen is 400 across and shows memory
    CHECK(pica_vk_set_wide(c.v, 0) == 0);
    pica_vk_screen_size(c.v, 0, &w, &h);
    CHECK(w == 400 * s);
    gfxhost_pica_set_framebuffer(c.p, 0, 0, FB_TOP, FB_TOP, 240 * 4, PICA_CF_RGBA8);
    CHECK(check_screen(&c, 0, FB_TOP, PICA_CF_RGBA8, 240 * 4) == 0);
    fprintf(stderr, "pica_vk_gpu: widescreen scale %u %s vertices: widened draws %llu, margins checked %d px\n", scale,
            cpu ? "CPU" : "GPU", (unsigned long long)st.wide_draws, mb);
    unmake(&c);
}

int main(void)
{
    vram = calloc(1, VRAM_SIZE);
    fcram = calloc(1, FCRAM_SIZE);
    if (!vram || !fcram)
        return 2;
    if (setup()) {
        printf("pica_vk_gpu: SKIP (no Vulkan 1.3 device)\n");
        return 0;
    }
    static uint8_t one[W * H * 4], two[W * H * 4], cpu[W * H * 4], d24[W * H * 4], d32[W * H * 4];
    t_flat(1, 0, 0, 0, one);
    t_flat(1, 0, 1, 0, NULL);
    t_flat(1, 0, 2, 0, NULL);
    t_flat(1, 0, 0, 1, NULL);
    t_flat(2, 0, 0, 0, two);
    CHECK(!memcmp(one, two, sizeof one));
    t_flat(1, 1, 0, 0, cpu);
    CHECK(!memcmp(one, cpu, sizeof one));
    t_tev();
    t_texture();
    t_alpha_blend_logic();
    t_depth(0, d24);
    t_depth(1, d32);
    int dd = 0;
    for (int i = 0; i < W * H * 4; i += 4) {
        uint32_t a = d24[i] | d24[i + 1] << 8 | d24[i + 2] << 16, b = d32[i] | d32[i + 1] << 8 | d32[i + 2] << 16;
        if (abs((int)a - (int)b) > 2 || d24[i + 3] != d32[i + 3])
            dd++;
    }
    CHECK(dd == 0);
    t_fog();
    t_lighting(0);
    t_lighting(1);
    t_screens(1);
    t_screens(2);
    t_wide(1, 0);
    t_wide(2, 0);
    t_wide(1, 1);
    printf("pica_vk_gpu: %d checks, %d failed, %d rounding ties\n", checks, fails, ties);
    printf("pica_vk_gpu: %s\n", fails ? "FAIL" : "PASS");
    shaderc_compiler_release(sc);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    return fails ? 1 : 0;
}
