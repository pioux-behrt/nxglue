// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/vulkan/device.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Vulkan device, swapchain and presentation (counterpart of the present half of metal.m). The window, its event loop
// and the overlay menu are the port's (rows B1-B8: GfxhostWindow, gfxhost_entry.h).
#include "../hud_sys.h"
#include "../bench_unlock.h"
#include "../drs_watch.h"
#include "../../capture/capture.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "../regions.h"
#include "memtrace.h"
#include "cbstat.h"
#include "../menu.h"  // (the GPU row: pick_device)
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../rqueue.h"
#include "vk.h"
#include "record.h"
#include "../ring_stats.h"
#include "hud_draw.h"   // (the setup screen: gfxhost__setup_frame)
#include "hud_layers_vk.h"   // (a port's HUD layers: gfxhost_hud.h)
#include "../screen_core.h"   // (the screen view: gfxhost__screen_draw)
#include "../stereo_pack.h"   // (3D display output: VR V1 S1)
#include "../output_scale.h"
#include "../aspect_layout.h"
#include "../display_line.h"
#include "../fps_target.h"
#include "../temporal.h"
#include "ext_present.h"  // (an outside renderer's frames: gfxhost_vk_external.h, CONTRACTS §1.40)
void vk_temporal_device(bool enabled);   // (exec_present.c)
void vk_fsr3_gpu(void);   // (exec_present.c: FSR 3.1's device fact, before the device is made)
#include "../vrr.h"          // (VRR detection for fr_pace)   // (the frame-rate pacer: fr_pace)
#include "../be.h"
#include "../shader_prep.h"
#include "../shader_guard.h"
#include "pcache_tag.h"
#include "../fg.h"        // (the frame generation seam)
#include "../drawhist.h"  // (the draw history: its frame closes before the seam)
extern int g_mv_on;                    // (exec_mv.c: NXGLUE_DEBUG_FEATURE=temporal_mv, the generated motion vectors; -1 unread, 0 off)
void mv_frame_end(uint64_t frame);
extern int g_rt_on;                    // (exec_rt.c: NXGLUE_RT, ray tracing; 0 off)
bool rt_wanted(void);
void rt_device_made(bool on);
void rt_frame_end(uint64_t frame);
extern int g_split_on;                // (exec_split.c: NXGLUE_DEBUG_LOG=split_log, the scene / UI split's detection; -1 unread, 0 off)
typedef struct { int on; float k, cx, cy, uv[4], vis[4]; } AspectLive;   // (exec_int.h: the aspect crop's layout)
extern AspectLive g_asp_live;
extern uint32_t g_asp_gen, g_asp_frame_gen;
void split_frame_end(NvnTexture *presented, uint64_t frame);
#include "../menu.h"      // (the Vsync row: gfxhost__present_*)
#include "gfxhost_menu.h" // (GFXHOST_VSYNC_AUTO)
#include "../picker.h"    // (the quick picker: gfxhost__picker_visible)
#include "../text.h"      // (the on-screen keyboard: gfxhost__text_visible, the run's present hooks)
#include "perf_hold.h"      // (the desktop power hold: start at window open, stop in backend_quit)
#include "hdr_vk.h"   // (HDR output stage 1: the swapchain pick and metadata fill; the encode maths and displays.ini through src/device/hdr_out.h)
#include "hdr_cal.h"  // (HDR stage 2: the calibration screen's pattern, src/nvn/hdr_cal.c)
#include "hdr_cal_mask.inc"   // (the nxglue mark's alpha, 256 x 256, tools/art/mkcalmask.py; CC BY 4.0 art)
static bool hdr_cs_ext;                       // (HDR output, create_swapchain) VK_EXT_swapchain_colorspace enabled on the instance
static PFN_vkSetHdrMetadataEXT hdr_set_meta;  // VK_EXT_hdr_metadata (NULL: not enabled)
#include <pthread.h>
#include <dirent.h>

VkG g_vk;
// The port's window (gfxhost_window_open): NULL until it opened one - headless (an adopted device, the C0 bridge)
static const GfxhostWindow *window;

// The system memory heap a whole-heap import (exec.c host_import) lands in and what it can hold: the largest heap with
// a host-visible memory type that isn't device-local (all of them device-local: the largest host-visible one), the
// smaller of its size and its budget (budget 0: unknown). -1: no host-visible heap. Plain types, so
// tools/test_gmem_lowmem.py builds it without Vulkan headers.
typedef struct { uint64_t size, budget; bool device_local, host_visible; } ImportHeap;
static int import_heap_room(const ImportHeap *h, uint32_t n, uint64_t *room) {
    int best = -1;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (uint32_t i = 0; i < n; i++)
            if (h[i].host_visible && (pass || !h[i].device_local) && (best < 0 || h[i].size > h[best].size)) best = (int)i;
    if (best >= 0) *room = h[best].budget && h[best].budget < h[best].size ? h[best].budget : h[best].size;
    return best;
}
// What the heap must hold beyond the import: the transient ring's chunks once they spill to system memory (64 MB
// each), readback, the driver's own. Issue #205 (8 GB laptop, Ryzen 5 5500U, AMD's Windows driver): system heap
// 2738 MB, budget 2601 - the 3220 MB import was accepted, then the first submission failed with out of device memory.
// An 8 GB desktop with a GPU of its own (system heap ~3950 MB, budget ~3840) stays on one import.
#define IMPORT_MARGIN (256ull << 20)
// Under this much room one import should fit but might not (a driver's own limits, other programs): the import is
// tried once at the start (exec.c whole_import_probe_oom), with buffer device addresses enabled so lazy chunks can take
// over. Machines with more (an RTX with 16 GB or more of RAM) skip the probe and keep the device as before.
#define IMPORT_PROBE_BELOW (2 * HEAP_MAX)

// Whether one import of the whole heap fits its system memory heap (import_heap_room), from the physical device;
// *probe: it fits, but not by much (IMPORT_PROBE_BELOW), or NXGLUE_DEBUG_TEST=sim_heap_oom=1 (the probe then fails).
static bool whole_import_fits(bool budget_ext, bool *probe) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT bp = VKI(PhysicalDeviceMemoryBudgetPropertiesEXT);
    VkPhysicalDeviceMemoryProperties2 mp2 = VKI(PhysicalDeviceMemoryProperties2,
                                             .pNext = budget_ext ? &bp : NULL);
    vkGetPhysicalDeviceMemoryProperties2(g_vk.phys, &mp2);
    const VkPhysicalDeviceMemoryProperties *mp = &mp2.memoryProperties;
    ImportHeap h[VK_MAX_MEMORY_HEAPS] = {{0}};
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++) {
        h[i].size = mp->memoryHeaps[i].size;
        h[i].budget = budget_ext ? bp.heapBudget[i] : 0;
        h[i].device_local = (mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
    }
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if (mp->memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) h[mp->memoryTypes[i].heapIndex].host_visible = true;
    uint64_t room = 0;
    int heap = import_heap_room(h, mp->memoryHeapCount, &room);
    const char *sim = gfxhost__getenv("NXGLUE_DEBUG_TEST:sim_heap_oom");
    if (heap < 0 || room >= HEAP_MAX + IMPORT_MARGIN) {
        *probe = (heap >= 0 && room < IMPORT_PROBE_BELOW) || (sim && atoi(sim));
        return true;
    }
    LOG("[vk] guest heap: memory heap %d holds %llu MB (size %llu, budget %llu), one import needs %llu MB: "
        "imported in chunks as the game binds them\n", heap, (unsigned long long)(room >> 20),
        (unsigned long long)(h[heap].size >> 20), (unsigned long long)(h[heap].budget >> 20),
        (unsigned long long)((HEAP_MAX + IMPORT_MARGIN) >> 20));
    return false;
}

// Whether the guest heap will be imported chunk by chunk (exec.c gmem_lazy): on a GPU whose storage buffers can't
// span the heap (maxStorageBufferRange < HEAP_MAX: Intel, 1 GB); where the system memory heap or its budget can't hold
// one import of the whole heap (whole_import_fits: 8 GB laptops, issue #205); and on RADV when the dma-buf heap
// (exec.c guest_heap_dmabuf) has no cached host-visible memory type that holds it - the same test, which needs only
// the physical device - or NXGLUE_DEBUG_FEATURE=gmem_lazy=1 (=0: never; a GPU with a short range then gets windows of one
// import, exec.c gmem_chunk_shift). Decided before the device exists because the lazy import needs buffer device
// addresses, and on RADV enabling them puts every allocation on the driver's global BO list (amdgpu checks all of
// them each submission): a device that imports the heap another way shouldn't pay for that.
// *probe: one import is to be tried first (whole_import_fits), lazy chunks if it runs out of memory.
static bool lazy_heap_predicted(void *ctx, const GfxhostVkDev *dev, bool *probe) {  // (gfxhost__vk_create_device)
    (void)ctx;
    bool budget_ext = dev->budget_ext;
    *probe = false;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_lazy");
    if (e) return atoi(e) != 0;
    if (!gfxhost__env_on("NXGLUE_DEBUG_FEATURE:gmem", 1)) return false;
    uint64_t lim = g_vk.props.limits.maxStorageBufferRange;
    if (lim && lim < HEAP_MAX) return true;  // (UHD 770 main pass: lazy 8.4 ms, 512 MB windows 8.5)
#ifdef _WIN32
    // The Windows AMD integrated driver accepts one import of the whole heap (the probe writes both ends) and then
    // faults a shader read of it: device lost, as soon as a save loads. Chunks stay inside the pages it maps.
    if (g_vk.dq.heap_import_faults) return true;
#endif
#ifdef __linux__
    // RADV / PanVK with the dma-buf heap (exec.c guest_heap_dmabuf): no import at all, so whole_import_fits doesn't apply; any
    // cached host-visible memory type will do, as there (a heap's reported size is only the driver's split: a ROG Ally
    // has 3305 MB for 3328, and the allocation works). Lazy chunks over it would never be imported: every shader access
    // a miss, and the render thread remaking the chunk set each frame (15 ms a frame on the Ally).
    const char *d = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:heap_dmabuf");
    if ((d ? atoi(d) != 0 : g_vk.heap_dmabuf_default) && (dev->dmabuf || dev->map_placed)) {
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((mp.memoryTypes[i].propertyFlags & want) == want) return false;
    }
#endif
    if (!whole_import_fits(budget_ext, probe)) return true;
    if (!g_vk.dq.heap_lazy_chunks) return false;
    *probe = false;  // (RADV without the dma-buf heap: lazy chunks, no probe)
    return true;
}
static atomic_bool ui_ready;
static VkDebugUtilsMessengerEXT messenger;
static void exit_after_shot(void);  // (UI thread section)

// ================================================================== instance / device
// NXGLUE_DEBUG_TEST=validation=<mode>: log or stop
static bool validation_is(const char *mode) {
    const char *v = gfxhost__getenv("NXGLUE_DEBUG_TEST:validation");
    return v && !strcmp(v, mode);
}
static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT *d, void *user) {
    (void)type, (void)user;
    static atomic_uint n;
    bool stop = sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT && validation_is("stop");
    if (sev >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT &&
        (stop || atomic_fetch_add_explicit(&n, 1, memory_order_relaxed) < 500)) LOG("[vk] %s\n", d->pMessage);
    if (stop) {
        LOG("[vk] stopping at the first validation error\n");
        fflush(stderr);
        _Exit(EXIT_FAILURE);  // do not run GPU cleanup after the validation failure
    }
    return VK_FALSE;
}

// NXGLUE_DEBUG_TEST=validation=log: Khronos validation layer (MSYS2 package vulkan-validation-layers)
// NXGLUE_DEBUG_TEST=validation=stop: require that layer and its callback, and exit nonzero on the first error.
static bool validating;  // the validation layer is on (validation_exit)
// NXGLUE_DEBUG_TEST=app_name=<text>: the application name the Vulkan instance reports (VkApplicationInfo); a driver may key
// its app profiles on it. A port sets its own (port default or [nvn] app_name); unset: "nxglue".
static const char *app_name(void) {
    const char *a = gfxhost__getenv("NXGLUE_DEBUG_TEST:app_name");
    return a && *a ? a : "nxglue";
}
static void create_instance(void) {
    uint32_t n_sdl = 0;
    const char *const *sdl_ext = window->instance_extensions(&n_sdl);   // (the port's window system's)
    const char *ext[16];
    uint32_t n_ext = 0;
    for (uint32_t i = 0; i < n_sdl && n_ext < 14; i++) ext[n_ext++] = sdl_ext[i];
    // HDR output (stage 1): the HDR colour spaces in the surface's list, where the loader offers the extension (optional;
    // the SDR pick is the same with it). Before the debug extension: the fallback below drops the last one.
    {
        uint32_t ni = 0;
        vkEnumerateInstanceExtensionProperties(NULL, &ni, NULL);
        VkExtensionProperties *ip = ni ? calloc(ni, sizeof *ip) : NULL;
        bool listed = false, have = false;
        if (ip && vkEnumerateInstanceExtensionProperties(NULL, &ni, ip) >= 0)
            for (uint32_t i = 0; i < ni; i++) listed |= !strcmp(ip[i].extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
        free(ip);
        for (uint32_t i = 0; i < n_ext; i++) have |= !strcmp(ext[i], VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);   // (the window's own list)
        if (listed && !have) ext[n_ext++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
        hdr_cs_ext = listed || have;
    }
    bool strict = validation_is("stop");
    bool validate = strict || validation_is("log");
    const char *le = gfxhost__getenv("NXGLUE_DEBUG_TRACE:debug_labels");
    bool labels = le && atoi(le) != 0;
    if (validate || labels) ext[n_ext++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    VkResult r = gfxhost__vk_create_instance(app_name(), ext, n_ext, layers, validate ? 1 : 0, &g_vk.inst);
    if (r != VK_SUCCESS && (validate || labels)) {
        if (strict) {
            LOG("[vk] cannot create an instance with required validation (%d)\n", r);
            fflush(stderr);
            _Exit(EXIT_FAILURE);
        }
        LOG("[vk] validation layer or VK_EXT_debug_utils unavailable (%d); continuing without (NXGLUE_DEBUG_TRACE=debug_labels off)\n", r);
        n_ext--;
        validate = false;
        labels = false;
        r = gfxhost__vk_create_instance(app_name(), ext, n_ext, layers, 0, &g_vk.inst);
    }
    if (labels && r == VK_SUCCESS) {
        rec_labels_enable((PFN_vkCmdBeginDebugUtilsLabelEXT)vkGetInstanceProcAddr(g_vk.inst, "vkCmdBeginDebugUtilsLabelEXT"),
                          (PFN_vkCmdEndDebugUtilsLabelEXT)vkGetInstanceProcAddr(g_vk.inst, "vkCmdEndDebugUtilsLabelEXT"));
        LOG("[vk] debug labels on (NXGLUE_DEBUG_TRACE=debug_labels): render passes are named\n");
    }
    validating = validate;
    if (r != VK_SUCCESS) {
        char m[400];
        gfxhost__vk_instance_message((int)r, m, sizeof m);
        FATAL("%s\n", m);
    }
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT f =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = debug_cb};
        VkResult result = f ? f(g_vk.inst, &mi, NULL, &messenger) : VK_ERROR_EXTENSION_NOT_PRESENT;
        if (result != VK_SUCCESS && strict) {
            LOG("[vk] required validation callback unavailable (%d)\n", result);
            fflush(stderr);
            _Exit(EXIT_FAILURE);
        }
        if (result == VK_SUCCESS) LOG("[vk] validation enabled%s\n", strict ? " (stop on error)" : "");
    }
}

// log lines from the shared Vulkan setup (src/device/vk_setup.c)
static void vk_log_line(void *ctx, const char *text) {
    (void)ctx;
    LOG("%s", text);
}

static void device_chosen(void);
// (r48) the test settings that make the device look older (src/device/device.h GfxhostVkForce): NXGLUE_DEBUG_TEST=force_vk12
// (1 / 12: used at 1.2, 11: at 1.1), NXGLUE_DEBUG_TEST=spirv_max, NXGLUE_DEBUG_FACT=vk_hide; NXGLUE_DEBUG_FEATURE=spirv_above_api (the device-fact rule)
static GfxhostVkForce vk_force(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:force_vk12"), *sm = gfxhost__getenv("NXGLUE_DEBUG_TEST:spirv_max");
    const char *ab = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:spirv_above_api");
    int v = e ? atoi(e) : 0;
    GfxhostVkForce f = {.api_max = v == 11 ? VK_API_VERSION_1_1 : v ? VK_API_VERSION_1_2 : 0,
                        .spirv_max = sm ? (uint32_t)atoi(sm) : 0, .hide = gfxhost__getenv("NXGLUE_DEBUG_FACT:vk_hide"),
                        .spirv_above_api = ab ? atoi(ab) : 0};
    return f;
}
// Discrete GPU first (NXGLUE_GPU=<index>, a name substring, discrete or integrated picks one: gfxhost__gpu_choose), needs what gfxhost__vk_caps checks (Vulkan 1.3, or 1.2 with
// the extensions) and a queue that can present.
// The menu's GPU row (GFXHOST_MENU_ITEM_GPU, menu.c): NXGLUE_GPU wins (the row locked), else the port's saved choice
// (gfxhost_menu_gpu_saved; one that matches no usable device is logged and Auto used), else Auto.
static void pick_device(void) {
    static GfxhostVkPick pk;  // (static: the device names are 2 KB)
    const char *env = gfxhost__getenv("NXGLUE_GPU"), *saved = gfxhost__menu_gpu_saved_sel();
    bool from_env = env && *env, from_saved = !from_env && saved && *saved;
    if (from_saved) LOG("[vk] gpu: the port's saved choice \"%s\" (NXGLUE_GPU unset)\n", saved);
    GfxhostVkForce force = vk_force();
    int pr = gfxhost__vk_pick_device(g_vk.inst, g_vk.surface, -1, from_env ? env : from_saved ? saved : NULL, &force,
                                    vk_log_line, NULL, NULL, NULL, &pk);
    if (pr != GFXHOST__VK_PICK_OK) {
        static char m[1400];
        gfxhost__vk_pick_message(pr, &pk, m, sizeof m);
        FATAL("%s\n", m);
    }
    g_vk.phys = pk.phys, g_vk.props = pk.props, g_vk.qfam = pk.qfam, g_vk.ts_bits = pk.ts_bits;
    if (from_saved && !pk.sel_matched) LOG("[vk] gpu: the saved choice \"%s\" is not here (no usable device matches): Auto\n", saved);
    {
        const char *names[8];
        int nd = pk.ndev < 8 ? (int)pk.ndev : 8;
        for (int i = 0; i < nd; i++) names[i] = pk.dev_name[i];
        gfxhost__menu_gpu_devices(nd, names, (from_env || from_saved) && pk.sel_matched && pk.chosen < 8 ? pk.chosen + 1 : 0, from_env);
    }
    gfxhost__dev_info(g_vk.phys, gfxhost__getenv("NXGLUE_DEBUG_FACT:quirks"), &g_vk.dq);  // (device facts + driver quirks, quirks.tsv)
    {
        char ql[1600];
        gfxhost__quirk_line(&g_vk.dq.quirks, g_vk.dq.driver_id, ql, sizeof ql);
        LOG("[vk] driver quirks (%s): %s\n", g_vk.dq.driver_name[0] ? g_vk.dq.driver_name : "?", ql);
    }
    device_chosen();
}

// The varying renumbering (exec.c compile_program, spirv_varyings.c): an owner's value as given
// (gfxhost__core_varying_compact, the C0 bridge: the instance logged its reason at create), else the host's
// NXGLUE_DEBUG_FEATURE=varying_compact, or LAS Recomp's own name for it, NXGLUE_DEBUG_TUNE=compact_varyings (LAS Recomp PR #633: the same switch in LAS Recomp's
// beta_6 + #633 base), else the device-policy row: on for every Mesa driver (PanVK before 26.1 misreads fragment
// inputs at Location 16 and up; harmless elsewhere), off on the others. No version check. (LAS Recomp decides the same in
// create_device with its mesa_driver, which is gfxhost__dev_is_mesa here: on for a Mesa driver of any class.)
int gfxhost__core_varying_compact = -1;
// The device-policy row key's value on this device (src/device/policy.c: the class row, then the feature floor),
// else the row's core default; *from: "policy" or "default". NULL for a key that is no row.
const char *vk_device_policy(const char *key, const char **from) {
    const GfxhostDevKnob *k = gfxhost__dev_knob_find(key);
    if (!k) return NULL;
    GfxhostDevFeat f;
    const char *v = gfxhost__dev_features(g_vk.phys, g_vk.ts_bits, NULL, NULL, &f) == 0 ? gfxhost__dev_policy(k, g_vk.dq.devclass, &f) : NULL;
    if (from) *from = v ? "device policy" : "core default";
    return v ? v : k->def;
}
// As vk_device_policy, with the user's value first and a device fact between the policy and the core default
// (gfxhost__dev_resolve). user / user_name: the env or ini value and its name; fact / fact_name: the value a device
// fact asks for (NULL: none on this device) and the log name. *from: the source's name for the log line
const char *vk_device_policy_fact(const char *key, const char *user, const char *user_name, const char *fact,
                                  const char *fact_name, const char **from) {
    const GfxhostDevKnob *k = gfxhost__dev_knob_find(key);
    GfxhostDevFeat f;
    const bool hf = k && gfxhost__dev_features(g_vk.phys, g_vk.ts_bits, NULL, NULL, &f) == 0;
    int src;
    const char *v = gfxhost__dev_resolve(k, user, hf ? g_vk.dq.devclass : GFXHOST__DEV_CLASSES, hf ? &f : NULL, fact, &src);
    if (from)
        *from = src == GFXHOST__DEV_SRC_USER ? user_name : src == GFXHOST__DEV_SRC_POLICY ? "device policy"
              : src == GFXHOST__DEV_SRC_FACT ? fact_name : "core default";
    return v;
}
static void varying_compact_chosen(void) {
    if (gfxhost__core_varying_compact >= 0) {
        g_vk.varying_compact = gfxhost__core_varying_compact != 0;
        LOG("[vk] varyings renumbered per vertex + fragment pair: %s (the owner's NXGLUE_DEBUG_FEATURE=varying_compact)\n",
            g_vk.varying_compact ? "on" : "off");
        return;
    }
    const char *name = "NXGLUE_DEBUG_FEATURE:varying_compact", *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:varying_compact");
    if (!(e && *e)) name = "NXGLUE_DEBUG_TUNE:compact_varyings", e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:compact_varyings");
    if (e && *e) {
        g_vk.varying_compact = atoi(e) != 0;
        LOG("[vk] varyings renumbered per vertex + fragment pair: %s (%s)\n", g_vk.varying_compact ? "on" : "off", name);
        return;
    }
    const GfxhostDevKnob *k = gfxhost__dev_knob_find("NXGLUE_DEBUG_FEATURE:varying_compact");
    GfxhostDevFeat f;
    const char *v = NULL;
    if (k && gfxhost__dev_features(g_vk.phys, g_vk.ts_bits, NULL, NULL, &f) == 0) v = gfxhost__dev_policy(k, g_vk.dq.devclass, &f);
    g_vk.varying_compact = atoi(v ? v : k ? k->def : "0") != 0;
    if (g_vk.varying_compact)
        LOG("[vk] varyings renumbered per vertex + fragment pair: on, a Mesa driver (%s; Mesa PanVK before 26.1 "
            "misreads fragment inputs at Location 16 and up, harmless elsewhere)\n", g_vk.dq.driver_name);
    else
        LOG("[vk] varyings renumbered per vertex + fragment pair: off, %s (%s)\n",
            g_vk.dq.mesa ? "the device class sets none" : "not a Mesa driver", g_vk.dq.driver_name);
}

// What the core decides from the device it runs on, made here or adopted (gfxhost__core_vk_adopt)
static void device_chosen(void) {
    LOG("[vk] using %s\n", g_vk.dq.name);
    g_vk.heap_dmabuf_default = g_vk.dq.heap_dmabuf_default;  // (LAS Recomp sets it in create_device; a device fact here)
    gfxhost__temporal_gpu(g_vk.dq.temporal_class);   // (before the device is made: the temporal upscaler's device class, its availability table)
    gfxhost__gpu_integrated = g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;  // (was LAS Recomp's g_gpu_integrated)
    VkPhysicalDeviceMemoryProperties dmp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &dmp);
    uint64_t dl = 0;  // the largest device-local heap (gfxhost_device_memory: ports size quality choices from it)
    for (uint32_t i = 0; i < dmp.memoryHeapCount; i++)
        if ((dmp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && dmp.memoryHeaps[i].size > dl) dl = dmp.memoryHeaps[i].size;
    gfxhost__gpu_discrete = g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    gfxhost__gpu_device_local_bytes = dl;
    LOG("[vk] device memory: %s, largest device-local heap %llu bytes\n", gfxhost__gpu_discrete ? "discrete" : gfxhost__gpu_integrated ? "integrated" : "other", (unsigned long long)dl);
    __atomic_store_n(&gfxhost__gpu_memory_known, 1, __ATOMIC_RELEASE);
    gfxhost__sv_device_facts(gfxhost__gpu_discrete);   // (the resolution default: Match display on discrete GPUs, settings_video.c)
    gfxhost__sv_ao_device(gfxhost__temporal_class_mobile(g_vk.dq.temporal_class));   // (Mali / Adreno: no AO in Ultra, owner 12-01)
    gfxhost__host.device_created(gfxhost__host.host_ctx, &(GfxhostDeviceInfo){.size = sizeof(GfxhostDeviceInfo), .integrated = g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
                                                    .vendor_id = g_vk.dq.vendor, .device_id = g_vk.dq.device});
    // On by default on integrated GPUs only: lean usage and the SMAA stencil measured faster on an Intel UHD 770 and
    // slightly slower on an RTX 3080 Ti; skipping the per-frame target clears saved 3.7 ms on the UHD 770 (2x) with
    // identical images. NXGLUE_DEBUG_FEATURE=lean_usage / NXGLUE_DEBUG_FEATURE=smaa_stencil / NXGLUE_DEBUG_FEATURE=-frame_clear =0 / =1 override.
    bool igpu = g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    // Intel Gen9 / 9.5 with Mesa ANV (device fact, policy.c lean_usage_off_default): lean usage off by
    // default. Its format lists let ANV keep CCS_E on the colour targets, and CCS_E with ANV's fast clears in GENERAL
    // layout hangs the GPU there (one game on a UHD 630, Mesa 26.2.7: rcs0 preemption timeout, device lost before the first
    // frame; INTEL_DEBUG=nofc or =noccs, or lean usage off, pass). Fully mutable images get CCS_D, pass-through in GENERAL.
    bool gen9_anv = g_vk.dq.lean_usage_off_default;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:lean_usage");
    bool lean_set = e && *e;
    g_vk.lean_usage = lean_set ? atoi(e) != 0 : igpu && !gen9_anv;
    e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:smaa_stencil");
    g_vk.smaa_stencil = e && *e ? atoi(e) != 0 : igpu;
    e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:frame_clear");
    g_vk.no_frame_clear = e && *e ? atoi(e) == 0 : igpu;   // (-frame_clear: skip the clear)
    // Intel Gen9 / 9.5 (device fact): the sRGB twin in the format list costs the UNORM RGBA8 targets their CCS_E
    // compression (policy.c intel_srgb_no_ccs_e); they are made without it until a view asks for the sRGB format
    e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:srgb_twin_lazy");
    g_vk.srgb_twin_lazy = g_vk.lean_usage && (e && *e ? atoi(e) != 0 : g_vk.dq.intel_srgb_no_ccs_e);
    LOG("[vk] sRGB twin %s (%s)\n", g_vk.srgb_twin_lazy ? "lazy: UNORM RGBA8 images without it until an sRGB view" : "listed",
        e && *e ? "NXGLUE_DEBUG_FEATURE:srgb_twin_lazy" : !g_vk.lean_usage ? "lean usage off" : g_vk.dq.intel_srgb_no_ccs_e ? "Intel Gen9 device fact" : "default");
    LOG("[vk] lean usage %s%s, SMAA stencil %s, per-frame target clears %s (%s GPU)\n", g_vk.lean_usage ? "on" : "off",
        !lean_set && igpu && gen9_anv ? " (Intel Gen9 + Mesa ANV device fact: CCS_E fast clears in GENERAL hang)" : "",
        g_vk.smaa_stencil ? "on" : "off", g_vk.no_frame_clear ? "off" : "on", igpu ? "integrated" : "not an integrated");
    varying_compact_chosen();
}

static bool g_fault_ext;
// After VK_ERROR_DEVICE_LOST: what the driver says faulted (VK_EXT_device_fault), into the log.
void vk_device_fault_report(void) {
    static int once;
    if (once++ || !g_fault_ext) return;
    PFN_vkGetDeviceFaultInfoEXT get = (PFN_vkGetDeviceFaultInfoEXT)vkGetDeviceProcAddr(g_vk.dev, "vkGetDeviceFaultInfoEXT");
    if (!get) return;
    VkDeviceFaultCountsEXT c = VKI(DeviceFaultCountsEXT);
    if (get(g_vk.dev, &c, NULL) != VK_SUCCESS) { LOG("[vk] device fault: no info\n"); return; }
    VkDeviceFaultAddressInfoEXT addr[16];
    VkDeviceFaultVendorInfoEXT vend[16];
    if (c.addressInfoCount > 16) c.addressInfoCount = 16;
    if (c.vendorInfoCount > 16) c.vendorInfoCount = 16;
    c.vendorBinarySize = 0;
    VkDeviceFaultInfoEXT info = VKI(DeviceFaultInfoEXT, .pAddressInfos = addr, .pVendorInfos = vend);
    if (get(g_vk.dev, &c, &info) != VK_SUCCESS && 0) return;
    LOG("[vk] device fault: %s\n", info.description);
    static const char *const kind[] = {"none", "read invalid", "write invalid", "execute invalid", "ip unknown", "ip invalid", "ip valid"};
    for (uint32_t i = 0; i < c.addressInfoCount; i++)
        LOG("[vk]   address %s %#llx (precision %#llx)\n", addr[i].addressType < 7 ? kind[addr[i].addressType] : "?",
            (unsigned long long)addr[i].reportedAddress, (unsigned long long)addr[i].addressPrecision);
    for (uint32_t i = 0; i < c.vendorInfoCount; i++)
        LOG("[vk]   vendor: %s (code %#llx data %#llx)\n", vend[i].description, (unsigned long long)vend[i].vendorFaultCode,
            (unsigned long long)vend[i].vendorFaultData);
}

// Each memory heap: its size, the driver's budget for this process (smaller when other programs hold that memory),
// this process's use and the part LAS Recomp allocated through VMA. Logged at start and when an allocation fails
// (issue #45: out of device memory on a 6 GB GTX 1060 - our own use, or other programs'?).
void vk_log_memory(const char *why) {
    if (!g_vk.vma) return;
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    VmaBudget b[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, b);
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++)
        LOG("[vk] memory (%s) heap %u %s: %llu MB, budget %llu MB, in use %llu MB, ours %llu MB in %u allocations\n", why, i,
            mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? "device-local" : "system",
            (unsigned long long)(mp->memoryHeaps[i].size >> 20), (unsigned long long)(b[i].budget >> 20),
            (unsigned long long)(b[i].usage >> 20), (unsigned long long)(b[i].statistics.allocationBytes >> 20),
            b[i].statistics.allocationCount);
}

