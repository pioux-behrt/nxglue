// SPDX-License-Identifier: MIT
// gfx-host: the Vulkan device choice (gpu_select.c), apart from Vulkan so test-core can check it.
#pragma once
#include <stddef.h>

// VkPhysicalDeviceType values
#define GFXHOST__GPU_OTHER      0
#define GFXHOST__GPU_INTEGRATED 1
#define GFXHOST__GPU_DISCRETE   2
#define GFXHOST__GPU_VIRTUAL    3
#define GFXHOST__GPU_CPU        4
typedef struct GfxhostGpuCand {
    const char *name;  // deviceName
    int type;          // GFXHOST__GPU_*
    int usable;        // gfxhost__vk_caps accepted it
} GfxhostGpuCand;
// The device to use, or -1 when none is usable. Default: discrete before integrated before the rest, the lowest index
// first within a type. want >= 0 (a caller's own index) wins when that device is usable. sel (NXGLUE_GPU, NULL or ""
// for none): an index ("0"; a number past the device count is taken as a name), "discrete" / "integrated" (the first usable one of that type), or else a case-insensitive
// substring of the device name ("2060", "intel"); a selector that matches no usable device falls back to the
// default. reason (rn bytes): why, for the log ("default, discrete first", "NXGLUE_GPU=intel (name)", ...).
int gfxhost__gpu_choose(const GfxhostGpuCand *c, int n, int want, const char *sel, char *reason, size_t rn);
const char *gfxhost__gpu_type_name(int type);
