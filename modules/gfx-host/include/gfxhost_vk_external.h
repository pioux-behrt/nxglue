// gfx-host: present an image an outside renderer drew (CONTRACTS §1.40 and §1.47, HOST_ABI 33, 38, 44, 45, 46, 47 and 48: minor steps, new
// calls and structs only). For a port whose game is not NVN (its own renderer, e.g. another console's GPU front end): it draws
// with its own Vulkan code on the library's device and queue, then hands each finished frame's image to the library,
// which shows it through the same present path an NVN game's frame takes: the window and swapchain, the frame-rate
// pacer (gfxhost_frame_rate_declare), the post passes (SMAA, FSR 1 / bilinear scaling to the window), the port's HUD
// layers, the debug HUD, the notices, the in-game menu, the on-screen keyboard and the port's overlay callback.
// The temporal upscalers take an outside frame only when it hands its depth and motion vectors (HOST_ABI 48: the frame's
// temporal inputs below) and the port called gfxhost_temporal_enable; other frames take the plain upscale. Not for an
// outside image: frame generation and the library's own render scale (the port renders at the size
// gfxhost_vk_external_hint asks for; gfxhost_vk_external_place tells it the size of the frame's place).
//
// Includable next to gfxhost.h (the core entry) or gfxhost_next.h. Built into the core (libgfxhost.a /
// libgfxhost.so.0); the B2 library does not have it. Backend-neutral like gfxhost.h (no Vulkan header: the guard
// tools/vk_include_guard.sh): Vulkan handles are void * (VkInstance, VkPhysicalDevice, VkDevice, VkQueue) or uint64_t
// (VkImage, the handle's bits), VkFormat / VkImageLayout are uint32_t, as GfxhostWindow does.
//
// The sequence: gfxhost_vk_external_enable (before gfxhost_window_open) -> gfxhost_window_open / _ready ->
// gfxhost_vk_external_device (the handles) -> per frame: gfxhost_vk_external_wait (the image is free) -> record and
// submit the drawing under gfxhost_vk_queue_lock -> gfxhost_vk_external_present. Before vkDestroyImage of an image
// it presented: gfxhost_vk_external_forget.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_SO_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_SO_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// Results (the values of gfxhost_next.h; defined here too so the core entry's ports can name them)
#ifndef GFXHOST_OK
#define GFXHOST_OK                0u
#endif
#ifndef GFXHOST_E_INVALID
#define GFXHOST_E_INVALID         0x100u
#endif
#ifndef GFXHOST_E_UNSUPPORTED
#define GFXHOST_E_UNSUPPORTED     0x102u
#endif
#ifndef GFXHOST_E_DEVICE
#define GFXHOST_E_DEVICE          0x104u
#endif
#ifndef GFXHOST_E_BUSY
#define GFXHOST_E_BUSY            0x10Bu
#endif
#ifndef GFXHOST_E_TIMEOUT
#define GFXHOST_E_TIMEOUT         0x10Cu
#endif
#ifndef GFXHOST_E_LIMIT
#define GFXHOST_E_LIMIT           0x113u
#endif

#define GFXHOST_VK_EXTERNAL_IMAGES   16u     // distinct images presented and not forgotten, at most: colour, screens and
                                             // a frame's depth, motion-vector and UI images all count (HOST_ABI 48: was 8)
#define GFXHOST_VK_EXTERNAL_MAX_SIDE 16384u  // width and height, 1..this

// Once, before gfxhost_window_open (main thread): the port will draw with its own Vulkan code on the library's device.
// From here on the library takes gfxhost_vk_queue_lock around each of its own queue calls (submissions, presents,
// vkDeviceWaitIdle in the present path); without this call nothing changes. GFXHOST_OK (also a second time);
// GFXHOST_E_BUSY: the device exists already (nothing changes).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_enable(struct GfxhostInstance *inst);

// (HOST_ABI 38, CONTRACTS §1.47) What the outside renderer needs on the device beyond the library's own: device
// extensions and feature bits, each enabled where the device has it (never a reason for the device to fail). The
// rules, so a port can tell what it got without another call: an extension is enabled when the device lists it
// (GfxhostVkExternalDevice.wants_granted, bit i = extensions[i]); a VK_TRUE member of features10 (a
// VkPhysicalDeviceFeatures) is enabled when the device reports it; a feature struct's VK_TRUE members are enabled when
// the device reports them and its extension (NULL: a core struct, VkPhysicalDeviceVulkan11/12/13Features at an
// effective API version that has the struct; else it is left out) was enabled. Extensions the wanted ones depend on
// are the port's to list. The library's own extensions and features are unchanged by this.
typedef struct GfxhostVkExternalFeature {
    const char *extension;               // the device extension the struct comes with; NULL: a core VulkanNN struct
    const void *features;                // a VkPhysicalDevice*Features struct: sType first, pNext ignored, its VkBool32
                                         // members after the 16-byte header; VK_TRUE = wanted
    uint32_t size;                       // sizeof that struct: 20 .. GFXHOST_VK_EXTERNAL_FEATURE_MAX, a multiple of 4
    uint32_t reserved;                   // 0
} GfxhostVkExternalFeature;
typedef struct GfxhostVkExternalWants {
    uint32_t size;                       // sizeof(GfxhostVkExternalWants)
    uint32_t n_extensions;               // 0 .. GFXHOST_VK_EXTERNAL_WANT_EXTENSIONS
    const char *const *extensions;       // device extension names
    const void *features10;              // NULL, or a VkPhysicalDeviceFeatures
    const GfxhostVkExternalFeature *features;
    uint32_t n_features;                 // 0 .. GFXHOST_VK_EXTERNAL_WANT_FEATURES, one per sType
    uint32_t reserved;                   // 0
} GfxhostVkExternalWants;
#define GFXHOST_VK_EXTERNAL_WANT_EXTENSIONS 32u
#define GFXHOST_VK_EXTERNAL_WANT_FEATURES   8u
#define GFXHOST_VK_EXTERNAL_FEATURE_MAX     512u
// After gfxhost_vk_external_enable, before gfxhost_window_open (main thread); copied (the port's memory may go). A
// second call replaces the first. GFXHOST_OK; GFXHOST_E_INVALID (NULL, size, reserved, counts, a NULL or too long name,
// a struct size, two structs of one sType); GFXHOST_E_UNSUPPORTED (no gfxhost_vk_external_enable); GFXHOST_E_BUSY: the
// device exists already (nothing changes).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_want(struct GfxhostInstance *inst, const GfxhostVkExternalWants *w);

