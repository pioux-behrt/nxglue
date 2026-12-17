// gfx-host internal: the temporal upscaler's backend interface (CONTRACTS §1.38; mv-hook S3). C, Vulkan types only.
// Three backends behind the one [video] row (temporal.h gfxhost__temporal_backend): Arm ASR (upscaler_asr.cpp, the only
// file that sees its headers; recorded on the recorder thread through rec_call) and SGSR2 (upscaler_sgsr2.c, Snapdragon
// Game Super Resolution 2's 2-pass fragment variant; recorded with the library's recorder calls). FSR 3.1 (upscaler_fsr3.cpp, AMD FidelityFX SDK
// v1.1.4, MIT; the same frame record as ASR, on the recorder thread; the device fact fsr3_desktop, temporal.h). exec_present.c
// drives both with the same inputs (up_prepare / up_run): a context per shape (made at the first frame or a resize,
// never per frame), one record per frame.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct GfxhostUpCtx GfxhostUpCtx;
typedef struct GfxhostFsr3 GfxhostFsr3;
typedef struct {
    VkDevice dev;
    VkPhysicalDevice phys;
    uint32_t max_render_w, max_render_h;  // the colour input's texture size
    uint32_t out_w, out_h;                // the output's size
    int preset;                           // 1 quality .. 4 ultra performance (temporal.h gfxhost__temporal_preset)
    bool depth_inverted, depth_infinite;
    bool general_layouts;                 // every image of ASR's in the GENERAL layout (NXGLUE_DEBUG_TEST=asr_general_layouts)
    void (*log)(const char *line);        // the library's log (messages from the runtime; NULL: none)
} GfxhostUpDesc;
// Allocates (its scratch memory, its images and pipelines). NULL: failed (err holds why).
GfxhostUpCtx *gfxhost__up_create(const GfxhostUpDesc *d, char *err, uint32_t errn);
// The device must be idle for it (the caller drains the recorder and waits).
void gfxhost__up_destroy(GfxhostUpCtx *c);

typedef struct { VkImage image; VkFormat format; uint32_t w, h; } GfxhostUpImage;   // in the GENERAL layout
typedef struct {
    GfxhostUpCtx *ctx;
    GfxhostFsr3 *fsr3;        // (the FSR 3.1 backend: its context in place of ctx; gfxhost__fsr3_record)
    GfxhostUpImage color;     // render size (an RGBA8 / RGBA16F / B10G11R11 / RGBA32F colour)
    GfxhostUpImage depth;     // R32_SFLOAT copy of the scene depth
    GfxhostUpImage mv;        // RGBA16F: R, G the UV delta to last frame's position (y down)
    GfxhostUpImage reactive;  // R8_UNORM (VK_NULL_HANDLE: none)
    GfxhostUpImage out;       // the output (RGBA8 UNORM, colour attachment + sampled + storage)
    uint32_t render_w, render_h;
    float jitter_x, jitter_y;  // render pixels, y down (temporal_math.h gfxhost__jitter_px)
    float dt_ms;
    float camera_near, camera_far, fov_y;
    float sharpness;           // 0: no sharpening pass
    bool reset;
} GfxhostUpFrame;
// rec_call target (the recorder thread; record.h): records the upscale of frame (an GfxhostUpFrame) into cb. Every
// image stays in the GENERAL layout before and after. A failure is logged once and records nothing.
void gfxhost__up_record(VkCommandBuffer cb, const void *frame);
// (tests, logs) the runtime's last error code of up_record, 0 none
int gfxhost__up_last_error(void);

// ---- FSR 3.1 (upscaler_fsr3.cpp): the same desc and frame record as ASR (frame.fsr3 in place of frame.ctx)
// Allocates (its scratch memory; the SDK's images and pipelines: the permutations tools/ffxperm generated). NULL: failed.
GfxhostFsr3 *gfxhost__fsr3_create(const GfxhostUpDesc *d, char *err, uint32_t errn);
// The device must be idle for it (as gfxhost__up_destroy).
void gfxhost__fsr3_destroy(GfxhostFsr3 *c);
// rec_call target (the recorder thread), as gfxhost__up_record: records the upscale of frame (an GfxhostUpFrame)
void gfxhost__fsr3_record(VkCommandBuffer cb, const void *frame);
// the SPIR-V capabilities the generated blobs declare (the fsr3_desktop probe, temporal.h gfxhost__fsr3_why)
int gfxhost__fsr3_caps(const uint32_t **caps);

// ---- SGSR2 (upscaler_sgsr2.c): the same desc (preset and depth_infinite unused), its own frame record
typedef struct GfxhostSgsr2 GfxhostSgsr2;
// Allocates (its three images; its two pipelines once per process). NULL: failed (err holds why).
GfxhostSgsr2 *gfxhost__sgsr2_create(const GfxhostUpDesc *d, char *err, uint32_t errn);
// The device must be idle for it, as for gfxhost__up_destroy (its images go through the library's deferred destroy).
void gfxhost__sgsr2_destroy(GfxhostSgsr2 *c);
typedef struct {
    GfxhostSgsr2 *ctx;
    VkImageView color;         // the game image (render size), raw view
    VkImageView depth;         // R32_SFLOAT copy of the scene depth (up_run's input pass)
    VkImageView mv;            // the motion-vector target (RGBA16F canonical UV deltas, temporal_math.h)
    VkImageView out;           // the output (RGBA8 UNORM colour attachment at the context's output size; out_f16: RGBA16F)
    bool out_f16;              // (ext-hdr-post-float) the output is R16G16B16A16_SFLOAT (an HDR frame above paper white)
    uint32_t render_w, render_h;
    float jitter_x, jitter_y;  // render pixels, y down (as ASR's)
    float fov_y;
    bool depth_inverted, reset;
} GfxhostSgsr2Frame;
// Records its two passes into cb with the library's recorder calls (record.h rec_*; the main thread, inside
// vk_frame_suspend). Every image stays in the GENERAL layout. Push constants: temporal_math.h gfxhost__sgsr2_push.
void gfxhost__sgsr2_record(VkCommandBuffer cb, const GfxhostSgsr2Frame *f);

#ifdef __cplusplus
}
#endif
