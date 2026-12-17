// HUD layers (gfxhost_hud.h, CONTRACTS §1.32): the pure part. The images' CPU copies, the layers, the fades, the
// placement in the game's viewport and the per-frame copy the render thread draws. No Vulkan: vulkan/hud_layers_vk.c
// uploads and draws the snapshot gfxhost__hud_layers_frame hands it; tests/core/t_core_hudlayers.c drives the rest with
// made-up times.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "gfxhost_hud.h"

#include "sense.h"

// the port's layers, plus the sense aid's sprites (sense.c: drawn first, under the port's layers)
#define HUD_LAYER_QUADS (GFXHOST_HUD_LAYERS * GFXHOST_HUD_SPRITES + SENSE_SPRITES)

// One sprite as the render thread draws it: window pixels and image texels, all resolved
typedef struct {
    uint32_t slot;               // the image's slot (0 .. GFXHOST_HUD_IMAGES - 1)
    uint64_t ver;                // the image version it shows (the GPU copy must be this one)
    float x0, y0, x1, y1;        // the destination rectangle, window pixels (x0, y0 whole)
    float u0, v0, u1, v1;        // the source rectangle, image texels
    float alpha;                 // the sprite's times the layer's, > 0
} HudQuad;
typedef struct {
    uint32_t slot, w, h;
    uint64_t ver;
    uint8_t *px;                 // malloc'd, w * h * 4; the GPU side owns it now (frees it)
} HudUpload;
// What the render thread draws this frame (its own copy: nothing in it is shared)
typedef struct {
    int n;                       // quads, lowest layer first, each layer's sprites in order
    HudQuad q[HUD_LAYER_QUADS];
    int nup;                     // images to upload before the draw (new or replaced pixels)
    HudUpload up[GFXHOST_HUD_IMAGES];
    uint64_t ver[GFXHOST_HUD_IMAGES];  // each slot's current version (0: no image: a GPU copy goes)
} HudLayerSnap;

// Non-zero while an image is live, a layer has sprites, or a freed image's GPU copy has to go: device.c's one branch
// per present. Read relaxed; written under the lock.
extern int gfxhost__hud_layers_live;

uint32_t gfxhost__hud_layer_fade_at(uint32_t layer, float to_alpha, uint32_t ms, uint64_t now_ns);
// A layer's alpha at a time (tests)
float gfxhost__hud_layer_alpha_at(uint32_t layer, uint64_t now_ns);
// The render thread, once a present while gfxhost__hud_layers_live: the quads at now_ns in the viewport (vx, vy,
// vw, vh: window pixels), the uploads taken over (their pixels are the caller's now), each slot's version. Any
// pixels in *snap from an earlier call must have been taken (freed) by then.
void gfxhost__hud_layers_frame(uint64_t now_ns, float vx, float vy, float vw, float vh, HudLayerSnap *snap);
// Where a sprite goes (the placement rule, tests): src_w / src_h resolved (not 0); out: x0, y0, x1, y1
void gfxhost__hud_place(const GfxhostHudSprite *s, uint32_t src_w, uint32_t src_h, float vx, float vy, float vw, float vh,
                        float out[4]);
// Back to the start: every image and layer gone, pending pixels freed (tests)
void gfxhost__hud_layers_reset(void);
// The text lines (hud_lines.c) back to the start: call after gfxhost__hud_layers_reset (tests)
void gfxhost__hud_text_reset(void);
