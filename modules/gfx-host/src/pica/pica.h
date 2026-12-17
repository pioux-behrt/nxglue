// SPDX-License-Identifier: MIT
// gfx-host PICA200 front end, inside the library (include/gfxhost_pica.h is the port's side).
// Design after UprisingRecompiled zakuro-gpu (MIT, (c) 2026 fearkov: lib.rs, registers.rs, raster.rs vertex input,
// texture.rs, format.rs), re-implemented in C. PROVENANCE row "pica".
#ifndef GFXHOST_PICA_INT_H
#define GFXHOST_PICA_INT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "gfxhost_pica.h"

#define PICA_HIDDEN __attribute__((visibility("hidden")))

// ---- registers (internal file, word indices) --------------------------------------------------------------------
enum {
    PICA_REGS = 0x300,
    PICA_EXT_WORDS = 0x1000,

    PICA_REG_FACE_CULLING = 0x040,
    PICA_REG_VIEWPORT_WIDTH = 0x041,
    PICA_REG_VIEWPORT_HEIGHT = 0x043,
    PICA_REG_DEPTH_RANGE = 0x04D,
    PICA_REG_DEPTH_NEAR = 0x04E,
    PICA_REG_SH_OUTPUT_TOTAL = 0x04F,
    PICA_REG_SH_OUTPUT_MAP = 0x050,  // .. 0x056
    PICA_REG_VIEWPORT_XY = 0x068,
    PICA_REG_TEXTURE_CONFIG = 0x080,
    PICA_REG_PROCTEX_INDEX = 0x0AF,
    PICA_REG_PROCTEX_DATA = 0x0B0,   // .. 0x0B7
    PICA_REG_FOG_INDEX = 0x0E6,
    PICA_REG_FOG_DATA = 0x0E8,       // .. 0x0EF
    PICA_REG_COLOR_BUFFER_FORMAT = 0x117,
    PICA_REG_DEPTH_BUFFER_FORMAT = 0x116,
    PICA_REG_DEPTH_BUFFER_ADDR = 0x11C,
    PICA_REG_COLOR_BUFFER_ADDR = 0x11D,
    PICA_REG_FB_DIMENSIONS = 0x11E,
    PICA_REG_LIGHT_INDEX = 0x1C5,
    PICA_REG_LIGHT_DATA = 0x1C8,     // .. 0x1CF
    PICA_REG_ATTR_BASE = 0x200,
    PICA_REG_ATTR_FORMAT_LO = 0x201,
    PICA_REG_ATTR_FORMAT_HI = 0x202,
    PICA_REG_ATTR_LOADER = 0x203,    // 12 loaders x 3 words
    PICA_ATTR_LOADERS = 12,
    PICA_REG_INDEX_ARRAY = 0x227,
    PICA_REG_VERTEX_COUNT = 0x228,
    PICA_REG_GEOSTAGE_CONFIG = 0x229,
    PICA_REG_VERTEX_OFFSET = 0x22A,
    PICA_REG_DRAW_ARRAYS = 0x22E,
    PICA_REG_DRAW_ELEMENTS = 0x22F,
    PICA_REG_FIXED_ATTR_INDEX = 0x232,
    PICA_REG_FIXED_ATTR_DATA = 0x233, // .. 0x235
    PICA_REG_CMDBUF_SIZE0 = 0x238,
    PICA_REG_CMDBUF_ADDR0 = 0x23A,
    PICA_REG_CMDBUF_JUMP0 = 0x23C,
    PICA_REG_CMDBUF_JUMP1 = 0x23D,
    PICA_REG_VS_NUM_ATTR = 0x242,
    PICA_REG_VS_COM_MODE = 0x244,
    PICA_REG_VS_OUTPUT_TOTAL = 0x24A,
    PICA_REG_GS_CONFIG = 0x252,
    PICA_REG_PRIMITIVE_CONFIG = 0x25E,
    PICA_REG_GS_BLOCK = 0x280,
    PICA_REG_VS_BLOCK = 0x2B0,
    PICA_SH_BLOCK_SIZE = 0x2E,