// ---- pipeline cache file
#define PCACHE_FILE "cache/vk_pipelines.bin"
#define PCACHE_TAG "cache/vk_pipelines.bin.tag"
static size_t pcache_saved;  // bytes of the last save (or load)
void vk_pipeline_cache_save(void);

// the driver's identity only (pcache_tag.h): a new build of the port keeps the cache
static void pipeline_cache_tag(char *out, size_t n) {
    pcache_tag_fmt(out, n, g_vk.dq.name, g_vk.dq.vendor, g_vk.dq.device, g_vk.props.driverVersion, g_vk.props.pipelineCacheUUID);
}
// NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb: a saved cache (or binaries folder) over it starts a new one; 0: no cap
static long pipeline_cache_cap_mb(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pipeline_cache_max_mb");
    return e && *e ? atol(e) : PCACHE_MAX_MB_DEFAULT;
}

// The early save (exec_prog.c slow_build): a build over a second has the cache saved PCACHE_SOON_MS later (at most
// one early save every PCACHE_SOON_GAP_MS, a big cache is not written over and over), on the saver thread
#define PCACHE_SOON_MS 3000ull
#define PCACHE_SOON_GAP_MS 20000ull
static _Atomic uint64_t pcache_soon_ns;  // when the early save is due (0: none)
static _Atomic uint64_t pcache_last_ns;  // the last save that wrote (0: none yet)
void vk_pipeline_cache_save_soon(void);
void vk_pipeline_cache_save_soon(void) {
    uint64_t now = gfxhost__now_ns(), want = now + PCACHE_SOON_MS * 1000000ull, last = atomic_load(&pcache_last_ns);
    if (last && last + PCACHE_SOON_GAP_MS * 1000000ull > want) want = last + PCACHE_SOON_GAP_MS * 1000000ull;
    uint64_t none = 0;
    atomic_compare_exchange_strong(&pcache_soon_ns, &none, want);  // (one due already: kept)
}

static void *pipeline_cache_saver(void *a) {  // every 3 minutes when it grew, and the early saves
    gfxhost__thread_name("nvnh-plcache");
    (void)a;
    gfxhost__hud_sys_note_lib_thread();
    uint64_t t_periodic = gfxhost__now_ns();
    for (;;) {
        gfxhost__sleep_ms(1000);
        if (rq_stopping()) break;  // (quitting: backend_quit saves it)
        uint64_t now = gfxhost__now_ns(), soon = atomic_load(&pcache_soon_ns);
        if (soon && now >= soon) {
            atomic_store(&pcache_soon_ns, 0);
            static int n;
            if (n++ < 8) LOG("[vk] pipeline cache: early save (a build took over a second)\n");
            vk_pipeline_cache_save();
        }
        if (now - t_periodic < 180000000000ull) continue;
        t_periodic = now;
        vk_pipeline_cache_save();
        gfxhost__ext_services_save();   // (HOST_ABI 44: an outside renderer's pipeline cache)
    }
    return NULL;
}

// ---- pipelines from our own stored binaries (VK_KHR_pipeline_binary, issue #509)
// AMD's Windows driver keeps nothing of its own compile in our VkPipelineCache (vk_pipelines.bin stayed at 395 KB,
// every launch compiled all pipelines again: 44-54 s). Where it's on (pb.on: AMD's drivers by default,
// NXGLUE_DEBUG_FEATURE=pipeline_binary=0 / =1 overrides), each pipeline's binaries are kept in cache/vk_binaries/<its key>.bin
// and the next launch creates it from them. The file name is the driver's key for the pipeline's create info
// (vkGetPipelineKeyKHR: shaders and state); the directory's tag is the GPU, the driver and the driver's global key
// (pcache_tag.h) - another one empties it, as does a folder over NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb. Other drivers: VkPipelineCache only, as before.
#define PBIN_DIR "cache/vk_binaries"
#define PBIN_TAG "cache/vk_binaries.tag"
#define PBIN_MAGIC 0x4250414cu  // "LAPB"
#define PBIN_MAX 8              // binaries per pipeline (one per stage at most here)
#ifdef VK_KHR_pipeline_binary
static struct {
    bool on;
    PFN_vkGetPipelineKeyKHR get_key;
    PFN_vkCreatePipelineBinariesKHR create;
    PFN_vkDestroyPipelineBinaryKHR destroy;
    PFN_vkGetPipelineBinaryDataKHR get_data;
    PFN_vkReleaseCapturedPipelineDataKHR release;
} pb;
static _Atomic int pb_loaded, pb_saved, pb_failed;

static void pb_path(char *out, size_t n, const VkPipelineBinaryKeyKHR *k) {
    char hex[2 * VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR + 1] = "";
    for (uint32_t i = 0; i < k->keySize && i < VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR; i++) snprintf(hex + 2 * i, 3, "%02x", k->key[i]);
    snprintf(out, n, PBIN_DIR "/%s.bin", hex);
}

static void pb_clear_dir(void) {
    DIR *d = opendir(PBIN_DIR);
    if (!d) return;
    struct dirent *e;
    int n = 0;
    char p[600];
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcmp(e->d_name + l - 4, ".bin")) continue;
        snprintf(p, sizeof p, PBIN_DIR "/%s", e->d_name);
        n += remove(p) == 0;
    }
    closedir(d);
    if (n) LOG("[vk] pipeline binaries: removed %d from another build / GPU / driver\n", n);
}

// After the device: the functions, and the directory's tag (with the driver's global key)
static void pb_setup(void) {
#define PB_FN(f, name) (pb.f = (void *)vkGetDeviceProcAddr(g_vk.dev, name))
    if (!PB_FN(get_key, "vkGetPipelineKeyKHR") || !PB_FN(create, "vkCreatePipelineBinariesKHR") ||
        !PB_FN(destroy, "vkDestroyPipelineBinaryKHR") || !PB_FN(get_data, "vkGetPipelineBinaryDataKHR") ||
        !PB_FN(release, "vkReleaseCapturedPipelineDataKHR")) {
        LOG("[vk] pipeline binaries: functions missing; pipeline cache only\n");
        pb.on = false;
        return;
    }
#undef PB_FN
    VkPipelineBinaryKeyKHR gk = VKI(PipelineBinaryKeyKHR);
    if (pb.get_key(g_vk.dev, NULL, &gk) != VK_SUCCESS) {
        LOG("[vk] pipeline binaries: no global key; pipeline cache only\n");
        pb.on = false;
        return;
    }
    char tag[700], base[512], hex[2 * VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR + 1] = "";
    for (uint32_t i = 0; i < gk.keySize && i < VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR; i++) snprintf(hex + 2 * i, 3, "%02x", gk.key[i]);
    pipeline_cache_tag(base, sizeof base);
    snprintf(tag, sizeof tag, "%s, binary key %s", base, hex);
    mkdir("cache", 0755);
    mkdir(PBIN_DIR, 0755);
    if (!shader_cache_tag_ok(PBIN_TAG, tag)) {
        pb_clear_dir();
        shader_cache_tag_write(PBIN_TAG, tag);
        return;
    }
    // (the tag no longer changes with each build: binaries of shaders no build makes any more stay, up to the cap)
    long cap = pipeline_cache_cap_mb();
    DIR *d = cap > 0 ? opendir(PBIN_DIR) : NULL;
    if (!d) return;
    uint64_t total = 0;
    struct dirent *e;
    char p[600];
    struct stat sb;
    while ((e = readdir(d))) {
        snprintf(p, sizeof p, PBIN_DIR "/%s", e->d_name);
        if (e->d_name[0] != '.' && stat(p, &sb) == 0 && S_ISREG(sb.st_mode)) total += (uint64_t)sb.st_size;
    }
    closedir(d);
    if (pcache_over_cap(total, cap)) {
        LOG("[vk] pipeline binaries: %.0f MB, over the cap (%ld MB): starting new ones\n", total / 1048576.0, cap);
        pb_clear_dir();
    }
}

typedef union { VkGraphicsPipelineCreateInfo g; VkComputePipelineCreateInfo c; } AnyPipeCI;
static VkResult pb_create_pipeline(AnyPipeCI *ci, bool compute, VkPipelineCache cache, VkPipeline *out) {
    return compute ? vkCreateComputePipelines(g_vk.dev, cache, 1, &ci->c, NULL, out)
                   : vkCreateGraphicsPipelines(g_vk.dev, cache, 1, &ci->g, NULL, out);
}

// The stored binaries for key k as handles (false: none, or unusable)
static bool pb_load(const VkPipelineBinaryKeyKHR *k, VkPipelineBinaryKHR *bins, uint32_t *nbins) {
    char path[600];
    pb_path(path, sizeof path, k);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = sz > 16 ? malloc((size_t)sz) : NULL;
    bool ok = buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz;
    fclose(f);
    // u32 magic, u32 key size, key, u32 count; per binary: u32 key size, key, u64 data size, data
    size_t at = 0, end = ok ? (size_t)sz : 0;
#define PB_TAKE(dst, n) (at + (n) <= end ? (memcpy((dst), buf + at, (n)), at += (n), true) : false)
    uint32_t magic = 0, ks = 0, n = 0;
    uint8_t key[VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR];
    ok = ok && PB_TAKE(&magic, 4) && magic == PBIN_MAGIC && PB_TAKE(&ks, 4) && ks == k->keySize &&
         ks <= sizeof key && PB_TAKE(key, ks) && !memcmp(key, k->key, ks) && PB_TAKE(&n, 4) && n && n <= PBIN_MAX;
    VkPipelineBinaryKeyKHR keys[PBIN_MAX];
    VkPipelineBinaryDataKHR data[PBIN_MAX];
    for (uint32_t i = 0; ok && i < n; i++) {
        keys[i] = VKI(PipelineBinaryKeyKHR);
        uint64_t ds = 0;
        ok = PB_TAKE(&keys[i].keySize, 4) && keys[i].keySize <= VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR &&
             PB_TAKE(keys[i].key, keys[i].keySize) && PB_TAKE(&ds, 8) && ds && ds <= end - at;
        if (ok) data[i] = (VkPipelineBinaryDataKHR){(size_t)ds, buf + at}, at += (size_t)ds;
    }
#undef PB_TAKE
    if (ok) {
        VkPipelineBinaryKeysAndDataKHR kd = {.binaryCount = n, .pPipelineBinaryKeys = keys, .pPipelineBinaryData = data};
        VkPipelineBinaryCreateInfoKHR ci = VKI(PipelineBinaryCreateInfoKHR, .pKeysAndDataInfo = &kd);
        VkPipelineBinaryHandlesInfoKHR h = VKI(PipelineBinaryHandlesInfoKHR,
                                            .pipelineBinaryCount = n, .pPipelineBinaries = bins);
        ok = pb.create(g_vk.dev, &ci, NULL, &h) == VK_SUCCESS;
        *nbins = n;
    }
    free(buf);
    if (!ok) remove(path);  // (damaged, or refused by the driver: captured again)
    return ok;
}

// A pipeline created with CAPTURE_DATA: its binaries into the file for key k, then the captured data released
static void pb_capture(VkPipeline p, const VkPipelineBinaryKeyKHR *k) {
    VkPipelineBinaryCreateInfoKHR ci = VKI(PipelineBinaryCreateInfoKHR, .pipeline = p);
    VkPipelineBinaryHandlesInfoKHR h = VKI(PipelineBinaryHandlesInfoKHR);
    VkPipelineBinaryKHR bins[PBIN_MAX];
    uint32_t n = 0;
    bool ok = pb.create(g_vk.dev, &ci, NULL, &h) == VK_SUCCESS && h.pipelineBinaryCount && h.pipelineBinaryCount <= PBIN_MAX;
    if (ok) {
        h.pPipelineBinaries = bins;
        ok = pb.create(g_vk.dev, &ci, NULL, &h) == VK_SUCCESS;
        n = ok ? h.pipelineBinaryCount : 0;
    }
    size_t total = 12 + k->keySize, cap = 0;
    uint8_t *buf = NULL;
    for (uint32_t i = 0; ok && i < n; i++) {
        VkPipelineBinaryDataInfoKHR di = VKI(PipelineBinaryDataInfoKHR, .pipelineBinary = bins[i]);
        VkPipelineBinaryKeyKHR bk = VKI(PipelineBinaryKeyKHR);
        size_t ds = 0;
        ok = pb.get_data(g_vk.dev, &di, &bk, &ds, NULL) == VK_SUCCESS && ds;
        if (!ok) break;
        size_t need = total + 12 + bk.keySize + ds;
        if (need > cap) {
            cap = need * 2;
            uint8_t *nb = realloc(buf, cap);
            if (!nb) { ok = false; break; }
            buf = nb;
        }
        uint8_t *w = buf + total;
        uint64_t ds64 = ds;
        memcpy(w, &bk.keySize, 4);
        memcpy(w + 4, bk.key, bk.keySize);
        memcpy(w + 4 + bk.keySize, &ds64, 8);
        ok = pb.get_data(g_vk.dev, &di, &bk, &ds, w + 12 + bk.keySize) == VK_SUCCESS && ds == ds64;
        total = need;
    }
    if (ok && n && buf) {
        uint32_t magic = PBIN_MAGIC;
        memcpy(buf, &magic, 4);
        memcpy(buf + 4, &k->keySize, 4);
        memcpy(buf + 8, k->key, k->keySize);
        memcpy(buf + 8 + k->keySize, &n, 4);
        char path[600];
        pb_path(path, sizeof path, k);
        if (shader_cache_write(path, buf, total)) atomic_fetch_add(&pb_saved, 1);
    } else if (atomic_fetch_add(&pb_failed, 1) < 5) LOG("[vk] pipeline binaries: capture failed (%u binaries)\n", n);
    free(buf);
    for (uint32_t i = 0; i < n; i++) pb.destroy(g_vk.dev, bins[i], NULL);
    VkReleaseCapturedPipelineDataInfoKHR ri = VKI(ReleaseCapturedPipelineDataInfoKHR, .pipeline = p);
    pb.release(g_vk.dev, &ri, NULL);
}

static VkResult pb_make(const void *info, bool compute, VkPipeline *out) {
    AnyPipeCI ci;
    if (compute) ci.c = *(const VkComputePipelineCreateInfo *)info;
    else ci.g = *(const VkGraphicsPipelineCreateInfo *)info;
    const void **pn = compute ? &ci.c.pNext : &ci.g.pNext;
    VkPipelineCreateFlags flags = compute ? ci.c.flags : ci.g.flags;
    const void *next = *pn;
    VkPipelineCreateInfoKHR ki = VKI(PipelineCreateInfoKHR, .pNext = (void *)info);
    VkPipelineBinaryKeyKHR k = VKI(PipelineBinaryKeyKHR);
    if (pb.get_key(g_vk.dev, &ki, &k) != VK_SUCCESS || !k.keySize) return pb_create_pipeline(&ci, compute, g_vk.pcache, out);
    VkPipelineBinaryKHR bins[PBIN_MAX];
    uint32_t n = 0;
    if (pb_load(&k, bins, &n)) {  // (a pipeline from binaries is created without a pipeline cache)
        VkPipelineBinaryInfoKHR bi = VKI(PipelineBinaryInfoKHR, .pNext = next,
                                      .binaryCount = n, .pPipelineBinaries = bins);
        *pn = &bi;
        VkResult r = pb_create_pipeline(&ci, compute, VK_NULL_HANDLE, out);
        for (uint32_t i = 0; i < n; i++) pb.destroy(g_vk.dev, bins[i], NULL);
        if (r == VK_SUCCESS) { atomic_fetch_add(&pb_loaded, 1); return r; }
        if (atomic_fetch_add(&pb_failed, 1) < 5) LOG("[vk] pipeline binaries: creating from stored ones failed (%d); compiling\n", r);
        char path[600];
        pb_path(path, sizeof path, &k);
        remove(path);
    }
    VkPipelineCreateFlags2CreateInfoKHR fl = VKI(PipelineCreateFlags2CreateInfoKHR, .pNext = next,
                                              .flags = (VkPipelineCreateFlags2KHR)flags | VK_PIPELINE_CREATE_2_CAPTURE_DATA_BIT_KHR);
    *pn = &fl;
    VkResult r = pb_create_pipeline(&ci, compute, VK_NULL_HANDLE, out);
    if (r == VK_SUCCESS) pb_capture(*out, &k);
    else {  // (as before)
        *pn = next;
        r = pb_create_pipeline(&ci, compute, g_vk.pcache, out);
    }
    return r;
}

static void pb_log(void) {  // (vk_pipeline_cache_save: under its lock)
    static int last[3] = {-1, -1, -1};
    int l = atomic_load(&pb_loaded), s = atomic_load(&pb_saved), f = atomic_load(&pb_failed);
    if (!pb.on || (l == last[0] && s == last[1] && f == last[2])) return;
    last[0] = l, last[1] = s, last[2] = f;
    LOG("[vk] pipeline binaries: %d pipelines from stored binaries, %d compiled and stored, %d failed\n", l, s, f);
}
#endif

bool g_shader_stats;
__thread char g_stats_label[128];  // (the caller's: which shaders the pipeline is made of)
static void log_pipeline_stats(VkPipeline p) {
    PFN_vkGetPipelineExecutablePropertiesKHR props = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetPipelineExecutablePropertiesKHR");
    PFN_vkGetPipelineExecutableStatisticsKHR stats = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetPipelineExecutableStatisticsKHR");
    if (!props || !stats) return;
    VkPipelineInfoKHR pi = VKI(PipelineInfoKHR, .pipeline = p);
    VkPipelineExecutablePropertiesKHR ep[8];
    uint32_t ne = 8;
    for (uint32_t i = 0; i < ne; i++) ep[i] = VKI(PipelineExecutablePropertiesKHR);
    if (props(g_vk.dev, &pi, &ne, ep) < 0) return;
    for (uint32_t e = 0; e < ne; e++) {
        VkPipelineExecutableInfoKHR ei = VKI(PipelineExecutableInfoKHR, .pipeline = p, .executableIndex = e);
        VkPipelineExecutableStatisticKHR st[32];
        uint32_t ns = 32;
        for (uint32_t i = 0; i < ns; i++) st[i] = VKI(PipelineExecutableStatisticKHR);
        if (stats(g_vk.dev, &ei, &ns, st) < 0) continue;
        char line[1024];
        int l = snprintf(line, sizeof line, "[stats] %s | %s:", g_stats_label, ep[e].name);
        for (uint32_t i = 0; i < ns && l < (int)sizeof line - 48; i++) {
            switch (st[i].format) {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: l += snprintf(line + l, sizeof line - l, " %s=%u", st[i].name, st[i].value.b32); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: l += snprintf(line + l, sizeof line - l, " %s=%lld", st[i].name, (long long)st[i].value.i64); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: l += snprintf(line + l, sizeof line - l, " %s=%llu", st[i].name, (unsigned long long)st[i].value.u64); break;
            default: l += snprintf(line + l, sizeof line - l, " %s=%.3f", st[i].name, st[i].value.f64);
            }
        }
        LOG("%s\n", line);
    }
}

VkResult vk_create_graphics_pipeline(const VkGraphicsPipelineCreateInfo *ci, VkPipeline *out) {
    if (g_shader_stats) {
        VkGraphicsPipelineCreateInfo c = *ci;
        c.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        VkResult r = vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &c, NULL, out);
        if (r == VK_SUCCESS) log_pipeline_stats(*out);
        return r;
    }
#ifdef VK_KHR_pipeline_binary
    if (pb.on) return pb_make(ci, false, out);
#endif
    return vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, ci, NULL, out);
}

