// src/nvn/vulkan/drvconst.h: words of a graphics stage's driver constant buffer (cbuf 0) that are not the storage buffer
// tables. Header-only so tests/core can check them without a GPU.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <string.h>

// c[0x0][0x610]: the largest point size. A vertex shader that writes gl_PointSize clamps its size to it
// (min(size, c[0x0][0x610])), so a 0 there makes every point sprite size 0 and draws nothing (one game's fog
// level: the fluid surface's disturbance points, so the fog never parted around the player). It is the device's largest point size
// (limits.pointSizeRange[1], 1 without largePoints); 2048 if the device reports none. Idea and offset from
// super-odyssey-pc-recomp a499a6f (MIT, see THIRD_PARTY.md); written here.
#define DRV_MAX_POINT_SIZE_OFS 0x610u

static inline float drv_max_point_size(float range_hi) { return range_hi > 0 ? range_hi : 2048.0f; }

// drv: the constants as built so far (size bytes will be used); the word is written only where the bound size holds it.
static inline void drv_set_point_size(uint32_t *drv, uint64_t size, float range_hi) {
    if (size < DRV_MAX_POINT_SIZE_OFS + 4) return;
    float v = drv_max_point_size(range_hi);
    memcpy(&drv[DRV_MAX_POINT_SIZE_OFS / 4], &v, 4);
}
