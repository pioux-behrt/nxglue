// gfx-host internal: the core's half of the C0 bridge (bridge.h). Built with the core's flags; linked only into the
// testing library, with the core's objects and tools/replay/null_port.c.
// SPDX-License-Identifier: MIT
#include <string.h>

#include "host.h"
#include "vulkan/vk.h"
#include "bridge.h"

static GfxhostBridgeHost g_bh;

static void b_log(void *hc, int level, const char *msg) { (void)hc; g_bh.log(g_bh.ctx, level, msg); }
static const char *b_setting(void *hc, const char *k) { (void)hc; return g_bh.setting(g_bh.ctx, k); }
static uint64_t b_heap_size(void *hc) { (void)hc; return g_bh.heap_len; }  // (all of it: the core imports it for global memory)
static uint64_t b_guest_now(void *hc) { (void)hc; return g_bh.guest_now_ns(g_bh.ctx); }
static void b_recorded(uint64_t frame) { g_bh.present_recorded(g_bh.ctx, frame); }
static void b_executed(uint64_t frame, uint64_t draws) { g_bh.frame_executed(g_bh.ctx, frame, draws); }
static void b_image(uint64_t frame, VkImage image, VkFormat format, uint32_t w, uint32_t h) {
    g_bh.frame_image(g_bh.ctx, frame, image, format, w, h);
}
static int b_render_host(void *(*fn)(void *), pthread_t *th) { return g_bh.render_host(g_bh.ctx, fn, th); }
static void b_scale(uint32_t gw, uint32_t gh, float *sx, float *sy) { g_bh.render_scale(g_bh.ctx, gw, gh, sx, sy); }
static void b_marker(const void *p, uint32_t len) { g_bh.marker(g_bh.ctx, p, len); }
static VkResult b_submit2(const VkSubmitInfo2 *si, VkFence f) { return g_bh.queue_submit2(g_bh.ctx, si, f); }
static void b_lost(const char *why) { g_bh.device_lost(g_bh.ctx, why); }
static void b_guest_wait(void *gctx, uint64_t ns) { g_bh.guest_wait(g_bh.ctx, gctx, ns); }
static uint64_t b_call_guest(void *hc, void *gctx, uint64_t addr, const uint64_t *args, uint32_t n) {
    (void)hc;
    return g_bh.call_guest(g_bh.ctx, gctx, addr, args, n);
}
void gfxhost__bridge_core_cancel_waits(void) { gfxhost__core_cancel_waits(); }
_Static_assert(GFXHOST__BRIDGE_MARKER_MAX == GFXHOST__CORE_MARKER_MAX, "the marker payload limits agree");
int gfxhost__bridge_cmdbuf_find(uint64_t g, int *recording) { return gfxhost__core_cmdbuf_find(g, recording); }
uint64_t gfxhost__bridge_cmdbuf_current(void) { return gfxhost__core_cmdbuf_current(); }
int gfxhost__bridge_cmdbuf_marker(uint64_t g, const void *p, uint32_t len) { return gfxhost__core_cmdbuf_marker(g, p, len); }
uint64_t gfxhost__bridge_cmdbuf_draws(uint64_t g) { return gfxhost__core_cmdbuf_draws(g); }
void gfxhost__bridge_core_varying_counts(uint64_t *renumbered, uint64_t *kept) { gfxhost__core_varying_counts(renumbered, kept); }
uint32_t gfxhost__rq_run_frames(uint32_t n);  // (rqueue.c; its header pulls stage A's LAS Recomp macros)
uint32_t gfxhost__bridge_core_run_frames(uint32_t n) { return gfxhost__rq_run_frames(n); }

void gfxhost__bridge_attach(const GfxhostBridgeHost *h, VkInstance vki, const GfxhostVkDev *dev, uint32_t ts_bits) {
    g_bh = *h;
    gfxhost__core_owned = true;  // (before the core's first use: its threads joinable, its exit handlers kept, D15)
    gfxhost__core_manual_render = h->manual_render != 0;
    if (h->present_recorded) gfxhost__core_on_present_recorded = b_recorded;
    if (h->frame_executed) gfxhost__core_on_frame_executed = b_executed;
    if (h->frame_image) gfxhost__core_on_frame_image = b_image;
    if (h->render_host) gfxhost__core_render_host = b_render_host;
    if (h->render_scale) gfxhost__core_render_scale = b_scale;
    if (h->marker) gfxhost__core_on_marker = b_marker;
    if (h->queue_submit2) gfxhost__core_queue_submit2 = b_submit2;
    if (h->device_lost) gfxhost__core_device_lost = b_lost;
    if (h->guest_wait) gfxhost__core_on_guest_wait = b_guest_wait;
    GfxhostHost host = {.size = sizeof host, .log = b_log, .setting = b_setting, .heap_size = b_heap_size,
                        .call_guest = h->call_guest ? b_call_guest : NULL};   // (NULL: the core's default, fatal)
    GfxhostGuestRegion heap = {.size = sizeof heap, .id = h->heap_id, .kind = GFXHOST_MEM_HEAP, .guest_base = h->heap_base,
                               .reserved_len = h->heap_len, .committed_len = h->heap_len,
                               .host_base = (void *)(uintptr_t)h->heap_base};
    GfxhostHostInitEx init = {.size = sizeof init, .region_count = h->heap_len ? 1 : 0, .regions = &heap,
                              .flags = h->guest_ilp32 ? GFXHOST_INIT_GUEST_ILP32 : 0};
    if (!gfxhost__core_create(&host, (const GfxhostHostInit *)&init)) gfxhost__fatal("[gfxhost] bridge: the core is attached already\n");
    if (h->guest_now_ns) gfxhost__core_set_guest_clock(b_guest_now, NULL);
    gfxhost__core_varying_compact = h->varying_compact != 0;   // (before the adoption decides the core's device state)
    gfxhost__core_vk_adopt(vki, dev, ts_bits, h->pcache);
}

void gfxhost__bridge_shutdown(void) { gfxhost__core_shutdown(); }

GfxhostBridgeProc gfxhost__bridge_proc(const char *name) {
    GfxhostProc p = gfxhost__core_proc(gfxhost__inst, name);
    GfxhostBridgeProc out;
    memcpy(&out, &p, sizeof out);  // (the same function type under the other header's GfxhostArgs)
    return out;
}
uint32_t gfxhost__bridge_proc_count(void) { return gfxhost__core_proc_count(gfxhost__inst); }
const char *gfxhost__bridge_proc_name(uint32_t i) { return gfxhost__core_proc_name(gfxhost__inst, i); }
const char *gfxhost__cap_subsystem_of(const char *name);
const char *gfxhost__bridge_proc_subsystem(uint32_t i) {
    const char *n = gfxhost__core_proc_name(gfxhost__inst, i);
    return n ? gfxhost__cap_subsystem_of(n) : NULL;
}
