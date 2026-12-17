// The one-line account of where the game is drawn and at what size, printed once after the swapchain is made and on every swapchain or
// render-scale change (log prefix "[display]"). Sizes are the MEASURED ones (the created swapchain's extent, the output's mode from KMS,
// the render target the game drew at), each with its source in parentheses; a size that was only asked for is shown as "requested" and
// flagged "mismatch=1" when the measured size differs. Pure formatting here: no Vulkan, no window system (tests/core/t_core_display.c).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef struct GfxhostDisplay {
    const char *target;       // "headless" (no window), "virtual" (a window on a compositor with no lit KMS output) or "monitor"
    char monitor[64];         // EDID model + connector, "KTC H27T22 (HDMI-A-1)"; "" = none
    int mode_w, mode_h;       // the output's mode (0: not known)
    double mode_hz;           // (<= 1: not known)
    const char *mode_src;     // "kms" (DRM CRTC mode) or "sdl" (the window system's refresh only)
    int sc_w, sc_h;           // the created swapchain's extent (0: none yet)
    int render_w, render_h;   // the size the game's frame was drawn at (0: not known yet)
    double scale;             // render scale (0: not known yet)
    const char *upscaler;     // "none", "fsr1", ... ("" unknown)
    const char *present;      // present mode name: "fifo", "mailbox", ...
    int req_w, req_h;         // a size that was asked for (NXGLUE_DEBUG_TEST=display_request=WxH from the port or the test harness; 0: none)
} GfxhostDisplay;

// "[display] target=monitor monitor=\"...\" mode=1920x1080@60(kms) swapchain=1920x1080(vk) render=1280x720(game) scale=0.667 upscaler=fsr1
//  present=fifo" (+ " requested=1280x720 mismatch=1"). Returns the length written (snprintf semantics). No trailing newline.
int gfxhost__display_format(const GfxhostDisplay *d, char *out, size_t n);

// ---- between the threads: the last line's values (device.c sets them at each [display] line; the menu's Now block reads
// them). get: false until the first swapchain.
void gfxhost__display_now_set(const GfxhostDisplay *d);
bool gfxhost__display_now_get(GfxhostDisplay *out);
void gfxhost__display_now_reset(void);   // (tests)
