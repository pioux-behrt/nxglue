// gfx-host: what a port's game-camera hooks read from the library each frame (rebuild gap camera-aspect, 12-07). Two
// lock-free reads, any thread; library symbols of libgfxhost.a (src/nvn/entry/names.c). Its own header, next to the
// hashed core entry (gfxhost_entry.h, tests/abi/core_entry.sha256), so a port includes it only where it needs it.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// The shape (width / height) the port's game camera takes this frame: the window's shape while the Aspect row resolves
// to fill on a side the port offers (profile GFXHOST_WIDE / GFXHOST_ASPECT_FILL), else 16:9 (1.7778; also before the
// first present). A port that widens (Hor+) or narrows (Vert+) its game's projection reads it in its projection hook;
// the library sizes the frame-shaped targets by the same resolve.
float gfxhost_camera_aspect(void);
// Frames presented so far (the game thread's frame number, as the library's own HLE hooks and [warp] lines count it;
// a port hands it to SyshostWarpPort.frame).
uint64_t gfxhost_present_count(void);
#ifdef __cplusplus
}
#endif
