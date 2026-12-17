// gfx-host: the core entry's window, frame-rate, present-interval, Vulkan-version and option-value names
// (HOST_ABI 25, CONTRACTS r59 section 1.30; gfxhost_quit: HOST_ABI 26, r60; gfxhost_device_memory:
// HOST_ABI 28, r63; gfxhost_temporal_enable: HOST_ABI 31, r73 section 1.38). Included by include/gfxhost.h, the core entry a port builds against.
// (These were the plain names of the stage-A header's GfxhostStageAWindow / GfxhostStageAFrameRate / gfxhost_stage_a_*
// / GFXHOST_SA_*; the old names are gone since v0.3.0, CONTRACTS r66-r69.) Forward declarations only, no Vulkan type: includable next to
// gfxhost_next.h too (the calls are in libgfxhost.a / libgfxhost.so.0, not in the B2 testing library).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// (CONTRACTS section 1.24; named here in HOST_ABI 26, r60; the call itself is HOST_ABI 18's) the backend step of a
// port's quit sequence: the render thread stops between items, the GPU goes idle, the pipeline cache is saved. Any
// thread; inst may be NULL; idempotent; does not end the process or destroy the instance. Declared identically in
// gfxhost_next.h; the body is src/nvn/quit.c (no behaviour change).
// (GFXHOST_API only when gfxhost_next.h came first: its dllimport must match on Windows; plain otherwise)
#ifdef GFXHOST_API
GFXHOST_API
#endif
void gfxhost_quit(struct GfxhostInstance *inst);

// (CONTRACTS section 1.28; named here in HOST_ABI 28, r63; the call and struct are HOST_ABI 23's) the device-memory
// facts, for a port that sizes quality choices (render size) from them. Any thread; inst may be NULL. 1 and `out`
// filled once the device exists, else 0 (`out` zeroed). Needs out->size >= offsetof(GfxhostDeviceMemory,
// device_local_bytes) + 8. On an integrated GPU the heap is system RAM: use `discrete` as a required condition of any
// VRAM threshold. The struct is guarded: gfxhost_next.h carries the same one.
#ifndef GFXHOST_DEVICE_MEMORY_DEFINED
#define GFXHOST_DEVICE_MEMORY_DEFINED
typedef struct GfxhostDeviceMemory {
    uint32_t size;                       // sizeof(GfxhostDeviceMemory) (the caller fills it; fields past it are not written)
    uint32_t discrete;                   // 1: a discrete GPU (VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU), else 0
    uint32_t integrated;                 // 1: an integrated GPU (the heap below is then shared system RAM), else 0
    uint32_t reserved0;
    uint64_t device_local_bytes;         // the largest device-local memory heap (Vulkan: VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
} GfxhostDeviceMemory;
#endif
#ifdef GFXHOST_API
GFXHOST_API
#endif
uint32_t gfxhost_device_memory(struct GfxhostInstance *inst, GfxhostDeviceMemory *out);

// ---- Option values (GfxhostHost.option, include/gfxhost.h GFXHOST_OPT_*) that the core tells apart.
// GFXHOST_OPT_RES_MODE: 0 match the display, 1..8 N x 1080 lines (v0.2.x; read as 1080p..8640p), or one of these
// (CONTRACTS section 1.20 / 1.29); GFXHOST_OPT_UPSCALER: 0 bilinear, or FSR 1; GFXHOST_OPT_ANTIALIAS: 0 off, or SMAA.
#define GFXHOST_RES_DYNAMIC 9         // dynamic: the internal resolution follows the frame time
#define GFXHOST_RES_Q75 10            // 75% of the display
#define GFXHOST_RES_Q25 11            // 25% of the display
#define GFXHOST_RES_Q50 12            // 50% of the display
#define GFXHOST_RES_CONSOLE 13        // the game's console size scaled to the window (CONTRACTS section 1.29)
#define GFXHOST_RES_LINES_BASE 0x1000 // + n (1..4999): n scene lines (540p .. 4320p)
#define GFXHOST_UPSCALE_FSR1 2        // AMD FSR 1 when the internal image is smaller than the window
#define GFXHOST_AA_SMAA 1             // SMAA on the game image before it is scaled