VkResult vk_fs_pipeline(const VkFsPipe *p, VkPipeline *out) {
    VkPipelineShaderStageCreateInfo stages[2] = {
        VKI(PipelineShaderStageCreateInfo, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = p->vs, .pName = "main"),
        VKI(PipelineShaderStageCreateInfo, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = p->fs, .pName = "main")};
    VkPipelineVertexInputStateCreateInfo vi = VKI(PipelineVertexInputStateCreateInfo);
    VkPipelineInputAssemblyStateCreateInfo ia = VKI(PipelineInputAssemblyStateCreateInfo,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    VkPipelineViewportStateCreateInfo vs = VKI(PipelineViewportStateCreateInfo, .viewportCount = 1, .scissorCount = 1);
    VkPipelineRasterizationStateCreateInfo rs = VKI(PipelineRasterizationStateCreateInfo,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1);
    VkPipelineMultisampleStateCreateInfo ms = VKI(PipelineMultisampleStateCreateInfo,
                                               .rasterizationSamples = p->samples ? p->samples : VK_SAMPLE_COUNT_1_BIT);
    VkPipelineDepthStencilStateCreateInfo ds0 = VKI(PipelineDepthStencilStateCreateInfo);
    VkPipelineColorBlendStateCreateInfo cb = VKI(PipelineColorBlendStateCreateInfo, .attachmentCount = p->ncolor,
                                              .pAttachments = p->cba);
    static const VkDynamicState vp_sc[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkDynamicState *d = p->dyn ? p->dyn : vp_sc;
    uint32_t nd = p->dyn ? p->ndyn : 2;
    VkDynamicState dyn[32];
    if (nd >= sizeof dyn / sizeof dyn[0]) return VK_ERROR_INITIALIZATION_FAILED;
    memcpy(dyn, d, nd * sizeof *d);
    if (p->vids) dyn[nd++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    VkPipelineDynamicStateCreateInfo dy = VKI(PipelineDynamicStateCreateInfo, .dynamicStateCount = nd, .pDynamicStates = dyn);
    VkFormat fmt = p->fmt;
    VkPipelineRenderingCreateInfo ri1 = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt);
    VkGraphicsPipelineCreateInfo pi = VKI(GraphicsPipelineCreateInfo, .pNext = p->ri ? p->ri : &ri1, .stageCount = 2,
                                       .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = p->ds ? p->ds : &ds0,
                                       .pColorBlendState = &cb, .pDynamicState = &dy, .layout = p->layout);
    return vkCreateGraphicsPipelines(p->dev, p->pcache, 1, &pi, NULL, out);
}

// (exec_pipe.c gpl_build) pipelines come from stored binaries (VK_KHR_pipeline_binary), not the pipeline cache
bool vk_pipeline_binary_on(void) {
#ifdef VK_KHR_pipeline_binary
    return pb.on;
#else
    return false;
#endif
}

VkResult vk_create_compute_pipeline(const VkComputePipelineCreateInfo *ci, VkPipeline *out) {
    if (g_shader_stats) {
        VkComputePipelineCreateInfo c = *ci;
        c.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        VkResult r = vkCreateComputePipelines(g_vk.dev, VK_NULL_HANDLE, 1, &c, NULL, out);
        if (r == VK_SUCCESS) log_pipeline_stats(*out);
        return r;
    }
#ifdef VK_KHR_pipeline_binary
    if (pb.on) return pb_make(ci, true, out);
#endif
    return vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, ci, NULL, out);
}

static void adopt_device(const GfxhostVkDev *d, bool persist);
static void create_device(void) {
    // the extension and feature logic is shared with the headless create (src/device/vk_setup.c); the knobs it
    // reads come from the settings here, as before
    const char *stats = gfxhost__getenv("NXGLUE_DEBUG_LOG:shader_stats"), *gplp = gfxhost__getenv("NXGLUE_DEBUG_TEST:gpl_probe");
    const char *gple = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gpl");  // (the extension for the probe or for gpl_build; adopt_device splits them)
    vk_fsr3_gpu();   // (CONTRACTS §1.38: whether the row's FSR 3.1 values are offered; before gfxhost__temporal_wanted below)
    GfxhostVkDev d = {.phys = g_vk.phys, .qfam = g_vk.qfam, .props = &g_vk.props, .swapchain = true,
                    .no_host_import = gfxhost__env_on("NXGLUE_DEBUG_TEST:no_host_import", 0),
                    .shader_stats = stats && atoi(stats), .gpl_probe = (gplp && atoi(gplp)) || (gple && atoi(gple) > 0),
                    .pipeline_binary = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:pipeline_binary"),
                    .dyn_vertex = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:dyn_vertex"), .force = vk_force(), .info = &g_vk.dq,
                    .pool_textures = gfxhost__getenv("GFXHOST_POOL_TEXTURES") && atoi(gfxhost__getenv("GFXHOST_POOL_TEXTURES")) != 0,
                    .pool_uab_req = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:pool_uab") ? atoi(gfxhost__getenv("NXGLUE_DEBUG_FEATURE:pool_uab")) != 0 : -1,
                    .lazy_heap = lazy_heap_predicted, .log = vk_log_line, .hdr_metadata = true,
                    .temporal = gfxhost__temporal_wanted(),   // (CONTRACTS §1.38: off unless on for the run)
                    .f16_easu = gfxhost__easu_fp16_want(gfxhost__getenv("NXGLUE_DEBUG_FEATURE:easu_fp16"), &g_vk.dq),
                    .ray_tracing = rt_wanted(),   // (NXGLUE_RT, exec_rt.c: off unless on for the run)
                    .wants = gfxhost__ext_wants()};   // (HOST_ABI 38: an outside renderer's extra extensions / features; NULL: none)
    VkResult dr = gfxhost__vk_create_device(&d);
    rt_device_made(d.ray_tracing);
    gfxhost__ext_wants_granted(d.wants_granted);
    if (dr == VK_SUCCESS && d.hdr_metadata) hdr_set_meta = (PFN_vkSetHdrMetadataEXT)vkGetDeviceProcAddr(d.dev, "vkSetHdrMetadataEXT");
    g_fault_ext = d.fault_ext;
    if (dr != VK_SUCCESS) {
        if (dr == VK_ERROR_DEVICE_LOST) vk_device_fault_report();
        FATAL("%s failed: %d (%s:%d)\n", "vkCreateDevice(g_vk.phys, &di, NULL, &g_vk.dev)", dr, __FILE__, __LINE__);
    }
    adopt_device(&d, true);
}

// The device acceptance (the M1b form): d was filled by gfxhost__vk_create_device (the B2
// create runs the same src/device/vk_setup.c, so its feature bits are the ones create_device would have had),
// inst is the VkInstance it was made on. Sets g_vk from them with no surface and no swapchain, then sets up what
// the core keeps on the device. The pipeline cache is the owner's (pcache: loaded from and merge-saved into the
// owner's per-game file, H7 D32) or, with none, an empty one; the core never saves it: no pipeline-binary store,
// no saver thread. Then the core's device-level init, as gfxhost__core_window_open does after its device (vk_exec_init,
// vk_shaders_init), and backend_init may go on.
// (r24) the version the core uses its device at (gfxhost_vk_api_version, the ImGui glue); 0: no device yet
uint32_t gfxhost__core_vk_api_version(void) { return g_vk.dev ? g_vk.api_eff : 0; }
// (be.h, backend split stage 3) the device caps in neutral terms; filled by adopt_device, all 0 before
const BeCaps *be_caps(void) { return &g_vk.caps; }

static VkPipelineCache owner_pcache;
void gfxhost__core_vk_adopt(VkInstance inst, const GfxhostVkDev *d, uint32_t ts_bits, VkPipelineCache pcache) {
    owner_pcache = pcache;
    g_vk.inst = inst, g_vk.surface = VK_NULL_HANDLE;
    g_vk.phys = d->phys, g_vk.props = *d->props, g_vk.qfam = d->qfam, g_vk.ts_bits = ts_bits;
    g_vk.dq = *d->info;
    device_chosen();
    adopt_device(d, false);
    vk_exec_init();
    vk_shaders_init();
    atomic_store(&ui_ready, true);  // (backend_init: the device exists)
}

// The core's state on a device that exists (made by create_device or adopted). persist: the pipeline cache is
// cache/vk_pipelines.bin, loaded here and saved by vk_pipeline_cache_save (and every few minutes), with the
// pipeline-binary store where it is on; else it starts empty and is never written.
static bool pcache_persist;
static void adopt_device(const GfxhostVkDev *dp, bool persist) {
    const GfxhostVkDev d = *dp;
    g_fault_ext = d.fault_ext;
    pcache_persist = persist;
    g_vk.dev = d.dev, g_vk.queue = d.queue;
    g_vk.custom_border = d.custom_border, g_vk.divisor = d.divisor, g_vk.host_import = d.host_import;
    g_vk.dmabuf = d.dmabuf, g_vk.vids = d.vids, g_vk.set_vertex_input = d.set_vertex_input;
    g_vk.vid_modifier = d.vid_modifier, g_vk.vid_sem_fd = d.vid_sem_fd, g_vk.vid_foreign = d.vid_foreign, g_vk.vid_drm = d.vid_drm;
    g_vk.vid_render = d.vid_render, g_vk.vid_render_major = d.vid_render_major, g_vk.vid_render_minor = d.vid_render_minor;
    gfxhost__be_caps_vk(&d, &g_vk.caps);  // (backend split stage 3: the neutral caps, be_caps(); no reader yet)
    vk_temporal_device(d.temporal);   // (exec_present.c, CONTRACTS §1.38: whether the temporal upscaler runs)
    g_vk.easu_f16 = d.f16_easu;   // (NXGLUE_DEBUG_FEATURE=easu_fp16: the input upscale's EASU / RCAS in half precision)
    LOG("[vk] EASU fp16 (input upscale): %s\n", d.f16_easu ? "on" : "off");
    {
        char node[40] = "unknown";
        if (d.vid_render) snprintf(node, sizeof node, "%lld:%lld", (long long)d.vid_render_major, (long long)d.vid_render_minor);
        LOG("[vk] video import: %s (dma-buf memory %s, drm format modifiers %s, sync_file semaphores %s, foreign queue %s, "
            "render node %s)\n", d.dmabuf && d.vid_modifier ? "on" : "off", d.dmabuf ? "yes" : "no", d.vid_modifier ? "yes" : "no",
            d.vid_sem_fd ? "yes" : "no", d.vid_foreign ? "yes" : "no (external)", node);
    }
    {   // the library extension serves the probe, gpl_build, or both: each only when its own variable asks
        const char *gplp = gfxhost__getenv("NXGLUE_DEBUG_TEST:gpl_probe"), *gple = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gpl");
        int gm = gple ? atoi(gple) : 0;
        g_vk.gpl_probe = d.gpl_probe_on && gplp && atoi(gplp);
        g_vk.gpl = d.gpl_probe_on && gm >= 1 && gm <= 3 ? (uint8_t)gm : 0;
        g_vk.gpl_cc = d.cache_control;
        if (gm && !g_vk.gpl) LOG("[gpl] NXGLUE_DEBUG_FEATURE=gpl=%s: off (%s)\n", gple, d.gpl_probe_on ? "value not 1, 2 or 3" : "no graphics pipeline library");
    }
    g_vk.map_placed = d.map_placed, g_vk.unmap_reserve = d.unmap_reserve;
    g_vk.pool_on = d.pool_on, g_vk.pool_uab = d.pool_uab;
    g_vk.xfb = d.xfb, g_vk.xfb_buffers = d.xfb_buffers, g_vk.xfb_bind = d.xfb_bind, g_vk.xfb_begin = d.xfb_begin, g_vk.xfb_end = d.xfb_end;
    g_vk.ssbo_chunks = d.ssbo_chunks, g_vk.lazy_heap = d.lazy_heap_on, g_vk.heap_probe = d.heap_probe, g_vk.bda = d.bda;
    g_vk.api_eff = d.api_eff, g_vk.khr13 = d.khr13, g_vk.fn = d.fn;   // (r24: the path and its entry points)
    g_vk.khr12 = d.khr12, g_vk.terminate = d.terminate, g_vk.maint4 = d.maint4, g_vk.spirv = d.spirv;   // (r48)
    g_vk.creation_feedback = d.creation_feedback, g_vk.format_props3 = d.format_props3;
#ifdef VK_KHR_pipeline_binary
    pb.on = d.pb_on;
#endif
    if (d.shader_stats_on) g_shader_stats = true;
    bool budget = d.budget_ext;
    // command buffers released before each begin (record.c begin_cb_run) by default on Arm's own driver: the implicit
    // reset of vkBeginCommandBuffer keeps the memory vkCmdBeginRendering allocates (64 KB blocks of host memory), so
    // the process grew by ~490 MB an hour, until it ran out of memory (libmali g29p1 on RK3588; PanVK and Turnip don't).
    // (LAS Recomp decides it in create_device; here the default is a device fact, GfxhostDevInfo.cb_release_default)
    const char *cbr = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:cb_release");
    g_vk.cb_release = cbr ? atoi(cbr) != 0 : g_vk.dq.cb_release_default;
    if (g_vk.cb_release) LOG("[vk] command buffers release their memory at each begin%s\n", cbr ? " (NXGLUE_DEBUG_FEATURE=cb_release)" : ": Arm's driver");

    {   // NXGLUE_DEBUG_FEATURE=cb_rows: the env value, else 2 on Turnip (GfxhostDevInfo.cb_rows_default), else 0 (translate.c reads the env itself)
        extern int gfxhost__mx_cb_rows_default;
        const char *crw = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:cb_rows");
        gfxhost__mx_cb_rows_default = g_vk.dq.cb_rows_default ? 2 : 0;
        LOG("[vk] constant-buffer rows: mode %d (%s)\n", crw ? atoi(crw) : gfxhost__mx_cb_rows_default,
            crw ? "NXGLUE_DEBUG_FEATURE=cb_rows set" : g_vk.dq.cb_rows_default ? "default on Turnip" : "default off");
    }
    VmaAllocatorCreateInfo ai = {.physicalDevice = g_vk.phys, .device = g_vk.dev, .instance = g_vk.inst,
                                 .vulkanApiVersion = g_vk.api_eff,   // (r48: 1.1 .. 1.3, the version the device is used at)
                                 .flags = budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0};
    extern const VmaDeviceMemoryCallbacks gfxhost__memtrace_vma_cb;
    ai.pDeviceMemoryCallbacks = &gfxhost__memtrace_vma_cb;  // (memtrace.c: the big allocations, for its trace)
    VK_CHECK(vmaCreateAllocator(&ai, &g_vk.vma));
    vk_log_memory("start");
    gfxhost__memtrace_start();
    gfxhost__cbstat_start();   // (before the pools: the main pool takes its counting allocator)

    VkSemaphoreTypeCreateInfo st = VKI(SemaphoreTypeCreateInfo,
                                    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE, .initialValue = 0);
    VkSemaphoreCreateInfo si = VKI(SemaphoreCreateInfo, .pNext = &st);
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &g_vk.timeline));
    VkCommandPoolCreateInfo pi = VKI(CommandPoolCreateInfo,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qfam);
    VK_CHECK(vkCreateCommandPool(g_vk.dev, &pi, gfxhost__cbstat_alloc(), &g_vk.pool));
    gfxhost__cbstat_add(GFXHOST__CBS_POOLS, 1);

    // pipeline cache: cache/vk_pipelines.bin (written by vk_pipeline_cache_save), used only with its tag
    // (vk_pipelines.bin.tag: the GPU and its driver, pcache_tag.h - another one starts it empty) and under the cap
    char tag[512];
    pipeline_cache_tag(tag, sizeof tag);
    size_t sz = 0;
    void *data = NULL;
    // NXGLUE_DEBUG_FEATURE=pipeline_cache=0 (test): start with an empty one, saved over the old as usual. The Android emulator's
    // gfxstream hangs in vkCreatePipelineCache given a large one (~300 MB after a session). (Only the persisted cache:
    // an adopted device's starts empty anyway.)
    const char *pce = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:pipeline_cache");
    bool pc_load = persist && !(pce && !atoi(pce));
    FILE *fp = pc_load && shader_cache_tag_ok(PCACHE_TAG, tag) ? fopen(PCACHE_FILE, "rb") : NULL;
    struct stat pst;
    long pcap = pipeline_cache_cap_mb();
    if (fp && fstat(fileno(fp), &pst) == 0 && pcache_over_cap((uint64_t)pst.st_size, pcap)) {
        LOG("[vk] pipeline cache: %.0f MB, over the cap (NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb %ld): starting a new one\n",
            pst.st_size / 1048576.0, pcap);
        fclose(fp);
        fp = NULL;
    } else if (persist && !pc_load) LOG("[vk] pipeline cache: starting empty (NXGLUE_DEBUG_FEATURE=pipeline_cache=0)\n");
    else if (!fp && persist && !access(PCACHE_FILE, F_OK)) LOG("[vk] pipeline cache from another build / GPU / driver: starting a new one\n");
    if (fp) {
        fseek(fp, 0, SEEK_END);
        sz = (size_t)ftell(fp);
        fseek(fp, 0, SEEK_SET);
        data = malloc(sz);
        if (fread(data, 1, sz, fp) != sz) sz = 0;
        fclose(fp);
    }
    VkPipelineCacheCreateInfo pc = VKI(PipelineCacheCreateInfo, .initialDataSize = sz,
                                    .pInitialData = data);
    if (!persist && owner_pcache) g_vk.pcache = owner_pcache;  // (an owner's cache, D32: its file is the owner's)
    else if (vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache) != VK_SUCCESS) {
        pc.initialDataSize = 0;
        VK_CHECK(vkCreatePipelineCache(g_vk.dev, &pc, NULL, &g_vk.pcache));
    }
    free(data);
    if (pc.initialDataSize) LOG("[vk] pipeline cache: loaded %zu bytes\n", pc.initialDataSize);
    pcache_saved = pc.initialDataSize;
    if (!persist) {
#ifdef VK_KHR_pipeline_binary
        pb.on = false;  // (its store is files under cache/)
#endif
        return;
    }
#ifdef VK_KHR_pipeline_binary
    if (pb.on) pb_setup();
#endif
    if (gfxhost__core_owned) return;  // (an owner keeps the file itself: no saver thread; backend_quit still saves)
    pthread_t t;  // (kept every few minutes while it grows, not only at a clean exit)
    pthread_create(&t, NULL, pipeline_cache_saver, NULL);
    pthread_detach(t);
}

// (shader_prep.c's prepared state, through exec.c) the tag of the cache this device keeps; its size now
bool vk_pipeline_cache_tag_text(char *out, size_t n);
bool vk_pipeline_cache_tag_text(char *out, size_t n) {
    if (!g_vk.dev) return false;
    pipeline_cache_tag(out, n);
    return true;
}
uint64_t vk_pipeline_cache_bytes(void);
uint64_t vk_pipeline_cache_bytes(void) {
    size_t sz = 0;
    if (!g_vk.dev || !g_vk.pcache || vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, NULL) != VK_SUCCESS) return 0;
    return sz;
}

// Saved atomically (temp file + rename: a crash mid-write leaves the previous one), with its tag; one save at a time
void vk_pipeline_cache_save(void) {
    if (!pcache_persist) return;  // (an adopted device: no file)
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    size_t sz = 0;
    if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, NULL) == VK_SUCCESS && sz && sz != pcache_saved) {
        void *data = malloc(sz);
        if (vkGetPipelineCacheData(g_vk.dev, g_vk.pcache, &sz, data) == VK_SUCCESS && shader_cache_write(PCACHE_FILE, data, sz)) {
            char tag[512];
            pipeline_cache_tag(tag, sizeof tag);
            if (!shader_cache_tag_ok(PCACHE_TAG, tag)) shader_cache_tag_write(PCACHE_TAG, tag);
            pcache_saved = sz;
            atomic_store(&pcache_last_ns, gfxhost__now_ns());
            extern void renderer_pipe_hits(uint64_t *pipes, uint64_t *hits, uint64_t *hits_fb);
            uint64_t np, nh, nf;
            renderer_pipe_hits(&np, &nh, &nf);
            LOG("[vk] pipeline cache: saved %zu bytes (pipelines %llu, cache hits %llu = %.0f%%, feedback bit %llu)\n", sz,
                (unsigned long long)np, (unsigned long long)nh, np ? 100.0 * (double)nh / (double)np : 0.0, (unsigned long long)nf);
        }
        free(data);
    }
#ifdef VK_KHR_pipeline_binary
    pb_log();
#endif
    pthread_mutex_unlock(&lock);
}

// ================================================================== swapchain
static bool sc_interp;  // (the swapchain was made for Frame Generation: FIFO; the menu's toggle makes a new one)
static int sc_want_seen = -2;   // (gfxhost__present_want when the swapchain was made: a change makes a new one)
static uint32_t sc_offered;     // (bit n: the surface offers present mode n, from the last swapchain's query)
static int sc_mode = -1;        // (the swapchain's present mode now)
static bool sc_env_fixed;       // (NXGLUE_PRESENT is set: the menu's Vsync row does not change the mode)

// The wish -> the mode used: an offered explicit mode; else Auto (menu.c gfxhost__present_resolve: MAILBOX,
// FIFO_RELAXED, FIFO, minus the known-bad modes of src/device/policy.c, then MAILBOX / IMMEDIATE)
static uint32_t sc_bad;          // (the modes Auto skips on this system)
static const char *sc_bad_why;
static bool sc_bad_read;
static int present_fallback(int want, uint32_t offered) {
    if (!sc_bad_read) {
        sc_bad_read = true;
        sc_bad = gfxhost__dev_present_bad(g_vk.dq.devclass, NULL, &sc_bad_why);
        gfxhost__present_bad = sc_bad;
        if (sc_bad) LOG("[vk] present modes Auto skips here: %s%s%s (%s)\n", (sc_bad >> 2) & 1u ? "fifo " : "",
                        (sc_bad >> 3) & 1u ? "fifo_relaxed " : "", (sc_bad & 3u) ? "others" : "", sc_bad_why);
    }
    return gfxhost__present_resolve(want, offered, sc_bad);
}

// The wish (and where it came from) before the surface's list: NXGLUE_PRESENT wins; else Frame Generation's FIFO
// (its in-betweens are presented one refresh apart before the frame's image: FIFO / FIFO_RELAXED queue them, mailbox or
// immediate would replace them unseen); else the menu's Vsync row (the port's saved choice once it binds the row);
// else Auto (MAILBOX first - with FIFO a throttled / captured compositor paces the game's fence waits,
// 4-21 fps on a busy one - then FIFO_RELAXED, FIFO).
static int present_wish(const char **from) {
    if (__builtin_expect(gfxhost__bench_unlock(), 0)) {   // (NXGLUE_BENCH=uncap: before NXGLUE_PRESENT, the row and frame generation)
        static bool said;
        if (!said)
            said = true, LOG("[bench] NXGLUE_BENCH=uncap: BENCH ONLY, the game runs FASTER THAN REAL "
                             "TIME: no frame pacing (fps_target and its present cap, the FIXED pacer), no 2 ms floor, present immediate "
                             "(else mailbox); game clocks untouched\n");
        *from = "NXGLUE_BENCH";
        sc_env_fixed = true;   // (the Vsync row does not decide the mode: present_changed)
        return VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    const char *e = gfxhost__getenv("NXGLUE_PRESENT");
    int env = gfxhost__present_parse(e);
    static bool warned;
    if (e && *e && env < 0 && !warned)
        warned = true, LOG("[vk] NXGLUE_PRESENT=%s is not fifo, fifo_relaxed, mailbox or immediate (on, adaptive, fast, off): "
                           "not used\n", e);
    sc_env_fixed = env >= 0;
    sc_interp = gfxhost__fg_needs_fifo();
    sc_want_seen = gfxhost__present_want;
    if (env >= 0) { *from = "NXGLUE_PRESENT"; return env; }
    int menu = sc_want_seen;
    if (sc_interp) {
        *from = "frame generation";
        return menu == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? menu : VK_PRESENT_MODE_FIFO_KHR;
    }
    if (menu >= 0 && menu <= 4) { *from = menu == GFXHOST_VSYNC_AUTO ? "the Vsync row: Auto" : "the Vsync row"; return menu; }
    *from = "the default: Auto";
    return GFXHOST_VSYNC_AUTO;
}

static VkPresentModeKHR present_mode(void) {
    const char *from = "";
    int want = present_wish(&from);
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, NULL);
    VkPresentModeKHR m[16];
    if (n > 16) n = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &n, m);
    uint32_t offered = 0;
    for (uint32_t i = 0; i < n; i++) if ((uint32_t)m[i] < 32) offered |= 1u << m[i];
    if (!offered) offered = 1u << VK_PRESENT_MODE_FIFO_KHR;   // (a driver that lists nothing: FIFO is required)
    int use = present_fallback(want, offered);
    char list[96] = "";
    for (int k = 0; k < 4; k++)
        if ((offered >> k) & 1u) snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", *list ? " " : "", gfxhost__present_name(k));
    if (offered != sc_offered || use != sc_mode || use != want)
        LOG("[vk] present mode %s (%s: wanted %s%s; the surface offers: %s)\n", gfxhost__present_name(use), from,
            gfxhost__present_name(want), want == GFXHOST_VSYNC_AUTO || use == want ? "" : ", not offered", list);
    if (want == GFXHOST_VSYNC_AUTO && (offered & sc_bad))
        LOG("[vk] Auto skipped %s: %s\n", (offered & sc_bad & (1u << 2)) ? "fifo" : "fifo_relaxed", sc_bad_why);
    if (want >= 0 && want < 4 && use == want && ((sc_bad >> want) & 1u))
        LOG("[vk] present mode %s chosen explicitly although known bad here: %s\n", gfxhost__present_name(use), sc_bad_why);
    sc_offered = offered;
    gfxhost__present_offered = offered;
    if (__builtin_expect(gfxhost__bench_unlock(), 0)) {   // (the A/B scripts' proof line, CONTRACTS §1.22; each swapchain)
        const char *b = gfxhost__getenv("NXGLUE_BENCH");   // (sys-host's vsync timer rate, as sys-host reads it; its own line is the proof)
        int hz = b && b[5] == ':' ? (!strcmp(b + 6, "immediate") ? 0 : atoi(b + 6)) : 1000;
        char vs[48];
        if (hz > 0) snprintf(vs, sizeof vs, "sys-host-fixed-%dHz", hz > 100000 ? 100000 : hz);
        else snprintf(vs, sizeof vs, "sys-host-immediate");
        LOG("[bench] uncap on: present=%s pacer=off vsync-event=%s\n", gfxhost__present_name(use), vs);
    }
    return (VkPresentModeKHR)use;
}

// The menu's Vsync row changed since the swapchain was made, to a mode that gives a different swapchain
static bool present_changed(void) {
    int w = gfxhost__present_want;
    if (w == sc_want_seen) return false;
    if (sc_env_fixed || sc_interp) { sc_want_seen = w; return false; }   // (the row does not decide the mode now)
    int use = present_fallback(w >= 0 && w <= 4 ? w : GFXHOST_VSYNC_AUTO, sc_offered);
    if (use == sc_mode) {
        sc_want_seen = w;
        if (use != w) LOG("[vk] present mode stays %s (%s%s)\n", gfxhost__present_name(use), gfxhost__present_name(w),
                          w == GFXHOST_VSYNC_AUTO ? " picks it" : " is not offered");
        return false;
    }
    LOG("[vk] present mode %s -> %s (the Vsync row: %s): new swapchain\n", gfxhost__present_name(sc_mode), gfxhost__present_name(use),
        gfxhost__present_name(w));
    return true;
}


// ---- [display]: where the game is drawn and at what size (display_line.c). Re-read from the live window system / KMS on every swapchain
// or render-scale change; printed when the line changed. NXGLUE_DEBUG_TEST=display_request=WxH (optional, set by whoever asked for a size) adds requested= / mismatch=.
static GfxhostDisplay g_disp;
static char g_disp_last[420];
// what the last probe found, kept for the HDR values (owner 12-07 playtest: the [display] line named the monitor while the
// [hdr] line said display="default": the probe filled only the line's copy): the monitor's name (displays.ini section)
// and its EDID HDR luminances (max, max frame-average, min nits; 0 not given)
static char g_mon[64];
static float g_edid_hdr[3];
static void display_emit(void) {
    GfxhostDisplay d = g_disp;
    GfxhostVrr vs = {0};
    uint32_t did = 0;
    double hz = window && window->refresh_hz ? window->refresh_hz(&did) : 0;
    d.target = window ? "virtual" : "headless";
    d.mode_hz = hz > 1 ? hz : 0, d.mode_src = "sdl";
    if (window && gfxhost__vrr_probe(hz, &vs) && vs.known) {   // a lit KMS output: the real monitor and mode
        d.target = "monitor", d.mode_src = "kms", d.mode_w = vs.mode_w, d.mode_h = vs.mode_h, d.mode_hz = vs.mode_hz;
        snprintf(d.monitor, sizeof d.monitor, "%s%s(%s)", vs.model, *vs.model ? " " : "", vs.output);
        g_edid_hdr[0] = vs.hdr_max, g_edid_hdr[1] = vs.hdr_avg, g_edid_hdr[2] = vs.hdr_min;
    }
    snprintf(g_mon, sizeof g_mon, "%s", d.monitor);
    const char *rq = gfxhost__getenv("NXGLUE_DEBUG_TEST:display_request");
    if (rq) sscanf(rq, "%dx%d", &d.req_w, &d.req_h);
    gfxhost__display_now_set(&d);   // (the menu's Now block)
    char line[420];
    gfxhost__display_format(&d, line, sizeof line);
    if (!strcmp(line, g_disp_last)) return;
    snprintf(g_disp_last, sizeof g_disp_last, "%s", line);
    LOG("%s\n", line);
}
static void display_note_scale(const OutScale *o) {
    int rw = (int)(o->g_w * o->sx + 0.5), rh = (int)(o->g_h * o->sy + 0.5);
    if (rw == g_disp.render_w && rh == g_disp.render_h && o->sx == g_disp.scale) return;
    g_disp.render_w = rw, g_disp.render_h = rh, g_disp.scale = o->sx;
    g_disp.upscaler = gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_FSR1 ? "fsr1" : gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_GSR1 ? "gsr1" : "none";
    display_emit();
}