    // offsets inside a shader unit's block
    PICA_SH_BOOL = 0x00,
    PICA_SH_INT = 0x01,              // .. 0x04
    PICA_SH_INPUT_CONFIG = 0x09,
    PICA_SH_ENTRY = 0x0A,
    PICA_SH_INPUT_MAP_LO = 0x0B,
    PICA_SH_INPUT_MAP_HI = 0x0C,
    PICA_SH_OUTPUT_MASK = 0x0D,
    PICA_SH_UNIFORM_INDEX = 0x10,
    PICA_SH_UNIFORM_DATA = 0x11,     // .. 0x18
    PICA_SH_PROGRAM_INDEX = 0x1B,
    PICA_SH_PROGRAM_DATA = 0x1C,     // .. 0x23
    PICA_SH_DESC_INDEX = 0x25,
    PICA_SH_DESC_DATA = 0x26,        // .. 0x2D

    // external registers (byte offsets from 0x1EF00000)
    PICA_EXT_LCD_TOP = 0x400,
    PICA_EXT_LCD_BOTTOM = 0x500,
    PICA_LCD_FB_A_LEFT = 0x68,
    PICA_LCD_FB_A_RIGHT = 0x6C,
    PICA_LCD_FB_FORMAT = 0x70,
    PICA_LCD_FB_SELECT = 0x78,
    PICA_LCD_FB_STRIDE = 0x90,
    PICA_LCD_FB_B_LEFT = 0x94,
    PICA_LCD_FB_B_RIGHT = 0x98,
};

enum {
    PICA_PROGRAM_WORDS = 4096,
    PICA_DESC_WORDS = 128,
    PICA_FLOAT_UNIFORMS = 96,
    PICA_INPUTS = 16,
    PICA_OUTPUTS = 16,
    PICA_LIGHT_TABLES = 24,
    PICA_PROCTEX_TABLES = 8,
    PICA_FOG_ENTRIES = 128,
    PICA_MAX_DRAW_VERTICES = 0x10000,
};

typedef float pica_vec4[4];

// ---- float24 (s1 e7 m16, bias 63) --------------------------------------------------------------------------------
static inline float pica_f24(uint32_t raw)
{
    raw &= 0xFFFFFF;
    uint32_t sign = raw >> 23, exp = (raw >> 16) & 0x7F, man = raw & 0xFFFF, bits;
    float f;
    if (exp == 0)
        bits = sign << 31;  // zero and subnormals read as (signed) zero
    else if (exp == 0x7F)
        bits = (sign << 31) | 0x7F800000u;
    else
        bits = (sign << 31) | ((exp + 64) << 23) | (man << 7);
    memcpy(&f, &bits, 4);
    return raw ? f : 0.0f;
}

// nearest float24 of f (round to nearest even; overflow to infinity, underflow to zero)
static inline uint32_t pica_to_f24(float f)
{
    uint32_t bits;
    memcpy(&bits, &f, 4);
    uint32_t sign = bits >> 31;
    int32_t exp = (int32_t)((bits >> 23) & 0xFF);
    uint32_t man = bits & 0x7FFFFF;
    if (exp == 0xFF)
        return (sign << 23) | (0x7Fu << 16) | (man ? 1 : 0);
    if (exp == 0)
        return sign << 23;
    uint32_t m = man >> 7, rest = man & 0x7F;
    if (rest > 0x40 || (rest == 0x40 && (m & 1)))
        m++;
    int32_t e = exp - 64;
    if (m == 0x10000) { m = 0; e++; }
    if (e >= 0x7F)
        return (sign << 23) | (0x7Fu << 16);
    if (e <= 0)
        return sign << 23;
    return (sign << 23) | ((uint32_t)e << 16) | m;
}