// ---- The port's window (CONTRACTS rows B1-B8): the port opens the window, runs its event loop, input and menu; the
// core makes the Vulkan instance, surface, device and swapchain for it and draws into it. Every entry is set. Given
// once by gfxhost_window_open (main thread, after the window is open); kept, not copied.
typedef struct GfxhostWindow {
    uint32_t size, reserved0;
    const char *const *(*instance_extensions)(uint32_t *n);   // the window system's Vulkan instance extensions
    // a Vulkan surface for the window on vk_instance (a VkInstance) into *vk_surface (a VkSurfaceKHR); false: none
    // (*why: the reason)
    bool (*create_surface)(void *vk_instance, uint64_t *vk_surface, const char **why);
    void (*pixel_size)(int *w, int *h);                         // the window's drawable size (0: minimised)
    double (*refresh_hz)(uint32_t *display);                    // its display's refresh rate (<= 1: unknown) and id
    // (render thread, per window image) the port's overlay into the image's command buffer (a VkCommandBuffer), w x h;
    // frame: the game frame being presented (-1 was an in-between image of the LAS Recomp frame interpolation, gone in v0.3.0)
    void (*overlay)(void *cmd, uint32_t w, uint32_t h, int64_t frame);
    void (*presented)(uint64_t frames);                         // (game thread, per present) frames presented so far
    bool (*save_png)(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, const char **why);   // RGBA8
} GfxhostWindow;

// (main thread) the port's window is open: the core makes its Vulkan instance, surface, device and swapchain (once;
// later calls do nothing). Then, once the port's event loop runs, gfxhost_window_ready (the core's backend start
// waits for it).
void gfxhost_window_open(struct GfxhostInstance *inst, const GfxhostWindow *w);
void gfxhost_window_ready(struct GfxhostInstance *inst);

// (CONTRACTS section 1.22) the present interval the game last asked for through nvnWindowSetPresentInterval / the
// window builder: 1 = 60 fps, 2 = 30 fps (vsyncs of the Switch's 60 Hz display); 0 until the game has set one. Any
// thread. With the frame-rate pacer (below) the library paces "native" by it; a port that paces itself reads it.
uint32_t gfxhost_game_present_interval(struct GfxhostInstance *inst);

// ---- Frame rate (CONTRACTS section 1.22): the library paces the game's presents by the [video] list's fps_target
// (auto | native | 60 | 120 | unlocked; default auto). The port declares how its game keeps time, which sets what the
// targets may do. Without the declaration (or without GFXHOST_FR_LIBRARY_PACES) nothing changes: the library does not
// pace and the menu's Frame rate row is hidden (the port's own pacing).
#define GFXHOST_TIMING_UNKNOWN 0u   // not classified: native only, the row locked
#define GFXHOST_TIMING_TIME    1u   // (a) the game steps by measured time: any rate, above and below native
#define GFXHOST_TIMING_FIXED   2u   // (b) a fixed step per tick: native only (above needs a decoupled draw)
#define GFXHOST_TIMING_MIXED   3u   // (c) per mode; the port vouches that its hooks keep game time: as TIME
#define GFXHOST_FR_LIBRARY_PACES 1u // the library paces the presents (the port drops its own present pacing)
#define GFXHOST_FR_CATCHUP       2u // the port runs extra game ticks when frames are slow (a catch-up clock): auto may go
                                    // below native for a FIXED / UNKNOWN game (TIME / MIXED may anyway)