// ---- HDR output (stage 1; src/device/hdr_out.h, research/hdr-design-20261128.md 1.1 / 1.2; owner 11-28 hdr-plan)
// hdr = off (default) or a surface with no HDR colour space: the swapchain pick, the images and the draws are today's.
// A HDR swapchain (HDR10, else scRGB): the whole present chain (the game image, post passes, HUD layers, the HUD, the
// notices, the menu) draws, unchanged, into window-sized BGRA8 images that stand in for the swapchain images in
// g_vk.sc_images / sc_views / sc_format, and vk_frame_end runs one encode pass from that image into the swapchain image:
// decode to linear (1.0 = SDR white), x paper white, BT.2390 roll-off to peak and black lift, then HDR10 (BT.2020, PQ,
// a 4x4 ordered dither, or blue noise with NXGLUE_DITHER on) or scRGB (nits / 80). Screenshots stay the SDR image. Nothing per frame on the heap; when off,
// one atomic load a frame (hdr_changed). The maths' C reference is hdr_out.c (G0: t_core_hdr).
void gfxhost__sv_hdr(int32_t out[4]);             // (settings_video.c: the four [video] rows' values)
uint32_t gfxhost__sv_hdr_gen(void);
int gfxhost__sv_dither(void);                     // (settings_video.c: the Dithering row, 0 off)
void gfxhost__sv_hdr_offered(bool offered);
void vk_hud_vertex_bind(VkCommandBuffer cb);       // (exec_pass.c: an attribute-less draw, the dynamic vertex input set)
static uint32_t hdr_gen_seen;
static int32_t hdr_rows[4];                       // the rows in effect (mode, peak, black, paper)
static bool hdr_broken;                           // the HDR images or pipeline could not be made: SDR from now on
static GfxhostScPick hdr_pick;                    // this swapchain's
static GfxhostHdrValues hdr_vals;
static GfxhostHdrEncode hdr_enc;
static char hdr_last_line[256];
static VkSurfaceFormatKHR hdr_fmts[64];           // the surface's list at the last swapchain (hdr_changed's re-pick)
static uint32_t hdr_nfmts;
static VkImage hdr_sc_img[VK_SC_MAX];             // a HDR swapchain's own images and views
static VkImageView hdr_sc_view[VK_SC_MAX];
static VkImage hdr_mid[VK_SC_MAX];                // the images the chain draws into (g_vk.sc_images while HDR is on)
// their format: B8G8R8A8_UNORM, or R16G16B16A16_SFLOAT once an outside renderer presented an HDR frame (ext_present.c
// gfxhost__ext_hdr_seen; its converted frames keep values above paper white, read back by the encode pass)
static VkFormat hdr_mid_fmt = VK_FORMAT_B8G8R8A8_UNORM;
static float hdr_src_nits;                        // (backend_present_now) this frame's HdrPC.src: 0, or an HDR frame's 10000
static int hdr_ext_eotf;                          // (create_swapchain) hdr_eotf(), for an HDR frame's convert pass
static VmaAllocation hdr_mid_mem[VK_SC_MAX];
static uint32_t hdr_n;
static VkSampler hdr_smp;
static VkDescriptorSetLayout hdr_dsl;
static VkPipelineLayout hdr_layout;
static VkDescriptorPool hdr_dpool;
static VkDescriptorSet hdr_set[VK_SC_MAX];
static VkPipeline hdr_pipe;
static VkFormat hdr_pipe_fmt;
// (stage 2: cal = 1 while the calibration screen's first page is up: card0 / card1 are its two cards (x0, y0, x1, y1 in
// window pixels), sig = (card 0, logo 0, card 1, logo 1) as PQ signals, drawn straight out with the logo mask between)
// dither: 0 the 4x4 ordered dither of HDR10 (as before), 1 the blue noise (NXGLUE_DITHER on / deband; the 64 x 64 table
// after the logo mask in the same storage buffer)
// src (HOST_ABI 48, an outside HDR frame): the top of the window image's range in nits, the EETF's source (0: paper white)
typedef struct { float paper, peak, black, src; uint32_t kind, eotf, cal, dither; float card0[4], card1[4], sig[4]; } HdrPC;
_Static_assert(sizeof(HdrPC) == 80, "push constants");
static VkBuffer hdr_mask_buf;                     // the logo mask (hdr_cal_mask.inc) then the blue noise (64 x 64 bytes) as a
                                                  // storage buffer, made with the pipeline
const unsigned char *vk_bluenoise64(void);       // (exec_present.c: bluenoise64.inc, CC0)
static VmaAllocation hdr_mask_mem;
static uint32_t hdr_cal_seen;                     // gfxhost__hdr_cal_gen at the last read
static GfxhostHdrCalPattern hdr_cal_pat;          // the calibration screen's pattern (screen 0: closed)

static const char *hdr_vs =
    "#version 450\n"
    "void main() {\n"
    "  vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));\n"
    "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
// (kept in step with hdr_out.c: gfxhost__pq_encode / _pq_decode / _sdr_decode / _bt709_to_bt2020 / _hdr_eetf / _hdr_encode_px)
static const char *hdr_fs =
    "#version 450\n"
    "layout(set = 0, binding = 0) uniform sampler2D src;\n"
    "layout(set = 0, binding = 1, std430) readonly buffer Mask { uint m[]; } mask;\n"
    "layout(push_constant) uniform PC { float paper; float peak; float black; float src; uint kind; uint eotf; uint cal; uint dither;\n"
    "  vec4 card0; vec4 card1; vec4 sig; } pc;\n"
    "layout(location = 0) out vec4 o;\n"
    "const float M1 = 2610.0 / 16384.0, M2 = 2523.0 / 4096.0 * 128.0, C1 = 3424.0 / 4096.0, C2 = 2413.0 / 4096.0 * 32.0, C3 = 2392.0 / 4096.0 * 32.0;\n"
    "float pq(float nits) { float p = pow(clamp(nits / 10000.0, 0.0, 1.0), M1); return pow((C1 + C2 * p) / (1.0 + C3 * p), M2); }\n"
    "float pqinv(float e) { float p = pow(clamp(e, 0.0, 1.0), 1.0 / M2); return 10000.0 * pow(max(p - C1, 0.0) / (C2 - C3 * p), 1.0 / M1); }\n"
    "float eetf(float nits) {\n"
    "  float s = pq(pc.src > 0.0 ? pc.src : pc.paper), e1 = min(pq(nits) / s, 1.0), minl = pc.black > 0.0 ? pq(pc.black) / s : 0.0, maxl = pq(pc.peak) / s, e2 = e1;\n"
    "  if (maxl < 1.0) {\n"
    "    float ks = max(1.5 * maxl - 0.5, 0.0);\n"
    "    if (e1 > ks) { float t = (e1 - ks) / (1.0 - ks), t2 = t * t, t3 = t2 * t;\n"
    "      e2 = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) + (-2.0 * t3 + 3.0 * t2) * maxl; }\n"
    "  }\n"
    "  float om = max(1.0 - e2, 0.0);\n"
    "  return pqinv((e2 + minl * om * om * om * om) * s);\n"
    "}\n"
    "float tm(float nits) { return pc.cal == 1u ? nits : eetf(nits); }\n"   // (the calibration page: no roll-off, no lift)
    "float mk(ivec2 p) { p = clamp(p, ivec2(0), ivec2(255)); int i = p.y * 256 + p.x; return float((mask.m[i >> 2] >> uint((i & 3) * 8)) & 255u) / 255.0; }\n"
    "float logo(vec4 r, vec2 xy) {\n"   // (the mask, bilinear, in a centred square of 0.8 x the card's short side)
    "  float s = 0.8 * min(r.z - r.x, r.w - r.y); vec2 o = 0.5 * (r.xy + r.zw) - 0.5 * s;\n"
    "  vec2 u = (xy - o) / s * 256.0 - 0.5; ivec2 i = ivec2(floor(u)); vec2 f = u - vec2(i);\n"
    "  if (u.x < -1.0 || u.y < -1.0 || u.x > 256.0 || u.y > 256.0) return 0.0;\n"
    "  return mix(mix(mk(i), mk(i + ivec2(1, 0)), f.x), mix(mk(i + ivec2(0, 1)), mk(i + ivec2(1, 1)), f.x), f.y);\n"
    "}\n"
    "bool inr(vec4 r, vec2 xy) { return xy.x >= r.x && xy.y >= r.y && xy.x < r.z && xy.y < r.w; }\n"
    "float dec(float v) { if (v <= 0.0) return 0.0; return pc.eotf == 1u ? (v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4)) : pow(v, 2.2); }\n"
    "void main() {\n"
    "  ivec2 xy = ivec2(gl_FragCoord.xy);\n"
    "  if (pc.cal == 1u) {\n"   // (the two cards: PQ straight out, the logo mixed in)
    "    vec2 p = gl_FragCoord.xy; int k = inr(pc.card0, p) ? 0 : inr(pc.card1, p) ? 1 : -1;\n"
    "    if (k >= 0) {\n"
    "      float v = k == 0 ? mix(pc.sig.x, pc.sig.y, logo(pc.card0, p)) : mix(pc.sig.z, pc.sig.w, logo(pc.card1, p));\n"
    "      o = pc.kind == 1u ? vec4(v, v, v, 1.0) : vec4(vec3(pqinv(v) / 80.0), 1.0);\n"
    "      return;\n"
    "    }\n"
    "  }\n"
    "  vec3 c = texelFetch(src, xy, 0).rgb;\n"
    "  vec3 l = vec3(dec(c.r), dec(c.g), dec(c.b)) * pc.paper;\n"
    "  if (pc.kind == 1u) {\n"
    "    vec3 r = max(vec3(dot(vec3(0.627404, 0.329283, 0.043313), l), dot(vec3(0.069097, 0.919540, 0.011362), l),\n"
    "                      dot(vec3(0.016391, 0.088013, 0.895595), l)), vec3(0.0));\n"
    "    vec3 e = vec3(pq(tm(r.r)), pq(tm(r.g)), pq(tm(r.b)));\n"
    "    const float B[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);\n"
    "    float d = ((B[(xy.y & 3) * 4 + (xy.x & 3)] + 0.5) / 16.0 - 0.5) / 1023.0;\n"
    "    if (pc.dither == 1u) { int i = 65536 + (xy.y & 63) * 64 + (xy.x & 63); d = (float((mask.m[i >> 2] >> uint((i & 3) * 8)) & 255u) + 0.5) / 256.0 - 0.5; d /= 1023.0; }\n"
    "    o = vec4(clamp(e + d, 0.0, 1.0), 1.0);\n"
    "  } else {\n"
    "    o = vec4(tm(l.r) / 80.0, tm(l.g) / 80.0, tm(l.b) / 80.0, 1.0);\n"
    "  }\n"
    "}\n";

static bool hdr_trust_surface(void) {   // (gamescope offers HDR only while it runs with HDR on: auto takes its list)
    const char *g = gfxhost__getenv("GAMESCOPE_WAYLAND_DISPLAY");
    return g && *g;
}
static int hdr_pref(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:hdr_output");
    return e && !strcmp(e, "hdr10") ? GFXHOST_HDR_PREF_HDR10 : e && !strcmp(e, "scrgb") ? GFXHOST_HDR_PREF_SCRGB : GFXHOST_HDR_PREF_AUTO;
}
static int hdr_eotf(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:hdr_sdr_eotf");
    return e && !strcmp(e, "srgb") ? GFXHOST_HDR_EOTF_SRGB : GFXHOST_HDR_EOTF_GAMMA22;
}

// The values in effect (the rows, then this monitor's displays.ini entry, then the fallback), the metadata, the line
static void hdr_values(void) {
    char disp[160], path[1024];
    const char *dn = gfxhost__getenv("NXGLUE_DEBUG_FACT:hdr_display");
    gfxhost__hdr_display_key(dn && *dn ? dn : g_mon[0] ? g_mon : "default", disp, sizeof disp);
    GfxhostHdrCal cal = {0};
    bool have = gfxhost__hdr_cal_path(gfxhost__getenv("NXGLUE_DEBUG_FACT:hdr_displays_file"), gfxhost__getenv("XDG_CONFIG_HOME"),
                                      gfxhost__getenv("HOME"), gfxhost__getenv("APPDATA"), path, sizeof path) &&
                gfxhost__hdr_cal_load(path, disp, &cal);
    // the OS values: the monitor's EDID HDR block (Linux DRM, vrr.c); its peak is the fallback before 1000 (the black
    // level stays 0 = no lift unless calibrated or set: design 1.4); both are the calibration screen's start values
    float os_peak = g_edid_hdr[0];
    gfxhost__hdr_resolve_os(hdr_rows[1], hdr_rows[2], hdr_rows[3], have ? &cal : NULL, os_peak, 0, "edid", &hdr_vals);
    GfxhostHdrNow now = {.kind = hdr_pick.kind, .have_cal = have, .cal = cal, .os_peak = os_peak, .os_black = g_edid_hdr[2],
                         .os_avg = g_edid_hdr[1], .vals = hdr_vals};   // (the calibration screen's start values and its row; the Now block)
    snprintf(now.os_src, sizeof now.os_src, "%s", os_peak > 0 || g_edid_hdr[2] > 0 ? "edid" : "");
    snprintf(now.display, sizeof now.display, "%s", disp);
    memcpy(now.rows, hdr_rows, sizeof now.rows);
    gfxhost__hdr_now_set(&now);
    hdr_cal_seen = gfxhost__hdr_cal_gen();
    gfxhost__hdr_cal_get(&hdr_cal_pat);
    if (hdr_cal_pat.screen == HDR_CAL_RANGE) {   // (the first page: the cards go straight to PQ; the metadata's max follows the
        // candidate peak, design 2.1's fallback: a 10000-nit declaration made KWin 6.8 tone-map the whole PQ range down to the
        // panel's peak, so the 8-code logo step near the top fell under one code and the peak card read white at every value
        // (owner 12-07 playtest, research/hdr-playtest-fixes-20261207.md))
        hdr_vals.peak = hdr_cal_pat.peak_nits > 0 ? hdr_cal_pat.peak_nits : 10000.0f, hdr_vals.black = 0.0f, hdr_vals.src = "calibration";
    } else if (hdr_cal_pat.screen == HDR_CAL_PAPER) {   // (the paper white page: the picture as the candidates would give it)
        hdr_vals.peak = hdr_cal_pat.peak_nits, hdr_vals.black = hdr_cal_pat.black_nits, hdr_vals.paper = hdr_cal_pat.paper_nits;
        hdr_vals.src = "calibration";
    }
    hdr_enc = (GfxhostHdrEncode){.paper_nits = hdr_vals.paper, .peak_nits = hdr_vals.peak, .black_nits = hdr_vals.black,
                                 .kind = hdr_pick.kind, .eotf = hdr_eotf()};
    bool sent = false;
    if (hdr_set_meta && g_vk.swapchain) {
        VkHdrMetadataEXT md;
        // (an outside renderer's HDR frames go above paper white: maxCLL at peak, as for the tone-map hook)
        gfxhost__hdr_metadata(&hdr_vals, atomic_load_explicit(&gfxhost__ext_hdr_seen, memory_order_relaxed) != 0, &md);
        hdr_set_meta(g_vk.dev, 1, &g_vk.swapchain, &md);
        sent = true;
    }
    LOG("[hdr] out=%s format=%d colorspace=%d reason=%s peak=%.0f black=%.3f paper=%.0f src=%s display=\"%s\" metadata=%s edid=%.0f/%.0f/%.4f\n",
        gfxhost__hdr_kind_name(hdr_pick.kind), (int)hdr_pick.fmt.format, (int)hdr_pick.fmt.colorSpace, hdr_pick.reason,
        hdr_vals.peak, hdr_vals.black, hdr_vals.paper, hdr_vals.src, disp,
        sent ? "sent (vkSetHdrMetadataEXT)" : "not sent (no VK_EXT_hdr_metadata)", g_edid_hdr[0], g_edid_hdr[1], g_edid_hdr[2]);
    hdr_last_line[0] = 0;
}

// A new swapchain: the HDR row changed to a mode that picks differently
static bool hdr_changed(void) {
    uint32_t g = gfxhost__sv_hdr_gen();
    if (__builtin_expect(g == hdr_gen_seen, 1)) return false;
    hdr_gen_seen = g;
    int32_t r[4];
    gfxhost__sv_hdr(r);
    bool mode = r[0] != hdr_rows[0];
    memcpy(hdr_rows, r, sizeof r);
    if (mode && !hdr_broken) {
        GfxhostScPick p = gfxhost__sc_pick(hdr_fmts, hdr_nfmts, r[0], hdr_pref(), -1, hdr_trust_surface());
        if (p.kind != hdr_pick.kind || p.fmt.format != hdr_pick.fmt.format || p.fmt.colorSpace != hdr_pick.fmt.colorSpace) {
            LOG("[hdr] the HDR row: %s -> %s: new swapchain\n", gfxhost__hdr_kind_name(hdr_pick.kind), gfxhost__hdr_kind_name(p.kind));
            return true;
        }
    }
    if (hdr_pick.kind != GFXHOST_HDR_OUT_SDR) hdr_values();   // (peak / black / paper: new push constants and metadata, same swapchain)
    return false;
}

static void hdr_free(void) {   // (the device is idle: create_swapchain's callers)
    for (uint32_t i = 0; i < hdr_n; i++) {
        if (hdr_sc_view[i]) vkDestroyImageView(g_vk.dev, hdr_sc_view[i], NULL), hdr_sc_view[i] = VK_NULL_HANDLE;
        if (hdr_mid[i]) vmaDestroyImage(g_vk.vma, hdr_mid[i], hdr_mid_mem[i]), hdr_mid[i] = VK_NULL_HANDLE;
        hdr_sc_img[i] = VK_NULL_HANDLE;
    }
    if (hdr_dpool) vkResetDescriptorPool(g_vk.dev, hdr_dpool, 0);
    hdr_n = 0;
}

static bool hdr_make_pipeline(VkFormat fmt) {
    if (hdr_pipe && hdr_pipe_fmt == fmt) return true;
    if (!hdr_layout) {
        VkSamplerCreateInfo si = VKI(SamplerCreateInfo, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                                     .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                     .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
        if (vkCreateSampler(g_vk.dev, &si, NULL, &hdr_smp) != VK_SUCCESS) return hdr_smp = VK_NULL_HANDLE, false;
        VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &hdr_smp},
                                             {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
        VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 2, .pBindings = b);
        if (vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &hdr_dsl) != VK_SUCCESS) return hdr_dsl = VK_NULL_HANDLE, false;
        VkPushConstantRange r = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HdrPC)};
        VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1, .pSetLayouts = &hdr_dsl,
                                            .pushConstantRangeCount = 1, .pPushConstantRanges = &r);
        if (vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &hdr_layout) != VK_SUCCESS) return hdr_layout = VK_NULL_HANDLE, false;
        VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SC_MAX}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SC_MAX}};
        VkDescriptorPoolCreateInfo pi = VKI(DescriptorPoolCreateInfo, .maxSets = VK_SC_MAX, .poolSizeCount = 2, .pPoolSizes = ps);
        if (vkCreateDescriptorPool(g_vk.dev, &pi, NULL, &hdr_dpool) != VK_SUCCESS) return hdr_dpool = VK_NULL_HANDLE, false;
        // the calibration screen's logo mask (64 KB, host-visible, written once; only read while that screen is up)
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = sizeof hdr_cal_mask + 4096, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                       .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        if (vmaCreateBuffer(g_vk.vma, &bi, &bai, &hdr_mask_buf, &hdr_mask_mem, &info) != VK_SUCCESS) return hdr_mask_buf = VK_NULL_HANDLE, false;
        memcpy(info.pMappedData, hdr_cal_mask, sizeof hdr_cal_mask);
        memcpy((char *)info.pMappedData + sizeof hdr_cal_mask, vk_bluenoise64(), 4096);   // (NXGLUE_DITHER)
        vmaFlushAllocation(g_vk.vma, hdr_mask_mem, 0, VK_WHOLE_SIZE);
    }
    VkShaderModule vs = vk_compile_glsl(hdr_vs, STAGE_VERTEX, "present_encode.vert"), fs = vk_compile_glsl(hdr_fs, STAGE_FRAGMENT, "present_encode.frag");
    if (!vs || !fs) {
        if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
        if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
        return false;
    }
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
    VkFsPipe fp = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vs, .fs = fs, .layout = hdr_layout, .fmt = fmt,
                   .ncolor = 1, .cba = &cba};
    VkPipeline p;
    VkResult r = vk_fs_pipeline(&fp, &p);
    vkDestroyShaderModule(g_vk.dev, vs, NULL);
    vkDestroyShaderModule(g_vk.dev, fs, NULL);
    if (r != VK_SUCCESS) return false;
    if (hdr_pipe) vkDestroyPipeline(g_vk.dev, hdr_pipe, NULL);   // (the device is idle here)
    hdr_pipe = p, hdr_pipe_fmt = fmt;
    return true;
}

// The swapchain's images are HDR: keep them (and views) aside, give the chain BGRA8 images in their place
static bool hdr_build(VkFormat fmt, VkExtent2D ext) {
    if (!hdr_make_pipeline(fmt)) return false;
    hdr_mid_fmt = atomic_load_explicit(&gfxhost__ext_hdr_seen, memory_order_relaxed) ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_B8G8R8A8_UNORM;
    hdr_n = g_vk.sc_count;
    for (uint32_t i = 0; i < hdr_n; i++) {
        hdr_sc_img[i] = g_vk.sc_images[i];
        VkImageViewCreateInfo vi = VKI(ImageViewCreateInfo, .image = hdr_sc_img[i], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
                                       .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
        if (vkCreateImageView(g_vk.dev, &vi, NULL, &hdr_sc_view[i]) != VK_SUCCESS) return hdr_sc_view[i] = VK_NULL_HANDLE, false;
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = hdr_mid_fmt,
                                   .extent = {ext.width, ext.height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                   .tiling = VK_IMAGE_TILING_OPTIMAL,
                                   .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                   .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &hdr_mid[i], &hdr_mid_mem[i], NULL) != VK_SUCCESS) return hdr_mid[i] = VK_NULL_HANDLE, false;
        VkImageViewCreateInfo mv = VKI(ImageViewCreateInfo, .image = hdr_mid[i], .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                       .format = hdr_mid_fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
        if (vkCreateImageView(g_vk.dev, &mv, NULL, &g_vk.sc_views[i]) != VK_SUCCESS) return g_vk.sc_views[i] = VK_NULL_HANDLE, false;
        g_vk.sc_images[i] = hdr_mid[i];
        VkDescriptorSetAllocateInfo sa = VKI(DescriptorSetAllocateInfo, .descriptorPool = hdr_dpool, .descriptorSetCount = 1, .pSetLayouts = &hdr_dsl);
        if (vkAllocateDescriptorSets(g_vk.dev, &sa, &hdr_set[i]) != VK_SUCCESS) return false;
        VkDescriptorImageInfo ii = {hdr_smp, g_vk.sc_views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo mb = {hdr_mask_buf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[2] = {VKI(WriteDescriptorSet, .dstSet = hdr_set[i], .dstBinding = 0, .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii),
                                     VKI(WriteDescriptorSet, .dstSet = hdr_set[i], .dstBinding = 1, .descriptorCount = 1,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &mb)};
        vkUpdateDescriptorSets(g_vk.dev, 2, w, 0, NULL);
    }
    g_vk.sc_format = hdr_mid_fmt;
    if (hdr_mid_fmt != VK_FORMAT_B8G8R8A8_UNORM) LOG("[hdr] the chain's images: R16G16B16A16_SFLOAT (an outside renderer's HDR frames)\n");
    return true;
}

// (ext_present.c, render thread) an outside HDR frame's convert numbers: paper white (HDR output's value in effect, else
// the paper row or 203), the SDR curve, wide: HDR output on with float chain images.
// GFXHOST_HDR_WIDE_TEST=1 (diag, tests: lavapipe lists no HDR colour space): wide with HDR output off too, so the post
// passes take the frame above paper white (ext-hdr-post-float); the 8-bit window image then clips it at paper white
void vk_hdr_ext_params(float *paper_nits, int *eotf, bool *wide) {
    static int wide_test = -1;
    if (__builtin_expect(wide_test < 0, 0)) {
        const char *e = gfxhost__getenv("GFXHOST_HDR_WIDE_TEST");
        wide_test = e && atoi(e) > 0;
        if (wide_test) LOG("[hdr] GFXHOST_HDR_WIDE_TEST=1: outside HDR frames kept above paper white with HDR output off (test)\n");
    }
    bool on = hdr_pick.kind != GFXHOST_HDR_OUT_SDR;
    *wide = (on && hdr_mid_fmt == VK_FORMAT_R16G16B16A16_SFLOAT) || wide_test;
    *paper_nits = on ? hdr_enc.paper_nits : hdr_rows[3] > 0 ? (float)hdr_rows[3] : GFXHOST_HDR_PAPER_DEFAULT;
    *eotf = on ? hdr_enc.eotf : hdr_ext_eotf;
}
// (exec_present.c post_process) this present draws an outside HDR frame kept above paper white: its post images are float
bool vk_hdr_wide_frame(void) { return hdr_src_nits > 0; }
// a new swapchain: HDR output is on with 8-bit chain images and an outside renderer's HDR frame came (once)
static bool hdr_wide_due(void) {
    return hdr_pick.kind != GFXHOST_HDR_OUT_SDR && hdr_mid_fmt != VK_FORMAT_R16G16B16A16_SFLOAT &&
           __builtin_expect(atomic_load_explicit(&gfxhost__ext_hdr_seen, memory_order_relaxed), 0);
}

static void create_swapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps));
    int w, h;
    window->pixel_size(&w, &h);
    VkExtent2D ext = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : (VkExtent2D){(uint32_t)w, (uint32_t)h};
    VkSurfaceTransformFlagBitsKHR transform = caps.currentTransform;
    if (!ext.width || !ext.height) return;  // minimised
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, NULL);
    VkSurfaceFormatKHR fmts[64];
    if (nf > 64) nf = 64;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fmts);
    // scanout shows the bytes the game wrote (see the raw views in the present pass): a UNORM swapchain like Metal's.
    // HDR output (stage 1): gfxhost__sc_pick gives exactly that pick unless the HDR row asks for HDR and the surface lists it
    gfxhost__sv_hdr(hdr_rows);
    hdr_gen_seen = gfxhost__sv_hdr_gen();
    hdr_ext_eotf = hdr_eotf();
    memcpy(hdr_fmts, fmts, nf * sizeof fmts[0]);
    hdr_nfmts = nf;
    bool hdr_listed = gfxhost__sc_lists_hdr(fmts, nf);
    gfxhost__sv_hdr_offered(hdr_listed);
    hdr_pick = gfxhost__sc_pick(fmts, nf, hdr_broken ? GFXHOST_HDR_OFF : hdr_rows[0], hdr_pref(), -1, hdr_trust_surface());
    if (hdr_broken && hdr_rows[0] != GFXHOST_HDR_OFF) hdr_pick.reason = "HDR images could not be made";
    VkSurfaceFormatKHR sf = hdr_pick.fmt;
    uint32_t count = caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (count > VK_SC_MAX) count = VK_SC_MAX;
    VkSwapchainKHR old = g_vk.swapchain;
    VkSwapchainCreateInfoKHR ci = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = g_vk.surface, .minImageCount = count,
        .imageFormat = sf.format, .imageColorSpace = sf.colorSpace, .imageExtent = ext, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = transform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = present_mode(), .clipped = VK_TRUE,
        .oldSwapchain = old};
    VK_CHECK(vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &g_vk.swapchain));
    sc_mode = (int)ci.presentMode;
    gfxhost__present_cur = sc_mode;
    LOG("[vk] swapchain %ux%u, %u images, %s\n", ext.width, ext.height, count, gfxhost__present_name(sc_mode));
    g_disp.sc_w = (int)ext.width, g_disp.sc_h = (int)ext.height, g_disp.present = gfxhost__present_name(sc_mode);
    g_disp.upscaler = gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_FSR1 ? "fsr1" : gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_GSR1 ? "gsr1" : "none";
    display_emit();
    for (uint32_t i = 0; i < g_vk.sc_count; i++) vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL);
    hdr_free();   // (a HDR swapchain's images: the views of its own images and the chain's images; none when SDR)
    if (old) vkDestroySwapchainKHR(g_vk.dev, old, NULL);
    g_vk.sc_format = sf.format;
    g_vk.sc_extent = ext;
    g_vk.sc_count = 8;
    vkGetSwapchainImagesKHR(g_vk.dev, g_vk.swapchain, &g_vk.sc_count, g_vk.sc_images);
    for (uint32_t i = 0; i < g_vk.sc_count; i++) {
        VkImageViewCreateInfo vi = VKI(ImageViewCreateInfo, .image = g_vk.sc_images[i],
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = sf.format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
        VK_CHECK(vkCreateImageView(g_vk.dev, &vi, NULL, &g_vk.sc_views[i]));
    }
    if (hdr_pick.kind != GFXHOST_HDR_OUT_SDR) {
        for (uint32_t i = 0; i < g_vk.sc_count; i++) vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL), g_vk.sc_views[i] = VK_NULL_HANDLE;
        if (!hdr_build(sf.format, ext)) {   // (out of memory, or the encode pipeline failed: SDR from now on, a new swapchain)
            LOG("[hdr] the HDR output images or the encode pipeline could not be made: SDR output from now on\n");
            for (uint32_t i = 0; i < hdr_n; i++) if (g_vk.sc_views[i]) vkDestroyImageView(g_vk.dev, g_vk.sc_views[i], NULL), g_vk.sc_views[i] = VK_NULL_HANDLE;
            g_vk.sc_count = 0;
            hdr_free();
            hdr_broken = true;
            create_swapchain();
            return;
        }
        hdr_values();
    } else {
        char l[256];
        snprintf(l, sizeof l, "[hdr] out=sdr reason=%s (surface HDR colour spaces: %s; VK_EXT_swapchain_colorspace %s; VK_EXT_hdr_metadata %s)",
                 hdr_pick.reason, hdr_listed ? "listed" : "none", hdr_cs_ext ? "on" : "absent", hdr_set_meta ? "on" : "absent");
        if (strcmp(l, hdr_last_line)) LOG("%s\n", l), snprintf(hdr_last_line, sizeof hdr_last_line, "%s", l);
        GfxhostHdrNow now = {.kind = GFXHOST_HDR_OUT_SDR};   // (the Calibrate HDR row hides)
        if (gfxhost__hdr_out_kind != GFXHOST_HDR_OUT_SDR) gfxhost__hdr_now_set(&now);
    }
}

