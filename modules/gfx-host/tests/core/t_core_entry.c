// SPDX-License-Identifier: MIT
// The core entry's HOST_ABI 25 names (include/gfxhost_entry.h, CONTRACTS r59 section 1.30), HOST_ABI 26's gfxhost_quit (r60) and
// HOST_ABI 28's gfxhost_device_memory (r63): the same types and values as
// the deprecated stage-A ones, and each old call a thin wrapper that reaches the core exactly as the new one does.
// Builds src/nvn/entry/names.c in, with stubs for the core bodies that live in the Vulkan half (device.c, objects.c).
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "gfxhost.h"
// HOST_ABI 28: the core entry alone (before the stage-A header) declares these; an undeclared name stops the build here
#ifndef GFXHOST_DEVICE_MEMORY_DEFINED
#error "gfxhost.h (gfxhost_entry.h) must define GfxhostDeviceMemory (HOST_ABI 28)"
#endif
static uint32_t (*const entry_device_memory)(struct GfxhostInstance *, GfxhostDeviceMemory *) = gfxhost_device_memory;
static void (*const entry_quit)(struct GfxhostInstance *) = gfxhost_quit;
#include "fps_target.h"
#include "gfxhost_camera.h"
#include "entry/names.c"
#include "quit.c"   // gfxhost_quit (HOST_ABI 26 names it in gfxhost_entry.h; the body is HOST_ABI 18's)
#include "devmem.c"   // gfxhost_device_memory (HOST_ABI 28 names it in gfxhost_entry.h; the body is HOST_ABI 23's)

// the values (the stage-A aliases of these are gone since v0.3.0)
_Static_assert(GFXHOST_RES_DYNAMIC == 9, "RES_DYNAMIC");
_Static_assert(GFXHOST_RES_Q75 == 10, "RES_Q75");
_Static_assert(GFXHOST_RES_Q25 == 11, "RES_Q25");
_Static_assert(GFXHOST_RES_Q50 == 12, "RES_Q50");
_Static_assert(GFXHOST_RES_CONSOLE == 13, "RES_CONSOLE");
_Static_assert(GFXHOST_RES_LINES_BASE == 0x1000, "RES_LINES_BASE");
_Static_assert(GFXHOST_UPSCALE_FSR1 == 2, "UPSCALE_FSR1");
_Static_assert(GFXHOST_AA_SMAA == 1, "AA_SMAA");
_Static_assert(GFXHOST_TIMING_UNKNOWN == 0 && GFXHOST_TIMING_TIME == 1 && GFXHOST_TIMING_FIXED == 2 && GFXHOST_TIMING_MIXED == 3, "TIMING");
_Static_assert(GFXHOST_FR_LIBRARY_PACES == 1 && GFXHOST_FR_CATCHUP == 2, "FR flags");
// the layouts the stage-A structs had (HOST_ABI 16 / 24): unchanged
_Static_assert(sizeof(GfxhostFrameRate) == 16 && offsetof(GfxhostFrameRate, fps_max) == 12, "GfxhostFrameRate layout");
_Static_assert(offsetof(GfxhostWindow, instance_extensions) == 8, "GfxhostWindow head");
_Static_assert(offsetof(GfxhostWindow, save_png) == 8 + 6 * sizeof(void *) && sizeof(GfxhostWindow) == 8 + 7 * sizeof(void *),
               "GfxhostWindow layout");

// stubs: the core bodies outside CORE_TEST_SRC, recording what reached them
static const GfxhostWindow *opened; static int ready_calls; static uint32_t api = 0x403000u;
void gfxhost__core_window_open(const GfxhostWindow *w) { opened = w; }
void gfxhost__core_window_ready(void) { ready_calls++; }
uint32_t gfxhost__core_vk_api_version(void) { return api; }
uint32_t gfxhost__game_present_interval;

static int quit_calls;
void backend_quit(void) { quit_calls++; }
uint32_t gfxhost__camera_aspect_bits;   // (vulkan/device.c: the present publishes it)
uint64_t renderer_present_count(void) { return 7; }
// gfxhost__gpu_*: defined in host.c (in CORE_TEST_SRC; device.c records them, devmem.c declares and reads them)

static int fails;
static void chk(const char *what, int ok) { if (!ok) { printf("FAIL %s\n", what); fails++; } }

typedef struct { bool active, locked, merged; } FrState;
static FrState fr_after(int old_name, uint32_t cls, uint32_t flags) {
    gfxhost__fr_reset();
    GfxhostFrameRate fr = { sizeof fr, cls, flags, 0 };
    (void)old_name; gfxhost_frame_rate_declare(NULL, &fr);
    FrState s = { gfxhost__fr_active(), gfxhost__fr_locked(), gfxhost__fr_merged() };
    return s;
}

