// gfx-host: HUD layers, a port's own overlay images drawn by the library (CONTRACTS §1.32, r62, HOST_ABI 27: new calls
// only), and text lines on them (§1.33, r64, HOST_ABI 29: gfxhost_hud_text). The port uploads RGBA images (an atlas is enough) and places sprites of them on up to GFXHOST_HUD_LAYERS
// layers; the library draws them over the game image, anchored to a corner or the centre of the game's viewport, under
// the debug HUD, the notices (gfxhost_toast.h), the in-game menu and the port's own overlay callback. A layer fades
// in or out over a time the port gives. With no layer set the present pays one branch and nothing is made on the GPU
// (no pipeline, no image) until the first gfxhost_hud_image. Includable next to gfxhost.h or gfxhost_next.h. Built
// into the core (libgfxhost.a / libgfxhost.so.0); the B2 library does not have it.
//
// Every call: any thread, any time (also before the window exists; inst may be NULL: the layers are the process's).
// The calls copy what they are given and return without waiting for the render thread, which takes a copy of the
// layers once a frame. Results: 0 (GFXHOST_OK), GFXHOST_E_INVALID (0x100: NULL, a wrong size, a bad index, anchor,
// scale, alpha or source rectangle, an image that is not live), GFXHOST_E_NO_MEMORY (0x103), GFXHOST_E_LIMIT (0x113:
// more than GFXHOST_HUD_SPRITES sprites, an image over GFXHOST_HUD_IMAGE_MAX a side, more than GFXHOST_HUD_IMAGES
// images live).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_SO_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_SO_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

#define GFXHOST_HUD_LAYERS     8u      // layers 0 .. 7; a higher layer is drawn over a lower one
#define GFXHOST_HUD_SPRITES    16u     // sprites a layer, drawn in the order given
#define GFXHOST_HUD_IMAGE_MAX  1024u   // pixels a side
#define GFXHOST_HUD_IMAGES     32u     // images live at once

// Where a sprite is placed: the sprite's own corner (or centre) of the same name sits on that corner (centre) of the
// game's viewport (the window area the game image is drawn in, letterbox excluded), moved by (x, y) window pixels,
// +x right, +y down (so a bottom-right sprite at x = y = -8 keeps 8 pixels from both edges).
#define GFXHOST_HUD_ANCHOR_TOP_LEFT     0u
#define GFXHOST_HUD_ANCHOR_TOP_RIGHT    1u
#define GFXHOST_HUD_ANCHOR_BOTTOM_LEFT  2u
#define GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT 3u
#define GFXHOST_HUD_ANCHOR_CENTRE       4u
// Or-ed into anchor: x, y and scale are in units of a 720-line viewport (multiplied by the viewport's height / 720),
// so the overlay keeps its size relative to the game at any window size
#define GFXHOST_HUD_ANCHOR_SCALED       0x100u

// Upload an image: w x h pixels, RGBA8 (r first, straight alpha), rows tightly packed (w * 4 bytes), copied before the
// call returns. *image: 0 makes a new image and returns its id (never 0) there; the id of a live image replaces that
// image's pixels and size (the id stays, sprites that show it show the new pixels from the next frame on).
GFXHOST_SO_EXPORT uint32_t gfxhost_hud_image(struct GfxhostInstance *inst, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t *image);
// Free an image (its GPU copy goes once the frames in flight are done). A sprite that still names it draws nothing.
GFXHOST_SO_EXPORT uint32_t gfxhost_hud_image_free(struct GfxhostInstance *inst, uint32_t image);

typedef struct GfxhostHudSprite {
    uint32_t size;                   // sizeof(GfxhostHudSprite): every element's (the array's stride)
    uint32_t image;                  // an id from gfxhost_hud_image
    uint32_t anchor;                 // GFXHOST_HUD_ANCHOR_*, optionally | GFXHOST_HUD_ANCHOR_SCALED
    int32_t x, y;                    // the offset from the anchor, window pixels (+x right, +y down)
    float scale;                     // window pixels per image pixel, > 0 and at most 64 (bilinear inside the source rect)
    float alpha;                     // 0 .. 1, times the layer's alpha
    uint32_t src_x, src_y, src_w, src_h;  // the part of the image shown (src_w or src_h 0: the whole image)
} GfxhostHudSprite;

// Replace a layer's sprites with these n (n 0 empties it; sprites may be NULL then). Images are checked now (live,
// the source rect inside); the layer's alpha and fade are kept.
GFXHOST_SO_EXPORT uint32_t gfxhost_hud_layer_set(struct GfxhostInstance *inst, uint32_t layer, const GfxhostHudSprite *sprites, uint32_t n);
// Fade a layer's alpha (1 at the start) from its value now to to_alpha (0 .. 1) in ms milliseconds, linear in the
// host's monotonic clock (ms 0: at once). Show: to_alpha 1; hide: 0 (a layer at alpha 0 is not drawn).
GFXHOST_SO_EXPORT uint32_t gfxhost_hud_layer_fade(struct GfxhostInstance *inst, uint32_t layer, float to_alpha, uint32_t ms);

// ---- text lines (CONTRACTS §1.33, HOST_ABI 29: one new call; modding API M1)
#define GFXHOST_HUD_TEXT_LINES 8u      // lines a layer
#define GFXHOST_HUD_TEXT_MAX   255u    // bytes a line (ASCII; anything else draws as '?')
// Show, replace or remove (text NULL or "") line `line` of `layer`: the text in white, the overlay pixel face, on a
// translucent box, 720-line units (twice its 9-pixel row at 720 lines), placed at `anchor` (GFXHOST_HUD_ANCHOR_*,
// without SCALED) 8 units in from the edges; a layer's lines with the same anchor stack away from it in line order
// (top anchors downwards, bottom anchors upwards). Each line is one HUD image (it counts against
// GFXHOST_HUD_IMAGES) and the layer's sprites are its lines: a layer holds either text lines or the port's own
// sprites (gfxhost_hud_layer_set on it replaces the lines' sprites until the next gfxhost_hud_text call there).
// The layer's fade applies as for sprites. Results: as above; GFXHOST_E_LIMIT also for a text over
// GFXHOST_HUD_TEXT_MAX bytes (nothing changed).
GFXHOST_SO_EXPORT uint32_t gfxhost_hud_text(struct GfxhostInstance *inst, uint32_t layer, uint32_t line, const char *text, uint32_t anchor);

#ifdef __cplusplus
}
#endif