// four float24 values packed in three words, w first: the format of float uniforms and fixed attributes
static inline void pica_unpack_f24x4(const uint32_t w[3], float out[4])
{
    out[0] = pica_f24(w[2] & 0xFFFFFF);
    out[1] = pica_f24(((w[1] & 0xFFFF) << 8) | (w[2] >> 24));
    out[2] = pica_f24(((w[0] & 0xFF) << 16) | (w[1] >> 16));
    out[3] = pica_f24(w[0] >> 8);
}

static inline void pica_pack_f24x4(const float v[4], uint32_t w[3])
{
    uint32_t x = pica_to_f24(v[0]), y = pica_to_f24(v[1]), z = pica_to_f24(v[2]), ww = pica_to_f24(v[3]);
    w[0] = (ww << 8) | (z >> 16);
    w[1] = ((z & 0xFFFF) << 16) | (y >> 8);
    w[2] = ((y & 0xFF) << 24) | x;
}

// ---- memory -----------------------------------------------------------------------------------------------------
PICA_HIDDEN void pica_mem_read(const gfxhost_pica_mem *m, uint32_t paddr, void *dst, uint32_t len);
PICA_HIDDEN void pica_mem_write(const gfxhost_pica_mem *m, uint32_t paddr, const void *src, uint32_t len);

// ---- shader units -----------------------------------------------------------------------------------------------
typedef struct pica_unit {
    uint32_t code[PICA_PROGRAM_WORDS];
    uint32_t desc[PICA_DESC_WORDS];
    pica_vec4 f[PICA_FLOAT_UNIFORMS];
    uint8_t i[4][4];
    uint16_t b;
    uint32_t entry;
    // generations: go up when the words change, for the translator's and renderer's caches
    uint64_t code_gen, uniform_gen;
    // upload cursors
    uint32_t code_at, desc_at, f_index, f_comp, f_wide, f_stage[4];
} pica_unit;

// ---- the renderer slot (G3 fills it; tests record through it) -----------------------------------------------------
enum { PICA_DRAW_ARRAYS = 0, PICA_DRAW_ELEMENTS = 1, PICA_DRAW_IMMEDIATE = 2 };

typedef struct pica_draw {
    const uint32_t *regs;            // PICA_REGS words at the draw
    const pica_unit *vs, *gs;
    const pica_vec4 *fixed;          // 16 fixed attribute values
    uint32_t kind;                   // PICA_DRAW_*
    uint32_t count;                  // vertices the draw names (indices for ELEMENTS)
    uint32_t topology;               // 0 list, 1 strip, 2 fan, 3 geometry-shader primitives
    const pica_vec4 (*imm)[PICA_INPUTS];  // IMMEDIATE: count vertices of attributes (not yet mapped to inputs)
} pica_draw;

typedef struct pica_sink {
    void *user;
    void (*draw)(void *user, gfxhost_pica *p, const pica_draw *d);
    // memory the CPU path is about to read (write = 0) or overwrite (write = 1): bring it up to date
    void (*sync)(void *user, uint32_t paddr, uint32_t len, int write);
    // memory the CPU path changed: drop or refresh what the renderer holds of it
    void (*wrote)(void *user, uint32_t paddr, uint32_t len);
    // the renderer may do a GX operation itself: return 1 when it did (the CPU path is skipped)
    int (*fill)(void *user, uint32_t start, uint32_t end, uint32_t value, uint32_t width);
    int (*transfer)(void *user, uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags);
    // gfxhost_pica_destroy: the renderer goes with the pica (its owner frees it; the sink is cleared after)
    void (*release)(void *user);
} pica_sink;

typedef struct pica_lcd {
    uint32_t a_left, a_right, b_left, b_right, stride, format, active;
} pica_lcd;