// The device to draw with. The port never destroys any of these; it makes its own command pools, pipelines, images and
// memory on the device and frees them before gfxhost_quit. The device's features and extensions are the library's
// (read them with vkGetPhysicalDeviceFeatures2 / the effective API version) plus what gfxhost_vk_external_want got.
typedef void (*GfxhostVkVoidFunction)(void);   // (PFN_vkVoidFunction)
typedef struct GfxhostVkExternalDevice {
    uint32_t size;                       // sizeof(GfxhostVkExternalDevice) (the caller sets it; the library writes what fits)
    uint32_t api_version;                // the physical device's apiVersion
    uint32_t effective_api_version;      // what the library uses it at (as gfxhost_vk_api_version): 1.3, or 1.2 / 1.1 with
                                         // the newer commands from extensions (then their KHR / EXT names: vk_flags)
    uint32_t vk_flags;                   // GFXHOST_VK_EXTERNAL_KHR13_NAMES, GFXHOST_VK_EXTERNAL_KHR12_NAMES
    void *instance;                      // VkInstance
    void *phys;                          // VkPhysicalDevice
    void *device;                        // VkDevice
    void *queue;                         // VkQueue: the library's one queue, every use under gfxhost_vk_queue_lock
    uint32_t queue_family;               // graphics + compute; images are presented from it (exclusive sharing is fine)
    uint32_t present_format;             // the window's VkFormat (information only: a frame need not match it)
    GfxhostVkVoidFunction (*get_instance_proc_addr)(void *instance, const char *name);   // the loader entry the library
                                         // uses (vkGetInstanceProcAddr)
    // HOST_ABI 38 (written when size covers it)
    uint32_t wants_granted;              // bit i: gfxhost_vk_external_want's extensions[i] was enabled
    uint32_t reserved0;
} GfxhostVkExternalDevice;
#define GFXHOST_VK_EXTERNAL_KHR13_NAMES 0x1u   // the 1.3 commands by their KHR / EXT names (vkCmdPipelineBarrier2KHR, ...)
#define GFXHOST_VK_EXTERNAL_KHR12_NAMES 0x2u   // the 1.2 commands by their KHR names (vkWaitSemaphoresKHR, ...)
// Any thread, after gfxhost_window_open. GFXHOST_OK; GFXHOST_E_INVALID: out NULL or out->size below the struct up to
// present_format; GFXHOST_E_UNSUPPORTED: gfxhost_vk_external_enable was not called; GFXHOST_E_DEVICE: no device yet.
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_device(struct GfxhostInstance *inst, GfxhostVkExternalDevice *out);

// The queue is the library's too. Vulkan wants every vkQueueSubmit / vkQueueSubmit2 / vkQueueWaitIdle /
// vkQueueBindSparse on it, and every vkDeviceWaitIdle, made by one thread at a time: the port makes its own under this
// lock and holds it for nothing else (the library's present thread waits for it). Not recursive. Any thread.
GFXHOST_SO_EXPORT void gfxhost_vk_queue_lock(struct GfxhostInstance *inst);
GFXHOST_SO_EXPORT void gfxhost_vk_queue_unlock(struct GfxhostInstance *inst);

