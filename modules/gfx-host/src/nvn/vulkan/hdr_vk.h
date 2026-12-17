// HDR output, stage 1: the Vulkan-facing half of hdr_out (the swapchain pick over VkSurfaceFormatKHR lists and the
// VK_EXT_hdr_metadata fill). Pure: no Vulkan calls, no library state (G0 tests/core/t_core_hdr.c). It lives in a vulkan/
// folder so the rest of hdr_out stays free of the Vulkan headers (tools/vk_include_guard.sh, backend design stage 2).
// SPDX-License-Identifier: MIT
#pragma once
#include <vulkan/vulkan.h>
#include "../../device/hdr_out.h"

typedef struct {
    VkSurfaceFormatKHR fmt;   // what the swapchain is made with
    int kind;                 // GFXHOST_HDR_OUT_*
    const char *reason;       // one word or two for the [hdr] line (static text)
} GfxhostScPick;

// os_hdr: the OS says the output is in HDR mode (1), not (0), unknown (-1: no hdr_info in the window table, stage 1).
// trust_surface: auto takes the surface list alone (under gamescope, where the compositor offers HDR only when it
// runs with HDR on). The SDR result is exactly today's pick: the first B8G8R8A8_UNORM + SRGB_NONLINEAR, else fmts[0].
GfxhostScPick gfxhost__sc_pick(const VkSurfaceFormatKHR *f, uint32_t n, int hdr_mode, int pref, int os_hdr, bool trust_surface);
bool gfxhost__sc_lists_hdr(const VkSurfaceFormatKHR *f, uint32_t n);   // HDR10 or scRGB in the list (the rows show)

// VK_EXT_hdr_metadata from the values in effect: BT.2020 primaries, D65 white, max = peak, min = black; content light
// levels: paper white (SDR content never goes above it; stage 3's tone-map hook raises maxCLL to peak)
void gfxhost__hdr_metadata(const GfxhostHdrValues *v, bool tonemap, VkHdrMetadataEXT *out);
