// nxglue_wide.h: the window's shape for a game's own camera (ports-as-data S3, core/port CONTRACTS 6.10). Wide screen
// (Hor+) and narrow (Vert+) ports read these from their projection hooks and patch rows instead of computing the shape
// themselves. The shape is gfx-host's camera aspect (gfxhost_camera_aspect: the window's shape while the Aspect row
// resolves to fill on a side the port offers, else 16:9). Exported from the app: the game code library's patch rows
// call them by name. Lock-free; any thread (nxglue_wide_camera: the game thread). SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#if defined(__GNUC__) && !defined(_WIN32)
#define NXGLUE_WIDE_EXPORT __attribute__((visibility("default")))
#else
#define NXGLUE_WIDE_EXPORT
#endif

#define NXGLUE_WIDE_169 (16.0f / 9.0f)
// The camera shape (width / height) the window asks for; 16:9 when the library's value is outside 0.35..9.
NXGLUE_WIDE_EXPORT float nxglue_wide_aspect(void);
// The Hor+ factor: nxglue_wide_aspect() / 16:9, at least 1 (a 16:9 or narrower window: 1), below 8 (else 1). A game
// value made for 16:9 (a camera aspect, a layout width) times this shows more of the scene at the sides.
NXGLUE_WIDE_EXPORT float nxglue_wide_factor(void);
// The game's camera takes the shape now (call it where the game builds its camera projection): returns
// nxglue_wide_aspect() and remembers its shape and the presented frame, for nxglue_wide_spot.
NXGLUE_WIDE_EXPORT float nxglue_wide_camera(void);
// A screen-space layout position {x, y} (a 16:9 layout placed at a spot of the 3D scene: reticles, prompts) rescaled
// to the shape the camera took within 2 presented frames: wider than 16:9: x times the factor; narrower: y divided by
// it; else (or no camera update that recently) unchanged.
NXGLUE_WIDE_EXPORT void nxglue_wide_spot(float *xy);
#ifdef __cplusplus
}
#endif
