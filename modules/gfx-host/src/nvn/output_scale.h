// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/output_scale.h (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Output resolution (runtime/nvn/output_scale.c), shared by the Metal and Vulkan backends.
#pragma once
#include <stdbool.h>

typedef struct {
    double sx, sy;             // render scale (relative to the game's 1920x1080 sizes): what a frame is drawn at
    double ax, ay;             // allocation scale: the render targets' size (Dynamic renders into a part of them)
    double shape;              // window aspect / 16:9 when the camera is widened, else 1
    double vx, vy, vw, vh;     // where the image is drawn in the window (pixels)
    double g_w, g_h;           // the game size in effect (the port's ladder entry, else the game's console size)
    double e;                  // the effective scene lines: g_h x sy (NF3 split with GFXHOST_SCENE_LINES: the scene's lines x sy)
    int clamped;               // res_model.h RES_CLAMP_*: the choice was cut by the memory budget or the texture limit
    int aspect;                // aspect_layout.h ASPECT_* in effect this frame
    double uv[4];              // the part of the image presented (origin, size; 0..1): all of it unless crop / zoom cut it
    double ui_k, ui_cx, ui_cy; // crop / zoom: the UI's scale inside the image (fit / scene scale; 1: not moved) and its
                               // box's centre (0..1 of the image): UI draws into the presented image go there (exec_draw)
} OutScale;

// dw x dh: the window's drawable size in pixels; now: seconds; GPU time of the last frame: game_ms the game's (< 0:
// unknown), win_ms the window step's - the game's image drawn into the window (upscale, SMAA) and the menu (< 0:
// unknown / not counted); aspect: aspect_layout.h ASPECT_* (fit 0: the 16:9 box; fill 1: the reshape, GFXHOST_WIDE;
// crop / zoom: the scene covers the window, render scale for the scene's scale; stretch)
void output_scale_set_zoom(double z, double zmax, double fx, double fy);  // (crop / zoom) z, the port's limit, the focus
void output_scale(double dw, double dh, int aspect, double now, double game_ms, double win_ms, OutScale *o);
double output_scale_dynamic_factor(void);
double output_scale_dynamic_floor(void);    // the factor's floor (from the window: about 1/3 of the scene lines)
void output_scale_test_reset(void);
// The scene lines the menu shows for a resolution value (GFXHOST_RES_*), from the last drawable:
// 0 = not known (no frame yet) or Dynamic.
int output_scale_mode_lines(int mode);
int output_scale_choice_lines(int choice);   // (the same, by its new name: the effective scene lines E of a choice)
// (diagnostics) "[scale] frame f drawable WxH -> render scale sx x sy" whenever the render scale or the window changes
void output_scale_log(unsigned long long frame, double dw, double dh, const OutScale *o);
void output_scale_set_repeat(bool repeat);   // the next output_scale() presents the last frame again (not measured)

// (Vulkan) where a frame's time went, noted once per frame before output_scale(); NXGLUE_DEBUG_LOG=log_dynres's [dynres] line
// shows the per-frame averages. ms over the frame: game = the game's submissions' GPU time, win = the window image's
// (from after its acquire wait), span = GPU time from the frame's first game work to its window submission's end
// (over `frames` frames that ended in it), CPU waits: frame slot's fence, acquire, present, other vk_wait_seq waits.
typedef struct {
    double game, win, span, frames, w_slot, w_acquire, w_present, w_other;
    bool win_counted;  // the window's GPU time is in what dynamic resolution goes by
} DynSplit;
void output_scale_note_split(const DynSplit *s);
// (Metal) the frame's command buffers' GPU spans summed, overlaps and all (what dynamic resolution went by before it
// counted their union): shown in NXGLUE_DEBUG_LOG=log_dynres's [dynres] line
void output_scale_note_sum(double ms);
