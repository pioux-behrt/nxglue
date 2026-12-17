// SPDX-License-Identifier: MIT
// gfx-host PICA200 Vulkan raster (pica-vk, G3 + G4): the renderer behind the pica_sink slot. Surfaces over guest memory,
// pipelines, draws, display transfers between surfaces, the screens, on a device the caller gives (the library's own:
// src/pica/lib/pica_lib.c; tests make a lavapipe one).
// Library-internal; may change at any time.
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs (MIT, (c) 2026 fearkov), re-implemented in C.
#ifndef GFXHOST_PICA_VK_H
#define GFXHOST_PICA_VK_H
#include <vulkan/vulkan.h>

#include "../pica.h"

typedef struct pica_vk pica_vk;

typedef struct pica_vk_cfg {
    VkPhysicalDevice phys;
    VkDevice dev;
    VkQueue queue;
    uint32_t qfam;
    uint32_t scale;              // render scale 1..4 at create (0 = 1); pica_vk_set_scale changes it
    VkPipelineCache pcache;      // optional (the library: gfxhost_vk_external_pipeline_cache)
    int spec_constants;          // device fact: one specialised fragment pipeline per TEV / lighting shape; 0 = the
                                 // generic fragment form reads them from the uniforms
    int force_d32s8;             // tests: store D24 / D24S8 as D32_SFLOAT_S8_UINT even where D24S8 exists
    void *user;
    // GLSL -> SPIR-V (stage 0 vertex, 1 fragment, 2 compute): 0 and malloc'd words, or -1 (the library:
    // gfxhost__xlat_glsl + the shared store)
    int (*compile)(void *user, uint32_t stage, const char *glsl, uint32_t **words, size_t *nwords);
    void (*lock)(void *user);    // the queue lock around submits and vkDeviceWaitIdle (optional)
    void (*unlock)(void *user);
    // the batch's submission (optional; NULL: vkQueueSubmit under lock / unlock): the VkResult (the library:
    // gfxhost_vk_queue_submit2, which takes the lock and sends a device loss down the library's path)
    int32_t (*submit)(void *user, VkCommandBuffer cmd, VkFence fence);
    // a failed device call's VkResult (fence waits; submits when submit is NULL): the library's device-loss path
    // (gfxhost_vk_external_lost; optional)
    void (*lost)(void *user, int32_t vk_result, const char *where);
    // gfxhost_pica_destroy of the attached pica: the owner frees v and what it holds (optional; pica_vk_attach)
    void (*release)(void *user);
} pica_vk_cfg;

typedef struct pica_vk_stats {
    uint64_t draws, draws_cpu_vs, skipped, pipelines, vs_modules, uploads, downloads, clears, submits, tex_uploads;
    uint64_t gpu_transfers, screens, rescales;   // (G4) display transfers between surfaces, screen images, scale changes
    uint64_t wide_draws;                         // (widescreen) draws whose viewport was widened into the side margins
} pica_vk_stats;

// NULL when the device lacks what it needs (dynamic rendering, a depth-stencil format) or memory runs out
PICA_HIDDEN pica_vk *pica_vk_create(const pica_vk_cfg *cfg);
PICA_HIDDEN void pica_vk_destroy(pica_vk *v);
// v becomes p's renderer (its pica_sink); NULL detaches
PICA_HIDDEN void pica_vk_attach(gfxhost_pica *p, pica_vk *v);
// submits what is recorded and waits for it
PICA_HIDDEN int pica_vk_flush(pica_vk *v);
PICA_HIDDEN void pica_vk_get_stats(const pica_vk *v, pica_vk_stats *out);
// the D24 storage the device got (VK_FORMAT_D24_UNORM_S8_UINT or VK_FORMAT_D32_SFLOAT_S8_UINT)
PICA_HIDDEN VkFormat pica_vk_depth_format(const pica_vk *v);

// ---- (G4) render scale and screens
// a new render scale (1..4) between frames: what draws changed goes to memory, the surfaces go (made again at s on use)
PICA_HIDDEN int pica_vk_set_scale(pica_vk *v, uint32_t s);
PICA_HIDDEN uint32_t pica_vk_scale(const pica_vk *v);
// a screen's image size at the render scale: screen 0 (top) 400s x 240s (widescreen: its rows x 240s), 1 (bottom)
// 320s x 240s
PICA_HIDDEN void pica_vk_screen_size(const pica_vk *v, uint32_t screen, uint32_t *w, uint32_t *h);
// records screen (0 top, 1 bottom) of the LCD state into dst, an R8G8B8A8_UNORM storage image of pica_vk_screen_size
// in GENERAL: the scanned-out buffer turned upright (the panel's column-major, bottom-to-top scan), its colour format's
// precision, alpha 1; black without a buffer. The caller flushes (pica_vk_flush) before it uses dst. 0, or -1.
PICA_HIDDEN int pica_vk_screen(pica_vk *v, uint32_t screen, VkImageView dst);

// ---- widescreen (proposal ext-widescreen): the top screen wider than the LCD's 400 columns
// The top screen's columns are the colour buffer's rows (240 x 400: the panel is turned a quarter). With rows > 400 the
// top screen's render targets (tiled 240k x 400k colour and depth surfaces, k 1 or 2) and the transfers out of them
// carry (rows - 400) / 2 extra rows on each side that no guest memory backs: memory keeps the centre 400 (uploads,
// downloads, a CPU read), a fill clears them too, a draw whose viewport spans the whole buffer is widened into them
// (the vertex form's clip y times 400 / rows: every vertex keeps its pixel, what lay outside the guest's frustum
// shows at the sides), and the screen pass reads them. rows: 0 off, else even, 402..1024. Between frames: what draws
// changed goes to memory, the surfaces go (made again on use). 0, or -1 (rows not allowed).
PICA_HIDDEN int pica_vk_set_wide(pica_vk *v, uint32_t rows);
PICA_HIDDEN uint32_t pica_vk_wide(const pica_vk *v);

#endif