// One frame. The image: 2D, 1 mip level, 1 layer, 1 sample, made on the library's device with at least
// VK_IMAGE_USAGE_SAMPLED_BIT (and TRANSFER_SRC for the test shots), owned by the queue family above. Formats:
// R8G8B8A8_UNORM, B8G8R8A8_UNORM, A2B10G10R10_UNORM_PACK32, R16G16B16A16_SFLOAT, and R8G8B8A8_SRGB / B8G8R8A8_SRGB if
// the image was made with VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT (the library reads its bytes through a UNORM view: colour
// values as encoded, like an NVN game's frame). Rows top-down; the whole image is the frame.
typedef struct GfxhostVkExternalFrame {
    uint32_t size;                       // sizeof(GfxhostVkExternalFrame)
    uint32_t flags;                      // 0 (none defined yet)
    uint64_t image;                      // the VkImage (its handle's bits: (uint64_t)(uintptr_t)img on 64-bit hosts)
    uint32_t format;                     // its VkFormat (above)
    uint32_t layout;                     // the VkImageLayout it is in once the port's submitted commands are done:
                                         // GENERAL, SHADER_READ_ONLY_OPTIMAL, COLOR_ATTACHMENT_OPTIMAL or
                                         // TRANSFER_SRC/DST_OPTIMAL. The library moves it to GENERAL and leaves it there.
    uint32_t width, height;              // the image's size, 1..GFXHOST_VK_EXTERNAL_MAX_SIDE
    float aspect;                        // the frame's display aspect (width / height); 0: width / height (of the content)
    uint32_t reserved0;                  // 0
    // (HOST_ABI 46; a frame of the earlier size ends above: the whole image) the rendered part, from the top-left
    // corner (dynamic resolution without new images: render at gfxhost_vk_external_hint's size into a larger image)
    uint32_t content_w, content_h;       // 1..width x 1..height, or 0 x 0: the whole image
    // (HOST_ABI 48; a frame of the HOST_ABI 46 size ends above: none of these) the colour space, the temporal inputs, the
    // port's GPU time and the UI layer. Each image below follows the colour image's rules (made on the library's device
    // with SAMPLED, the queue order as the dependency, the library's until gfxhost_vk_external_wait on it returns,
    // gfxhost_vk_external_forget before vkDestroyImage) and counts in GFXHOST_VK_EXTERNAL_IMAGES; the library moves each
    // to GENERAL and leaves it there. 0: none.
    uint32_t colorspace;                 // GFXHOST_VK_EXTERNAL_CS_* (0: the colour image is sRGB-encoded SDR, as before;
                                         // 1 / 2: HDR, through the HDR output or tone-mapped to SDR while it is off)
    uint32_t reset;                      // 1: the temporal history is not valid (a camera cut, a new scene); else 0
    uint64_t depth;                      // the scene depth (VkImage), the colour image's width x height: with mv, or 0
    uint32_t depth_format;               // D16_UNORM, X8_D24_UNORM_PACK32, D24_UNORM_S8_UINT, D32_SFLOAT, D32_SFLOAT_S8_UINT
                                         // or R32_SFLOAT; its depth as the port's projection wrote it (reversed:
                                         // GFXHOST_TEMPORAL_DEPTH_INVERTED in gfxhost_temporal_enable)
    uint32_t depth_layout;               // GENERAL, SHADER_READ_ONLY_OPTIMAL, DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                         // DEPTH_STENCIL_READ_ONLY_OPTIMAL, or for R32_SFLOAT COLOR_ATTACHMENT_OPTIMAL
    uint64_t mv;                         // the motion vectors (VkImage), the colour image's width x height: with depth, or 0
    uint32_t mv_format;                  // R16G16_SFLOAT, R16G16B16A16_SFLOAT or R32G32_SFLOAT (R, G the vector)
    uint32_t mv_layout;                  // GENERAL, SHADER_READ_ONLY_OPTIMAL or COLOR_ATTACHMENT_OPTIMAL
    float mv_scale_x, mv_scale_y;        // (R x mv_scale_x, G x mv_scale_y) = the move from this frame's pixel to where
                                         // it was the frame before, in UV of the render size, y down (0: 1). Vectors in
                                         // render pixels: 1 / the content width, 1 / the content height
    float jitter_x, jitter_y;            // the sub-pixel offset the frame was drawn at, render pixels, y down
                                         // (gfxhost_vk_external_hint's jitter is the library's sequence)
    float camera_near, camera_far;       // the camera's planes (0: the values of gfxhost_temporal_enable)
    float fov_y;                         // its vertical field of view, radians (0: as gfxhost_temporal_enable's)
    float gpu_ms;                        // the port's GPU time of its latest measured frame, ms (0: not measured): dynamic
                                         // resolution goes by it instead of frame times
    uint64_t ui;                         // the UI layer (VkImage): premultiplied RGBA drawn over the upscaled frame in
                                         // its place, before the port's HUD layers; or 0
    uint32_t ui_format;                  // as format (above)
    uint32_t ui_layout;                  // as layout (above)
    uint32_t ui_width, ui_height;        // its size (any: it is scaled over the whole place), 1..GFXHOST_VK_EXTERNAL_MAX_SIDE
} GfxhostVkExternalFrame;
// (HOST_ABI 48) GfxhostVkExternalFrame.colorspace. 1 and 2 (CONTRACTS r98): a frame already HDR; the library converts
// it on its render thread: kept above paper white while HDR output is on (§1.37), else tone-mapped to SDR (BT.2390 from
// 1000 nits to paper white), so the port renders HDR whatever the output is. The UI layer and the HUD stay SDR.
#define GFXHOST_VK_EXTERNAL_CS_SRGB_NONLINEAR       0u
#define GFXHOST_VK_EXTERNAL_CS_EXTENDED_SRGB_LINEAR 1u   // (R16G16B16A16_SFLOAT)
#define GFXHOST_VK_EXTERNAL_CS_HDR10_ST2084         2u   // (A2B10G10R10_UNORM_PACK32)
// The port's game thread (the thread that presents; the pacer may sleep in it). Every command that writes the image
// must have been submitted to the library's queue (under the lock) before this call: queue order is the dependency
// (the library's first command over the image is a barrier from all earlier commands). Returns once the frame is
// queued (the library draws it on its own thread). The image stays the library's until gfxhost_vk_external_wait on
// it returns; while the port presents nothing new (a paused game, the menu or keyboard up) the library may draw the
// last frame again, so the last image presented is not written until the next frame is presented. GFXHOST_OK;
// GFXHOST_E_INVALID (NULL, size, a format, layout, size or reserved field out of range, flags, a content size beyond
// the image or only one of its sides 0; HOST_ABI 48: a colorspace above 2 or its format, reset above 1, only one of
// depth / mv, their size not the colour image's, an image twice in the frame, a float not finite, camera_near / _far / fov_y /
// gpu_ms negative, a UI size); GFXHOST_E_UNSUPPORTED (no gfxhost_vk_external_enable); GFXHOST_E_DEVICE (no device yet);
// GFXHOST_E_LIMIT (GFXHOST_VK_EXTERNAL_IMAGES other images live: forget one). A new image (or a new size or format for
// one) first waits until its slot is free.
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_present(struct GfxhostInstance *inst, const GfxhostVkExternalFrame *f);

// Until the library is done with image (every present of it drawn and those submissions finished on the GPU): then the
// port may write it again. timeout_ns: UINT64_MAX waits for ever. Any thread. GFXHOST_OK (also for an image never
// presented); GFXHOST_E_TIMEOUT.
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_wait(struct GfxhostInstance *inst, uint64_t image, uint64_t timeout_ns);

// The library forgets image (its views go): call it, then vkDestroyImage. Waits as gfxhost_vk_external_wait.
// GFXHOST_OK (also for an image never presented); GFXHOST_E_TIMEOUT; GFXHOST_E_BUSY: it is the last frame presented
// (present another first, or call gfxhost_quit).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_forget(struct GfxhostInstance *inst, uint64_t image, uint64_t timeout_ns);

// The size in window pixels of the last outside frame's place in the window (the game's place, then the frame's own
// aspect inside it): a port may render at this size (or smaller: FSR 1 / bilinear scale it up, by the menu's Upscaler).
// 0 x 0 before the first frame is drawn. Any thread. GFXHOST_OK; GFXHOST_E_INVALID (w or h NULL).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_place(struct GfxhostInstance *inst, uint32_t *w, uint32_t *h);


// ---- (HOST_ABI 44, CONTRACTS §1.47 r92) services for an outside renderer: its config, the device facts, a pipeline
// cache and a cache folder the library keeps, and its queue submissions through the library's device-loss path.

// Once, after gfxhost_vk_external_enable, before gfxhost_window_open (main thread); copied (the strings too). A second
// call replaces the first.
#define GFXHOST_VK_EXTERNAL_F_SCALES 0x1u   // (HOST_ABI 46) GfxhostVkExternalConfig.flags: the port renders at
                                            // gfxhost_vk_external_hint's size, so adaptive's scale lever may move
typedef struct GfxhostVkExternalConfig {
    uint32_t size;                       // sizeof(GfxhostVkExternalConfig)
    uint32_t flags;                      // GFXHOST_VK_EXTERNAL_F_SCALES; without it the scale lever is held
    const char *cache_id;                // NULL, or the game's cache id, 1..63 of [A-Za-z0-9._-] (e.g. "ctr-0004000000AB0100"):
                                         // names the port's cache folder (gfxhost_vk_external_cache_dir) and is part of
                                         // the pipeline cache's tag; NULL: "default"
    const char *pipeline_key;            // NULL, or the renderer's version, 1..127 printable ASCII: part of the pipeline
                                         // cache's tag (another key starts a new cache)
    uint64_t mem_reserve_bytes;          // the GPU memory the port expects to use; the library keeps that much free of
                                         // its own optional allocations (texture residency) while the port uses less
} GfxhostVkExternalConfig;
// GFXHOST_OK; GFXHOST_E_INVALID (NULL, size, flags, a cache_id / pipeline_key out of range); GFXHOST_E_UNSUPPORTED (no
// gfxhost_vk_external_enable); GFXHOST_E_BUSY: the device exists already (nothing changes).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_config(struct GfxhostInstance *inst, const GfxhostVkExternalConfig *c);

