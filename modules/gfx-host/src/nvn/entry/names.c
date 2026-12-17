// gfx-host internal: the core entry's public names (include/gfxhost.h, gfxhost_entry.h), as ports link them from libgfxhost.a. Each
// forwards to the core's body (src/nvn/host.c, gfxhost__core_*). Built only into libgfxhost.a: the B2 testing
// library links the core's objects without this file, next to the B2 API's own gfxhost_create / destroy / reset /
// proc*. (The stage-A wrappers are gone since v0.3.0, r66.)
// SPDX-License-Identifier: MIT
#include "host.h"
#include "gfxhost_camera.h"   // (rebuild gap camera-aspect)

// the library builds with -fvisibility=hidden; gfxhost.h / gfxhost_entry.h have no GFXHOST_API, so the names say it here
#pragma GCC visibility push(default)
GfxhostInstance *gfxhost_create(const GfxhostHost *host, const GfxhostHostInit *init) { return gfxhost__core_create(host, init); }
void gfxhost_destroy(GfxhostInstance *inst) { gfxhost__core_destroy(inst); }
void gfxhost_reset(GfxhostInstance *inst) { gfxhost__core_reset(inst); }
void gfxhost_guest_map(GfxhostInstance *inst, const GfxhostGuestRegion *r) { gfxhost__core_guest_map(inst, r); }
void gfxhost_guest_resize(GfxhostInstance *inst, uint32_t id, uint64_t n) { gfxhost__core_guest_resize(inst, id, n); }
void gfxhost_guest_unmap(GfxhostInstance *inst, uint32_t id) { gfxhost__core_guest_unmap(inst, id); }
GfxhostProc gfxhost_proc(GfxhostInstance *inst, const char *nvn_name) { return gfxhost__core_proc(inst, nvn_name); }
uint32_t gfxhost_proc_count(GfxhostInstance *inst) { return gfxhost__core_proc_count(inst); }
const char *gfxhost_proc_name(GfxhostInstance *inst, uint32_t i) { return gfxhost__core_proc_name(inst, i); }
void gfxhost__core_window_open(const GfxhostWindow *w);   // (vulkan/device.c)
void gfxhost__core_window_ready(void);
extern uint32_t gfxhost__game_present_interval;   // (src/nvn/objects.c)
void gfxhost__fr_declare(const GfxhostFrameRate *d);   // (fps_target.c)
bool gfxhost__catchup_allowed(void);                    // (fps_target.c)
uint32_t gfxhost__core_vk_api_version(void);
// the HOST_ABI 25 names (include/gfxhost_entry.h, CONTRACTS r59 section 1.30)
void gfxhost_window_open(struct GfxhostInstance *inst, const GfxhostWindow *w) { (void)inst; gfxhost__core_window_open(w); }
void gfxhost_window_ready(struct GfxhostInstance *inst) { (void)inst; gfxhost__core_window_ready(); }
uint32_t gfxhost_game_present_interval(struct GfxhostInstance *inst) { (void)inst; return __atomic_load_n(&gfxhost__game_present_interval, __ATOMIC_RELAXED); }
void gfxhost_frame_rate_declare(struct GfxhostInstance *inst, const GfxhostFrameRate *fr) { (void)inst; gfxhost__fr_declare(fr); }
uint32_t gfxhost_vk_api_version(struct GfxhostInstance *inst) { (void)inst; return gfxhost__core_vk_api_version(); }
// shape catchup (port rebuild 12-07; no HOST_ABI number): the catch-up driver asks whether extra ticks are allowed now
bool gfxhost_catchup_allowed(struct GfxhostInstance *inst) { (void)inst; return gfxhost__catchup_allowed(); }
// rebuild gap camera-aspect (12-07): the camera shape the present's aspect resolve published (vulkan/device.c) and the
// presented-frame counter
extern uint32_t gfxhost__camera_aspect_bits;
uint64_t renderer_present_count(void);
float gfxhost_camera_aspect(void) {
    uint32_t b = __atomic_load_n(&gfxhost__camera_aspect_bits, __ATOMIC_RELAXED);
    float a;
    __builtin_memcpy(&a, &b, sizeof a);
    return a > 0.0f ? a : 16.0f / 9.0f;
}
uint64_t gfxhost_present_count(void) { return renderer_present_count(); }
// the HOST_ABI 31 name (CONTRACTS section 1.38): temporal upscaling's opt-in (src/nvn/temporal.c)
int gfxhost__temporal_enable(const GfxhostTemporal *t);
int gfxhost_temporal_enable(struct GfxhostInstance *inst, const GfxhostTemporal *t) { (void)inst; return gfxhost__temporal_enable(t); }
#pragma GCC visibility pop
