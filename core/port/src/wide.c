// The window's shape for a game's camera (nxglue_wide.h, CONTRACTS 6.10; ports-as-data S3). SPDX-License-Identifier: MIT
#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "nxglue_wide.h"
#include "gfxhost_camera.h"

static _Atomic uint32_t g_cam_shape_bits = 0x3f800000u;   // the shape / 16:9 the camera took (float bits; 1.0)
static _Atomic uint64_t g_cam_frame = UINT64_MAX;         // the presented frame it took it at (none yet)

float nxglue_wide_aspect(void) {
    float a = gfxhost_camera_aspect();
    return a > 0.35f && a < 9.0f ? a : NXGLUE_WIDE_169;
}
float nxglue_wide_factor(void) {
    float k = nxglue_wide_aspect() / NXGLUE_WIDE_169;
    return k >= 1.0f && k < 8.0f ? k : 1.0f;
}
float nxglue_wide_camera(void) {
    float a = nxglue_wide_aspect(), k = a / NXGLUE_WIDE_169;
    uint32_t b;
    memcpy(&b, &k, 4);
    atomic_store_explicit(&g_cam_shape_bits, b, memory_order_relaxed);
    atomic_store_explicit(&g_cam_frame, gfxhost_present_count(), memory_order_relaxed);
    return a;
}
void nxglue_wide_spot(float *xy) {
    if (!xy) return;
    uint64_t at = atomic_load_explicit(&g_cam_frame, memory_order_relaxed);
    if (at == UINT64_MAX) return;
    int64_t ago = (int64_t)(gfxhost_present_count() - at);
    if (ago < -2 || ago > 2) return;
    uint32_t b = atomic_load_explicit(&g_cam_shape_bits, memory_order_relaxed);
    float k;
    memcpy(&k, &b, 4);
    if (k > 1.001f) xy[0] *= k;
    else if (k > 0.1f && k < 0.999f) xy[1] /= k;
}
