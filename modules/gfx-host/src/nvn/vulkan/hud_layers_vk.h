// HUD layers on the GPU (gfxhost_hud.h, CONTRACTS §1.32): the images' GPU copies, one textured-quad pipeline, the
// uploads and the draws of the snapshot hud_layers.c hands the render thread. The device and the window format come in
// a context (device.c fills it from g_vk; tests/b2lib/t_lib_hudlayers.c from a device of its own), the commands go
// through the rec_* recorder as the HUD's do. Not thread-safe: one present at a time, as the present path is.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <vulkan/vulkan.h>
#include "../hud_layers.h"

typedef struct {
    VkDevice dev;
    VkPhysicalDevice phys;
    VkPipelineCache pcache;          // may be VK_NULL_HANDLE
    VkFormat fmt;                    // the window image's
    VkExtent2D ext;                  // the window image's
    bool vids;                       // dynamic vertex input is on (the pipeline lists it; draws reset it)
    uint64_t (*pending_seq)(void);   // the number the submission being recorded will get
    uint64_t (*completed_seq)(void); // the last one the GPU finished
    void (*wait_seq)(uint64_t seq);  // wait for one
    PFN_vkCmdPipelineBarrier2 barrier2;  // tests (a device of their own, no recorder): barriers through this; NULL (the
                                         // core): rec_CmdPipelineBarrier2, the core device's entry point
} HudGpuCtx;

// Outside the window image's rendering, before the draw (only when snap->nup: device.c suspends the rendering for it):
// copies the new pixels into images of their own and frees the snapshot's pixels; GPU copies of freed or replaced
// images go once the frames that used them are done
void gfxhost__hud_layers_upload(const HudGpuCtx *c, VkCommandBuffer cb, HudLayerSnap *snap);
// Inside the window image's rendering: the quads (nothing is made or bound when there are none). Also retires the
// GPU copies of images the snapshot no longer has.
void gfxhost__hud_layers_record(const HudGpuCtx *c, VkCommandBuffer cb, const HudLayerSnap *snap);
// The device is idle: everything made here goes (tests; a device teardown)
void gfxhost__hud_layers_gpu_release(const HudGpuCtx *c);
