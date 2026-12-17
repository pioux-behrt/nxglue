// SPDX-License-Identifier: MIT
// gfx-host PICA200 Vulkan raster (pica-vk): what vk_dev.c, vk_surf.c, vk_pipe.c and vk_draw.c share.
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs (MIT, (c) 2026 fearkov), re-implemented in C.
#ifndef GFXHOST_PICA_VK_INT_H
#define GFXHOST_PICA_VK_INT_H
#include "vk.h"
#include "../fs.h"
#include "../sh.h"

enum {
    PVK_RING_BYTES = 32u << 20,     // per batch: vertices, indices, uniforms, tables, staging
    PVK_SURFACES = 64,
    PVK_TEXTURES = 128,
    PVK_SAMPLERS = 32,
    PVK_PIPELINES = 1024,
    PVK_VS_MODULES = 256,
    PVK_SETS = 2048,                // descriptor sets per batch
    PVK_ALIGN = 256,
    PVK_VTX_GPU = 16 * 16,          // bytes per vertex: the 16 input registers
    PVK_VTX_CPU = 6 * 16,           // bytes per vertex: the six semantic vec4
};

typedef struct pvk_buf {
    VkBuffer buf;
    VkDeviceMemory mem;
    uint8_t *map;
    VkDeviceSize size;
} pvk_buf;

typedef struct pvk_image {
    VkImage img;
    VkDeviceMemory mem;
    VkImageView view;
    VkFormat format;
    uint32_t w, h;                  // pixels of the image (scaled for surfaces)
} pvk_image;

enum { PVK_DEPTH = 0x10 };          // surface fmt: PICA_CF_* for colour, PVK_DEPTH | depth format (0 D16, 2 D24, 3 D24S8)
enum { PVK_SURF_LINEAR = 1, PVK_SURF_DISCARD = 2,   // pvk_surface_ex: linear rows; the caller overwrites it all (no upload)
       PVK_SURF_WIDE = 4 };                         // (widescreen) a linear surface with the side margins (tiled: by size)

typedef struct pvk_surf {
    int used;
    uint32_t addr, width, height, fmt, bpp, bytes;
    pvk_image im;
    int valid;                      // the image holds what memory has (uploaded, drawn or cleared since)
    int gpu_dirty;                  // drawn or cleared since memory last got it back
    int linear;                     // (G4) rows of pixels in memory order (a display transfer's output), not 8x8 tiles
    uint32_t mrg;                   // (widescreen) extra rows on each side with no memory (1x units): image row
                                    // (r + mrg) x scale is memory row r; 0: none
    uint64_t last_use;
} pvk_surf;

typedef struct pvk_tex {
    int used;
    uint32_t addr, width, height, fmt;
    uint64_t hash;
    pvk_image im;
    uint64_t last_use;
} pvk_tex;

typedef struct pvk_pipe_key {
    uint64_t vs;                    // the vertex module (VkShaderModule handle; the pass-through form for CPU vertices)
    uint32_t cpu_vertices;          // vertex input: 1 = six semantic vec4, 0 = sixteen input registers
    uint32_t frag[PICA_FS_CONSTANTS];
    uint32_t color_mask, blend, blend_func, logic_op;
    uint32_t depth_format;          // VkFormat of the depth attachment, 0 = none
    uint32_t depth_test, depth_write, depth_func;
    uint32_t stencil_test, stencil_func, stencil_ops;
    uint32_t cull;
} pvk_pipe_key;

typedef struct pvk_pipe {
    pvk_pipe_key key;
    uint64_t hash;
    VkPipeline pipe;
} pvk_pipe;

typedef struct pvk_vs {
    uint64_t hash;                  // of the program and descriptors (pica_sh_hash)
    uint32_t entry;
    pica_outmap outmap;
    VkShaderModule mod;             // VK_NULL_HANDLE: not translated, the CPU shades it
    int cpu;
} pvk_vs;

typedef struct pvk_sampler {
    uint32_t key;
    VkSampler s;
} pvk_sampler;

struct pica_vk {
    pica_vk_cfg cfg;
    uint32_t scale;
    uint32_t wide;                  // (widescreen) the top screen's rows, 0: off (pica_vk_set_wide)
    VkPhysicalDeviceMemoryProperties memprops;
    VkFormat d24;                   // D24 / D24S8 storage
    int logic_ops;                  // the device has logicOp
    VkDeviceSize ubo_align, ssbo_align;
    // batch
    VkCommandPool cpool;
    VkCommandBuffer cmd;
    VkFence fence;
    int recording;
    pvk_buf ring;
    VkDeviceSize ring_at;
    VkDescriptorPool dpool;
    uint32_t sets_used;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    // rendering
    int rendering;
    int r_color, r_depth;           // surfaces of the open rendering (-1: none)
    VkPipeline bound;
    // tables staged in this batch
    uint64_t tables_gen;
    VkDeviceSize tables_at;
    int tables_staged;
    // caches
    pvk_surf surf[PVK_SURFACES];
    pvk_tex tex[PVK_TEXTURES];
    pvk_sampler samplers[PVK_SAMPLERS];
    uint32_t nsamplers;
    pvk_pipe *pipes;
    uint32_t npipes;
    pvk_vs vs[PVK_VS_MODULES];
    uint32_t nvs;
    VkShaderModule fs_mod[2];       // raster.frag, without / with gl_FragDepth
    VkShaderModule pass_vs;         // the pass-through vertex form
    pvk_image dummy;                // 1x1 texture for units that are off
    VkSampler dummy_sampler;
    // (G4) the screen pass: a compute pipeline turning a scanned-out buffer upright into a screen image
    VkDescriptorSetLayout scr_dsl;
    VkPipelineLayout scr_layout;
    VkPipeline scr_pipe;
    // the vertex unit's translation, by generation
    uint64_t vs_gen;
    int vs_gen_valid;
    uint64_t vs_hash;
    pica_sh_prog *prog;             // decode scratch (the CPU path: the program of prog_hash)
    uint64_t prog_hash;
    int prog_valid;
    uint64_t tick;
    uint8_t *scratch;
    size_t scratch_cap;
    gfxhost_pica *p;
    pica_vk_stats stats;
};