// The device facts, so a port reads named facts instead of comparing vendor ids (driver_class, quirks).
#define GFXHOST_VK_DRIVER_OTHER      0u
#define GFXHOST_VK_DRIVER_LIBMALI    1u   // Arm's proprietary Mali driver
#define GFXHOST_VK_DRIVER_PANVK      2u   // Mesa PanVK (Mali)
#define GFXHOST_VK_DRIVER_TURNIP     3u   // Mesa Turnip (Adreno)
#define GFXHOST_VK_DRIVER_QCOM       4u   // Qualcomm's proprietary Adreno driver
#define GFXHOST_VK_DRIVER_RADV       5u   // Mesa RADV (AMD)
#define GFXHOST_VK_DRIVER_AMD        6u   // AMD's own drivers (proprietary, AMDVLK)
#define GFXHOST_VK_DRIVER_ANV        7u   // Mesa ANV (Intel)
#define GFXHOST_VK_DRIVER_INTEL      8u   // Intel's Windows driver
#define GFXHOST_VK_DRIVER_NVK        9u   // Mesa NVK (NVIDIA)
#define GFXHOST_VK_DRIVER_NVIDIA    10u   // NVIDIA's proprietary driver
#define GFXHOST_VK_DRIVER_SOFTWARE  11u   // lavapipe, SwiftShader
#define GFXHOST_VK_DRIVER_APPLE     12u   // MoltenVK
// Public driver quirk bits (the library's quirk rows, src/device/quirks.tsv, docs/QUIRKS.md, matched once at device pick)
#define GFXHOST_VK_QUIRK_DYN_VERTEX_INPUT_OFF 0x1u   // dynamic vertex input draws nothing on this driver: put the
                                                     // vertex input in each pipeline
#define GFXHOST_VK_QUIRK_ASTC_5X5_CPU         0x2u   // sampling ASTC 5x5 images next to aux surfaces hangs: decode
                                                     // ASTC 5x5 on the CPU
#define GFXHOST_VK_QUIRK_SRGB8_NO_CCS_E       0x4u   // the 8-bit sRGB RGBA / BGRA formats lose colour compression:
                                                     // prefer UNORM images with sRGB views where it matters
#define GFXHOST_VK_QUIRK_PIPELINE_CACHE_EMPTY 0x8u   // the driver keeps nothing of its compiles in a VkPipelineCache
                                                     // between launches (the library's pipeline cache file does not help)
typedef struct GfxhostVkExternalFacts {
    uint32_t size;                       // sizeof(GfxhostVkExternalFacts) (the caller sets it; the library writes what fits)
    uint32_t driver_class;               // GFXHOST_VK_DRIVER_*
    uint32_t vendor_id, device_id;       // VkPhysicalDeviceProperties (logs, bug reports: decide by driver_class / quirks)
    uint32_t driver_id;                  // VkDriverId (0: not reported)
    uint32_t driver_version;             // VkPhysicalDeviceProperties.driverVersion (raw)
    uint32_t quirks;                     // GFXHOST_VK_QUIRK_* bits
    uint32_t integrated;                 // 1: an integrated GPU (its heap is system memory)
    uint64_t heap_device_local;          // the largest device-local heap, bytes
    uint64_t budget_bytes;               // live: every heap's budget (VK_EXT_memory_budget where the driver has it)
    uint64_t usage_bytes;                // live: the process's use of every heap (the port's and the library's)
    uint64_t library_bytes;              // live: the library's own pooled device memory (its allocator's blocks;
                                         // 0 until it made one; memory it allocates per object is not counted)
    uint64_t port_budget_bytes;          // what the port may use: mem_reserve_bytes when it set one, else 85% of the
                                         // budget less the library's memory (0 when that is negative)
} GfxhostVkExternalFacts;
// Any thread, after gfxhost_window_open. GFXHOST_OK; GFXHOST_E_INVALID (out NULL or out->size below the struct up to
// integrated); GFXHOST_E_UNSUPPORTED (no enable); GFXHOST_E_DEVICE (no device yet).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_facts(struct GfxhostInstance *inst, GfxhostVkExternalFacts *out);

// A VkPipelineCache for the port's own pipelines, kept by the library: loaded at the first call from
// cache/ext_pipelines.bin when its tag (the GPU, the driver and its pipelineCacheUUID, cache_id and pipeline_key)
// matches and it is under NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb, saved with the library's cache (every few minutes while it
// grows, and at gfxhost_quit). The port passes it to vkCreate*Pipelines (internally synchronised there) from any
// thread and never destroys or merges into it. Any thread, after gfxhost_window_open. GFXHOST_OK (*out the handle's
// bits); GFXHOST_E_INVALID (out NULL); GFXHOST_E_UNSUPPORTED (no enable); GFXHOST_E_DEVICE (no device yet, or the
// driver refused an empty cache).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_pipeline_cache(struct GfxhostInstance *inst, uint64_t *out);

// The port's own cache folder (absolute, made if missing): cache/ext/<cache_id> in the library's working folder, and
// its byte budget (GFXHOST_EXT_CACHE_MAX_MB). The library prunes the files under cache/ext (least recently modified
// first, to three quarters of the budget) at this call and at gfxhost_quit; a port touches a file it uses (its mtime)
// to keep it. Any thread, after gfxhost_vk_external_enable. GFXHOST_OK; GFXHOST_E_INVALID (buf NULL, n 0, or
// budget_bytes NULL); GFXHOST_E_LIMIT (n too small: buf gets ""); GFXHOST_E_UNSUPPORTED (no enable); GFXHOST_E_DEVICE
// (the folder cannot be made).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_cache_dir(struct GfxhostInstance *inst, char *buf, uint32_t n,
                                                         uint64_t *budget_bytes);

// The port's queue submission (vkQueueSubmit2 on the library's queue, by its KHR name where the effective API version
// is 1.2): takes gfxhost_vk_queue_lock itself (do not hold it), and a VK_ERROR_DEVICE_LOST goes through the library's
// device-loss path (gfxhost_vk_external_lost). submits: n VkSubmitInfo2; fence: a VkFence's bits or 0. Returns the
// VkResult; VK_ERROR_INITIALIZATION_FAILED (-3) without enable or before the device. After a loss every call returns
// VK_ERROR_DEVICE_LOST without submitting.
GFXHOST_SO_EXPORT int32_t gfxhost_vk_queue_submit2(struct GfxhostInstance *inst, uint32_t n, const void *submits,
                                                   uint64_t fence);

