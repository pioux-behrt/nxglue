// SPDX-License-Identifier: MIT
// gfx-host PICA200 fragment stages (pica-vk, G3): what a draw's fragment shader reads, worked out on the CPU from the
// register file and the raw lookup tables (fs_gen.c, no Vulkan here: t_core_pica tests it), and the shader texts
// (the carried raster.frag, the pass-through vertex form). Library-internal; may change at any time.
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs, lighting.rs, proctex.rs, fog.rs, blend.rs (MIT,
// (c) 2026 fearkov), re-implemented in C. PROVENANCE row "pica".
#ifndef GFXHOST_PICA_FS_H
#define GFXHOST_PICA_FS_H
#include "pica.h"

enum {
    // the Draw uniform block of raster.frag (std140): tev[12], misc, units[3], flags, light_config, light_flags,
    // lookups[7], global_ambient, lights[8] (9 vec4 each), proctex[2], fog
    PICA_FS_UBO_WORDS = 12 * 4 + 4 + 3 * 4 + 4 + 328 + 8 + 4,
    PICA_FS_CONSTANTS = 32,          // raster.frag's specialization constants
    PICA_FS_DYNAMIC = 29,            // the constant that makes it the generic shader
    PICA_FS_WRITES_DEPTH = 4,        // the depth mode bit of the build that writes gl_FragDepth
    // the Tables storage buffer, in vec2: 24 x 256 lighting, 3 x 128 proctex maps, 256 x 2 proctex colours,
    // 256 x 2 their steps, 128 fog
    PICA_FS_TABLE_VEC2 = 24 * 256 + 3 * 128 + 2 * 256 + 2 * 256 + 128,
};

// registers the fragment side reads
enum {
    PICA_REG_DEPTHMAP_ENABLE = 0x06D,
    PICA_REG_TEX_UNIT0 = 0x081, PICA_REG_TEX_UNIT1 = 0x091, PICA_REG_TEX_UNIT2 = 0x099,
    PICA_REG_LIGHTING_ENABLE = 0x08F,
    PICA_REG_PROCTEX_CONFIG = 0x0A8,
    PICA_REG_TEV0 = 0x0C0, PICA_REG_TEV1 = 0x0C8, PICA_REG_TEV2 = 0x0D0, PICA_REG_TEV3 = 0x0D8,
    PICA_REG_TEV4 = 0x0F0, PICA_REG_TEV5 = 0x0F8,
    PICA_REG_TEV_UPDATE = 0x0E0,     // buffer update bits 8-15, fog mode bits 0-2, fog flip bit 16
    PICA_REG_FOG_COLOR = 0x0E1,
    PICA_REG_TEV_BUFFER_COLOR = 0x0FD,
    PICA_REG_COLOR_OPERATION = 0x100,
    PICA_REG_BLEND_FUNC = 0x101,
    PICA_REG_LOGIC_OP = 0x102,
    PICA_REG_BLEND_COLOR = 0x103,
    PICA_REG_ALPHA_TEST = 0x104,
    PICA_REG_STENCIL_TEST = 0x105,
    PICA_REG_STENCIL_OP = 0x106,
    PICA_REG_DEPTH_COLOR_MASK = 0x107,
    PICA_REG_COLOR_BUFFER_WRITE = 0x113,
    PICA_REG_DEPTH_STENCIL_WRITE = 0x115,
    PICA_REG_LIGHTS = 0x140,         // 8 lights x 16 words
    PICA_REG_GLOBAL_AMBIENT = 0x1C0,
    PICA_REG_LIGHT_COUNT = 0x1C2,
    PICA_REG_LIGHT_CONFIG0 = 0x1C3,
    PICA_REG_LIGHT_CONFIG1 = 0x1C4,
    PICA_REG_LIGHTING_DISABLE = 0x1C6,
    PICA_REG_LUT_ABSOLUTE = 0x1D0,
    PICA_REG_LUT_INPUT = 0x1D1,
    PICA_REG_LUT_SCALE = 0x1D2,
    PICA_REG_LIGHT_SLOTS = 0x1D9,
};

// the depth map: z/w * scale + offset; a w-buffer multiplies by w
typedef struct pica_depth_map {
    float scale, offset;
    int w_buffer;
} pica_depth_map;
PICA_HIDDEN void pica_fs_depth_map(const uint32_t *regs, pica_depth_map *out);

// the depth / stencil / colour state of a draw, as the raster pipeline needs it
typedef struct pica_fs_state {
    uint32_t color_mask;     // RGBA write bits (bit 0 = R)
    uint8_t depth_test, depth_write, depth_func;   // depth_func: PICA compare 0..7 (never..gequal); 1 = always
    uint8_t stencil_test;    // only with a depth buffer that has stencil
    uint8_t writable;        // GPUREG_DEPTHBUFFER_WRITE: depth / stencil may change
    uint8_t uses_depth;      // the draw reads or writes the depth buffer
    uint8_t blend;           // blending (else the logic op)
    uint8_t logic_op;        // 0..15 (PICA = Vulkan numbering after the table in fs_gen.c); 3 = copy = none
    uint32_t blend_func;     // GPUREG_BLEND_FUNC & 0xFFFF0707
    uint8_t cull;            // 0 none, 1 front (as the reference names them), 2 back
    uint8_t writes_depth;    // the fragment shader writes gl_FragDepth
    float depth_min, depth_max;   // the viewport's depth range
} pica_fs_state;
// has_stencil: the draw's depth buffer is D24S8. *mapped_ok: the depth map fits a viewport (both ends inside 0..1)
PICA_HIDDEN void pica_fs_state_read(const uint32_t *regs, int has_depth, int has_stencil, pica_fs_state *out);
// the Vulkan logic op of a PICA one (VkLogicOp values; same numbering as the PICA's except the table in fs_gen.c)
PICA_HIDDEN uint32_t pica_fs_vk_logic_op(uint32_t pica_op);

// the Draw uniform words. tex_enabled: the units that have a texture bound (bits 0-2)
PICA_HIDDEN void pica_fs_ubo(const gfxhost_pica *p, const uint32_t *regs, uint32_t tex_enabled,
                             uint32_t out[PICA_FS_UBO_WORDS]);
// the specialization constants (DYNAMIC 0) of the draw, and the generic form's (DYNAMIC 1, keeps proctex, lighting
// and the depth build)
PICA_HIDDEN void pica_fs_constants(const uint32_t *regs, uint32_t tex_enabled, int writes_depth,
                                   uint32_t out[PICA_FS_CONSTANTS]);
PICA_HIDDEN void pica_fs_generic(const uint32_t in[PICA_FS_CONSTANTS], uint32_t out[PICA_FS_CONSTANTS]);
// the Tables buffer (PICA_FS_TABLE_VEC2 x 2 floats) from the raw words
PICA_HIDDEN void pica_fs_tables(const gfxhost_pica *p, float *out);
// a generation over the three tables' (changes when any of them changes)
static inline uint64_t pica_fs_tables_gen(const gfxhost_pica *p) { return p->light_gen + p->proctex_gen + p->fog_gen; }

// the fragment shader text (writes_depth: the build that writes gl_FragDepth); static storage
PICA_HIDDEN const char *pica_fs_text(int writes_depth);
// the pass-through vertex form for vertices the CPU shaded (sh_ref: geometry shaders, programs the translator
// refuses): the six semantic vec4 at locations 0..5 in, the same epilogue as sh_glsl's vertex form, its uniform block
// at (set, binding) with the vertex form's layout (PICA_SH_UBO_SIZE)
PICA_HIDDEN const char *pica_fs_passthrough_vs(void);

// sampler state of a texture unit: wrap codes (raw, 3 bits) and filters
typedef struct pica_fs_sampler {
    uint8_t wrap_s, wrap_t;  // 0 clamp to edge, 1 clamp to border (drawn by the shader, edge for the sampler),
                             // 2 repeat, 3 mirrored repeat (4..7 as 0..3, the reference's reading)
    uint8_t mag_linear, min_linear;
} pica_fs_sampler;
PICA_HIDDEN void pica_fs_sampler_read(const uint32_t *regs, uint32_t unit, pica_fs_sampler *out);

#endif
