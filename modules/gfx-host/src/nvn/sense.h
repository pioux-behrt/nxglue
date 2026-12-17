// Sense aid (gfxhost_sense.h, CONTRACTS §1.43): the pure part. The port's last target list and camera, the
// player's level, the warm-cold bands and the chime cue, the library's own glow atlas, and the sprites the HUD
// layers draw under the port's layers (hud_layers.c calls gfxhost__sense_sprites once a present). No Vulkan;
// tests/core/t_core_sense.c drives it with made-up times.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "gfxhost_hud.h"
#include "gfxhost_sense.h"

#define SENSE_SPRITES   40u          // at most a frame: the compass (2), markers (24), edge pips (the rest)
#define SENSE_MARKERS   24u
#define SENSE_ATLAS_W   320u         // 4 warmth glows (cold .. hot) then the base-colour ring, 64 x 64 each
#define SENSE_ATLAS_H   64u
#define SENSE_BANDS     4
#define SENSE_STALE_NS  500000000ull // a list older than this is not drawn

extern _Atomic int gfxhost__sense_level;   // -1: not read yet; else GFXHOST_SENSE_* (the [video] row sense_aid sets it)
int gfxhost__sense_parse(const char *s);    // off|chime|markers|view or 0..3 -> 0..3; else -1
uint32_t gfxhost__sense_level_now(void);

// Warmth band of a distance in a range: -1 out of range, 0 (cold, far) .. 3 (hot, near)
int gfxhost__sense_band(float dist, float range);
// Where a world point lands in a viewport of vw x vh pixels (origin top left): 1 in view (xy = the point), 0 out of
// view in front, -1 behind the camera (xy = the edge point in its direction, inset by `inset` pixels, for both)
int gfxhost__sense_project(const GfxhostSenseView *v, const float p[3], float vw, float vh, float inset, float xy[2],
                           float *w);
// Bearing of a point about the up axis, radians: 0 straight ahead, + right, in (-pi, pi]
float gfxhost__sense_bearing(const GfxhostSenseView *v, const float p[3]);
// The atlas, SENSE_ATLAS_W x SENSE_ATLAS_H RGBA8 straight alpha; base = 0xRRGGBB of the ring
void gfxhost__sense_atlas(uint8_t *rgba, uint32_t base);

// gfxhost_sense_frame at a given time (tests); the public call passes the host clock
uint32_t gfxhost__sense_frame_at(const GfxhostSenseView *view, const GfxhostSenseTarget *t, uint32_t n, uint32_t *cue,
                                 uint64_t now_ns);
// The render thread (hud_layers.c, under the HUD lock): this present's sprites in the viewport, anchor top left,
// x / y relative to the viewport's corner. Returns how many (0 at level OFF, with no list or a stale one).
uint32_t gfxhost__sense_sprites(uint64_t now_ns, float vw, float vh, GfxhostHudSprite *out, uint32_t max);
// Forget everything (tests; the atlas image id is dropped, not freed)
void gfxhost__sense_reset(void);