// A VkResult from any other Vulkan call of the port (a fence wait, vkQueuePresentKHR of its own, an allocation):
// VK_ERROR_DEVICE_LOST (-4) enters the library's device-loss path (the last GPU operations and the driver's fault
// report in the log, then the library's outcome for a lost device: a fatal stop, or the owner's LOST state); other
// values do nothing. where: a short name for the log (NULL: "port"). Any thread.
GFXHOST_SO_EXPORT void gfxhost_vk_external_lost(struct GfxhostInstance *inst, int32_t vk_result, const char *where);


// ---- (HOST_ABI 45, CONTRACTS §1.40 r93) screens: up to GFXHOST_VK_EXTERNAL_SCREENS images a frame (a main screen and
// its sub screens, e.g. the two screens of a handheld), laid out by the library: the [video] rows screen_layout,
// screen_swap and screen_rotate (Display page, Screens section; live), the hotkeys (below), and the mapping of a window
// point to a screen's pixel for touch input.
#define GFXHOST_VK_EXTERNAL_SCREENS 4u
#define GFXHOST_SCREEN_MAIN 0u                    // role: exactly one per frame; its image takes the present path above
#define GFXHOST_SCREEN_SUB  1u                    // role: drawn by the library's screen pass (no post passes)
#define GFXHOST_SCREEN_FILTER_DEFAULT  0u         // main: the menu's Upscaler / Scale filter rows; sub: bilinear
#define GFXHOST_SCREEN_FILTER_NEAREST  1u         // (subs only)
#define GFXHOST_SCREEN_FILTER_BILINEAR 2u         // (subs only)
#define GFXHOST_SCREEN_FILTER_INTEGER  3u         // (subs only) nearest at the largest whole multiple that fits (1x or more)
typedef struct GfxhostVkExternalScreen {
    uint64_t image;                      // the VkImage, as GfxhostVkExternalFrame.image (the same rules)
    uint32_t format, layout;             // as GfxhostVkExternalFrame
    uint32_t width, height;              // as GfxhostVkExternalFrame
    float aspect;                        // the screen's display aspect (e.g. 5:3, 4:3); 0: width / height
    uint32_t role;                       // GFXHOST_SCREEN_MAIN / _SUB
    uint32_t filter;                     // GFXHOST_SCREEN_FILTER_*; the main screen: DEFAULT only
    uint32_t touch;                      // 1: the touch surface (gfxhost_vk_external_map_point's default screen); at most one
    uint32_t reserved;                   // 0
} GfxhostVkExternalScreen;
typedef struct GfxhostVkExternalScreens {
    uint32_t size;                       // sizeof(GfxhostVkExternalScreens)
    uint32_t flags;                      // 0 (stereo: reserved)
    uint32_t n;                          // 1..GFXHOST_VK_EXTERNAL_SCREENS
    uint32_t reserved;                   // 0
    const GfxhostVkExternalScreen *s;    // n screens; the index is the screen's number in map_point / screen_rects
} GfxhostVkExternalScreens;
// One frame of n screens: as gfxhost_vk_external_present for each image (the same thread, wait / forget, the
// GFXHOST_VK_EXTERNAL_IMAGES limit counts every image), drawn together. A frame of only a main screen is the same as
// gfxhost_vk_external_present but laid out (rotation, the map). GFXHOST_OK; GFXHOST_E_INVALID (NULL, size, flags,
// reserved, n, not exactly one main screen, two touch screens, a filter other than DEFAULT on the main screen, one
// image twice, any screen's fields as gfxhost_vk_external_present's); GFXHOST_E_UNSUPPORTED; GFXHOST_E_DEVICE;
// GFXHOST_E_LIMIT (as gfxhost_vk_external_present: nothing of the frame is presented).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_present_screens(struct GfxhostInstance *inst, const GfxhostVkExternalScreens *f);

// The layouts (the [video] screen_layout row's values; with one screen a frame every layout shows the main screen)
#define GFXHOST_SCREEN_LAYOUT_AUTO        0u   // MAIN_LARGE in a landscape window, STACKED in a portrait one (after rotation)
#define GFXHOST_SCREEN_LAYOUT_STACKED     1u   // a column: main, then the subs; each at one height
#define GFXHOST_SCREEN_LAYOUT_SIDE        2u   // a row: main, then the subs; each at one height
#define GFXHOST_SCREEN_LAYOUT_MAIN_ONLY   3u   // the main screen only (the subs are not drawn)
#define GFXHOST_SCREEN_LAYOUT_MAIN_LARGE  4u   // the main screen large, the subs small at its right
#define GFXHOST_SCREEN_LAYOUT_SUB_OVERLAY 5u   // the main screen, the first sub small over its bottom centre, translucent
#define GFXHOST_SCREEN_LAYOUT_SUB_ONLY    6u   // the first sub only
#define GFXHOST_SCREEN_LAYOUT_SINGLE_HUD  7u   // (HOST_ABI 47) the main screen, parts of the subs on it as HUD widgets (below)
#define GFXHOST_SCREEN_LAYOUT_SWAP        0x100u   // (gfxhost_vk_external_layout) the screen_swap row: subs first / the
                                                   // first sub large