// vk_dev.c
PICA_HIDDEN int pvk_mem_type(pica_vk *v, uint32_t bits, VkMemoryPropertyFlags want);
PICA_HIDDEN int pvk_begin(pica_vk *v);                       // opens the batch's command buffer when needed
PICA_HIDDEN void pvk_end_rendering(pica_vk *v);
PICA_HIDDEN void pvk_barrier(pica_vk *v);                    // everything before, before everything after
// ring space for len bytes (align), flushing the batch when full; -1 when it can never fit
PICA_HIDDEN int pvk_ring(pica_vk *v, VkDeviceSize len, VkDeviceSize align, VkDeviceSize *at);
PICA_HIDDEN uint8_t *pvk_scratch(pica_vk *v, size_t len);
PICA_HIDDEN int pvk_image_make(pica_vk *v, pvk_image *im, VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags use,
                               VkImageAspectFlags view_aspect);
PICA_HIDDEN void pvk_image_free(pica_vk *v, pvk_image *im);

// vk_surf.c
// the surface for (addr, fmt, w, h), made and uploaded when needed; -1 on failure
PICA_HIDDEN int pvk_surface(pica_vk *v, uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h);
PICA_HIDDEN int pvk_surface_ex(pica_vk *v, uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h, uint32_t flags);
// (widescreen) the side margin a w x h surface gets while widescreen is on: a top-screen shape (240k x 400k, k 1 or 2)
// k x (rows - 400) / 2, else 0
PICA_HIDDEN uint32_t pvk_wide_margin(const pica_vk *v, uint32_t w, uint32_t h);
// the cached surface at (addr, fmt, w, h, linear) whatever its margin; -1: none
PICA_HIDDEN int pvk_surf_find(const pica_vk *v, uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h, int linear);
// (G4) every surface goes (what draws changed goes to memory first); textures stay
PICA_HIDDEN void pvk_surf_drop_all(pica_vk *v);
PICA_HIDDEN void pvk_surf_sync(pica_vk *v, uint32_t paddr, uint32_t len, int write);
PICA_HIDDEN void pvk_surf_wrote(pica_vk *v, uint32_t paddr, uint32_t len);
PICA_HIDDEN int pvk_surf_fill(pica_vk *v, uint32_t start, uint32_t end, uint32_t value, uint32_t width);
PICA_HIDDEN void pvk_surf_free_all(pica_vk *v);
// a texture unit's image view (a cached colour surface of the same address and layout, or an upload); NULL: none
PICA_HIDDEN VkImageView pvk_texture(pica_vk *v, const pica_tex_unit *t, int target);

// vk_pipe.c
// a shader module of GLSL text through the compile hook (stage 0 vertex, 1 fragment, 2 compute); VK_NULL_HANDLE: failed
PICA_HIDDEN VkShaderModule pvk_module(pica_vk *v, uint32_t stage, const char *glsl);
PICA_HIDDEN int pvk_pipe_init(pica_vk *v);
PICA_HIDDEN void pvk_pipe_free(pica_vk *v);
PICA_HIDDEN VkPipeline pvk_pipeline(pica_vk *v, const pvk_pipe_key *k);
// the vertex unit's module for this draw (*cpu = 1: shade on the CPU)
PICA_HIDDEN VkShaderModule pvk_vs_module(pica_vk *v, const pica_unit *u, const pica_outmap *om, int *cpu);
PICA_HIDDEN VkSampler pvk_sampler_get(pica_vk *v, const pica_fs_sampler *s);

// vk_draw.c
PICA_HIDDEN void pvk_draw(void *user, gfxhost_pica *p, const pica_draw *d);

// vk_screen.c (G4)
PICA_HIDDEN int pvk_screen_init(pica_vk *v);
PICA_HIDDEN void pvk_screen_free(pica_vk *v);
// sink.transfer: a display transfer from a cached colour surface into linear rows, on the GPU; 1 done, 0 the CPU path
PICA_HIDDEN int pvk_transfer(void *user, uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags);

#endif
