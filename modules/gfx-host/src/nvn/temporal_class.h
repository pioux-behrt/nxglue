// gfx-host internal: the temporal upscaler's device class (F3, owner 11-29 mvs3-asr-menu-fu1 + 11-30 asr-opt-1129). Plain
// C, no Vulkan: src/device/device.h reads it from the device facts (gfxhost__dev_temporal_class), src/nvn/temporal.c
// keys the per-backend availability table on it (gfxhost__temporal_cell). Never a port name: vendor id, driver id,
// device type and host architecture only.
// SPDX-License-Identifier: MIT
#pragma once

// 0 is "no GPU picked yet" (treated as desktop: nothing is gated before the device is known)
#define GFXHOST__TCLASS_UNKNOWN 0
// a desktop-class GPU: discrete on any host, or integrated on an x86 host (AMD / NVIDIA / Intel dGPUs and iGPUs)
#define GFXHOST__TCLASS_DESKTOP 1
// Arm Mali (libmali, PanVK)
#define GFXHOST__TCLASS_MALI 2
// Qualcomm Adreno (Turnip, Qualcomm's driver)
#define GFXHOST__TCLASS_ADRENO 3
// any other: an integrated GPU on a host that is not x86 (Imagination, Broadcom, Apple, ...), or a CPU (software) driver
#define GFXHOST__TCLASS_OTHER 4
#define GFXHOST__TCLASS_N 5