#define GFXHOST_SCREEN_LAYOUT_ROT_SHIFT   16       // (gfxhost_vk_external_layout) quarter turns clockwise, bits 16..17
#define GFXHOST_SCREEN_HOTKEYS_OFF        0x1u     // GfxhostVkExternalLayouts.flags: no library hotkeys
typedef struct GfxhostVkExternalLayouts {
    uint32_t size;                       // sizeof(GfxhostVkExternalLayouts)
    uint32_t mask;                       // bit l: layout l in the L3 cycle; 0: all (AUTO and MAIN_ONLY always; the
                                         // row lists every layout)
    uint32_t dflt;                       // the port's default layout for this game (a port table value): the row's
                                         // default until the player picks one (then the ini keeps the player's)
    uint32_t flags;                      // GFXHOST_SCREEN_HOTKEYS_OFF
    float sub_scale;                     // MAIN_LARGE / SUB_OVERLAY (and SINGLE_HUD with no widget table): the small
                                         // screen's height / the large one's; 0: 0.35
    float overlay_opacity;               // SUB_OVERLAY (and SINGLE_HUD with no table): the small screen's opacity, 0..1;
                                         // 0: 0.6
} GfxhostVkExternalLayouts;
// Once, after gfxhost_vk_external_enable, before gfxhost_window_open (main thread). The rows show in the menu from
// here on (or from the first gfxhost_vk_external_present_screens, with every layout and AUTO). Hotkeys (unless
// HOTKEYS_OFF; read in gfxhost_menu_pad while the menu is closed; L3 and R3 then do not reach the game): tap R3 toggles
// the sub screens (MAIN_ONLY, or SINGLE_HUD when offered and a widget table is set (HOST_ABI 47), <-> the last layout
// that showed them whole), hold R3 shows them while held (peek), tap L3
// cycles the offered layouts; L3 + R3 together stays the menu chord. Each change posts a notice. GFXHOST_OK;
// GFXHOST_E_INVALID (NULL, size, a mask or dflt bit beyond SINGLE_HUD (beyond SUB_ONLY before HOST_ABI 47), dflt not
// offered, flags, a scale or opacity out of 0..1); GFXHOST_E_UNSUPPORTED (no enable); GFXHOST_E_BUSY (the window is
// open).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_layouts(struct GfxhostInstance *inst, const GfxhostVkExternalLayouts *l);
// The layout in effect now (AUTO resolved for the window, a peek included) | GFXHOST_SCREEN_LAYOUT_SWAP | quarter
// turns << GFXHOST_SCREEN_LAYOUT_ROT_SHIFT: a port with its own merged layouts keys off it. Any thread. GFXHOST_OK;
// GFXHOST_E_INVALID (cur NULL); GFXHOST_E_UNSUPPORTED (no enable).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_layout(struct GfxhostInstance *inst, uint32_t *cur);

// Screen actions (CONTRACTS §1.40 Actions r99, no HOST_ABI step): the hotkeys' work from the port's own bindable controls. The bits are in the order of
// input-host's INPUTHOST_SCREEN_ACTIONS rows (inputhost.h), so with those rows declared from action index k the port
// passes inputhost_action_poll's (pressed >> k) & 15 and (held >> k) & 15 each frame.
#define GFXHOST_SCREEN_ACT_TOGGLE 0x1u   // pressed: as a tap of R3 (the sub screens hidden / shown again)
#define GFXHOST_SCREEN_ACT_CYCLE  0x2u   // pressed: as a tap of L3 (the next offered layout)
#define GFXHOST_SCREEN_ACT_PEEK   0x4u   // held: the sub screens shown while held, as a held R3 (not stored)
#define GFXHOST_SCREEN_ACT_SWAP   0x8u   // pressed: the screen_swap row flips (the sub screens before / after the main), with its notice
#define GFXHOST_SCREEN_ACT_ALL    0xFu
// Each pressed bit runs once (toggle before cycle) and posts the hotkey's notice; held PEEK peeks until a call without
// it. Works with GFXHOST_SCREEN_HOTKEYS_OFF too (then L3 / R3 reach the game and only the actions change the layout).
// Nothing happens while the in-game menu is open (a peek ends), nor before the screens are offered. Any thread, once
// a frame. GFXHOST_OK; GFXHOST_E_INVALID (a bit beyond GFXHOST_SCREEN_ACT_ALL); GFXHOST_E_UNSUPPORTED (no enable).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_screen_actions(struct GfxhostInstance *inst, uint32_t pressed, uint32_t held);

// A window point (window pixels, as SDL reports touch / mouse positions times the pixel density) to a screen's pixel,
// by the last frame drawn: the screen drawn on top there (inside 1), else the touch screen (else the main) with the
// point clamped to it (inside 0). While the touch screen is not drawn (MAIN_ONLY, SINGLE_HUD, a peek released) every
// point maps to it through the last frame that drew it (hidden 1), so the game still gets touch. (HOST_ABI 47) A point
// on a HUD widget maps first: to the widget's source screen at the crop's pixel there (inside 1, hidden 0). Any thread.
typedef struct GfxhostScreenPoint {
    uint32_t size;                       // sizeof(GfxhostScreenPoint) (the caller sets it)
    uint32_t screen;                     // the screen's index in the frame
    uint32_t inside;                     // 1: the point is on that screen
    uint32_t hidden;                     // 1: that screen is not drawn now (the last frame that drew it mapped the point)
    float x, y;                          // the point in that screen's image pixels (0 .. width / height)
} GfxhostScreenPoint;
// GFXHOST_OK; GFXHOST_E_INVALID (out NULL or out->size); GFXHOST_E_UNSUPPORTED (no enable); GFXHOST_E_BUSY (no frame
// drawn yet).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_map_point(struct GfxhostInstance *inst, float wx, float wy, GfxhostScreenPoint *out);
// Where each screen of the last frame drawn went, in window pixels (whole pixels; rot: quarter turns clockwise;
// visible 0: not drawn). *n: the frame's screens (0 before the first). Any thread. GFXHOST_OK; GFXHOST_E_INVALID
// (out NULL with cap > 0, n NULL); GFXHOST_E_UNSUPPORTED (no enable); GFXHOST_E_LIMIT (cap < *n: the first cap written).
typedef struct GfxhostScreenRect { float x, y, w, h; uint32_t rot, visible; } GfxhostScreenRect;
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_screen_rects(struct GfxhostInstance *inst, GfxhostScreenRect *out, uint32_t cap,
                                                            uint32_t *n);