static void recreate_swapchain(void) {
    rec_drain();  // (every queued present and submission made: the queue is idle for the wait)
    gfxhost__vk_device_idle();
    create_swapchain();
}

// Time this thread spends waiting here - for a frame slot's GPU work, a window image, the presentation engine -
// counts as idle for the frame pacer (pace.c), like the game's own waits: in FIFO (exclusive fullscreen
// on Windows offers no mailbox) acquire / present block until the display's refresh, and counted as busy that made
// every frame look ~16.6 ms: the game's 30 fps mode outdoors on a fast GPU (issue #44). GPU-bound frames still show
// in the game's GPU counters.
#define WAITING(x) do { uint64_t w0_ = gfxhost__now_ns(); rq_watch(#x, 0); x; rq_watch(NULL, 0); gfxhost__add_blocked_ns(gfxhost__now_ns() - w0_); } while (0)
// the same, also counted by place (dynamic resolution's log / NXGLUE_DEBUG_LOG=prof: 0 frame slot, 1 acquire, 2 present)
uint64_t g_vk_frame_waits[4];
#define WAITING_AT(i, x) do { uint64_t w0_ = gfxhost__now_ns(); rq_watch(#x, 0); x; rq_watch(NULL, 0); uint64_t w1_ = gfxhost__now_ns() - w0_; \
                              gfxhost__add_blocked_ns(w1_); g_vk_frame_waits[i] += w1_; } while (0)

// ================================================================== frames (start screen and game)
// Acquire semaphores rotate per frame in flight; a slot is reused once the submission that waited on it is done.
#define FRAMES 3
static VkSemaphore acquire_sem[FRAMES], done_sem[VK_SC_MAX];
static uint64_t slot_seq[FRAMES];
static int slot;

static VkSemaphore binary_semaphore(void) {
    VkSemaphoreCreateInfo si = VKI(SemaphoreCreateInfo);
    VkSemaphore s;
    VK_CHECK(vkCreateSemaphore(g_vk.dev, &si, NULL, &s));
    return s;
}

// The window image's rendering (attachment ca: vk_frame_begin clears it, vk_frame_resume keeps it), whole-window
// viewport and scissor
static void window_rendering_begin(VkCommandBuffer cb, const VkRenderingAttachmentInfo *ca) {
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, g_vk.sc_extent}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = ca);
    rec_CmdBeginRendering(cb, &ri);
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
}

static void image_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = vk_color_layout_barrier(img, from, to);
    // and every earlier write to every resource, not only the window image's: the window pass samples the game's image
    // (and the overlay's), which the last submission rendered with no barrier after it. The image barrier's execution
    // dependency was already global (ALL_COMMANDS both sides); its memory dependency covered this image only
    // (synchronization validation: SYNC-HAZARD-READ-AFTER-WRITE, a fragment sampled read after a colour attachment
    // write, once a frame on RADV)
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb,
                           .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b);
    rec_CmdPipelineBarrier2(cb, &di);
}

// id: frames acquired so far; secondary: the window image's rendering open now is the overlay's (vk_overlay_end), for
// secondary command buffers only
// cleared: the window image's rendering has begun this frame (its clear done); a lazy begin leaves that to the first
// vk_frame_open / vk_frame_resume, so the post passes before the present run outside it (vk_frame_begin_lazy)
typedef struct { uint32_t image; VkSemaphore acquired; bool ok, secondary, cleared; uint64_t id; float clear[4]; } Frame;
static Frame cur_frame;

// Acquire the next window image and begin rendering into it (cleared to `clear`). Returns false when there is
// nothing to draw into (minimised window).
static bool frame_begin(const float clear[4], bool lazy);
void vk_frame_open(void);
bool vk_frame_begin(const float clear[4]) { return frame_begin(clear, false); }
// The present's frames (backend_present_now, ip_present_mid): the window image's rendering begins at vk_present_draw,
// after the post passes (SMAA, FSR 1, ASR) - not begun with its clear and suspended for them at once, which on a tiler
// stored the cleared window image and loaded it again (a whole window image written and read, every frame)
bool vk_frame_begin_lazy(const float clear[4]) { return frame_begin(clear, true); }
static bool frame_begin(const float clear[4], bool lazy) {
    cur_frame.ok = false;
    extern VkImageView g_vk_scene_view;  // (exec.c: the game image isn't drawn yet this frame)
    g_vk_scene_view = VK_NULL_HANDLE;
    if (rq_stopping()) return false;  // quitting: no window image after the window closed (#40)
    if (!window) return false;        // (headless: an adopted device, the C0 bridge)
    int w, h;
    window->pixel_size(&w, &h);
    if (!w || !h) return false;  // minimised
    // The last present (the recorder's, record.c) must be done before the swapchain is used again - acquire and present
    // on the same swapchain are not allowed at the same time - and it may have asked for a new swapchain
    WAITING(rec_wait_presents(rec_presents_queued()));
    if (rec_present_recreate()) recreate_swapchain();
    // (the Vsync row: a new present mode is a new swapchain, made here like a resize - every queued present and
    // submission done and the device idle first, the old swapchain retired through oldSwapchain)
    if (!g_vk.swapchain || (uint32_t)w != g_vk.sc_extent.width || (uint32_t)h != g_vk.sc_extent.height ||
        sc_interp != gfxhost__fg_needs_fifo() || present_changed() || hdr_changed() || hdr_wide_due()) recreate_swapchain();
    if (!g_vk.swapchain) return false;
    static int trace = -1;
    if (trace < 0) trace = gfxhost__env_on("NXGLUE_DEBUG_TRACE:trace", 0);
    if (trace) LOG("[vk] frame begin %dx%d (swapchain %ux%u)\n", w, h, g_vk.sc_extent.width, g_vk.sc_extent.height);
    slot = (slot + 1) % FRAMES;
    if (!acquire_sem[slot]) acquire_sem[slot] = binary_semaphore();
    WAITING_AT(0, vk_wait_seq(slot_seq[slot]));
    VkResult r;
    WAITING_AT(1, r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, UINT64_MAX, acquire_sem[slot], VK_NULL_HANDLE, &cur_frame.image));
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR) {
        recreate_swapchain();
        WAITING_AT(1, r = vkAcquireNextImageKHR(g_vk.dev, g_vk.swapchain, UINT64_MAX, acquire_sem[slot], VK_NULL_HANDLE,
                                          &cur_frame.image));
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { LOG("[vk] acquire failed: %d\n", r); return false; }
    cur_frame.acquired = acquire_sem[slot];
    cur_frame.id++;
    cur_frame.secondary = false;
    slot_seq[slot] = vk_pending_seq();
    VkCommandBuffer cb = vk_cmd();
    image_barrier(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    vk_gpu_timer_window_start();  // (the GPU timer: this submission's work starts after that barrier, which waits for the image)
    memcpy(cur_frame.clear, clear, sizeof cur_frame.clear);
    cur_frame.cleared = false;
    cur_frame.ok = true;
    if (!lazy) vk_frame_open();
    return true;
}

// The window image's rendering, begun with its clear, if it has not begun this frame (a lazy vk_frame_begin)
void vk_frame_open(void) {
    if (!cur_frame.ok || cur_frame.cleared) return;
    const float *c = cur_frame.clear;
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = g_vk.sc_views[cur_frame.image],
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                    .clearValue.color.float32 = {c[0], c[1], c[2], c[3]});
    window_rendering_begin(vk_cmd(), &ca);
    cur_frame.cleared = true;
}

// Passes of their own between vk_frame_begin and vk_frame_end (exec.c post passes): end the window image's
// rendering, and begin it again keeping what was drawn.
void vk_frame_suspend(void) {
    if (cur_frame.ok && cur_frame.cleared) rec_CmdEndRendering(vk_cmd());
}
void vk_frame_resume(void) {
    if (!cur_frame.ok) return;
    cur_frame.secondary = false;
    if (!cur_frame.cleared) { vk_frame_open(); return; }   // (a lazy begin: its first rendering clears)
    VkCommandBuffer cb = vk_cmd();
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = g_vk.sc_views[cur_frame.image],
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    window_rendering_begin(cb, &ca);
}

VkExtent2D vk_frame_extent(void) { return g_vk.sc_extent; }
// The window image's command buffer for direct recording (the start screen's ImGui): the recorder has recorded
// everything queued before it, and records what is queued after it.
void *vk_frame_cmd(void) {
    VkCommandBuffer cb = vk_cmd();
    rec_drain();
    return (void *)cb;
}

// ---- the overlay (menu.mm menu_render: ImGui's FPS counter, run timer, cards, the menu)
// ImGui's backend (imgui_impl_vulkan.cpp) makes its vkCmd* calls itself, on the thread that presents. With the recorder
// thread on (record.c), the window image's command buffer and its pool are the recorder's until it has caught up:
// ImGui recording into that buffer needed a full rec_drain first, every frame an overlay was up, which serialised the
// two threads (the render thread waited for the recorder to record the whole frame: ~5 ms a frame on a desktop, 20-30
// on a Steam Deck with only the FPS counter shown). Now ImGui records into a secondary command buffer from a pool of
// this file's - one per frame slot, never recorded by the recorder - and the recorder executes it in its place in the
// window image's commands: the window's rendering ends, a rendering of secondary command buffers begins on the same
// image (its contents loaded) and executes it. That rendering stays open for vk_frame_end to end: nothing is drawn
// into the window image inline after the overlay.
// A slot's buffer is recorded again (its pool reset) only once the GPU finished the submission that executed it - the
// slot comes round after vk_frame_begin waited for the window submission three frames back, so normally that is
// already so - which implies the recorder made that vkCmdExecuteCommands long before: the pool is this thread's alone
// whenever it touches it. ImGui's own objects (pipeline, buffers, descriptor sets) were only ever used by this thread.
// The recorder off, NXGLUE_DEBUG_FEATURE=overlay_direct=1, or a second overlay in one frame: ImGui records into the window
// image's command buffer itself, after rec_drain (a no-op with the recorder off), as before.
static VkCommandPool ov_pool[FRAMES];
static VkCommandBuffer ov_cb[FRAMES];
static uint64_t ov_seq[FRAMES], ov_frame[FRAMES];  // the submission that executed the slot's buffer; the frame it was for
static VkCommandBuffer ov_open;                    // (handed out by vk_overlay_begin, until vk_overlay_end)
static int ov_direct = -1;

static bool ov_slot_ready(void) {  // (the slot's pool and buffer exist, and the buffer is free to record)
    if (!ov_pool[slot]) {
        VkCommandPoolCreateInfo pi = VKI(CommandPoolCreateInfo, .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                                      .queueFamilyIndex = g_vk.qfam);
        if (vkCreateCommandPool(g_vk.dev, &pi, NULL, &ov_pool[slot]) != VK_SUCCESS) { ov_pool[slot] = VK_NULL_HANDLE; return false; }
        gfxhost__cbstat_add(GFXHOST__CBS_POOLS, 1);
        VkCommandBufferAllocateInfo ai = VKI(CommandBufferAllocateInfo, .commandPool = ov_pool[slot],
                                          .level = VK_COMMAND_BUFFER_LEVEL_SECONDARY, .commandBufferCount = 1);
        if (vkAllocateCommandBuffers(g_vk.dev, &ai, &ov_cb[slot]) != VK_SUCCESS) {
            vkDestroyCommandPool(g_vk.dev, ov_pool[slot], NULL);
            gfxhost__cbstat_add(GFXHOST__CBS_POOLS, -1);
            ov_pool[slot] = VK_NULL_HANDLE;
            return false;
        }
        gfxhost__cbstat_add(GFXHOST__CBS_CBS, 1);
        return true;
    }
    if (!vk_seq_done(ov_seq[slot])) vk_wait_seq(ov_seq[slot]);  // (normally done already: see above)
    VK_CHECK(vkResetCommandPool(g_vk.dev, ov_pool[slot], 0));
    gfxhost__cbstat_add(GFXHOST__CBS_POOL_RESETS, 1);
    return true;
}

// The command buffer for ImGui to record the overlay into (window_cmd: the window image's, inside its rendering), then
// vk_overlay_end with both
void *vk_overlay_begin(void *window_cmd) {
    if (ov_direct < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:overlay_direct");
        ov_direct = !rec_on() || (e && atoi(e) != 0);
        LOG("[vk] overlay: %s\n", ov_direct ? "recorded into the window image's command buffer" : "a secondary command buffer the recorder executes");
    }
    if (ov_direct || !cur_frame.ok || ov_open || ov_frame[slot] == cur_frame.id || !ov_slot_ready()) {
        if (cur_frame.ok && cur_frame.secondary) {  // (a second overlay this frame: inline draws again, in a rendering of their own)
            vk_frame_suspend();
            vk_frame_resume();
        }
        rec_drain();  // (ImGui records into window_cmd itself: the recorder caught up and idle first)
        return window_cmd;
    }
    VkCommandBufferInheritanceRenderingInfo ir = VKI(CommandBufferInheritanceRenderingInfo,
                                                  .colorAttachmentCount = 1, .pColorAttachmentFormats = &g_vk.sc_format,
                                                  .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT);
    VkCommandBufferInheritanceInfo ii = VKI(CommandBufferInheritanceInfo, .pNext = &ir);
    VkCommandBufferBeginInfo bi = VKI(CommandBufferBeginInfo,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT,
                                   .pInheritanceInfo = &ii);
    VK_CHECK(vkBeginCommandBuffer(ov_cb[slot], &bi));
    ov_frame[slot] = cur_frame.id;
    ov_open = ov_cb[slot];
    return (void *)ov_open;
}

void vk_overlay_end(void *window_cmd, void *cmd) {
    if (!cmd || cmd == window_cmd || (VkCommandBuffer)cmd != ov_open) return;  // (recorded into window_cmd directly)
    VkCommandBuffer sec = ov_open, cb = (VkCommandBuffer)window_cmd;
    ov_open = VK_NULL_HANDLE;
    VK_CHECK(vkEndCommandBuffer(sec));
    rec_CmdEndRendering(cb);
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = g_vk.sc_views[cur_frame.image],
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT,
                          .renderArea = {{0, 0}, g_vk.sc_extent}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca);
    rec_CmdBeginRendering(cb, &ri);
    rec_CmdExecuteCommands(cb, 1, &sec);
    cur_frame.secondary = true;
    ov_seq[slot] = vk_pending_seq();  // (the submission window_cmd goes in)
}