struct gfxhost_pica {
    gfxhost_pica_mem mem;
    pica_sink sink;
    uint32_t regs[PICA_REGS];
    uint32_t ext[PICA_EXT_WORDS];
    pica_lcd lcd[2];
    pica_unit vs, gs;
    pica_vec4 fixed[16];
    uint32_t fixed_stage[3], fixed_words;
    // immediate mode: the vertex being sent, and the finished ones waiting for the next state change
    pica_vec4 imm_attr[PICA_INPUTS];
    uint32_t imm_next;
    pica_vec4 (*imm)[PICA_INPUTS];
    uint32_t imm_count, imm_cap;
    // lookup tables, raw words as written (the renderer decodes them)
    uint32_t light[PICA_LIGHT_TABLES][256];
    uint32_t proctex[PICA_PROCTEX_TABLES][256];
    uint32_t fog[PICA_FOG_ENTRIES];
    uint64_t light_gen, proctex_gen, fog_gen;
    // command list scratch
    uint32_t *words;
    uint32_t words_cap;
    int jump_pending;
    uint32_t jump_addr, jump_size;
    // scratch the CPU GX path reuses
    uint8_t *scratch;
    uint32_t scratch_cap;
    gfxhost_pica_stats stats;
};

// ---- cmd.c ------------------------------------------------------------------------------------------------------
PICA_HIDDEN void pica_write_reg(gfxhost_pica *p, uint32_t reg, uint32_t value, uint32_t mask);
PICA_HIDDEN void pica_flush_immediate(gfxhost_pica *p);
PICA_HIDDEN void pica_set_sink(gfxhost_pica *p, const pica_sink *sink);
PICA_HIDDEN uint8_t *pica_scratch(gfxhost_pica *p, uint32_t len);

// ---- tex.c: colour and texture formats ----------------------------------------------------------------------------
enum {  // colour buffer / LCD / transfer formats (transfer and LCD numbering)
    PICA_CF_RGBA8 = 0, PICA_CF_RGB8 = 1, PICA_CF_RGB565 = 2, PICA_CF_RGB5A1 = 3, PICA_CF_RGBA4 = 4,
};
enum {
    PICA_TF_RGBA8 = 0, PICA_TF_RGB8, PICA_TF_RGBA5551, PICA_TF_RGB565, PICA_TF_RGBA4, PICA_TF_LA8, PICA_TF_HILO8,
    PICA_TF_L8, PICA_TF_A8, PICA_TF_LA4, PICA_TF_L4, PICA_TF_A4, PICA_TF_ETC1, PICA_TF_ETC1A4, PICA_TF_COUNT,
};

PICA_HIDDEN uint32_t pica_cf_from_raw(uint32_t raw);           // transfer / LCD numbering (4..7 = RGBA4)
PICA_HIDDEN uint32_t pica_cf_from_color_buffer(uint32_t raw);  // GPUREG_COLORBUFFER_FORMAT numbering
PICA_HIDDEN uint32_t pica_cf_bpp(uint32_t cf);
PICA_HIDDEN void pica_cf_decode(uint32_t cf, const uint8_t *src, uint8_t rgba[4]);
PICA_HIDDEN void pica_cf_encode(uint32_t cf, const uint8_t rgba[4], uint8_t *dst);

static inline uint32_t pica_morton(uint32_t x, uint32_t y)
{
    x &= 7; y &= 7;
    return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}
// byte offset of pixel (x, y) in an 8x8-tiled image width pixels wide
static inline uint32_t pica_tiled_offset(uint32_t x, uint32_t y, uint32_t width, uint32_t bpp)
{
    return ((y / 8) * (width / 8) + x / 8) * 64 * bpp + pica_morton(x, y) * bpp;
}