// ---- (HOST_ABI 46, CONTRACTS §1.40 r94) the render size: what the Internal resolution row and adaptive performance
// ask of an outside renderer's main screen. The port renders render_w x render_h (into the top-left part of a larger
// image: GfxhostVkExternalFrame.content_w / _h) and the library scales it into the place, like an NVN game's frame.
// The scale lever of adaptive performance moves the size only for a port that set GFXHOST_VK_EXTERNAL_F_SCALES; without
// it the lever is held (the frame-rate lever is the same for both). The library's GPU timer does not see the port's
// work: dynamic resolution goes by frame times for an outside renderer, or (HOST_ABI 48) by the frame's gpu_ms.
typedef struct GfxhostVkExternalHint {
    uint32_t size;                       // sizeof(GfxhostVkExternalHint) (in: at least the HOST_ABI 46 size, offsetof
                                         // jitter_x; out: what was written, the smaller of that and this size)
    uint32_t screen;                     // GFXHOST_SCREEN_MAIN
    uint32_t render_w, render_h;         // what to render the next frame at: the main screen's place x the Internal
                                         // resolution row x adaptive's factor (0 x 0 before the first frame is drawn);
                                         // with a temporal upscaler on and the ratio row at preset: / its ratio
                                         // (CONTRACTS §1.38; the row is in the resolution model)
    uint32_t min_w, min_h, max_w, max_h; // where the scale lever may take it (all equal to render_w x _h while it is held)
    float present_hz;                    // the rate the pacer presents at (0: unpaced, or not known yet)
    float refresh_hz;                    // the display's refresh rate (0: not known yet)
    uint32_t scaling;                    // 1: the scale lever moves render_w x _h (F_SCALES and adaptive's lever on)
    uint32_t reserved;                   // 0
    uint64_t frame;                      // the present (count of frames presented so far, from 1) the hint is for
    // (HOST_ABI 48)
    float jitter_x, jitter_y;            // the library's jitter for that frame (render pixels, y down; 0 while temporal
                                         // is 0): draw at it and hand it back in GfxhostVkExternalFrame.jitter_x / _y
    uint32_t temporal;                   // the temporal upscaler a frame with depth and mv takes (the [video] row value
                                         // upscaler_temporal in effect); 0: none (the row off, no gfxhost_temporal_enable,
                                         // or the device cannot run it): the frame's depth and mv are not read
    uint32_t reserved1;                  // 0
} GfxhostVkExternalHint;
// The game thread, once a frame before it renders (the hint follows the last frame drawn: a change shows a frame or two
// later). GFXHOST_OK; GFXHOST_E_INVALID (out NULL, size, screen not GFXHOST_SCREEN_MAIN); GFXHOST_E_UNSUPPORTED (no
// gfxhost_vk_external_enable).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_hint(struct GfxhostInstance *inst, uint32_t screen, GfxhostVkExternalHint *out);

// ---- (HOST_ABI 47, CONTRACTS §1.40 r96) HUD widgets: the layout GFXHOST_SCREEN_LAYOUT_SINGLE_HUD (the row value hud,
// "One screen") draws the main screen fitted, as MAIN_ONLY, and over it (or in the window's bars) parts of the sub
// screens: each a crop of a sub screen's image, placed by an anchor, an offset and a scale, drawn after every screen in
// table order (bilinear, or nearest when its screen's filter is NEAREST / INTEGER or the widget is INTEGER; no post
// passes), in the window image's own render pass (no copy of the sub image). The table is per-game data (a port's
// rows). With no table the layout shows the touch screen (else the first sub) whole, small in the main screen's
// bottom-right corner (GfxhostVkExternalLayouts.sub_scale and overlay_opacity). (HOST_ABI 51) The [video] row
// screen_hud_scale (Inset size) multiplies every widget's size (offsets are not scaled); AUTO resolves to SINGLE_HUD in
// a landscape window when the port's default layout (GfxhostVkExternalLayouts.dflt) is SINGLE_HUD (any window with
// GFXHOST_HUD_SETS_TALL_HUD).
#define GFXHOST_HUD_WIDGETS 32u          // widgets in a table, at most (HOST_ABI 51: was 16)
#define GFXHOST_HUD_NAME    24u          // a name's bytes with its NUL
#define GFXHOST_HUD_ANCHOR_TOP_LEFT     0u   // anchors: the widget's corner / edge centre at the same corner / edge of the
#define GFXHOST_HUD_ANCHOR_TOP          1u   // anchor box (the main screen's rect; GFXHOST_HUD_IN_WINDOW: the window)
#define GFXHOST_HUD_ANCHOR_TOP_RIGHT    2u
#define GFXHOST_HUD_ANCHOR_LEFT         3u
#define GFXHOST_HUD_ANCHOR_CENTRE       4u
#define GFXHOST_HUD_ANCHOR_RIGHT        5u
#define GFXHOST_HUD_ANCHOR_BOTTOM_LEFT  6u
#define GFXHOST_HUD_ANCHOR_BOTTOM       7u
#define GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT 8u
#define GFXHOST_HUD_FADE_STATIC 0x1u     // flags: fades to fade_opacity while its crop's pixels do not change
#define GFXHOST_HUD_HIDDEN      0x2u     // flags: starts hidden (gfxhost_vk_external_hud_visible shows it)
#define GFXHOST_HUD_IN_WINDOW   0x4u     // flags: anchored to the window (e.g. the bars beside a 5:3 main screen)
#define GFXHOST_HUD_INTEGER     0x8u     // (HOST_ABI 51) flags: drawn nearest at the whole multiple of its crop's pixels
                                         // nearest the asked height (at least 1x; at most what fits the window)
#define GFXHOST_HUD_PREFER_BARS 0x10u    // (HOST_ABI 51) flags: anchored to the window when the window's bar on the
                                         // anchor's side (either side of a corner; none for CENTRE) holds the widget
                                         // and the safe margin across it, else to the main screen; with a bottom
                                         // anchor the main screen is drawn at the window's top (the free space below
                                         // as one strip) while the widget is shown
#define GFXHOST_HUD_NO_TOUCH    0x20u    // (HOST_ABI 51) flags: not a touch place (map_point and hud_rects skip it)
typedef struct GfxhostHudWidget {
    char name[GFXHOST_HUD_NAME];         // unique in the table, 1..23 bytes and a NUL (gfxhost_vk_external_hud_visible)
    uint32_t screen;                     // the source screen's index in the frame (GfxhostVkExternalScreens.s); a frame
                                         // where that is not a sub screen does not draw the widget
    uint32_t x, y, w, h;                 // the crop in that image's pixels (w, h >= 1; clipped to the image)
    uint32_t anchor;                     // GFXHOST_HUD_ANCHOR_*
    uint32_t flags;                      // GFXHOST_HUD_*
    float dx, dy;                        // offset from the anchored place, in main-screen heights (+x right, +y down),
                                         // -1..1; the widget then stays inside the window
    float scale;                         // 0..8; 0: 1 = the crop as large as it would be with its screen drawn at the main
                                         // screen's height (two screens of one line count: their pixels at one size)
    float opacity;                       // 0..1; 0: 1
    float fade_opacity;                  // FADE_STATIC: the opacity once faded, 0..1 (0: gone)
    uint32_t fade_after;                 // FADE_STATIC: frames presented with the crop unchanged before the fade; 0: 120
    uint32_t fade_frames;                // FADE_STATIC: frames the fade takes; 0: 30 (a change shows it at once)
} GfxhostHudWidget;
typedef struct GfxhostHudWidgets {
    uint32_t size;                       // sizeof(GfxhostHudWidgets)
    uint32_t n;                          // 0..GFXHOST_HUD_WIDGETS; 0: no table (the corner fallback above)
    const GfxhostHudWidget *w;           // n widgets (NULL when n is 0)
    uint32_t flags;                      // 0
    uint32_t reserved;                   // 0
} GfxhostHudWidgets;
// The table, copied (the port's memory may go); replaces the one before (every widget's shown state from its flags;
// HOST_ABI 51: the sets are dropped, set them again after a new table).
// Any thread, after gfxhost_vk_external_enable; takes effect at the next frame drawn. GFXHOST_OK; GFXHOST_E_INVALID
// (NULL, size, flags, reserved, n, w NULL with n > 0, a name empty, unterminated or twice, screen >=
// GFXHOST_VK_EXTERNAL_SCREENS, w or h 0, x + w or y + h over GFXHOST_VK_EXTERNAL_MAX_SIDE, anchor, a widget's flags, an
// offset, scale or opacity out of range); GFXHOST_E_UNSUPPORTED (no enable).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_hud_widgets(struct GfxhostInstance *inst, const GfxhostHudWidgets *t);
// Shows (on 1) or hides (on 0) the widget named name, for state-driven widgets (e.g. a panel only in battle, from the
// port's game-state reads). Any thread; takes effect at the next frame drawn. GFXHOST_OK; GFXHOST_E_INVALID (name NULL,
// on > 1, no such widget in the table); GFXHOST_E_UNSUPPORTED (no enable).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_hud_visible(struct GfxhostInstance *inst, const char *name, uint32_t on);