int main(void) {
    GfxhostWindow w1, w2; memset(&w1, 0, sizeof w1); memset(&w2, 0, sizeof w2); w1.size = w2.size = sizeof w1;
    gfxhost_window_open(NULL, &w1); chk("window_open reaches the core", opened == &w1);
    gfxhost_window_ready(NULL); chk("window_ready reaches the core", ready_calls == 1);

    chk("present interval 0 before the game sets one", gfxhost_game_present_interval(NULL) == 0);
    gfxhost__game_present_interval = 2;
    chk("present interval 2", gfxhost_game_present_interval(NULL) == 2);

    // rebuild gap camera-aspect: 16:9 before the first present, then the published shape; the frame counter
    chk("camera aspect 16:9 before a present", gfxhost_camera_aspect() > 1.777f && gfxhost_camera_aspect() < 1.778f);
    { float a = 2.37f; memcpy(&gfxhost__camera_aspect_bits, &a, 4); }
    chk("camera aspect published", gfxhost_camera_aspect() == 2.37f);
    chk("present count", gfxhost_present_count() == 7);
    chk("vk api version 1.3", gfxhost_vk_api_version(NULL) == 0x403000u);
    api = 0; chk("vk api version 0 before the device", gfxhost_vk_api_version(NULL) == 0);

    // HOST_ABI 26: gfxhost_quit is declared by the core entry (gfxhost_entry.h) and by the stage-A header with one type,
    // reaches the backend step on any instance (also NULL), and repeatedly
    _Static_assert(_Generic(&gfxhost_quit, void (*)(struct GfxhostInstance *): 1, default: 0), "gfxhost_quit signature");
    gfxhost_quit(NULL); chk("quit reaches the backend step", quit_calls == 1);
    gfxhost_quit((struct GfxhostInstance *)(uintptr_t)0x2b0); gfxhost_quit(NULL); chk("quit again, any instance", quit_calls == 3);

    // HOST_ABI 28: gfxhost_device_memory through the core entry's declarations (the pointers
    // above were taken before the stage-A header was included): the same calls and bodies as HOST_ABI 20 / 23
    chk("entry quit is gfxhost_quit", entry_quit == gfxhost_quit);
    // shape catchup: the public name reaches fps_target.c (nothing set: allowed; the declaration gains GFXHOST_FR_CATCHUP)
    { GfxhostFrameRate fr = { sizeof fr, GFXHOST_TIMING_FIXED, GFXHOST_FR_LIBRARY_PACES, 0 }; gfxhost__fr_reset(); gfxhost_frame_rate_declare(NULL, &fr);
      chk("catchup_allowed reaches the core", gfxhost_catchup_allowed(NULL)); gfxhost__fr_reset(); }
    _Static_assert(sizeof(GfxhostDeviceMemory) == 24 && offsetof(GfxhostDeviceMemory, device_local_bytes) == 16, "GfxhostDeviceMemory layout (HOST_ABI 23)");
    GfxhostDeviceMemory dm; memset(&dm, 0xa5, sizeof dm); dm.size = sizeof dm;
    chk("device_memory 0 before the device, out zeroed", entry_device_memory(NULL, &dm) == 0 && dm.size == sizeof dm && dm.discrete == 0 && dm.device_local_bytes == 0);
    gfxhost__gpu_discrete = true; gfxhost__gpu_device_local_bytes = 8ull << 30; gfxhost__gpu_memory_known = 1;
    chk("device_memory 1 once known", entry_device_memory(NULL, &dm) == 1 && dm.discrete == 1 && dm.integrated == 0 && dm.device_local_bytes == 8ull << 30);
    dm.size = 8; chk("device_memory: too small a struct -> 0", entry_device_memory(NULL, &dm) == 0);

    static const struct { uint32_t cls, flags; } C[] = {
        { GFXHOST_TIMING_TIME, GFXHOST_FR_LIBRARY_PACES }, { GFXHOST_TIMING_FIXED, GFXHOST_FR_LIBRARY_PACES },
        { GFXHOST_TIMING_FIXED, GFXHOST_FR_LIBRARY_PACES | GFXHOST_FR_CATCHUP }, { GFXHOST_TIMING_MIXED, GFXHOST_FR_LIBRARY_PACES },
        { GFXHOST_TIMING_UNKNOWN, GFXHOST_FR_LIBRARY_PACES }, { GFXHOST_TIMING_TIME, 0 },
    };
    for (size_t i = 0; i < sizeof C / sizeof C[0]; i++) {
        FrState a = fr_after(0, C[i].cls, C[i].flags), b = fr_after(1, C[i].cls, C[i].flags);
        char what[80]; snprintf(what, sizeof what, "frame_rate_declare = stage_a_frame_rate (class %u flags %u)", C[i].cls, C[i].flags);
        chk(what, a.active == b.active && a.locked == b.locked && a.merged == b.merged);
    }
    FrState t = fr_after(0, GFXHOST_TIMING_TIME, GFXHOST_FR_LIBRARY_PACES), f = fr_after(0, GFXHOST_TIMING_FIXED, GFXHOST_FR_LIBRARY_PACES);
    chk("declare TIME: the library paces, row unlocked", t.active && !t.locked);
    chk("declare FIXED: the library paces, native only", f.active && f.locked);
    FrState n = fr_after(0, GFXHOST_TIMING_TIME, 0);
    chk("no LIBRARY_PACES: nothing changes", !n.active);
    gfxhost__fr_reset();
    printf(fails ? "FAIL\n" : "PASS t_core_entry\n");
    return fails != 0;
}
