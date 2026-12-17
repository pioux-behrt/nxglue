// gfx-host internal: the C0 core bridge (design D11, D12). The stage-A core
// (src/nvn/) linked into the testing library only, behind the B2 API, until M1b deletes this directory. Two halves
// that share only this header (plain C types: the core's include/gfxhost.h and the B2 API's gfxhost_next.h both
// define GfxhostInstance, GfxhostArgs and GfxhostHost differently, so no file includes both):
//   core.c  built with the core's flags, next to src/nvn/: the core's host table, the device adoption, the table
//   src/api/bridge.c  built into libgfxhost_b2_testing.a only (GFXHOST_TESTING): the instance's side
// The core is a process singleton (Q3): attached once, at the first gfxhost_proc that finds an entry point, on that
// instance's device, and never torn down; the instance's destroy leaves the VkDevice and VkInstance to it.
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "../device/device.h"

typedef struct GfxhostBridgeHost {
    void *ctx;
    void (*log)(void *ctx, int level, const char *msg);  // the core's levels: 0 error, 1 warning, 2 info, 3 debug
    const char *(*setting)(void *ctx, const char *key);   // a core knob by the core's name (its GFXHOST_* name, src/settings/settings.tsv)
    uint64_t (*guest_now_ns)(void *ctx);                 // the guest clock (the instance's, set_guest_clock)
    // the guest heap (the instance's GFXHOST_MEM_HEAP region; len 0: none). The stage-A core addresses guest memory
    // as host memory, so the region must be identity-mapped: guest_base == host_base, committed and readable.
    uint32_t heap_id;
    uint64_t heap_base, heap_len;
    // frames (C2, D16): the guest's present recorded (its thread); a frame's work submitted (draws: its draw count)
    void (*present_recorded)(void *ctx, uint64_t frame);
    void (*frame_executed)(void *ctx, uint64_t frame, uint64_t draws);
    // the present target (C2b, D18): the executed frame's presented image (layout GENERAL), before frame_executed;
    // the queue is the owner's to submit on until it returns
    void (*frame_image)(void *ctx, uint64_t frame, VkImage image, VkFormat format, uint32_t w, uint32_t h);
    // the render scale (D26): the presented texture's guest size in; the scale of the next frames' targets out
    void (*render_scale)(void *ctx, uint32_t guest_w, uint32_t guest_h, float *sx, float *sy);
    // a marker record reached by the executor (D27): the payload the owner recorded
    void (*marker)(void *ctx, const void *payload, uint32_t len);
    int manual_render;                                  // GFXHOST_TEST_MANUAL_RENDER: no render thread (D16)
    // the instance's RENDER thread (D19): runs the core's render loop fn; 0 = taken (*th = that thread), else the
    // core starts its own
    int (*render_host)(void *ctx, void *(*fn)(void *), pthread_t *th);
    // guest waits and device loss (C4, D28): every core submission through the instance's submit wrapper (its
    // fault point and LOST); a wait that saw the driver's loss; a guest wait's time with the call's guest_ctx
    VkResult (*queue_submit2)(void *ctx, const VkSubmitInfo2 *si, VkFence fence);
    void (*device_lost)(void *ctx, const char *why);
    void (*guest_wait)(void *ctx, void *guest_ctx, uint64_t ns);
    // guest code from inside an NVN call (the command memory callback): the instance's GfxhostHost.call_guest
    uint64_t (*call_guest)(void *ctx, void *guest_ctx, uint64_t addr, const uint64_t *args, uint32_t n);
    // the owner's pipeline cache (H7, D32): the core builds every pipeline into it and never saves or destroys it
    // (the owner merge-saves it into its per-game file); VK_NULL_HANDLE: the core's own empty one
    VkPipelineCache pcache;
    // the varying renumbering: the instance's effective NXGLUE_DEBUG_FEATURE=varying_compact (0 / 1; snapshot,
    // policy or default), so the core builds what gfxhost_setting_get reports
    int varying_compact;
    // GFXHOST_CFG_GUEST_ILP32: the core reads guest pointers as 32 bits
    int guest_ilp32;
} GfxhostBridgeHost;
// (C4) every guest wait the core has open returns now as if timed out (gfxhost__core_cancel_waits)
void gfxhost__bridge_core_cancel_waits(void);
// (manual frames) run queued items on the calling thread up to the n-th present; the presents run
uint32_t gfxhost__bridge_core_run_frames(uint32_t n);
// markers in the core's command stream (D27): the core's gfxhost__core_cmdbuf_* (host.h), by these names
#define GFXHOST__BRIDGE_MARKER_MAX 256u
int gfxhost__bridge_cmdbuf_find(uint64_t guest, int *recording);
uint64_t gfxhost__bridge_cmdbuf_current(void);
int gfxhost__bridge_cmdbuf_marker(uint64_t guest, const void *payload, uint32_t len);
uint64_t gfxhost__bridge_cmdbuf_draws(uint64_t guest);
// (V1) the core's vertex + fragment pairs renumbered, and kept as they were by a bail-out (gfxhost__core_varying_counts)
void gfxhost__bridge_core_varying_counts(uint64_t *renumbered, uint64_t *kept);

// Sets the core's host table from h (time, threads and memory keep the core's standalone defaults), adopts the
// device (gfxhost__core_vk_adopt: headless, h->pcache its pipeline cache) and runs the core's device-level init. Once per process.
void gfxhost__bridge_attach(const GfxhostBridgeHost *h, VkInstance vki, const GfxhostVkDev *dev, uint32_t ts_bits);
// The attached instance's destroy (C2, D15): every core thread stopped and joined, the core's exit handlers run.
// The VkDevice and VkInstance stay with the core; it answers no more work (the process singleton, Q3).
void gfxhost__bridge_shutdown(void);
// The core's generated entry-point table (sorted by name); a found entry is an GfxhostProc of either header.
typedef void (*GfxhostBridgeProc)(void *args);
GfxhostBridgeProc gfxhost__bridge_proc(const char *name);
uint32_t gfxhost__bridge_proc_count(void);
const char *gfxhost__bridge_proc_name(uint32_t i);
// the capture subsystem an entry point belongs to (src/capture/capture.c's table), or NULL
const char *gfxhost__bridge_proc_subsystem(uint32_t i);
