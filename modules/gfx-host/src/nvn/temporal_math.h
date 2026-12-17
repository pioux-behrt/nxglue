// Temporal inputs maths (library-internal, header only): the jitter sequence and the motion-vector conventions of
// research/mv-hook-design-20261121.md section 2 (S2: the generated vectors; no public header, no HOST_ABI change).
//
// Canonical motion vector (what the velocity variant writes, ShaderKey.velocity): the UV-space delta from a pixel to
// where its surface was last frame, y down (the target's orientation), no jitter: mv = uv_prev - uv_cur, so the
// previous position is uv + mv. Arm ASR (MIT-equivalent licence, github.com/arm/accuracy-super-resolution, generic
// library README) and FSR 3.1 take current -> previous vectors in render pixels, unjittered by default: their
// motionVectorScale is the render size (gfxhost__mv_backend_scale).
//
// Jitter: Halton(2, 3), phase i of n (i from 1, as ASR's ffxmFsr2GetJitterOffset), each axis in [-0.5, 0.5) render
// pixels, +x right, +y down. A backend takes the same pixel offset as its jitterOffset. In clip space it moves
// gl_Position.xy by (2 * jx / w, ysign * 2 * jy / h) * w. ysign maps clip y to target rows: -1 where the viewport has a
// negative Vulkan height (set_viewport's usual case: clip y up, ASR's projection form -2 * jy / h), +1 where clip y
// already runs down the rows. The vectors use the same ysign (found by mvcheck 11-28: without it y was mirrored).
// SPDX-License-Identifier: MIT
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

static inline float gfxhost__halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (i > 0) {
        f /= (float)base;
        r += f * (float)(i % base);
        i /= base;
    }
    return r;
}
// the phase count for a ratio of display to render width (ASR / FSR2: 8 * ratio^2); at least 8 for a native ratio
static inline uint32_t gfxhost__jitter_phases(uint32_t render_w, uint32_t display_w) {
    float r = render_w ? (float)display_w / (float)render_w : 1.0f;
    uint32_t n = (uint32_t)(8.0f * r * r + 0.5f);
    return n < 8 ? 8 : n;
}
// frame f's offset in render pixels (phase f % n + 1)
static inline void gfxhost__jitter_px(uint64_t f, uint32_t n, float *jx, float *jy) {
    uint32_t i = (uint32_t)(f % (n ? n : 8)) + 1;
    *jx = gfxhost__halton(i, 2) - 0.5f;
    *jy = gfxhost__halton(i, 3) - 0.5f;
}
// the same offset in clip units for a w x h viewport (what NhT.jit.xy holds; multiplied by w in the shader)
static inline void gfxhost__jitter_clip(float jx, float jy, float w, float h, float ysign, float out[2]) {
    out[0] = w > 0 ? 2.0f * jx / w : 0.0f;
    out[1] = h > 0 ? ysign * 2.0f * jy / h : 0.0f;
}
// what the fragment variant computes from the two clip positions (x, y, w) and ysign: the canonical vector (UV units)
static inline void gfxhost__mv_from_clip(const float cur[3], const float prev[3], float ysign, float mv[2]) {
    mv[0] = (prev[0] / prev[2] - cur[0] / cur[2]) * 0.5f;
    mv[1] = (prev[1] / prev[2] - cur[1] / cur[2]) * 0.5f * ysign;
}
// a backend's motionVectorScale for canonical vectors (ASR, FSR 3.1: render pixels, current -> previous)
static inline void gfxhost__mv_backend_scale(uint32_t render_w, uint32_t render_h, float s[2]) {
    s[0] = (float)render_w;
    s[1] = (float)render_h;
}
// SGSR2's push constants (upscaler_sgsr2.c, third_party/sgsr2/gfxhost/*.frag `Push`) for a render_w x render_h colour
// input upscaled to ow x oh: jitter x, y (render pixels, y down, as ASR's jitterOffset); upstream scaleRatio = output
// / render width and min(20, (output area / render area)^3) (Qualcomm's sample framework); upstream
// cameraFovAngleHor = tan(fov_y / 2) x render width / height; minLerpContribution 0 (upstream raises it to 0.3 after
// five still-camera frames; the library has no still-camera signal); reset 0 / 1; depth inverted 0 / 1.
static inline void gfxhost__sgsr2_push(uint32_t render_w, uint32_t render_h, uint32_t ow, uint32_t oh, float jx, float jy,
                                       float fov_y, bool reset, bool depth_inverted, float out[8]) {
    float rw = render_w ? (float)render_w : 1.0f, rh = render_h ? (float)render_h : 1.0f;
    float area = (float)ow * (float)oh / (rw * rh);
    float s = area * area * area;
    out[0] = jx, out[1] = jy;
    out[2] = (float)ow / rw, out[3] = s < 20.0f ? s : 20.0f;
    out[4] = tanf(fov_y * 0.5f) * rw / rh;
    out[5] = 0.0f;
    out[6] = reset ? 1.0f : 0.0f;
    out[7] = depth_inverted ? 1.0f : 0.0f;
}
