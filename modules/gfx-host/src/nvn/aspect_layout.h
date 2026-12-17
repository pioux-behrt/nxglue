// SPDX-License-Identifier: MIT
// The present's aspect layout (research/aspect-narrow-design-20261202.md §4.1): where the game's 16:9 image and its UI
// go in a window of any shape, per mode. Pure (no state, no environment reads): output_scale.c calls it once a frame, and
// tests/core/t_core_aspect.c checks it at 4:3, 5:4, 3:2, 16:10, 16:9, 21:9 and 32:9.
#pragma once

// The modes (the NXGLUE_ASPECT row's values, design §4.3; values are stable)
enum {
    ASPECT_FIT = 0,      // the whole 16:9 image in a fitted box, bars where the window's shape differs (default)
    ASPECT_FILL = 1,     // the port widened / narrowed its camera to the window (GFXHOST_WIDE=1 is this mode)
    ASPECT_CROP = 2,     // the scene covers the window (cut on the long sides), the UI stays whole at the fit scale
    ASPECT_ZOOM = 3,     // between fit (z 0) and crop (z 1), geometric
    ASPECT_STRETCH = 4,  // the 16:9 image stretched to the window (distorts)
    ASPECT_N,
    ASPECT_AUTO = ASPECT_N   // (the row's auto: device.c resolves it to fill, zoom or fit; not a layout)
};

typedef struct {
    double fit, cover;               // min / max of (dw/1920, dh/1080)
    double s;                        // the scene's scale: window pixels per 16:9 guest pixel (height axis)
    double shape;                    // the render shape (window / 16:9 in fill, else 1)
    double scene_x, scene_y, scene_w, scene_h;  // the whole scene image in window pixels (may overflow the window)
    double vis_x, vis_y, vis_w, vis_h;          // its visible part, clipped by the window (the present's rect)
    double uv_x, uv_y, uv_w, uv_h;              // the visible part of the image, 0..1 (the present's uv crop)
    double ui_x, ui_y, ui_w, ui_h;              // the UI rect in window pixels: whole, at the fit scale, centred
    double ui_k;                     // the UI's scale inside the image: fit / s (1: UI draws are not moved)
    double ui_cx, ui_cy;             // the UI box's centre inside the image, 0..1 (the window's centre)
    int cut;                         // 1: the scene is cut (some of the image is outside the window)
} AspectLayout;

// dw x dh: the window's drawable pixels; z: the zoom 0..1 (zoom mode; crop is z 1); zmax: the port's crop limit 0..1
// (GFXHOST_ASPECT_CROP_MAX: the most of the way from fit to cover it allows); fx, fy: the crop window's focus -1..1
// (0: centred; the L2 pan-and-scan hint), clamped so the scene still covers the window where it overflows.
void aspect_layout(double dw, double dh, int mode, double z, double zmax, double fx, double fy, AspectLayout *o);
// (crop / zoom: the executor's two decisions; pure, so tests/core/t_core_aspect.c checks them)
// A draw into the UI chain (the presented image, or a target copied into it): 1 = the scene's composite (drawn whole
// over the image, not moved), 0 = UI (squeezed into the UI box). split_kind: the split's class of the draw (exec_split.c
// split_draw: 'c' it covers its target and samples a target written earlier this frame, 'z' depth-tested, 'm' mixed,
// 'u' UI-like, 0 not recorded); reads_scene: it samples a target the split classed scene; fade: a full-target flat black
// or white fill; fill_after_comp: a full-target untextured fill in a frame whose composite came first.
// (Fix 12-04: the composite was only "samples a scene-class target"; when a composite samples a frame target that is
// not scalable (class none), the scene was squeezed with the UI: the picture not enlarged, the clear colour around.)
int aspect_draw_composite(char split_kind, int reads_scene, int fade, int fill_after_comp);
// The layout the present shows for a frame that is not a repeat: 2 the presented texture's own latch (draws into it
// were squeezed this generation), 1 the frame's latch (the UI base was squeezed and reached the presented image by a
// copy: the final chain "presented <- U"), 0 none (the split in doubt: the whole image in the fit box).
// (Fix 12-04: only the presented texture's latch counted; when a port copies U into the presented image, its squeezed
// frame was shown whole in the fit box, shrunk by k again.)
int aspect_present_source(unsigned gen, unsigned tex_gen, int tex_squeezed, unsigned frame_gen);
// "fit" .. "stretch" (and "0".."4"); -1: not a mode
int aspect_parse(const char *s);
const char *aspect_name(int mode);
