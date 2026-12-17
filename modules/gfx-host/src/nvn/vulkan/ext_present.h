// gfx-host: an outside renderer's frames through the present path (include/gfxhost_vk_external.h, CONTRACTS §1.40,
// HOST_ABI 33): the core's side. The port draws with its own Vulkan on the library's device and hands each frame's
// image to gfxhost_vk_external_present; the image is wrapped as a texture of the library's own (a fixed table of
// slots, no heap allocation per frame) and goes through backend_present like an NVN game's, so the post passes, the
// pacer, the HUD, the notices, the menu and the keyboard are the same.
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

struct NvnTexture;

// The VkQueue lock (gfxhost_vk_queue_lock): taken by the library around its queue calls only once an outside renderer
// was enabled (gfxhost__vk_queue_shared, set before the device exists and never cleared). Off: nothing changes.
extern pthread_mutex_t gfxhost__vk_queue_mu;
extern _Atomic int gfxhost__vk_queue_shared;
void gfxhost__vk_device_idle(void);   // vkDeviceWaitIdle, under the lock when the queue is shared

// (render thread, backend_present_now) t is one of the outside renderer's slots
bool gfxhost__ext_is(const struct NvnTexture *t);
// the layout barrier (not on a repeat), stale views dropped; returns the texture to draw: the slot's own, or (an HDR frame,
// colorspace 1 / 2) the library's converted copy of it. *src_nits: the top of the window image's range for the HDR
// encode pass (0: SDR white = paper, as for every other frame; the copy of an HDR frame while HDR output is on: 10000)
struct TexBackend *gfxhost__ext_begin(struct NvnTexture *t, bool repeat, float *src_nits);
// (device.c) an HDR outside frame was presented: the HDR chain images become R16G16B16A16_SFLOAT (one relaxed load a
// frame while HDR output is on). vk_hdr_ext_params: the convert pass's numbers (paper white nits, the SDR encode curve
// GFXHOST_HDR_EOTF_*, wide: HDR output on with float chain images, so values above paper white are kept)
extern _Atomic int gfxhost__ext_hdr_seen;
void vk_hdr_ext_params(float *paper_nits, int *eotf, bool *wide);
// (exec_present.c post_process) this present draws an HDR frame's copy kept above paper white: the post passes' images
// and the temporal upscalers' output are R16G16B16A16_SFLOAT for it (ext-hdr-post-float); every other frame: RGBA8
bool vk_hdr_wide_frame(void);
void gfxhost__ext_place(const struct NvnTexture *t, double *vx, double *vy, double *vw, double *vh);   // its aspect
void gfxhost__ext_end(struct NvnTexture *t, bool repeat);            // the release point: submitted, seq published
// (HOST_ABI 46, after gfxhost__ext_place) the render size hint from output_scale's choice; the frame's content part
void gfxhost__ext_note_scale(double box_h, double lines, double full, double floor);
void gfxhost__ext_part(float *fx, float *fy);
// (HOST_ABI 45, after vk_present_draw of an outside renderer's frame) the frame's other screens and a turned main screen;
// (HOST_ABI 48) its UI layer over the main screen
void gfxhost__ext_screens_draw(struct VkCommandBuffer_T *cb);
// (HOST_ABI 48) the temporal inputs of the frame being drawn (render thread, exec_present.c up_prepare / up_run): the
// port's depth and vectors as slot textures (GENERAL, the colour image's size) and the frame's numbers
typedef struct GfxhostExtTemporal {
    struct TexBackend *depth, *mv;
    float mv_sx, mv_sy;              // the vectors' scale to UV deltas (0 in the frame: 1)
    float jx, jy;                    // the frame's jitter, render pixels, y down
    float cam_near, cam_far, fov_y;  // 0: the port's gfxhost_temporal_enable values
    bool reset;
} GfxhostExtTemporal;
// true when colour is the frame's main image and it handed depth and vectors (only while a temporal upscaler runs)
bool gfxhost__ext_temporal(const struct TexBackend *colour, GfxhostExtTemporal *out);
double gfxhost__ext_gpu_ms(void);   // (device.c) the port's GPU time of its latest measured frame, ms; < 0: none

// (HOST_ABI 34) the outside renderer's wants for the device create (NULL: none) and what it enabled of them
struct GfxhostVkWants;
const struct GfxhostVkWants *gfxhost__ext_wants(void);
void gfxhost__ext_wants_granted(uint32_t bits);

// (HOST_ABI 44, ext_services.c) an outside renderer was enabled; its services' hooks in the library's own paths
bool gfxhost__ext_enabled(void);
extern _Atomic uint64_t gfxhost__ext_mem_reserve;                // (pool.c) 0: no reserve (one relaxed load)
uint64_t gfxhost__ext_mem_headroom(uint64_t usage, uint64_t lib); // (pool.c) the room kept for the port's declared memory
void gfxhost__ext_services_save(void);                           // (device.c) its pipeline cache, with the library's
void gfxhost__ext_services_quit(void);                           // (device.c backend_quit) its cache folder's prune
void vk_devlost_dump(void);                                      // (exec.c)
