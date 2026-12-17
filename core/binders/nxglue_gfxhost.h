// TRANSITIONAL (lib-rename S2L F10, owner lib-api-sdk-scope 12-06): an older port entry surface. core/port
// (nxglue_port.h) is the one port contract; this surface is frozen (fixes only, no new features, no new callers) and
// becomes private after the last port wave moves onto core/port. New port code calls core/port.
// nxglue binder for gfx-host (header only, compiled in the port's own file: libnxglue.a never includes an gfx-host
// header, CONTRACTS 1). Includes gfxhost.h (the core entry; its names only, no stage-A header). Two parts:
//   nxglue_gfxhost_window(overlay)  the GfxhostWindow a port hands to gfxhost_window_open, filled from nxglue's
//                                   window (drawable size with the fullscreen snap, refresh rate, Vulkan surface, PNG);
//                                   the overlay stays the port's (or NULL). Presented frames go to nxglue's frame hook.
//   nxglue_gfxhost_bind(hooks)      quit_backend = gfxhost_quit (HOST_ABI 18; in the core entry since HOST_ABI 26, gfx-host CONTRACTS 1.24: render thread
//                                   stopped, GPU idle, pipeline cache saved). The backend is process-wide, so no
//                                   instance is needed. A quit_backend the port set before runs after it.
// Call nxglue_gfxhost_bind before nxglue_init (nxglue copies the hooks there). Include this header in one file of the
// port: the binder's state is that file's. No ABI of its own: it follows gfx-host's HOST_ABI.
// SPDX-License-Identifier: MIT
#pragma once
#include <string.h>
#include "nxglue.h"
// the core entry's names only (gfx-host CONTRACTS r60): GfxhostWindow, gfxhost_quit
#include "gfxhost.h"

typedef struct NxglueGfxhostState { void (*prev_backend)(void *ctx); } NxglueGfxhostState;
static inline NxglueGfxhostState *nxglue_gfxhost__s(void) { static NxglueGfxhostState s; return &s; }

static inline void nxglue_gfxhost__pixel_size(int *w, int *h) { nxglue_pixel_size(w, h); }
static inline GfxhostWindow nxglue_gfxhost_window(void (*overlay)(void *cmd, uint32_t w, uint32_t h, int64_t frame)) {
    GfxhostWindow w;
    memset(&w, 0, sizeof w);
    w.size = sizeof(GfxhostWindow);
    w.instance_extensions = nxglue_vk_instance_extensions;
    w.create_surface = nxglue_vk_create_surface;
    w.pixel_size = nxglue_gfxhost__pixel_size;
    w.refresh_hz = nxglue_refresh_hz;
    w.overlay = overlay;
    w.presented = nxglue_presented;
    w.save_png = nxglue_save_png;
    return w;
}

static inline void nxglue_gfxhost__backend(void *ctx) {
    gfxhost_quit(NULL);
    if (nxglue_gfxhost__s()->prev_backend) nxglue_gfxhost__s()->prev_backend(ctx);
}
static inline void nxglue_gfxhost_bind(NxglueHooks *h) {
    if (h->quit_backend != nxglue_gfxhost__backend) nxglue_gfxhost__s()->prev_backend = h->quit_backend;
    h->quit_backend = nxglue_gfxhost__backend;
}