typedef struct GfxhostFrameRate {
    uint32_t size;                  // sizeof(GfxhostFrameRate)
    uint32_t timing_class;          // GFXHOST_TIMING_*
    uint32_t flags;                 // GFXHOST_FR_*
    uint32_t fps_max;               // the highest rate the port supports (0: no limit but the display's refresh)
} GfxhostFrameRate;
// Once, before the game's first present (main thread, e.g. next to gfxhost_window_open). Copied.
void gfxhost_frame_rate_declare(struct GfxhostInstance *inst, const GfxhostFrameRate *fr);
// (CONTRACTS section 1.22; game thread, once per game loop) a port's catch-up clock (core/rt nxglue_rt_hooks.h
// nxrt_catchup_install runs it) asks whether it may run extra game ticks now: false while render skip (the [video]
// render_skip row, or the frame skip debug override) or the bench uncap is in effect, read from the library's own
// settings; one "[catchup]" line when the answer changes. The first call also
// marks the port as running a catch-up clock: GFXHOST_FR_CATCHUP is added to the frame-rate declaration, now and at
// every later gfxhost_frame_rate_declare. A few loads; not a settings getter.
bool gfxhost_catchup_allowed(struct GfxhostInstance *inst);

// (CONTRACTS section 1.15) the Vulkan version the core uses its device at, for the port's overlay (the window's
// overlay callback records into the core's command buffer): VK_API_VERSION_1_3 (0x403000), or VK_API_VERSION_1_2
// (0x402000) when the 1.3 functionality comes from extensions: then call the KHR / EXT names
// (vkCmdBeginRenderingKHR, ...); also VK_API_VERSION_1_1 (0x401000), the 1.2 commands by their KHR names too. 0 before
// the device exists (gfxhost_window_open makes it). Any thread.
uint32_t gfxhost_vk_api_version(struct GfxhostInstance *inst);

// ---- Temporal upscaling (CONTRACTS section 1.38, HOST_ABI 31): an opt-in hook. A port that declares it (flag
// GFXHOST_TEMPORAL_OPT_IN) offers the [video] row upscaler_temporal (Off / ASR Quality / Balanced / Performance / Ultra
// performance; default Auto: SGSR2 Quality on Mali / Adreno, Off elsewhere; applies on restart): with it on, and on a device that can run it, the library makes motion
// vectors, jitters the scene pass and upscales the game image with Arm ASR (MIT) instead of FSR 1 / bilinear when the
// image is smaller than its place in the window. Without the call, or with the row Off, nothing changes. Today the
// upscale runs where FSR 1 does (at the present, after the game's UI: the UI is upscaled too); UI_AFTER_SCENE tells the
// library the game draws its UI into the scene's colour target, for a later pre-UI split.
#define GFXHOST_TEMPORAL_OPT_IN          1u  // the port's game may be upscaled temporally (the row shows)
#define GFXHOST_TEMPORAL_DEPTH_INVERTED  2u  // the game's depth is reversed (near 1, far 0)
#define GFXHOST_TEMPORAL_DEPTH_INFINITE  4u  // the game's projection has no far plane
#define GFXHOST_TEMPORAL_UI_AFTER_SCENE  8u  // the game draws its UI into the scene's colour target after the 3D scene
typedef struct GfxhostTemporal {
    uint32_t size;                  // sizeof(GfxhostTemporal)
    uint32_t flags;                 // GFXHOST_TEMPORAL_*
    float camera_near, camera_far;  // the game camera's planes (0: unknown, the library's defaults 0.1 / 1000)
    float fov_y;                    // its vertical field of view in radians (0: unknown, 1.0)
    float reactive_max;             // the most a blended draw's alpha counts as reactive (0: 0.9)
    uint32_t jitter_phases;         // the jitter sequence length (0: 16, Halton 2,3)
} GfxhostTemporal;
// Once, before gfxhost_window_open (the device's features follow it); main thread. Copied. 1: taken; 0: refused (NULL,
// size too small, or the device exists already: nothing changes).
int gfxhost_temporal_enable(struct GfxhostInstance *inst, const GfxhostTemporal *t);

#ifdef __cplusplus
}
#endif