PICA_HIDDEN uint32_t pica_tf_bits(uint32_t tf);  // bits per texel; 0 for an unknown format
// bytes of a width x height level (whole 8x8 tiles), 0 for an unknown format
PICA_HIDDEN uint32_t pica_tf_size(uint32_t tf, uint32_t width, uint32_t height);
// decodes a tiled texture level into width*height RGBA8 texels, top row first as stored (row 0 = first tile row).
// width and height are multiples of 8; returns 0, or -1 when len is short or the format unknown (out zeroed).
PICA_HIDDEN int pica_tf_decode(uint32_t tf, const uint8_t *src, uint32_t len, uint32_t width, uint32_t height,
                               uint8_t *out);
// one texel (any size; out of range = 0)
PICA_HIDDEN void pica_tf_texel(uint32_t tf, const uint8_t *src, uint32_t len, uint32_t width, uint32_t x, uint32_t y,
                               uint8_t rgba[4]);

typedef struct pica_tex_unit {
    uint32_t enabled, addr, width, height, format, params, lod, border, levels;
} pica_tex_unit;
// texture unit 0..2 as the registers describe it
PICA_HIDDEN void pica_tex_unit_read(const uint32_t *regs, uint32_t unit, pica_tex_unit *out);

// ---- vtx.c: vertex input, assembly, clipping ----------------------------------------------------------------------
typedef struct pica_vtx_field {
    uint8_t type;      // 0 s8, 1 u8, 2 s16, 3 f32
    uint8_t count;     // 1..4
    uint8_t reg;       // input register
    uint8_t offset;    // byte offset in the loader's vertex
} pica_vtx_field;

typedef struct pica_vtx_loader {
    uint32_t offset, stride, size, nfields;
    pica_vtx_field fields[12];
} pica_vtx_loader;

typedef struct pica_vtx_plan {
    uint32_t base;                      // attribute base (physical)
    pica_vec4 tmpl[PICA_INPUTS];        // inputs no array feeds: fixed values or (0,0,0,1)
    uint32_t nloaders;
    pica_vtx_loader loaders[PICA_ATTR_LOADERS];
} pica_vtx_plan;

PICA_HIDDEN void pica_vtx_plan_build(pica_vtx_plan *plan, const uint32_t *regs, const pica_vec4 *fixed);
PICA_HIDDEN void pica_vtx_fetch(const pica_vtx_plan *plan, const gfxhost_pica_mem *mem, uint32_t index,
                                pica_vec4 out[PICA_INPUTS]);
// the vertex numbers a draw uses, in draw order (count of them). ELEMENTS reads the index buffer; ARRAYS counts from
// GPUREG_VERTEX_OFFSET. Returns count, or 0 for an empty / oversized draw.
PICA_HIDDEN uint32_t pica_vtx_indices(const uint32_t *regs, const gfxhost_pica_mem *mem, int indexed, uint32_t *out);
// immediate-mode attributes (count of them) placed in input registers by the vertex unit's input map
PICA_HIDDEN void pica_vtx_map_inputs(const uint32_t *regs, const pica_vec4 *attrs, pica_vec4 out[PICA_INPUTS]);
// triangles of count vertices for topology 0 (list; also 3), 1 (strip), 2 (fan): 3 vertex positions each into out
// (room for 3 * count). Returns the number of indices written.
PICA_HIDDEN uint32_t pica_assemble(uint32_t topology, uint32_t count, uint32_t *out);

// the semantic each shader output component carries: for semantic s (0..23), (register << 2 | component), or 0xFF
typedef struct pica_outmap {
    uint8_t slot[24];
    uint32_t total;
} pica_outmap;
PICA_HIDDEN void pica_outmap_read(const uint32_t *regs, pica_outmap *out);

// clips a triangle to the PICA's volume (w >= 1e-5, z <= 0, z + w >= 0). Each vertex is n floats, clip x y z w first;
// out has room for 9 vertices. Returns the polygon's vertex count (0 when nothing is left).
PICA_HIDDEN uint32_t pica_clip_triangle(const float *a, const float *b, const float *c, uint32_t n, float *out);

#endif
