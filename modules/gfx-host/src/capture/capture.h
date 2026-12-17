// gfx-host internal: frame capture (GFXHOST_CAPTURE, capture.c) and the frame digest hook (cap_backend.c).
// docs/CAPTURE.md. Nothing here is port API: ports turn capture on with settings only, and the replayer
// (tools/replay) links the core and uses the digest sink directly.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "gfxhost.h"

// gfxhost_proc's result for entry point `index` of the name table: fn itself unless a capture is recording, then a
// thunk that records the call around fn. Decides (reads the settings) on the first call.
GfxhostProc gfxhost__cap_wrap(uint32_t index, GfxhostProc fn);

// The present hook (device.c, where the presented image is drawn): one predictable branch when nothing listens.
// nvn_texture: the presented NvnTexture, backend: its renderer texture.
extern int gfxhost__cap_present_on;
void gfxhost__cap_present_slow(void *nvn_texture, void *backend);
#define gfxhost__cap_present(t, b) \
    do { if (__builtin_expect(__atomic_load_n(&gfxhost__cap_present_on, __ATOMIC_RELAXED), 0)) gfxhost__cap_present_slow((t), (b)); } while (0)

// Who gets the presented images: index counts presents from 0 since the process started; only presents in
// [first, last] are read back (a readback waits for the GPU). One sink at a time; NULL fn: none.
typedef void (*GfxhostCapImageFn)(void *u, uint64_t index, uint32_t nvn_format, const uint8_t *rgba, uint32_t w, uint32_t h);
void gfxhost__cap_image_sink(GfxhostCapImageFn fn, void *u, uint64_t first, uint64_t last);

// (capture.c) true while a capture records: the replayer refuses to run with GFXHOST_CAPTURE set on itself
bool gfxhost__cap_recording(void);