static uint32_t window_px_bytes(void) { return g_vk.sc_format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4; }   // (HDR chain: float)
static void save_window_image(VkCommandBuffer cb, VkSpan *out) {
    uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
    *out = vk_readback((uint64_t)w * h * window_px_bytes());
    image_barrier(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy rg = {.bufferOffset = out->off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .imageExtent = {w, h, 1}};
    rec_CmdCopyImageToBuffer(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out->buf, 1, &rg);
    image_barrier(cb, g_vk.sc_images[cur_frame.image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

// HDR output: the encode pass, from the chain's image (sampled) into the swapchain image, left in PRESENT_SRC
static void hdr_encode(VkCommandBuffer cb, uint32_t img) {
    GPM(cb, "lib: hdr encode");
    image_barrier(cb, g_vk.sc_images[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    image_barrier(cb, hdr_sc_img[img], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = hdr_sc_view[img], .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                       .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, g_vk.sc_extent}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca);
    rec_CmdBeginRendering(cb, &ri);
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sc = {{0, 0}, g_vk.sc_extent};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hdr_pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hdr_layout, 0, 1, &hdr_set[img], 0, NULL);
    if (__builtin_expect(gfxhost__hdr_cal_gen() != hdr_cal_seen, 0)) hdr_values();   // (the calibration screen moved, or saved)
    HdrPC pc = {.paper = hdr_enc.paper_nits, .peak = hdr_enc.peak_nits, .black = hdr_enc.black_nits, .src = hdr_src_nits,
                .kind = (uint32_t)hdr_enc.kind, .eotf = (uint32_t)hdr_enc.eotf, .dither = gfxhost__sv_dither() != 0};
    if (hdr_cal_pat.screen == HDR_CAL_RANGE) {   // (the calibration screen's two cards, straight to PQ)
        HdrCalRect cr[2];
        gfxhost__hdr_cal_cards((int)g_vk.sc_extent.width, (int)g_vk.sc_extent.height, cr);
        pc.cal = 1;
        float *cd[2] = {pc.card0, pc.card1};
        for (int k = 0; k < 2; k++)
            cd[k][0] = (float)cr[k].x, cd[k][1] = (float)cr[k].y, cd[k][2] = (float)(cr[k].x + cr[k].w), cd[k][3] = (float)(cr[k].y + cr[k].h);
        pc.sig[0] = hdr_cal_pat.card[0], pc.sig[1] = hdr_cal_pat.logo[0], pc.sig[2] = hdr_cal_pat.card[1], pc.sig[3] = hdr_cal_pat.logo[1];
    }
    rec_CmdPushConstants(cb, hdr_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    vk_hud_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    image_barrier(cb, hdr_sc_img[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

// End rendering into the window image and present it. shot_path: also save the window image as PNG.
void vk_frame_end(const char *shot_path) {
    if (!cur_frame.ok) return;
    vk_frame_open();   // (a lazy begin with nothing drawn: the clear still happens)
    vk_texdec_frame();  // (textures.c: render-thread decode time per frame, frame-time spikes)
    VkCommandBuffer cb = vk_cmd();
    rec_CmdEndRendering(cb);
    VkSpan shot = {0};
    if (shot_path) save_window_image(cb, &shot);
    uint32_t img = cur_frame.image;
    if (hdr_pick.kind != GFXHOST_HDR_OUT_SDR) hdr_encode(cb, img);   // (HDR: the chain's image into the swapchain's)
    else image_barrier(cb, g_vk.sc_images[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    hdr_src_nits = 0;
    if (!done_sem[img]) done_sem[img] = binary_semaphore();
    uint64_t seq = vk_pending_seq();
    vk_submit_extra(cur_frame.acquired, done_sem[img], VK_NULL_HANDLE);
    // the present follows the submission in the recorder's order (its wait for the display is the recorder's, counted in
    // g_vk_frame_waits[2]; an out-of-date result makes the next vk_frame_begin recreate the swapchain)
    rec_QueuePresentKHR(done_sem[img], g_vk.swapchain, img);
    cur_frame.ok = false;
    if (shot_path) {
        vk_wait_seq(seq);
        uint32_t w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
        uint8_t *px = shot.ptr;
        uint32_t pb = window_px_bytes();
        vk_readback_sync((uint64_t)w * h * pb);
        if (pb == 8) {   // (float chain images: the SDR picture, values clamped to 0..1, into 8-bit RGBA in place)
            const uint16_t *hp = (const uint16_t *)px;
            for (uint64_t i = 0; i < (uint64_t)w * h * 4; i++) {
                uint16_t v = hp[i];
                uint32_t e = (v >> 10) & 31, m = v & 1023;
                float f = (v & 0x8000) || e == 0 ? 0.0f : e == 31 ? 1.0f : ldexpf((float)(m | 1024), (int)e - 25);
                px[i] = (uint8_t)lrintf(fminf(f, 1.0f) * 255.0f);
            }
        }
        bool bgr = g_vk.sc_format == VK_FORMAT_B8G8R8A8_UNORM || g_vk.sc_format == VK_FORMAT_B8G8R8A8_SRGB;
        for (uint64_t i = 0; bgr && i < (uint64_t)w * h; i++) { uint8_t t = px[i * 4]; px[i * 4] = px[i * 4 + 2]; px[i * 4 + 2] = t; }
        for (uint64_t i = 0; i < (uint64_t)w * h; i++) px[i * 4 + 3] = 255;
        extern StereoCfg g_vk_stereo;
        if (__builtin_expect(g_vk_stereo.mode == STEREO_SBS || g_vk_stereo.mode == STEREO_TB, 0)) {
            // 3D (VR V1 S1 / S6): the packed frame's check, headless: the halves, their measured shift, the expected one
            extern float vk_stereo_expected_shift(void);
            float want = vk_stereo_expected_shift();
            int maxs = (int)fabsf(want) + 16;
            StereoMeasure m;
            if (stereo_measure(px, (int)w, (int)h, g_vk_stereo.mode, maxs, 4, &m))
                LOG("[stereo] shot %ux%u mode %d: halves %dx%d differ %d shift %d expected %.2f err %.2f err0 %.2f %s\n", w, h,
                    g_vk_stereo.mode, m.half_w, m.half_h, m.differ ? 1 : 0, m.shift, want, m.err, m.err0,
                    (fabsf((float)m.shift - want) <= 1.5f && (want == 0 || m.differ)) ? "OK" : "MISMATCH");
            else LOG("[stereo] shot %ux%u mode %d: not measured (halves too small)\n", w, h, g_vk_stereo.mode);
#if GFXHOST_STEREO_BUILD   // (x86 builds: an Arm build never shows 3D; its frame end stays the mono one)
            // (S3e) each half filled out to its right and bottom edges: a frame laid out for another size than the one
            // shown, without a scale, leaves them black (G3c rock5 labwc 720p60: the top-left two thirds only)
            float fill;
            if (stereo_fill(px, (int)w, (int)h, g_vk_stereo.mode, &fill))
                LOG("[stereo] fill %ux%u mode %d: lit share of the halves' right / bottom thirds %.3f (min %.2f) %s\n", w, h,
                    g_vk_stereo.mode, (double)fill, (double)STEREO_FILL_MIN, fill >= STEREO_FILL_MIN ? "OK" : "CROPPED");
#endif
        }
        vk_save_png(shot_path, px, w, h);
        vk_readback_wrote((uint64_t)w * h * pb);  // (the swap and the alpha above were written in place)
    }
}

void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {   // (the port's PNG writer)
    const char *why = "no port window";
    if (!window || !window->save_png(path, rgba, w, h, &why)) LOG("[vk] saving %s failed: %s\n", path, why);
    else LOG("[vk] saved %s (%ux%u)\n", path, w, h);
}

// ================================================================== game presentation (metal.m backend_present)
// Draws the game's image into the window with the widescreen crop, then the overlay menu.
extern void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8]);
extern bool g_debug_frame;  // (exec.c; set in present_hooks, read in the render thread's present)
void renderer_submit(void);
void renderer_set_scale(float sx, float sy);
void renderer_save_texture_tex(TexBackend *b, const char *path);
void renderer_save_texture_tex_async(TexBackend *b, const char *path);

static uint64_t frames, total_frames, g_frame_counter;
uint64_t renderer_present_count(void) { return total_frames; }
// the camera shape the port takes (gfxhost_camera_aspect, entry/names.c): float bits, 0 = 16:9 (no present yet)
uint32_t gfxhost__camera_aspect_bits;  // (the game thread's frame: the HLE hooks')
// The frame whose work is being translated (rqueue.h rq_frame): "once per frame" state of the translation. Without the
// render thread, total_frames.
uint64_t renderer_exec_frame(void) { return rq_current_item() ? rq_frame() : total_frames; }
uint64_t vk_frame_counter(void) { return renderer_exec_frame(); }  // (the translation's: g_frame_counter == total_frames)
static float g_shot_crop[4] = {0, 0, 1, 1};
static double last_fps_time;
static NvnTexture *g_last_presented;
NvnTexture *g_dbg_big_rt; TexBackend *g_dbg_big_rt_b; uint64_t g_dbg_big_rt_frame;

const float *vk_shot_crop(void) { return g_shot_crop; }

void *backend_pool_push(void) { return NULL; }
void backend_pool_pop(void *p) { (void)p; }
static bool direct_repeat;  // (render thread off) backend_represent's present
static bool text_on_render_thread(void) { return rq_current_item() != 0; }
void backend_represent(void) {
    if (!g_last_presented) { gfxhost__sleep_ms(16); return; }
    if (rq_on()) rq_present(g_last_presented, total_frames, false);
    else { direct_repeat = true; backend_present_now(g_last_presented, total_frames); direct_repeat = false; }
}

// (NXGLUE_DEBUG_LOG=prof) the present's time by part, per frame in the fps line ("present/frame"): submit = the frame's
// last work submitted, acquire = frame slot + window image (waits included), scale = output scale / widescreen /
// dynamic resolution, blit = the game image into the window (FSR / blit / AA recording), overlay = menu_render (ImGui),
// end = the window image's submission + vkQueuePresentKHR, rest = test hooks and the fps line
enum { PP_SUBMIT, PP_ACQUIRE, PP_SCALE, PP_BLIT, PP_OVERLAY, PP_END, PP_REST, PP_N };
static int pp_on = -1;
static uint64_t pp_ns[PP_N], pp_frames, pp_t;
static void pp_mark(int part) {
    if (!pp_on) return;
    uint64_t t = gfxhost__now_ns();
    pp_ns[part] += t - pp_t;
    pp_t = t;
}
static const char *pp_text(void) {
    static char s[192];
    s[0] = 0;
    if (!pp_on || !pp_frames) return s;
    double f = (double)pp_frames * 1e6;
    snprintf(s, sizeof s, " | present/frame submit %.3f acquire %.3f scale %.3f blit %.3f overlay %.3f end %.3f rest %.3f ms",
             pp_ns[PP_SUBMIT] / f, pp_ns[PP_ACQUIRE] / f, pp_ns[PP_SCALE] / f, pp_ns[PP_BLIT] / f, pp_ns[PP_OVERLAY] / f,
             pp_ns[PP_END] / f, pp_ns[PP_REST] / f);
    memset(pp_ns, 0, sizeof pp_ns);
    pp_frames = 0;
    return s;
}

// ---- frame interpolation's in-betweens (runtime/nvn/interp.c; Metal: metal.m ip_present, with a presenter thread)
// Inline: before a game frame's image, its in-betweens (between the previous frame and this one) are made - each a
// replay of the frame's lists with blended uniforms into the game's own targets - and presented, each with the
// previous image's placement; FIFO (present_mode) shows each for one refresh. The frame's image is set aside first
// (a copy) and put back before it is presented. In-betweens per frame: the refresh rate over the game's 60, less one
// (120 Hz: 1, 240 Hz: 3), from 100 Hz.
static struct { bool ok; float vx, vy, vw, vh, pv[8]; } ip_place;  // (the last image's placement in the window)
static VkImage ip_held;
static VmaAllocation ip_held_mem;
static uint32_t ip_held_w, ip_held_h;
static VkFormat ip_held_fmt;
static bool ip_hold(TexBackend *b, bool restore) {  // false: no copy (no memory)
    if (!restore && (!ip_held || ip_held_w != b->width || ip_held_h != b->height || ip_held_fmt != b->format)) {
        if (ip_held) { rec_drain(); gfxhost__vk_device_idle(); vmaDestroyImage(g_vk.vma, ip_held, ip_held_mem); ip_held = VK_NULL_HANDLE; }
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = b->format,
                                .extent = {b->width, b->height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &ip_held, &ip_held_mem, NULL) != VK_SUCCESS) { ip_held = VK_NULL_HANDLE; return false; }
        ip_held_w = b->width, ip_held_h = b->height, ip_held_fmt = b->format;
        VkCommandBuffer cb = vk_cmd();
        VkImageMemoryBarrier2 ib = VKI(ImageMemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                    .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = ip_held,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
        VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib);
        rec_CmdPipelineBarrier2(cb, &di);
    }
    if (!ip_held) return false;
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkImageCopy r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .extent = {b->width, b->height, 1}};
    if (restore) rec_CmdCopyImage(cb, ip_held, VK_IMAGE_LAYOUT_GENERAL, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    else rec_CmdCopyImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, ip_held, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    vk_full_barrier(cb);
    return true;
}
// A port's HUD layers (gfxhost_hud.h, src/nvn/hud_layers.c), over the game image in its viewport (vx, vy, vw, vh), under
// the debug HUD, the notices, the menu and the port's overlay. Only while gfxhost__hud_layers_live (one branch a present
// otherwise). New pixels are copied outside the window image's rendering (suspended for it: rare).
static void hud_layers_present(VkCommandBuffer cb, float vx, float vy, float vw, float vh) {
    static HudLayerSnap snap;  // (the render thread's copy: one present at a time)
    gfxhost__hud_layers_frame(gfxhost__now_ns(), vx, vy, vw, vh, &snap);
    HudGpuCtx c = {.dev = g_vk.dev, .phys = g_vk.phys, .pcache = g_vk.pcache, .fmt = g_vk.sc_format, .ext = g_vk.sc_extent,
                   .vids = g_vk.vids, .pending_seq = vk_pending_seq, .completed_seq = vk_completed_seq, .wait_seq = vk_wait_seq};
    if (snap.nup) {
        vk_frame_suspend();
        gfxhost__hud_layers_upload(&c, cb, &snap);   // (the same command buffer: vk_cmd)
        vk_frame_resume();
    }
    extern StereoCfg g_vk_stereo;   // (exec_present.c vk_present_draw: this present's 3D rows)
    if (__builtin_expect(g_vk_stereo.mode == STEREO_SBS || g_vk_stereo.mode == STEREO_TB, 0)) {
        // 3D (VR V1 S1): the port's HUD layers once per eye at screen depth (zero disparity), squeezed into each half
        static HudLayerSnap eye;
        eye.n = snap.n, eye.nup = 0;
        memcpy(eye.ver, snap.ver, sizeof eye.ver);
        for (int slot = 0; slot < 2; slot++) {
            for (int i = 0; i < snap.n; i++) {
                const HudQuad *q = &snap.q[i];
                StereoRect r = stereo_to_half(g_vk_stereo.mode, (int)g_vk.sc_extent.width, (int)g_vk.sc_extent.height, slot,
                                              (StereoRect){q->x0, q->y0, q->x1 - q->x0, q->y1 - q->y0});
                eye.q[i] = *q;
                eye.q[i].x0 = r.x, eye.q[i].y0 = r.y, eye.q[i].x1 = r.x + r.w, eye.q[i].y1 = r.y + r.h;
            }
            gfxhost__hud_layers_record(&c, cb, &eye);
        }
        return;
    }
    gfxhost__hud_layers_record(&c, cb, &snap);
}

static void ip_present_mid(TexBackend *b) {  // an in-between in b (the game's image), placed as the last image
    static const float black[4] = {0, 0, 0, 1};
    if (vk_frame_begin_lazy(black)) {
        VkCommandBuffer cb = vk_cmd();
        vk_present_draw(cb, b, ip_place.vx, ip_place.vy, ip_place.vw, ip_place.vh, ip_place.pv);
        if (__atomic_load_n(&gfxhost__hud_layers_live, __ATOMIC_RELAXED)) hud_layers_present(cb, ip_place.vx, ip_place.vy, ip_place.vw, ip_place.vh);
        window->overlay((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height, -1);   // (the port's menu)
        gfxhost__fg_space();
        vk_frame_end(NULL);
    }
}
// The frame generation seam's window side (fg.h GfxhostFgEnv): the in-betweens are drawn into the game's image b,
// which is held aside around them, and each goes through window composition like the frame's own image.
static double fg_refresh_hz(void *ctx, uint32_t *display) { (void)ctx; return window->refresh_hz(display); }
static bool fg_hold(void *ctx, bool restore) { return ip_hold(ctx, restore); }
static void fg_present_mid(void *ctx) { ip_present_mid(ctx); }
static void fg_wait_ns(void *ctx, uint64_t ns) { (void)ctx; WAITING(gfxhost__sleep_rel_ns(ns)); }

void (*gfxhost__core_on_frame_image)(uint64_t frame, VkImage image, VkFormat format, uint32_t w, uint32_t h);
void (*gfxhost__core_render_scale)(uint32_t guest_w, uint32_t guest_h, float *sx, float *sy);
VkResult (*gfxhost__core_queue_submit2)(const VkSubmitInfo2 *si, VkFence fence);
void (*gfxhost__core_device_lost)(const char *why);

// The GPU side of a present (the render thread when it's on, rqueue.c): the present pass, the overlay, shots.
// frame: the number of this present (the game thread's frame when it was queued).
extern int gfxhost__hud_mode;
void gfxhost__hud_draw(VkCommandBuffer cb);
void gfxhost__hud_note_frame(uint32_t tex_w, uint32_t tex_h, double sx, double sy);
void gfxhost__menu_draw(VkCommandBuffer cb);            // (vulkan/hud.c: the in-game menu, src/nvn/menu.c)
extern int gfxhost__toast_live;                         // (src/nvn/toast.c: non-zero while a notice is queued or up)
void gfxhost__toast_draw(VkCommandBuffer cb);           // (vulkan/hud.c: the notices, gfxhost_toast.h)
extern _Atomic int gfxhost__menu_visible;
void gfxhost__picker_draw(VkCommandBuffer cb);          // (vulkan/picker_draw.c: the quick picker, src/nvn/picker.c)
void gfxhost__osk_draw(VkCommandBuffer cb);             // (vulkan/osk_draw.c: the on-screen keyboard, src/nvn/text.c)
void backend_present_now(NvnTexture *t, uint64_t frame) {
    if (pp_on < 0) pp_on = gfxhost__env_on("NXGLUE_DEBUG_LOG:prof", 0);
    if (pp_on) pp_t = gfxhost__now_ns();
    extern void vk_ctd_flush_all(void);  // (exec.c: texture clears held for the next pass are done before the frame ends)
    vk_ctd_flush_all();
    TexBackend *b = vk_tex(t, true);
    b->presented = true;
    vk_end_pass();
    // (an outside renderer's image, gfxhost_vk_external.h: its layout to GENERAL after the port's writes; one compare otherwise)
    const bool ext = __builtin_expect(gfxhost__ext_is(t), 0);
    if (ext) {   // (HOST_ABI 48: an HDR frame is drawn from the library's converted copy; hdr_src_nits its encode range)
        b = gfxhost__ext_begin(t, rq_on() ? rq_present_is_repeat() : direct_repeat, &hdr_src_nits);
        b->presented = true;
    }
    {   // NXGLUE_DEBUG_LOG=log_present_src=1: the presented texture vs the last big colour target, every 120 frames and on a change
        static int on = -1; static NvnTexture *lt; static TexBackend *lb; static bool lstale;
        if (on < 0) on = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_present_src", 0);
        if (on) {
            bool stale = frame > b->dbg_rt_frame + 2;
            if (!(frame % 120) || t != lt || b != lb || stale != lstale)
                LOG("[present-src] frame %llu: tex %p addr %#llx %ux%u fmt %#x backend %p img %p last rt frame %llu%s | last big rt %p addr %#llx %ux%u fmt %#x backend %p frame %llu\n",
                    (unsigned long long)frame, (void *)t, (unsigned long long)t->addr, t->width, t->height, t->format, (void *)b,
                    (void *)b->image, (unsigned long long)b->dbg_rt_frame, stale ? " STALE" : "", (void *)g_dbg_big_rt,
                    g_dbg_big_rt ? (unsigned long long)g_dbg_big_rt->addr : 0ull, g_dbg_big_rt ? g_dbg_big_rt->width : 0,
                    g_dbg_big_rt ? g_dbg_big_rt->height : 0, g_dbg_big_rt ? g_dbg_big_rt->format : 0, (void *)g_dbg_big_rt_b,
                    (unsigned long long)g_dbg_big_rt_frame);
            lt = t, lb = b, lstale = stale;
        }
    }
    // the frame's work goes to the GPU now, in a submission of its own: it starts while we wait for the window's image.
    // Its GPU time is counted, and the window image's submission's from after its wait (exec.c gpu_timer_add)
    if (__builtin_expect(g_rt_on > 0, 0) && !(rq_on() ? rq_present_is_repeat() : direct_repeat)) rt_frame_end(frame);   // (exec_rt.c: structures, debug view)
    renderer_submit();
    pp_mark(PP_SUBMIT);
    if (!(rq_on() ? rq_present_is_repeat() : direct_repeat)) gfxhost__drs_frame_end(frame);   // (../drs_watch.c: the scene size watch, [drs] lines)
    if (gfxhost__dh_enabled() && !(rq_on() ? rq_present_is_repeat() : direct_repeat))   // (NXGLUE_DEBUG_TRACE=drawhist: the frame closes, a cut marks the record)
        gfxhost__dh_frame_end(frame);
    if (__builtin_expect(g_mv_on > 0, 0) && !(rq_on() ? rq_present_is_repeat() : direct_repeat)) mv_frame_end(frame);   // (exec_mv.c)
    if (__builtin_expect(g_split_on > 0, 0) && !(rq_on() ? rq_present_is_repeat() : direct_repeat)) split_frame_end(t, frame);   // (exec_split.c)
    if (gfxhost__fg_backend() && !ext) {   // frame generation (not over an outside renderer's image: it would write into it) (fg.h): the seam, after the game's image, before window composition
        GfxhostFgEnv e = {.ctx = b, .out = b, .can_mid = ip_place.ok && b && b->image && b->depth <= 1 && b->layers <= 1,
                          .refresh_hz = fg_refresh_hz, .hold = fg_hold, .present_mid = fg_present_mid, .wait_ns = fg_wait_ns};
        gfxhost__fg_present(&e, frame, total_frames, rq_on() ? rq_present_is_repeat() : direct_repeat);
    }
    static const float black[4] = {0, 0, 0, 1};
    // render skip (render_skip; exec.c frameskip_exec.h): a skipped tick - its work is submitted, no window image or present
    extern bool gfxhost__fs_present(TexBackend *pb, bool repeat);
    bool fs_skipped = gfxhost__fs_present(b, rq_on() ? rq_present_is_repeat() : direct_repeat);
    if (!fs_skipped) gfxhost__fps_cap_wait();   // (fps_cap, the [video] list: presents at least 1/n s apart; off: returns at once)
    uint64_t t0 = gfxhost__now_ns();
    bool have = !fs_skipped && vk_frame_begin_lazy(black);
    pp_mark(PP_ACQUIRE);
    uint64_t nd = gfxhost__now_ns() - t0;
    if (nd > 30000000) {
        static int warned;
        if (warned++ < 20) LOG("[vk] acquire blocked %llums\n", (unsigned long long)(nd / 1000000));
    }
    if (have) {
        double dw = g_vk.sc_extent.width, dh = g_vk.sc_extent.height;
        // render scale + placement in the window: runtime/nvn/output_scale.c (Video tab "Internal resolution");
        // GPU time since the last frame (exec.c's GPU timer; -1 without one: dynamic resolution goes by frame times):
        // the game's submissions and the window image's (NXGLUE_DEBUG_FEATURE=dynres_count_present=0: the game's only, as before)
        static int count_present = -1;
        if (count_present < 0) count_present = !gfxhost__getenv("NXGLUE_DEBUG_FEATURE:dynres_count_present") || atoi(gfxhost__getenv("NXGLUE_DEBUG_FEATURE:dynres_count_present"));
        static uint64_t sp_prev[4], wt_prev[4], cw_prev;
        static bool sp_have;
        uint64_t sp[4], wt[4];
        for (int i = 0; i < 4; i++) wt[i] = __atomic_load_n(&g_vk_frame_waits[i], __ATOMIC_RELAXED);  // ([2], [3]: the recorder's)
        double game_ms = -1, win_ms = -1;
        if (vk_gpu_split_ns(sp)) {
            uint64_t cw = vk_cum_wait_ns();
            if (sp_have) {
                double game = (sp[0] - sp_prev[0]) / 1e6, win = (sp[1] - sp_prev[1]) / 1e6;
                // A GPU timer that yields no valid samples (a driver that writes 0 for a stage: every sample is dropped as
                // nonsense in exec.c gpu_timer_add): after GPU_TIMER_DEAD_FRAMES frames with no GPU time at all, dynamic
                // resolution goes by frame times (-1) until samples come back. Logged once.
                enum { GPU_TIMER_DEAD_FRAMES = 120 };
                static unsigned dead_frames;
                static bool dead_logged;
                if (game + win > 0) {
                    if (dead_frames >= GPU_TIMER_DEAD_FRAMES) LOG("[vk] GPU timer samples are back: dynamic resolution goes by GPU time again\n");
                    dead_frames = 0;
                } else if (dead_frames < ~0u) dead_frames++;
                bool dead = dead_frames >= GPU_TIMER_DEAD_FRAMES;
                if (dead && !dead_logged) {
                    dead_logged = true;
                    LOG("[vk] GPU timer on but no valid samples for %d frames: dynamic resolution goes by frame times\n", GPU_TIMER_DEAD_FRAMES);
                }
                if (!dead) {
                    game_ms = game, win_ms = count_present ? win : -1;
                    double slotw = (wt[0] - wt_prev[0]) / 1e6;
                    DynSplit ds = {game, win, (sp[2] - sp_prev[2]) / 1e6, (double)(sp[3] - sp_prev[3]), slotw,
                                   (wt[1] - wt_prev[1]) / 1e6, (wt[2] - wt_prev[2]) / 1e6,
                                   fmax(0, (cw - cw_prev) / 1e6 - slotw), count_present != 0};
                    output_scale_note_split(&ds);
                }
            }
            memcpy(sp_prev, sp, sizeof sp);
            memcpy(wt_prev, wt, sizeof wt_prev);
            cw_prev = cw;
            sp_have = true;
        }
        OutScale os;
        output_scale_set_repeat(rq_on() ? rq_present_is_repeat() : direct_repeat);   // (a repeat is not a sample: adaptive.c)
        // GFXHOST_WIDE=1 (a port profile value: the port widened the game's camera to the window's shape, Hor+): the
        // frame-shaped targets are allocated wider by the window's shape over 16:9 and the image fills the window
        // (output_scale reshape; draws into the presented image keep the UI in a centred 16:9 box, exec_draw.c)
        // The Aspect row (research/aspect-narrow-design-20261202.md §4.3; aspect_layout.h): the player's mode, resolved
        // against what the port offers. Profile values: GFXHOST_ASPECT_FILL none|wide|narrow|both (the port widens /
        // narrows its camera to the window; GFXHOST_WIDE=1 is its alias "wide", and then fill is the row's default),
        // GFXHOST_ASPECT_CROP=1 (the port's split was verified: crop / zoom offered), GFXHOST_ASPECT_CROP_MAX 0..1.
        // A mode the port does not offer for this window shows fit.
        static int asp_fill = -1, asp_crop, asp_wide;
        static double asp_cmax = 1;
        if (asp_fill < 0) {
            const char *f = gfxhost__getenv("GFXHOST_ASPECT_FILL"), *c = gfxhost__getenv("GFXHOST_ASPECT_CROP"),
                       *m = gfxhost__getenv("GFXHOST_ASPECT_CROP_MAX"), *w = gfxhost__getenv("GFXHOST_WIDE");
            asp_fill = !f ? 0 : !strcmp(f, "wide") ? 1 : !strcmp(f, "narrow") ? 2 : !strcmp(f, "both") ? 3 : 0;
            asp_wide = w && atoi(w) > 0;
            if (asp_wide) asp_fill |= 1;
            asp_crop = c && atoi(c) > 0;
            asp_cmax = m && *m ? fmin(1, fmax(0, atof(m))) : 1;
            if (asp_fill || asp_crop)
                LOG("[aspect] the port offers fill %s, crop %s (most %.2f of the way to cover)\n",
                    asp_fill == 3 ? "both" : asp_fill == 2 ? "narrow" : asp_fill ? "wide" : "none", asp_crop ? "on" : "off", asp_cmax);
        }
        int32_t av[3];
        gfxhost__sv_aspect(av);   // (the row: mode, zoom %, set by the player / ini / env)
        bool wwin = dw * 9 > dh * 16 * 1.01, nwin = dw * 9 < dh * 16 * 0.99;
        bool fill_ok = (wwin && (asp_fill & 1)) || (nwin && (asp_fill & 2));
        int amode = av[0];
        if (!av[2] && asp_wide) amode = ASPECT_FILL;   // (GFXHOST_WIDE=1: fill unless the player chose)
        if (amode == ASPECT_AUTO) amode = fill_ok ? ASPECT_FILL : asp_crop ? ASPECT_ZOOM : ASPECT_FIT;
        if ((amode == ASPECT_FILL && !fill_ok) || ((amode == ASPECT_CROP || amode == ASPECT_ZOOM) && !asp_crop)) amode = ASPECT_FIT;
        {   // (gfxhost_camera_aspect: the window's shape under fill, else 16:9; one relaxed store per present)
            float cam = amode == ASPECT_FILL && dh > 0 ? (float)(dw / dh) : 16.0f / 9.0f;
            uint32_t cb;
            memcpy(&cb, &cam, sizeof cb);
            __atomic_store_n(&gfxhost__camera_aspect_bits, cb, __ATOMIC_RELAXED);
        }
        output_scale_set_zoom(av[1] / 100.0, asp_cmax, 0, 0);
        // (an outside renderer's GPU work is not in the GPU timer: its frames go by frame times, HOST_ABI 46, or by the GPU
        // time it measured itself and handed with the frame, gpu_ms, plus the window step's, HOST_ABI 48)
        double ext_ms = ext ? gfxhost__ext_gpu_ms() : -1;
        output_scale(dw, dh, amode, gfxhost__now_ns() / 1e9, ext ? ext_ms : game_ms, ext && ext_ms < 0 ? -1 : win_ms, &os);
        static int last_amode = -1;
        if (amode != last_amode) {
            LOG("[aspect] %s (row %s, zoom %d%%) at %.0fx%.0f\n", aspect_name(amode), av[0] == ASPECT_AUTO ? "auto" : aspect_name(av[0]),
                av[1], dw, dh);
            last_amode = amode;
        }
        // (crop / zoom) the frame shows its latched layout (aspect_present_source): the presented texture's (its draws'
        // UI squeeze), else the frame's (the UI base was squeezed and copied into the presented image: the chain
        // "presented <- U"), the last one on a repeat; none (the split in doubt, or the UI not squeezed this frame): the
        // whole image in the fit box
        bool arepeat = rq_on() ? rq_present_is_repeat() : direct_repeat;
        static AspectLive a_last;
        if (os.aspect == ASPECT_CROP || os.aspect == ASPECT_ZOOM) {
            const TexBackend *lb = (const TexBackend *)t->backend;
            AspectLive a = {0};
            int asrc = aspect_present_source(g_asp_gen, lb ? lb->asp_gen : 0u, lb && lb->asp_k < 0.999f, g_asp_frame_gen);
            if (asrc == 2) {
                a.on = 1, a.k = lb->asp_k;
                memcpy(a.uv, lb->asp_uv, sizeof a.uv), memcpy(a.vis, lb->asp_vis, sizeof a.vis);
            } else if (asrc == 1) {   // (g_asp_live is the latched layout until this present publishes the next one, below)
                a.on = 1, a.k = g_asp_live.k;
                memcpy(a.uv, g_asp_live.uv, sizeof a.uv), memcpy(a.vis, g_asp_live.vis, sizeof a.vis);
            } else if (arepeat) a = a_last;
            static int asrc_last = -1, asrc_logs;
            if (!arepeat && asrc != asrc_last && asrc_logs < 16) {   // (diagnostics: which latch the crop shows, on a change)
                asrc_logs++, asrc_last = asrc;
                LOG("[aspect] frame %llu: the present shows %s\n", (unsigned long long)frame,
                    asrc == 2 ? "the presented image's UI squeeze" : asrc == 1 ? "the frame's UI squeeze (copied into the presented image)"
                                                                       : "the fit box (no UI squeeze this frame)");
            }
            if (!a.on) {
                double fit = fmin(dw / 1920.0, dh / 1080.0);
                a.uv[0] = a.uv[1] = 0, a.uv[2] = a.uv[3] = 1;
                a.vis[2] = (float)(1920.0 * fit), a.vis[3] = (float)(1080.0 * fit);
                a.vis[0] = (float)((dw - a.vis[2]) * 0.5), a.vis[1] = (float)((dh - a.vis[3]) * 0.5);
            }
            a_last = a;
            os.vx = a.vis[0], os.vy = a.vis[1], os.vw = a.vis[2], os.vh = a.vis[3];
            for (int i = 0; i < 4; i++) os.uv[i] = a.uv[i];
        }
        if (!arepeat) {   // (the next frame's draws latch this)
            g_asp_gen++;
            AspectLive *l = &g_asp_live;
            extern int g_split_crop_ok;
            l->on = (os.aspect == ASPECT_CROP || os.aspect == ASPECT_ZOOM) && os.ui_k < 0.999 && g_split_crop_ok;
            l->k = (float)os.ui_k, l->cx = (float)os.ui_cx, l->cy = (float)os.ui_cy;
            if (l->on) {   // (output_scale's own rect and uv for crop / zoom, before the latch above replaced them)
                AspectLayout al;
                aspect_layout(dw, dh, os.aspect, av[1] / 100.0, asp_cmax, 0, 0, &al);
                l->uv[0] = (float)al.uv_x, l->uv[1] = (float)al.uv_y, l->uv[2] = (float)al.uv_w, l->uv[3] = (float)al.uv_h;
                l->vis[0] = (float)al.vis_x, l->vis[1] = (float)al.vis_y, l->vis[2] = (float)al.vis_w, l->vis[3] = (float)al.vis_h;
            }
        }
        double sx = os.sx, sy = os.sy, vx = os.vx, vy = os.vy, vw = os.vw, vh = os.vh;
        if (ext) {   // (its own aspect inside the game's place; HOST_ABI 46: the render size hint from that place)
            gfxhost__ext_place(t, &vx, &vy, &vw, &vh);
            gfxhost__ext_note_scale(os.vh, os.e, os.g_h * os.ay, output_scale_dynamic_floor());
        }
        output_scale_log((unsigned long long)frame, dw, dh, &os);  // (diagnostics: [scale] on a change)
        display_note_scale(&os);
        float crop[4] = {0, 0, 1, 1};  // uv origin and size: the part of the image presented (all of it)
        {   // (NXGLUE_DEBUG_FEATURE=tex_size_alias) a smaller view of a larger texture's memory: its top-left part
            extern void renderer_texture_user_part(NvnTexture *t, float *fx, float *fy);
            renderer_texture_user_part(t, &crop[2], &crop[3]);
            if (ext) gfxhost__ext_part(&crop[2], &crop[3]);   // (HOST_ABI 46: the frame's content part)
        }
        // (aspect crop / zoom: output_scale's uv, the visible middle of the image; all of it otherwise)
        crop[0] += (float)os.uv[0] * crop[2], crop[1] += (float)os.uv[1] * crop[3];
        crop[2] *= (float)os.uv[2], crop[3] *= (float)os.uv[3];
        extern void renderer_set_alloc_scale(float ax, float ay);
        renderer_set_alloc_scale((float)os.ax, (float)os.ay);
#if GFXHOST_STEREO_BUILD   // (x86 builds: the 3D size request moves the window after the first UI image; Arm: as before)
        extern void renderer_ui_note_window(uint32_t w, uint32_t h);
        renderer_ui_note_window(g_vk.sc_extent.width, g_vk.sc_extent.height);   // (the UI images' scale follows the window)
#endif
        renderer_set_scale((float)sx, (float)sy);
        pp_mark(PP_SCALE);
        if (gfxhost__hud_mode == 3) gfxhost__hud_note_frame(t->width, t->height, os.sx, os.sy);  // (HUD_FULL: the resolutions line)
        VkCommandBuffer cb = vk_cmd();
        float pv[8] = {renderer_origin_lower_left() && !ext ? 1.0f : 0.0f, 0, 0, 0, crop[0], crop[1], crop[2], crop[3]};
        memcpy(g_shot_crop, crop, sizeof crop);
        ip_place.ok = true, ip_place.vx = (float)vx, ip_place.vy = (float)vy, ip_place.vw = (float)vw, ip_place.vh = (float)vh;
        memcpy(ip_place.pv, pv, sizeof ip_place.pv);
        vk_present_draw(cb, b, (float)vx, (float)vy, (float)vw, (float)vh, pv);
        if (ext) gfxhost__ext_screens_draw(cb);   // (HOST_ABI 45: an outside renderer's other screens, beside or over it)
        pp_mark(PP_BLIT);
        if (__atomic_load_n(&gfxhost__hud_layers_live, __ATOMIC_RELAXED)) {   // (a port's layers: gfxhost_hud.h)
            double hx = vx, hy = vy, hw = vw, hh = vh;
            if (os.aspect == ASPECT_CROP || os.aspect == ASPECT_ZOOM) {   // (crop / zoom: the UI rect, the fit box)
                double fit = fmin(dw / 1920.0, dh / 1080.0);
                hw = 1920.0 * fit, hh = 1080.0 * fit, hx = (dw - hw) * 0.5, hy = (dh - hh) * 0.5;
            }
            hud_layers_present(cb, (float)hx, (float)hy, (float)hw, (float)hh);
        }  // (a port's layers: gfxhost_hud.h)
        if (gfxhost__hud_mode) gfxhost__hud_draw(cb);  // (NXGLUE_HUD: vulkan/hud.c; the mode is -1 until the first present reads it)
        if (__atomic_load_n(&gfxhost__toast_live, __ATOMIC_RELAXED)) gfxhost__toast_draw(cb);  // (notices, HUD off too: gfxhost_toast.h)
        if (gfxhost__menu_visible) gfxhost__menu_draw(cb);  // (the in-game menu while it is up: gfxhost_menu.h)
        if (gfxhost__picker_visible) gfxhost__picker_draw(cb);  // (the quick picker while it is up: gfxhost_picker.h)
        if (gfxhost__text_visible) gfxhost__osk_draw(cb);  // (the on-screen keyboard while it is up: gfxhost_text.h)
        // (the port's menu: LAS Recomp's ImGui records through vk_overlay_begin / vk_overlay_end, when it draws anything)
        window->overlay((void *)cb, g_vk.sc_extent.width, g_vk.sc_extent.height, (int64_t)frame);
        pp_mark(PP_OVERLAY);
        // NXGLUE_DEBUG_SHOT=window_shot=<frame>: build/window.png; =<frame>,<frame>,... (up to 16): build/window_<frame>.png each,
        // NXGLUE_DEBUG_SHOT=exit_after_shot after the last (menu tests: several states of the window in one run)
        static long win_shot[16];
        static int n_win_shot = -1;
        if (n_win_shot < 0) {
            n_win_shot = 0;
            const char *e = gfxhost__getenv("NXGLUE_DEBUG_SHOT:window_shot");
            for (const char *p = e; p && *p && n_win_shot < 16;) {
                long v = strtol(p, (char **)&p, 10);
                if (v > 0) win_shot[n_win_shot++] = v;
                if (*p == ',') p++; else break;
            }
        }
        int shot_i = -1;
        long shot_max = 0;
        for (int i = 0; i < n_win_shot; i++) {
            if ((long)frame + 1 == win_shot[i]) shot_i = i;
            if (win_shot[i] > shot_max) shot_max = win_shot[i];
        }
        char shot_path[64];
        if (n_win_shot > 1) snprintf(shot_path, sizeof shot_path, "build/window_%ld.png", shot_i >= 0 ? win_shot[shot_i] : 0L);
        else snprintf(shot_path, sizeof shot_path, "build/window.png");
        gfxhost__fg_space();   // (the frame's own present: spaced after its in-betweens, fg.c)
        const char *text_shot = gfxhost__text_visible && shot_i < 0 ? gfxhost__text_shot_path() : NULL;  // (NXGLUE_DEBUG_SHOT=text_shot)
        vk_frame_end(shot_i >= 0 ? shot_path : text_shot);
        if (shot_i >= 0 && win_shot[shot_i] == shot_max && gfxhost__env_on("NXGLUE_DEBUG_SHOT:exit_after_shot", 0)) exit_after_shot();
    } else {
        renderer_submit();
    }
    pp_mark(PP_END);
    pp_frames++;
    extern void vk_prof_frame(uint64_t frame, uint64_t present_ns);
    vk_prof_frame(frame, gfxhost__now_ns() - t0);
    frames++;
    static long shot_every = -1;
    if (shot_every < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_SHOT:screenshot_every"); shot_every = e ? atol(e) : 0; }
    {   // NXGLUE_DEBUG_LOG=gpuprof_at=<frame>[,<frame>...]: GPU time per pass of those frames ("[gpuprof]" in the log)
        extern bool g_gpuprof_frame;
        extern void vk_gpuprof_report(void);
        if (g_gpuprof_frame) { g_gpuprof_frame = false; vk_gpuprof_report(); }
        // NXGLUE_DEBUG_LOG=gpuprof_file=<path>: on demand - when that file appears (checked once a second) it is removed and
        // 10 frames half a second apart are profiled (an A/B at one spot: touch the file while standing still)
        static const char *pf;
        static int pf_init;
        static uint64_t pf_next, pf_left;
        if (!pf_init) { pf_init = 1; pf = gfxhost__getenv("NXGLUE_DEBUG_LOG:gpuprof_file"); }
        if (pf && !pf_left && frame % 60 == 0 && access(pf, F_OK) == 0) {
            unlink(pf);
            pf_left = 10, pf_next = frame + 1;
            LOG("[gpuprof] on demand: 10 frames from %llu\n", (unsigned long long)pf_next);
        }
        if (pf_left && frame == pf_next) { g_gpuprof_frame = true; pf_left--; pf_next = frame + 30; }
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:gpuprof_at");
        for (const char *p = e; p && *p;) {
            long at = strtol(p, (char **)&p, 10);
            if (at == (long)frame) { g_gpuprof_frame = true; break; }
            if (*p == ',') p++; else break;
        }
    }
    if (g_debug_frame) LOG("===== debug frame %llu =====\n", (unsigned long long)frame);
    {   // NXGLUE_DEBUG_SHOT=shot_at=<frame>,<frame>,... (ascending): the game image at those frames -> <dir>/frame_N.png
        static const char *next;
        static int init;
        static const char *dir;  // NXGLUE_DEBUG_SHOT=shot_dir: the folder (default build/frames), so parallel runs need not share one
        if (!init) {
            init = 1; next = gfxhost__getenv("NXGLUE_DEBUG_SHOT:shot_at");
            dir = gfxhost__getenv("NXGLUE_DEBUG_SHOT:shot_dir");
            if (!dir || !*dir) dir = "build/frames";
            if (next) mkdir(dir, 0755);
        }
        while (next && *next) {
            long at = strtol(next, (char **)&next, 10);
            if ((long)frame < at) { while (next > gfxhost__getenv("NXGLUE_DEBUG_SHOT:shot_at") && next[-1] != ',') next--; break; }
            if ((long)frame == at) {
                char path[256];
                snprintf(path, sizeof path, "%s/frame_%05llu.png", dir, (unsigned long long)frame);
                renderer_save_texture_tex_async(b, path);  // (the PNG written on its own thread)
                extern TexBackend *g_vk_post_out;   // (exec_present.c) the upscaled / post-processed image as presented
                if (g_vk_post_out) {
                    snprintf(path, sizeof path, "%s/post_%05llu.png", dir, (unsigned long long)frame);
                    renderer_save_texture_tex_async(g_vk_post_out, path);
                }
            }
            if (*next == ',') next++;
        }
    }
    gfxhost__cap_present(t, b);  // capture / replay: the frame digest (src/capture/cap_vk.c; one branch when off)
    static long shot_from = -1;
    if (shot_from < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_SHOT:screenshot_from"); shot_from = e ? atol(e) : 0; }
    if (shot_every && frame % shot_every == 0 && (long)frame >= shot_from) {
        char path[256];
        if (shot_from) mkdir("build/frames", 0755);
        snprintf(path, sizeof path, shot_from ? "build/frames/frame_%05llu.png" : "build/frame_%05llu.png",
                 (unsigned long long)frame);
        renderer_save_texture_tex(b, path);
        // a series (SCREENSHOT_FROM) runs on until NXGLUE_DEBUG_SHOT=window_shot exits
        if (gfxhost__env_on("NXGLUE_DEBUG_SHOT:exit_after_shot", 0) && !shot_from) exit_after_shot();
    }
    double now = (gfxhost__now_ns() / 1000000) / 1000.0;
    static double fps_iv = -1, prev_present, max_gap;
    if (fps_iv < 0) fps_iv = gfxhost__getenv("NXGLUE_DEBUG_LOG:fps_interval") ? atof(gfxhost__getenv("NXGLUE_DEBUG_LOG:fps_interval")) : 2.0;
    if (prev_present > 0 && now - prev_present > max_gap) max_gap = now - prev_present;
    static double hitch_ms = -1;  // NXGLUE_DEBUG_LOG=log_hitch_ms=<ms>: every present gap over that (tests: hitches per run)
    if (hitch_ms < 0) hitch_ms = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_hitch_ms") ? atof(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_hitch_ms")) : 0;
    if (hitch_ms > 0 && prev_present > 0 && (now - prev_present) * 1000 > hitch_ms)
        LOG("[hitch] t=%.2f frame %llu gap %.0f ms\n", now, (unsigned long long)frame, (now - prev_present) * 1000);
    prev_present = now;
    pp_mark(PP_REST);  // (the fps line itself is not counted)
    if (now - last_fps_time >= fps_iv) {
        double gms = 0, gp90 = 0;
        uint32_t gn = vk_gpu_frame_stats(&gms, &gp90);  // (this interval's frames: read here even in the first, to reset)
        char gtxt[96];
        if (!gn && !vk_gpu_split_ns((uint64_t[4]){0})) snprintf(gtxt, sizeof gtxt, " gpu=n/a");
        else if (!gn) snprintf(gtxt, sizeof gtxt, " gpu_ms_med=- gpu_ms_p90=- gpu_n=0");
        else snprintf(gtxt, sizeof gtxt, " gpu_ms_med=%.2f gpu_ms_p90=%.2f gpu_n=%u", gms, gp90, gn);
        if (last_fps_time > 0)
            LOG(gfxhost__bench_unlock() ? "[vk] t=%.1f frame %llu %.1f fps max %.0fms level %s (%s%s)%s [bench-unlock: faster than real time]\n"
                                        : "[vk] t=%.1f frame %llu %.1f fps max %.0fms level %s (%s%s)%s\n", now, (unsigned long long)frame,
                frames / (now - last_fps_time), max_gap * 1000.0, "", renderer_stats(), pp_text(), gtxt);
        max_gap = 0;
        frames = 0;
        last_fps_time = now;
    }
    if (__builtin_expect(gfxhost__bench_unlock(), 0)) {   // (bench uncap: achieved fps + per-thread busy ms every second)
        static double b_t0;
        static uint64_t b_frames;
        b_frames++;
        if (b_t0 <= 0) {
            char z[8];
            b_t0 = now, b_frames = 0;
            gfxhost__hud_sys_bench_busy(z, sizeof z, 1, 1, NULL);   // (the first sample: the baseline)
        } else if (now - b_t0 >= 1.0) {
            char busy[640];
            double wall = now - b_t0, top_ms;
            gfxhost__hud_sys_bench_busy(busy, sizeof busy, wall, 8, &top_ms);
            LOG("[bench] t=%.1f fps=%.1f frames=%llu frame_ms=%.2f busiest_ms_per_frame=%.2f busy_ms_per_s: %s\n", now,
                (double)b_frames / wall, (unsigned long long)b_frames, b_frames ? wall * 1000.0 / (double)b_frames : 0.0,
                b_frames && top_ms >= 0 ? top_ms * wall / (double)b_frames : -1.0, busy);
            b_t0 = now, b_frames = 0;
        }
    }
    static double mem_at = 60.0;  // (memory in steady state: a minute in, then every 10 minutes)
    if (now >= mem_at) { vk_log_memory("playing"); gfxhost__regions_report("playing"); vk_exec_tables_report("playing"); mem_at = now + 600.0; }
    {   // NXGLUE_DEBUG_TUNE=mem_cap_mb=<n>: the process's GPU memory (every heap's usage, VK_EXT_memory_budget through VMA:
        // on an integrated GPU that is system memory RSS doesn't show) checked every half second; past n MB it ends
        // with a fatal error (shared test machines). The peak is logged every 10 s.
        static long cap = -1;
        static double cap_at, peak_at;
        static uint64_t peak;
        if (cap < 0) cap = gfxhost__mem_cap_mb(g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
        if (g_vk.vma && now >= cap_at) {
            cap_at = now + 0.5;
            const VkPhysicalDeviceMemoryProperties *mp;
            vmaGetMemoryProperties(g_vk.vma, &mp);
            VmaBudget bud[VK_MAX_MEMORY_HEAPS];
            vmaGetHeapBudgets(g_vk.vma, bud);
            uint64_t use = 0;
            for (uint32_t i = 0; i < mp->memoryHeapCount; i++) use += bud[i].usage;
            if (use > peak) peak = use;
            if (now >= peak_at) { peak_at = now + 10.0; LOG("[vk] memory peak: heapUsage %llu MB\n", (unsigned long long)(peak >> 20)); }
            if (cap > 0 && use > (uint64_t)cap << 20) {
                vk_log_memory("cap");
                FATAL("[vk] GPU memory %llu MB is over NXGLUE_DEBUG_TUNE=mem_cap_mb=%ld: stopping\n", (unsigned long long)(use >> 20), cap);
            }
        }
    }
    if (ext) gfxhost__ext_end(t, rq_on() ? rq_present_is_repeat() : direct_repeat);   // (the image's last read submitted: its release point)
    if (gfxhost__core_render_scale) {  // (an owner's render scale, D26: the next frames' scalable targets, lazily remade)
        extern void renderer_get_scale(float *sx, float *sy);
        extern void renderer_set_alloc_scale(float ax, float ay);
        float sx, sy;
        renderer_get_scale(&sx, &sy);
        gfxhost__core_render_scale(t->width, t->height, &sx, &sy);
        renderer_set_alloc_scale(sx, sy);
        renderer_set_scale(sx, sy);
    }
    if (gfxhost__core_on_frame_image && b->image && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {  // (an owner's target, D18)
        rec_drain();  // (the frame's submissions handed to the driver; the recorder idle while the owner submits)
        gfxhost__core_on_frame_image(frame, b->image, b->format, b->width, b->height);
    }
    if (gfxhost__core_on_frame_executed) {  // (an owner's frames, D16)
        extern uint64_t gfxhost__core_draws(void);
        static uint64_t draws_at;
        uint64_t d = gfxhost__core_draws();
        gfxhost__core_on_frame_executed(frame, d - draws_at);
        draws_at = d;
    }
}

// fps_target (fps_target.c, CONTRACTS §1.22): the display's refresh from the port's window (SDL3: wl_output's
// mode on Wayland, RandR on X11, the CRTC mode on KMS; <= 1 unknown: 60), read every 30 frames; NXGLUE_DEBUG_FACT=refresh_hz
// overrides it (tests). VRR: NXGLUE_DEBUG_TUNE=vrr = auto (default) | on | off. auto = the output reports VRR active now
// (vrr.c: the kernel's vrr_capable + VRR_ENABLED and the EDID range, read-only DRM ioctls, ~20 us), probed with the
// refresh, so a fullscreen toggle (KWin's Automatic policy) or a move to another output shows within 30 frames.
extern uint32_t gfxhost__game_present_interval;   // (entry/names.c)
static void fr_vrr_poll(int mode, double win_hz, bool *use) {
    static GfxhostVrr last;
    static bool last_use, logged;
    GfxhostVrr vs;
    if (mode != GFXHOST_VRR_OFF) gfxhost__vrr_probe(win_hz, &vs);
    else gfxhost__vrr_fill(&vs, NULL, 0, win_hz, "none");
    *use = gfxhost__vrr_use(mode, &vs);
    gfxhost__fr_vrr_range(*use && vs.known ? vs.min_hz : 0, *use && vs.known ? vs.max_hz : 0);
    if (logged && *use == last_use && vs.known == last.known && vs.capable == last.capable && vs.active == last.active &&
        vs.min_hz == last.min_hz && vs.max_hz == last.max_hz && !strcmp(vs.output, last.output)) return;
    char line[64];
    gfxhost__vrr_text(mode, &vs, line, sizeof line);
    LOG("[fps] %s%s; mode %.2f Hz, %d lit output%s%s\n", line, mode == GFXHOST_VRR_AUTO ? " (NXGLUE_DEBUG_TUNE=vrr auto)" : "",
        vs.mode_hz, vs.outputs, vs.outputs == 1 ? "" : "s", vs.outputs > 1 ? ": picked by refresh, then VRR active" : "");
    gfxhost__fr_vrr_publish(line);
    last = vs, last_use = *use, logged = true;
}
static void fr_pace(void) {
    if (!gfxhost__fr_active()) return;
    static double hz, hz_env = -1;
    static int vrr_mode = -1;
    static bool vrr;
    static uint32_t polled;
    if (hz_env < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FACT:refresh_hz");
        hz_env = e ? atof(e) : 0;
        vrr_mode = gfxhost__vrr_mode(gfxhost__getenv("NXGLUE_DEBUG_TUNE:vrr"));
    }
    if (polled++ % 30 == 0) {   // (the first frame, then every 30th)
        uint32_t did = 0;
        double r = window && window->refresh_hz ? window->refresh_hz(&did) : 0;
        hz = hz_env > 0 ? hz_env : r > 1 ? r : 0;   // (0: not known; the pacer paces it as 60 and the menu offers every rate)
        fr_vrr_poll(vrr_mode, r > 1 ? r : hz, &vrr);
    }
    uint64_t until = gfxhost__fr_frame(gfxhost__now_ns(), hz, vrr,
                                       __atomic_load_n(&gfxhost__game_present_interval, __ATOMIC_RELAXED), gfxhost__sv_fps_target());
    if (until) gfxhost__sleep_until_ns(until);
    gfxhost__fr_waited(gfxhost__now_ns());
}

// The game thread's side of a present: the frame counters and the per-frame hooks (input, pacing, test hooks).
static void present_hooks(void) {
    total_frames++;
    g_frame_counter++;
    if (window) window->presented(total_frames);   // (the port's input)
    static long slow_ms = -1;  // NXGLUE_DEBUG_TEST=sim_slow_frame_ms=<ms>: sleep per presented frame (simulate a slow machine)
    if (slow_ms < 0) slow_ms = gfxhost__getenv("NXGLUE_DEBUG_TEST:sim_slow_frame_ms") ? atol(gfxhost__getenv("NXGLUE_DEBUG_TEST:sim_slow_frame_ms")) : 0;
    static long slow_until = -1;  // NXGLUE_DEBUG_TEST=slow_frame_until=<frame>: the stall ends there (frame pacing recovery tests)
    if (slow_until < 0) slow_until = gfxhost__getenv("NXGLUE_DEBUG_TEST:slow_frame_until") ? atol(gfxhost__getenv("NXGLUE_DEBUG_TEST:slow_frame_until")) : 0;
    if (slow_ms > 0 && total_frames > 2600 && (!slow_until || (long)total_frames < slow_until)) gfxhost__sleep_ms((uint32_t)slow_ms);
    fr_pace();   // (fps_target: the library's frame-rate pacer, for a port that declared GFXHOST_FR_LIBRARY_PACES)
    gfxhost__host.frame_end(gfxhost__host.host_ctx, total_frames);   // (the port's per-frame work: LAS Recomp's warps, tests, save editor)
    static long debug_at = -1;
    if (debug_at < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:debug_frame"); debug_at = e ? atol(e) : 0; }
    if (gfxhost__host.debug_frame_request(gfxhost__host.host_ctx)) { debug_at = (long)total_frames + 1; }
    // NXGLUE_DEBUG_TRACE=debug_frames=<n> (with NXGLUE_DEBUG_TRACE=debug_frame / F9): dump n consecutive frames (build/pass_<frame>_NNN.png)
    static long debug_n = -1;
    if (debug_n < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:debug_frames"); debug_n = e && atol(e) > 1 ? atol(e) : 1; }
    g_debug_frame = debug_at && total_frames >= (uint64_t)debug_at && total_frames < (uint64_t)debug_at + (uint64_t)debug_n;
}

void backend_present(NvnTexture *t) {
    g_last_presented = t;
    uint64_t frame = total_frames, t0 = gfxhost__now_ns();
    gfxhost__text_last_present_ns = t0;   // (text.c: the keyboard's run presents again only while the game presents nothing)
    if (!gfxhost__text_represent) gfxhost__text_on_render_thread = text_on_render_thread, gfxhost__text_represent = backend_represent;
    if (gfxhost__core_on_present_recorded) gfxhost__core_on_present_recorded(frame);  // (an owner's frames, D16)
    if (rq_on()) rq_present(t, frame, true);
    else backend_present_now(t, frame);
    uint64_t t1 = gfxhost__now_ns();
    g_present_ns += t1 - t0;  // (NXGLUE_DEBUG_LOG=log_pace, pace.c)
    present_hooks();
    uint64_t t2 = gfxhost__now_ns();
    g_hooks_ns += t2 - t1;
    void frametrace_present(uint64_t now_ns);  // (slowframe.h: NXGLUE_DEBUG_LOG=frametrace, the per-frame trace; one branch when off)
    frametrace_present(t2);
}

// ================================================================== UI thread
void vk_exec_init(void);
void vk_shaders_init(void);

// The end of a validation run (NXGLUE_DEBUG_TEST=validation, after backend_quit: the GPU idle, the pipeline cache kept):
// the debug messenger goes, then the process ends at once - no vkDestroyDevice / vkDestroyInstance, no atexit
// handlers, no DLL teardown. _exit() alone isn't enough on Windows: it ends in ExitProcess, which runs the layer's
// and the driver's DLL teardown after every other thread is gone, and with the Khronos layer on NVIDIA that left the
// process hung there and unkillable (one thread waiting, gigabytes of the layer's state).
static _Noreturn void validation_exit(void) {
    if (messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT f =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_vk.inst, "vkDestroyDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerEXT m = messenger;
        messenger = VK_NULL_HANDLE;
        if (f) f(g_vk.inst, m, NULL);
    }
    LOG("[vk] validation run: ending without GPU teardown\n");
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32) || defined(__linux__)
    gfxhost__terminate();
#endif
    _Exit(0);
}

// NXGLUE_DEBUG_SHOT=exit_after_shot: the test run ends with its shot. As it always did (_exit: no cache save), except under
// validation: backend_quit, then validation_exit.
static void exit_after_shot(void) {
    fflush(stderr);
    if (validating) {
        backend_quit();
        validation_exit();
    }
    _exit(0);
}

// Quitting, before exit() (the window closed; also from exit() itself, quick_exit_handler): the render thread stops
// between items, so no image is acquired or presented any more; the recorder thread stops making driver calls (the
// packets it still had are dropped, record.c rec_quit) and is idle; then the GPU finishes and the pipeline cache is
// kept. All of it before exit() runs the atexit handlers and the libraries' destructors: a Vulkan layer loaded with
// the instance (the Steam overlay on the Steam Deck, #40) tears its swapchain state down there, and a present from
// the render thread after that crashed in vkQueuePresentKHR. The swapchain, surface and window are never destroyed
// explicitly: the process ends with them.
void gfxhost__exec_quit(uint32_t ms);  // (exec.c)
void backend_quit(void) {
    static atomic_flag once = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&once)) return;
    static int trace = -1;
    if (trace < 0) trace = gfxhost__env_on("NXGLUE_DEBUG_TRACE:trace", 0);
    gfxhost__perf_hold_stop();  // (the power hold ends with the game: ports may _exit after quitting, past the exit handlers)
    if (trace) LOG("[vk] quit: stopping the render thread\n");
    rq_stop();
    if (trace) LOG("[vk] quit: stopping the recorder\n");
    rec_quit();  // (what it still had is dropped, not run: no submission or present after this; the queue idle for the wait)
    gfxhost__rings_log();  // (the run's ring counters: ring_stats.h)
    if (!g_vk.dev) return;
    // no shader build in the driver after this (exec.c, poolquit.h): exit() runs the driver's destructors next, and a
    // compile still running then crashed in it (libmali). 3 s at most: ports end the process 5-6 s into a quit.
    if (trace) LOG("[vk] quit: stopping the shader builds\n");
    gfxhost__exec_quit(3000);
    shader_guard_clean_exit();  // (a clean quit: a build still in flight now is not a crash; shader_guard.h)
    if (trace) LOG("[vk] quit: waiting for the GPU\n");
    gfxhost__vk_device_idle();
    if (trace) LOG("[vk] quit: saving the pipeline cache\n");
    vk_pipeline_cache_save();
    gfxhost__ext_services_save();   // (HOST_ABI 44: the outside renderer pipeline cache, then the prune of its cache folder)
    gfxhost__ext_services_quit();
}

// exit() from any thread: backend_quit (when the window close didn't already), then end the process without the DLL
// teardown (driver / validation-layer threads can stall it for minutes while the game's threads still run).
static void quick_exit_handler(void) {
    backend_quit();
    if (validating) validation_exit();
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32) || defined(__linux__)
    gfxhost__terminate();
#endif
}

// An owned core's end (host.h): what backend_quit does, then every core thread joined and the
// exit handlers run, newest first. The VkDevice and VkInstance stay (the C0 bridge holds them, D12).
void gfxhost__exec_join(void);
void gfxhost__seen_join(void);
void gfxhost__core_shutdown(void) {
    if (!gfxhost__core_owned) return;
    backend_quit();
    gfxhost__memtrace_stop();
    gfxhost__cbstat_stop();
    gfxhost__rq_join();
    gfxhost__rec_join();
    gfxhost__exec_join();
    gfxhost__seen_join();
    gfxhost__core_run_exit_handlers();
}

// The port's window is open (rows B1-B8; main thread, once): the instance with its window system's extensions, the
// surface, the device, the swapchain, the executor and the shaders. Was the second half of ui_window_init.
const char *gfxhost_version_string(void);  // (src/api/version.c, in libgfxhost.a too)
void gfxhost__core_window_open(const GfxhostWindow *w) {
    if (window) return;
    LOG("[gfx-host] %s\n", gfxhost_version_string());
    gfxhost__on_exit(quick_exit_handler);
    gfxhost__perf_hold_start();  // (desktop Linux: ask the OS for CPU performance while the game runs; perf_hold.c)
    window = w;
    extern void gfxhost__stereo_output_request(void);   // (stereo_out.c: 3D on + a size row: the window asked first, S3)
    gfxhost__stereo_output_request();
    create_instance();
    const char *why = "";
    if (!window->create_surface(g_vk.inst, (uint64_t *)&g_vk.surface, &why)) FATAL("SDL_Vulkan_CreateSurface: %s\n", why);
    pick_device();
    create_device();
    create_swapchain();
    vk_exec_init();
    vk_shaders_init();
}
void gfxhost__core_window_ready(void) { atomic_store(&ui_ready, true); }   // (the port's window loop runs: backend_init)

void backend_init(void) {
    while (!atomic_load(&ui_ready)) gfxhost__sleep_ms(1);
    LOG("[vk] %s, swapchain %ux%u\n", g_vk.dq.name, g_vk.sc_extent.width, g_vk.sc_extent.height);
}

// ---- in-place reboot (runtime/main.c teardown; main thread, guest threads stopped)
void backend_reset(void) {
    if (!g_vk.dev) return;
    rq_drain();  // (the render thread: everything queued ran; it idles while the game is down)
    rec_drain();  // (the recorder: everything the render thread queued is recorded and submitted)
    gfxhost__vk_device_idle();
    extern void vk_textures_reset(void);
    extern void vk_exec_reset(void);
    vk_textures_reset();
    vk_exec_reset();
    g_last_presented = NULL;
}
void backend_guest_memory_reset(void) {}  // (exec.c re-imports the heap on first use)
void backend_clear_window(void) {
    if (rq_stopping()) return;
    rq_drain();
    static const float black[4] = {0, 0, 0, 1};
    if (g_vk.dev && vk_frame_begin(black)) vk_frame_end(NULL);
}


// The setup screen (src/nvn/setup.c, before the game boots; main thread): one window frame, these rows of text in the
// HUD's text box centred on a plain background, at the menu's scale or the largest that fits. shot: also a PNG.
int gfxhost__hud_scale(uint32_t height);   // (hud_text.c)
bool gfxhost__setup_frame(const char *const *rows, int nrows, int ncols, int highlight, const char *shot) {
    if (rq_stopping() || !g_vk.dev) return false;
    rq_drain();
    static const float bg[4] = {0.02f, 0.03f, 0.06f, 1};
    if (!vk_frame_begin(bg)) return false;
    uint32_t fw = g_vk.sc_extent.width, fh = g_vk.sc_extent.height;
    int scale = gfxhost__hud_scale(fh);
    int w = ncols * gfxhost__ui_cw(UI_FACE_BODY, 2 * scale), h = nrows * gfxhost__ui_rh(UI_FACE_BODY, 2 * scale);
    while (scale > 1 && (w > (int)fw || h > (int)fh))
        scale--, w = ncols * gfxhost__ui_cw(UI_FACE_BODY, 2 * scale), h = nrows * gfxhost__ui_rh(UI_FACE_BODY, 2 * scale);
    int x = ((int)fw - w) / 2, y = ((int)fh - h) / 2;
    HudTextBox b = {.rows = rows, .nrows = nrows, .ncols = ncols, .highlight = highlight, .x = x > 0 ? x : 0,
                    .y = y > 0 ? y : 0, .scale = scale};
    gfxhost__text_box_draw(vk_cmd(), &b);
    vk_frame_end(shot);
    return true;
}

// ---- the screen view (src/nvn/screen.c, include/gfxhost_screen.h; main thread, before the game boots)
// The art: one image with the frames in a grid (column by column, scr_rows frames per column, so no side passes the
// device's maxImageDimension2D: 32 frames of 216 rows stacked would be 6912 rows, over the 4096 every device takes),
// uploaded once per begin (bg_gen), blitted nearest-neighbour into the window image each frame (outside the rendering:
// suspend, blit, resume), then the layout's rects and text. Nothing is decoded or uploaded per frame.
static VkImage scr_img;
static VmaAllocation scr_mem;
static VkBuffer scr_stage;
static VmaAllocation scr_stage_mem;
static uint64_t scr_gen = ~0ull, scr_stage_seq;
static bool scr_blit_ok = true, scr_told;
static uint32_t scr_rows = 1;   // frames per grid column
static VkImage scr_st_img;       // (the video background: scr_stream_upload below)
static VmaAllocation scr_st_mem;
static VkBuffer scr_st_stage;
static VmaAllocation scr_st_stage_mem;
static void *scr_st_map;
static uint32_t scr_st_w, scr_st_h;
static uint64_t scr_st_gen = ~0ull, scr_st_seq;
static bool scr_st_inited, scr_st_linear;
bool gfxhost__screen_window_size(int *w, int *h) {
    if (rq_stopping() || !g_vk.dev || !window) return false;
    window->pixel_size(w, h);
    return *w > 0 && *h > 0;
}
static void scr_stream_free(void);   // (the video background's image and buffer, below)
static void scr_ri_release(void);    // (the row images, below)
static bool scr_ri_any;
void gfxhost__screen_release(void) {
    if (!g_vk.dev) return;
    if (scr_img || scr_stage || scr_st_img || scr_st_stage || scr_ri_any) {   // (the blit of the last screen frame may still sit in the recorder ring, not recorded
        rq_drain();                  // or submitted: the recorder first, then the GPU, then the image goes)
        rec_drain();
        gfxhost__vk_device_idle();
    }
    if (scr_img) vmaDestroyImage(g_vk.vma, scr_img, scr_mem), scr_img = VK_NULL_HANDLE;
    if (scr_stage) vmaDestroyBuffer(g_vk.vma, scr_stage, scr_stage_mem), scr_stage = VK_NULL_HANDLE;
    scr_gen = ~0ull;
    scr_stream_free();
    scr_ri_release();
}
static bool scr_upload(VkCommandBuffer cb, const uint8_t *px, uint32_t w, uint32_t h, uint32_t nf) {
    if (scr_img || scr_stage) {   // (a new begin: the old image may still be read by a frame in flight)
        vk_wait_seq(vk_pending_seq() - 1);
        gfxhost__vk_device_idle();
        if (scr_img) vmaDestroyImage(g_vk.vma, scr_img, scr_mem), scr_img = VK_NULL_HANDLE;
        if (scr_stage) vmaDestroyBuffer(g_vk.vma, scr_stage, scr_stage_mem), scr_stage = VK_NULL_HANDLE;
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);
    VkFormatProperties dp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, g_vk.sc_format, &dp);
    scr_blit_ok = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
    if (!scr_blit_ok) {
        if (!scr_told) LOG("[screen] the window format can't be a blit target here: no background art\n"), scr_told = true;
        return false;
    }
    if (!nf) nf = 1;
    uint32_t lim = g_vk.props.limits.maxImageDimension2D;
    if (lim < 4096) lim = 4096;   // (the Vulkan minimum)
    uint32_t rows = lim / h < nf ? lim / h : nf, cols = rows ? (nf + rows - 1) / rows : 0;
    if (!rows || (uint64_t)cols * w > lim) {
        if (!scr_told) LOG("[screen] %u art frames of %ux%u do not fit one %u-pixel image: no background art\n", nf, w, h, lim), scr_told = true;
        return false;
    }
    scr_rows = rows;
    VkDeviceSize fbytes = (VkDeviceSize)w * h * 4, bytes = fbytes * nf;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                   .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    if (vmaCreateBuffer(g_vk.vma, &bi, &bai, &scr_stage, &scr_stage_mem, &info) != VK_SUCCESS) { scr_stage = VK_NULL_HANDLE; return false; }
    memcpy(info.pMappedData, px, (size_t)bytes);
    vmaFlushAllocation(g_vk.vma, scr_stage_mem, 0, VK_WHOLE_SIZE);
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {w * cols, h * rows, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &scr_img, &scr_mem, NULL) != VK_SUCCESS) { scr_img = VK_NULL_HANDLE; return false; }
    image_barrier(cb, scr_img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c[GFXHOST_SCREEN_BG_MAX_FRAMES];   // (one region a frame: frame f at column f / rows, row f % rows)
    if (nf > GFXHOST_SCREEN_BG_MAX_FRAMES) nf = GFXHOST_SCREEN_BG_MAX_FRAMES;
    for (uint32_t f = 0; f < nf; f++)
        c[f] = (VkBufferImageCopy){.bufferOffset = fbytes * f, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                   .imageOffset = {(int32_t)(w * (f / rows)), (int32_t)(h * (f % rows)), 0}, .imageExtent = {w, h, 1}};
    rec_CmdCopyBufferToImage(cb, scr_stage, scr_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, nf, c);
    image_barrier(cb, scr_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    scr_stage_seq = vk_pending_seq();
    return true;
}
// The video background (gfxhost_screen_bg_stream, HOST_ABI 32): one image of the stream's size and one mapped staging
// buffer, made at the first frame (re-made only when the size changes); a new frame (gen) is copied into the staging
// buffer once the GPU is done with the previous copy, then copied into the image. Drawn cover-scaled to the whole
// window with a bilinear blit (nearest when the device cannot filter RGBA8 blits). Nothing is allocated per frame.
static void scr_stream_free(void) {
    if (scr_st_img) vmaDestroyImage(g_vk.vma, scr_st_img, scr_st_mem), scr_st_img = VK_NULL_HANDLE;
    if (scr_st_stage) vmaDestroyBuffer(g_vk.vma, scr_st_stage, scr_st_stage_mem), scr_st_stage = VK_NULL_HANDLE;
    scr_st_map = NULL, scr_st_w = scr_st_h = 0, scr_st_gen = ~0ull, scr_st_inited = false;
}
static bool scr_stream_upload(VkCommandBuffer cb, const ScrStream *st) {
    if (scr_st_img && scr_st_gen == st->gen) return true;
    if (!scr_st_img || st->w != scr_st_w || st->h != scr_st_h) {
        if (scr_st_img || scr_st_stage) {   // (a new size: the old image may still be read by a frame in flight)
            vk_wait_seq(vk_pending_seq() - 1);
            gfxhost__vk_device_idle();
            scr_stream_free();
        }
        VkFormatProperties fp, dp;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, g_vk.sc_format, &dp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !(dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
            if (!scr_told) LOG("[screen] the window format can't be a blit target here: no video background\n"), scr_told = true;
            scr_blit_ok = false;
            return false;
        }
        scr_st_linear = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = (VkDeviceSize)st->w * st->h * 4, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                       .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        if (vmaCreateBuffer(g_vk.vma, &bi, &bai, &scr_st_stage, &scr_st_stage_mem, &info) != VK_SUCCESS) { scr_st_stage = VK_NULL_HANDLE; return false; }
        scr_st_map = info.pMappedData;
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                   .extent = {st->w, st->h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                   .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                   .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &scr_st_img, &scr_st_mem, NULL) != VK_SUCCESS) { scr_st_img = VK_NULL_HANDLE; scr_stream_free(); return false; }
        scr_st_w = st->w, scr_st_h = st->h, scr_st_inited = false;
        LOG("[screen] video background image %ux%u, %s blit\n", st->w, st->h, scr_st_linear ? "bilinear" : "nearest");
    } else vk_wait_seq(scr_st_seq);   // (the previous copy out of the staging buffer is done: usually long ago)
    memcpy(scr_st_map, st->px, (size_t)st->w * st->h * 4);
    vmaFlushAllocation(g_vk.vma, scr_st_stage_mem, 0, VK_WHOLE_SIZE);
    image_barrier(cb, scr_st_img, scr_st_inited ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {st->w, st->h, 1}};
    rec_CmdCopyBufferToImage(cb, scr_st_stage, scr_st_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    image_barrier(cb, scr_st_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    scr_st_inited = true, scr_st_gen = st->gen, scr_st_seq = vk_pending_seq();
    return true;
}
// (the stream's image cover-scaled into the window image: the whole window filled, the image centred and cut)
static void scr_stream_blit(VkCommandBuffer cb, VkImage dst) {
    const double W = g_vk.sc_extent.width, H = g_vk.sc_extent.height, k = W / scr_st_w > H / scr_st_h ? W / scr_st_w : H / scr_st_h;
    int sw = (int)(W / k + 0.5), sh = (int)(H / k + 0.5);
    if (sw > (int)scr_st_w) sw = (int)scr_st_w;
    if (sh > (int)scr_st_h) sh = (int)scr_st_h;
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    int sx = ((int)scr_st_w - sw) / 2, sy = ((int)scr_st_h - sh) / 2;
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{sx, sy, 0}, {sx + sw, sy + sh, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)W, (int32_t)H, 1}}};
    rec_CmdBlitImage(cb, scr_st_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                     scr_st_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}
// The row images (gfxhost_screen_image, HOST_ABI 49): one device image per slot, with a mip chain (each level half the
// one above, made by filtered blits) where the device filters RGBA8 blits. A slot is uploaded at the first frame that
// shows its pixels (gen), its staging buffer freed once that copy is done; a replaced or freed slot's image goes after
// the frames in flight. Blitted after the page's rects and text (one suspend / resume in a frame that has any): from the
// smallest level still at least the square's size, filtered in the AAA theme, nearest in the Pixel theme.
typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkBuffer stage;
    VmaAllocation stage_mem;
    uint64_t gen, seq;           // the pixels it holds; the submission that copies them (the staging buffer's last use)
    uint32_t w, h, levels;
} ScrRowImg;
static ScrRowImg scr_ri[GFXHOST_SCREEN_IMAGE_MAX];
static void scr_ri_free(ScrRowImg *r) {
    if (r->img) vmaDestroyImage(g_vk.vma, r->img, r->mem);
    if (r->stage) vmaDestroyBuffer(g_vk.vma, r->stage, r->stage_mem);
    *r = (ScrRowImg){0};
}
static void scr_ri_release(void) {   // (the device is idle: gfxhost__screen_release)
    for (uint32_t k = 0; k < GFXHOST_SCREEN_IMAGE_MAX; k++) scr_ri_free(&scr_ri[k]);
    scr_ri_any = false;
}
static void scr_ri_barrier(VkCommandBuffer cb, VkImage img, uint32_t level, uint32_t n, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = vk_color_layout_barrier(img, from, to);
    b.subresourceRange.baseMipLevel = level, b.subresourceRange.levelCount = n;
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b);
    rec_CmdPipelineBarrier2(cb, &di);
}
static bool scr_ri_upload(VkCommandBuffer cb, ScrRowImg *r, const ScrImage *im) {
    if (r->img || r->stage) {   // (replaced: a frame in flight may still read the old one)
        vk_wait_seq(vk_pending_seq() - 1);
        gfxhost__vk_device_idle();
        scr_ri_free(r);
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);
    bool lin = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    uint32_t levels = 1;
    while (lin && levels < 10 && (im->w >> levels) >= 1 && (im->h >> levels) >= 1) levels++;
    VkDeviceSize bytes = (VkDeviceSize)im->w * im->h * 4;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                   .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    if (vmaCreateBuffer(g_vk.vma, &bi, &bai, &r->stage, &r->stage_mem, &info) != VK_SUCCESS) { r->stage = VK_NULL_HANDLE; return false; }
    memcpy(info.pMappedData, im->px, (size_t)bytes);
    vmaFlushAllocation(g_vk.vma, r->stage_mem, 0, VK_WHOLE_SIZE);
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                               .extent = {im->w, im->h, 1}, .mipLevels = levels, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &r->img, &r->mem, NULL) != VK_SUCCESS) { r->img = VK_NULL_HANDLE; scr_ri_free(r); return false; }
    scr_ri_any = true;
    scr_ri_barrier(cb, r->img, 0, levels, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {im->w, im->h, 1}};
    rec_CmdCopyBufferToImage(cb, r->stage, r->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    for (uint32_t l = 1; l < levels; l++) {   // (each level from the one above, filtered)
        scr_ri_barrier(cb, r->img, l - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        int32_t sw = (int32_t)(im->w >> (l - 1)), sh = (int32_t)(im->h >> (l - 1));
        VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l - 1, 0, 1}, .srcOffsets = {{0, 0, 0}, {sw, sh, 1}},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1},
                          .dstOffsets = {{0, 0, 0}, {(int32_t)(im->w >> l), (int32_t)(im->h >> l), 1}}};
        rec_CmdBlitImage(cb, r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, r->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                         VK_FILTER_LINEAR);
    }
    scr_ri_barrier(cb, r->img, levels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    r->gen = im->gen, r->seq = vk_pending_seq(), r->w = im->w, r->h = im->h, r->levels = levels;
    LOG("[screen] row image %ux%u uploaded, %u level(s)\n", im->w, im->h, levels);
    return true;
}
// (one IMAGE op: the slot's image fitted into the op's square, aspect kept, centred; clipped to the window)
static void scr_ri_blit(VkCommandBuffer cb, VkImage dst, const ScrRowImg *r, const ScrOp *o, bool smooth) {
    int sq = o->w, dw = sq, dh = sq;
    if (r->w >= r->h) dh = (int)((int64_t)sq * r->h / r->w); else dw = (int)((int64_t)sq * r->w / r->h);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    uint32_t l = 0;   // (the smallest level still at least the square's size: a filtered blit then reads every texel's area)
    while (l + 1 < r->levels && (int)(r->w >> (l + 1)) >= dw && (int)(r->h >> (l + 1)) >= dh) l++;
    int sw = (int)(r->w >> l), sh = (int)(r->h >> l);
    int x0 = o->x + (sq - dw) / 2, y0 = o->y + (sq - dh) / 2, x1 = x0 + dw, y1 = y0 + dh;
    int W = (int)g_vk.sc_extent.width, H = (int)g_vk.sc_extent.height;
    if (x0 >= W || y0 >= H || x1 <= 0 || y1 <= 0) return;
    // (cut by the window edge: the source cut by the same share)
    int sx0 = 0, sy0 = 0, sx1 = sw, sy1 = sh;
    if (x0 < 0) sx0 = (int)((int64_t)-x0 * sw / dw), x0 = 0;
    if (y0 < 0) sy0 = (int)((int64_t)-y0 * sh / dh), y0 = 0;
    if (x1 > W) sx1 = sw - (int)((int64_t)(x1 - W) * sw / dw), x1 = W;
    if (y1 > H) sy1 = sh - (int)((int64_t)(y1 - H) * sh / dh), y1 = H;
    if (sx1 <= sx0 || sy1 <= sy0) return;
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1}, .srcOffsets = {{sx0, sy0, 0}, {sx1, sy1, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{x0, y0, 0}, {x1, y1, 1}}};
    rec_CmdBlitImage(cb, r->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                     smooth && r->levels > 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}
// (the frame's IMAGE ops, after its rects and text; slots whose pixels went or changed are dropped / re-made first)
static void scr_ri_draw(VkCommandBuffer cb, const ScrImage *img, uint32_t n_img, bool smooth, const ScrLayout *lay) {
    if (n_img > GFXHOST_SCREEN_IMAGE_MAX) n_img = GFXHOST_SCREEN_IMAGE_MAX;
    if (scr_ri_any) {   // (staging buffers whose copy is done, and images whose slot was freed or refilled)
        uint64_t done = vk_completed_seq();
        bool stale = false;
        for (uint32_t k = 0; k < GFXHOST_SCREEN_IMAGE_MAX; k++) {
            ScrRowImg *r = &scr_ri[k];
            if (r->stage && r->seq <= done) vmaDestroyBuffer(g_vk.vma, r->stage, r->stage_mem), r->stage = VK_NULL_HANDLE;
            if (r->img && (k >= n_img || !img[k].px || img[k].gen != r->gen)) stale = true;
        }
        if (stale) {   // (rare: a freed or replaced image; the frames in flight may still read it)
            vk_wait_seq(vk_pending_seq() - 1);
            gfxhost__vk_device_idle();
            for (uint32_t k = 0; k < GFXHOST_SCREEN_IMAGE_MAX; k++)
                if (scr_ri[k].img && (k >= n_img || !img[k].px || img[k].gen != scr_ri[k].gen)) scr_ri_free(&scr_ri[k]);
        }
    }
    bool any = false;
    for (int i = 0; i < lay->nops && !any; i++) any = lay->ops[i].kind == SCR_OP_IMAGE;
    if (!any || !scr_blit_ok) return;
    VkFormatProperties dp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, g_vk.sc_format, &dp);
    if (!(dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
        if (!scr_told) LOG("[screen] the window format can't be a blit target here: no row images\n"), scr_told = true;
        return;
    }
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_R8G8B8A8_UNORM, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
        if (!scr_told) LOG("[screen] RGBA8 images can't be blitted here: no row images\n"), scr_told = true;
        return;
    }
    vk_frame_suspend();
    for (int i = 0; i < lay->nops; i++) {   // (uploads first: a slot shown for the first time, or with new pixels)
        const ScrOp *o = &lay->ops[i];
        if (o->kind != SCR_OP_IMAGE || o->image < 1 || (uint32_t)o->image > n_img || !img[o->image - 1].px) continue;
        ScrRowImg *r = &scr_ri[o->image - 1];
        if (!r->img || r->gen != img[o->image - 1].gen) scr_ri_upload(cb, r, &img[o->image - 1]);
    }
    VkImage dst = g_vk.sc_images[cur_frame.image];
    image_barrier(cb, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (int i = 0; i < lay->nops; i++) {
        const ScrOp *o = &lay->ops[i];
        if (o->kind != SCR_OP_IMAGE || o->image < 1 || (uint32_t)o->image > n_img || !img[o->image - 1].px) continue;
        const ScrRowImg *r = &scr_ri[o->image - 1];
        if (r->img && r->gen == img[o->image - 1].gen) scr_ri_blit(cb, dst, r, o, smooth);
    }
    image_barrier(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    vk_frame_resume();
}
bool gfxhost__screen_draw(const uint8_t *bg_px, uint32_t bg_w, uint32_t bg_h, uint32_t bg_frames, uint64_t bg_gen,
                          uint32_t frame, const ScrStream *st, const ScrImage *img, uint32_t n_img, bool smooth,
                          const ScrLayout *lay, const char *shot, int *win_w, int *win_h) {
    if (rq_stopping() || !g_vk.dev) return false;
    rq_drain();
    static const float clear[4] = {0.02f, 0.03f, 0.06f, 1};
    if (!vk_frame_begin(clear)) return false;
    *win_w = (int)g_vk.sc_extent.width, *win_h = (int)g_vk.sc_extent.height;
    VkCommandBuffer cb = vk_cmd();
    bool streamed = false;
    if (st && st->px && scr_blit_ok) {   // (the video background, in place of the art)
        vk_frame_suspend();
        if (scr_stream_upload(cb, st)) {
            VkImage dst = g_vk.sc_images[cur_frame.image];
            image_barrier(cb, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            scr_stream_blit(cb, dst);
            image_barrier(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            streamed = true;
        }
        vk_frame_resume();
    }
    if (!streamed && bg_px && lay->have_bg && lay->bg.scale > 0) {
        vk_frame_suspend();
        bool have = scr_img != VK_NULL_HANDLE && scr_gen == bg_gen;
        if (!have && scr_blit_ok) have = scr_upload(cb, bg_px, bg_w, bg_h, bg_frames), scr_gen = bg_gen;
        if (have) {
            VkImage dst = g_vk.sc_images[cur_frame.image];
            image_barrier(cb, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            const ScrBgPlace *p = &lay->bg;
            uint32_t fi = frame % (bg_frames ? bg_frames : 1);
            int fx = (int)(fi / scr_rows) * (int)bg_w, fy = (int)(fi % scr_rows) * (int)bg_h;
            int dw = p->dst_w < (int)g_vk.sc_extent.width ? p->dst_w : (int)g_vk.sc_extent.width;
            int dh = p->dst_h < (int)g_vk.sc_extent.height ? p->dst_h : (int)g_vk.sc_extent.height;
            // (the last art column / row may be cut by the window edge: its source is cut to the visible part, in art
            // pixels rounded up, so the scale stays within one window pixel of exact)
            int sw = (dw + p->scale - 1) / p->scale, sh = (dh + p->scale - 1) / p->scale;
            if (sw > p->src_w) sw = p->src_w;
            if (sh > p->src_h) sh = p->src_h;
            VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .srcOffsets = {{fx + p->src_x, fy + p->src_y, 0}, {fx + p->src_x + sw, fy + p->src_y + sh, 1}},
                              .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .dstOffsets = {{0, 0, 0}, {sw * p->scale > dw ? dw : sw * p->scale, sh * p->scale > dh ? dh : sh * p->scale, 1}}};
            rec_CmdBlitImage(cb, scr_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                             VK_FILTER_NEAREST);
            image_barrier(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
        vk_frame_resume();
    }
    for (int i = 0; i < lay->nops; i++) {
        const ScrOp *o = &lay->ops[i];
        if (o->kind == SCR_OP_RECT) gfxhost__rect_draw(cb, o->x, o->y, o->w, o->h, o->color);
        else if (o->kind == SCR_OP_TEXT) {
            const char *rows[1] = {o->text};
            HudTextBox b = {.rows = rows, .nrows = 1, .ncols = o->w, .highlight = -1, .x = o->x, .y = o->y, .scale2 = o->s2};
            gfxhost__text_box_draw_c(cb, &b, o->color, o->bg);
        }
    }
    scr_ri_draw(cb, img, n_img, smooth, lay);   // (the row images last: over the cursor's bar)
    vk_frame_end(shot);
    return true;
}