// ---- (HOST_ABI 51, CONTRACTS §1.40 r102) HUD widget sets: per game state, which widgets of the table are shown and,
// for the moments a game needs its whole second screen (touch play), a two-screen layout. A set's layout applies only
// while the player's Screen layout row is hud (or AUTO resolved to it) and the row screen_hud_expand ("Both screens
// when needed") is on; a player who picked a two-screen layout keeps it in every set. The first time a set changes the
// layout a notice names it. The hotkeys and actions keep working (toggle: the row; peek: both screens while held).
#define GFXHOST_HUD_SETS          32u          // sets in a list, at most
#define GFXHOST_HUD_SET_KEEP      0xFFFFFFFFu  // GfxhostHudSet.layout: the player's layout (the set only shows widgets)
#define GFXHOST_HUD_SETS_TALL_HUD 0x1u         // GfxhostHudSets.flags: AUTO resolves to SINGLE_HUD in upright windows too
                                               // (a port whose default is SINGLE_HUD; else upright windows stack)
typedef struct GfxhostHudSet {
    char name[GFXHOST_HUD_NAME];         // unique in the list, 1..23 bytes and a NUL (gfxhost_vk_external_hud_set)
    uint32_t layout;                     // GFXHOST_SCREEN_LAYOUT_* (AUTO .. SINGLE_HUD) | GFXHOST_SCREEN_LAYOUT_SWAP, or
                                         // GFXHOST_HUD_SET_KEEP; SWAP here replaces the screen_swap row while it applies
    uint32_t widgets;                    // bit i: table widget i shown in this set (bits beyond the table's n: 0)
    uint32_t hold;                       // frames this set stays drawn before a later gfxhost_vk_external_hud_set takes
                                         // effect (that one waits; only the last asked is kept); 0: none
    uint32_t flags;                      // 0
} GfxhostHudSet;
typedef struct GfxhostHudSets {
    uint32_t size;                       // sizeof(GfxhostHudSets)
    uint32_t n;                          // 0..GFXHOST_HUD_SETS; 0: no sets (the table's own shown states)
    const GfxhostHudSet *s;              // n sets (NULL when n is 0)
    float safe;                          // window-anchored widgets (IN_WINDOW, PREFER_BARS in a bar) keep this many
                                         // window heights from the window's edges, 0..0.25 (e.g. 0.02)
    uint32_t flags;                      // GFXHOST_HUD_SETS_TALL_HUD
    uint32_t reserved;                   // 0
} GfxhostHudSets;
// The sets, copied; replaces the ones before (no set in effect: the table's shown states until
// gfxhost_vk_external_hud_set). After gfxhost_vk_external_hud_widgets (a mask bit beyond its n is refused). Any thread.
// GFXHOST_OK; GFXHOST_E_INVALID (NULL, size, flags, reserved, n, s NULL with n > 0, safe out of range, a name empty,
// unterminated or twice, a layout other than KEEP or AUTO .. SINGLE_HUD with SWAP, a widget bit with no table widget, a
// set's flags); GFXHOST_E_UNSUPPORTED (no enable).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_hud_sets(struct GfxhostInstance *inst, const GfxhostHudSets *s);
// Puts the set named name in effect (NULL: none, the table's shown states from its flags): every widget's shown state
// from the set's mask (gfxhost_vk_external_hud_visible still shows / hides one inside the set), and its layout. Any
// thread; takes effect at the next frame drawn (or when the set in effect has held its frames). Asking for the set in
// effect changes nothing. GFXHOST_OK; GFXHOST_E_INVALID (no such set); GFXHOST_E_UNSUPPORTED (no enable).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_hud_set(struct GfxhostInstance *inst, const char *name);
// Where the table's widgets went in the last frame drawn, for touch (input-host): one entry per table widget in table
// order, NO_TOUCH widgets left out (with no table: the corner fallback, index 0, when drawn). shown 0: not drawn that
// frame (hidden, another layout, its source not a sub, an empty crop; the rect and crop are then 0). Any thread.
typedef struct GfxhostHudRect {
    float x, y, w, h;                    // the drawn rect in window pixels (whole pixels)
    uint32_t rot;                        // quarter turns clockwise the crop is drawn with
    uint32_t screen;                     // the source screen's index in the frame
    float sx, sy, sw, sh;                // the crop drawn, in that screen's image pixels (clipped to the image)
    uint32_t index;                      // the widget's index in the table
    uint32_t shown;                      // 1: drawn in that frame
    uint32_t flags;                      // the widget's GFXHOST_HUD_* flags
    uint32_t reserved;                   // 0
} GfxhostHudRect;
// *n: the entries (0 before the first frame drawn). GFXHOST_OK; GFXHOST_E_INVALID (out NULL with cap > 0, n NULL);
// GFXHOST_E_UNSUPPORTED (no enable); GFXHOST_E_LIMIT (cap < *n: the first cap written).
GFXHOST_SO_EXPORT uint32_t gfxhost_vk_external_hud_rects(struct GfxhostInstance *inst, GfxhostHudRect *out, uint32_t cap, uint32_t *n);

#ifdef __cplusplus
}
#endif
