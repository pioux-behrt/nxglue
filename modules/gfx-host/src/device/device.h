// gfx-host internal: device facts, device policy and the Vulkan setup shared by every create path (
// driver and vendor comparisons live in src/device/ only). Used by the stage-A core (LAS Recomp's SDL
// path, src/nvn/vulkan/device.c) and by the B2 headless create (src/api/create.c). Plain C on the Vulkan headers:
// it includes neither gfxhost.h nor gfxhost_next.h, so both sides can use it.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "../nvn/be_caps.h"  // (BeCaps: gfxhost__be_caps_vk below)
#include "../nvn/temporal_class.h"  // (GFXHOST__TCLASS_*: gfxhost__dev_temporal_class below)
#include "quirks.h"

// device-policy rows; the values are GFXHOST_DEVCLASS_* of include/gfxhost_next.h
#define GFXHOST__DEV_DESKTOP   1u
#define GFXHOST__DEV_LIBMALI   2u
#define GFXHOST__DEV_PANVK     3u
#define GFXHOST__DEV_TURNIP    4u
#define GFXHOST__DEV_APPLE     5u
#define GFXHOST__DEV_SOFTWARE  6u
#define GFXHOST__DEV_QCOM      7u
#define GFXHOST__DEV_TIER_LOW  1u   // GFXHOST_TIER_*
#define GFXHOST__DEV_TIER_MID  2u
#define GFXHOST__DEV_TIER_HIGH 3u

#define GFXHOST_POOL_PLAIN_IMAGES 14  // (vulkan/pool.c: the image bindings of a pool set, checked there; vk_setup.c)
// What the rest of the library may know about the device: named facts instead of vendor ids and name matches.
typedef struct GfxhostDevInfo {
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    char driver_name[VK_MAX_DRIVER_NAME_SIZE];
    char driver_info[VK_MAX_DRIVER_INFO_SIZE];
    uint32_t vendor, device, driver_id, api_version, driver_version;
    bool integrated;          // VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
    bool arm, qualcomm, intel, amd, nvidia;   // by PCI vendor id (Arm covers libmali and PanVK)
    bool radv;                // Mesa's RADV (its device name, as LASRecomp has always matched it)
    bool amd_driver;          // AMD's own drivers (proprietary or AMDVLK)
    bool mesa;                // a Mesa driver (gfxhost__dev_is_mesa: driverInfo "Mesa ...", or a Mesa VkDriverId)
    // ---- the driver quirk fields (src/device/quirks.tsv sets them, once, at device pick; docs/QUIRKS.md has each
    // row's driver, version range, evidence and probe). The identity facts above are for logs and the policy rows;
    // decisions read these (tools/gen_quirks.sh check refuses identity reads outside src/device).
    bool heap_dmabuf_default; // the guest heap as driver memory by default (LA #564, #483): RADV and Mesa's PanVK
    bool cb_rows_default;     // constant-buffer row reads with the else-arm fix (NXGLUE_DEBUG_FEATURE=cb_rows=2) by default: Turnip
    bool fast_minmax_default; // fmin / fmax / saturate as the GPU own min / max / clamp by default: Mesa ANV (a fact, not a class)
    bool i2f_rne_default;     // 32-bit int -> float in translated shaders rounded by hand (shader.h maxwell_glsl_i2f_rne) where the
                              // driver truncates (quirks.tsv i2f_rne_turnip); GFXHOST_I2F_RNE=0 / =1 overrides
    bool overlap_default;     // the GPU overlap (+ its safety) on by default even over the gmem copies: Turnip, PanVK, libmali
    uint8_t overlap_safety_default; // the OVS_ bit mask the safety takes while the overlap is on by default (0 = all four): libmali 7
    uint8_t region_window_mb_default; // RADV 4: the pool import window (NXGLUE_DEBUG_TUNE=region_window) acts here (its kernel driver checks the pages); 0: stays off
    bool overlap_group_default; // fence waits deferred by wait group (NXGLUE_DEBUG_FEATURE=overlap_group=1) by default: every driver but libmali
    bool cb_release_default;  // command buffers reset with RELEASE_RESOURCES before each begin (LA 057afe2): Arm's driver
    bool radv_vb_mask_bug;    // RADV before Mesa 26.1: a vertex buffer bind assigns its misalignment re-check marks
                              // instead of adding them (exec.c vb_new_order)
    bool intel_srgb_no_ccs_e; // Intel Gen9 / 9.5 (Skylake .. Comet Lake): the sRGB 8-bit RGBA / BGRA formats have no CCS_E
                              // (Gen11+ only), so Mesa's ANV gives a UNORM image that lists its sRGB twin as a view format
                              // CCS_D, which in GENERAL layout is no compression and no fast clear (textures.c create_image)
    bool lean_usage_off_default; // Intel Gen9 / 9.5 with Mesa ANV: lean usage (device.c) off by default. Its format lists keep
                              // CCS_E on the colour targets, and CCS_E with ANV fast clears in GENERAL layout hangs the GPU there
                              // (UHD 630, Mesa 26.2.7, 11-29); NXGLUE_DEBUG_FEATURE=lean_usage=1 still overrides
    bool astc_5x5_decode;     // Intel Gen9 / 9.5 with Mesa ANV: ASTC 5x5 textures are decoded on the CPU (textures.c
                              // create_image). The Gen9 sampler hangs when an ASTC 5x5 texture and a texture with an aux
                              // surface are in its cache together; ANV offers the format with no workaround (Mesa iris does
                              // not offer it on Gen9; UHD 630, Mesa 26.2.7, 11-29); NXGLUE_DEBUG_FEATURE=astc_5x5_decode=0 / =1 overrides
    bool heap_import_faults;  // Windows: AMD's integrated driver (one import of the whole heap faults): lazy chunks
    bool dyn_vertex_off;      // Windows: Intel's frozen driver for older iGPUs (Vulkan <= 1.3.215) draws nothing with dynamic vertex input
    bool split_barrier_default; // pass barriers split by stage by default (NXGLUE_DEBUG_FEATURE=split_barrier): Arm
    bool easu_fp16_default;   // the input upscale's EASU / RCAS in half precision by default (NXGLUE_DEBUG_FEATURE=easu_fp16=auto): the
                              // drivers where it measurably wins (quirks.tsv rows easu_fp16_*)
    bool opt_fs_default;      // fragment / compute SPIR-V optimised by default (NXGLUE_DEBUG_FEATURE=opt_fs): Arm
    bool soft_write_tracking_default; // soft write tracking over the userptr heap (NXGLUE_WRITE_TRACKING): Arm (kbase pins)
    bool region_import_host_copy; // host-copy regions may be imported in place (exec.c region imports): every vendor but Arm
    bool structured_default;  // structured shaders by default (NXGLUE_DEBUG_FEATURE=structure): Arm, Qualcomm
    bool push_cb_default;     // c1 inlined + push constants by default (NXGLUE_DEBUG_FEATURE=push_cb): Arm, Qualcomm
    bool stack_vars_default;  // branch stacks as variables by default (NXGLUE_DEBUG_FEATURE=stack_arrays=0): Intel
    bool placeholder_color_default; // a throwaway colour attachment in depth-only passes (NXGLUE_DEBUG_FEATURE=placeholder_color): Intel
    bool heap_whole_userptr;  // the guest heap as one whole userptr import, not chunks: AMD
    bool host_import_heap_off; // no whole-heap host import: NVIDIA
    bool heap_lazy_chunks;    // the guest heap in lazy chunks when the dma-buf heap is off: RADV
    bool pipeline_binary_default; // our own pipeline binaries by default (NXGLUE_DEBUG_FEATURE=pipeline_binary): AMD's own drivers
    bool asr_left_out;        // the Arm ASR temporal upscaler is not offered (exec_present.c vk_temporal_device): Intel with Mesa
    bool fsr3_desktop_vendor; // FSR 3.1's GPU class marker (temporal.h GfxhostFsr3Dev.desktop_vendor): AMD, NVIDIA, Intel
    GfxhostQuirkResult quirks; // the applied rows, forced ids and decoded driver version (the startup line)
    uint32_t devclass;        // GFXHOST__DEV_* (detected)
    uint32_t perf_tier;       // GFXHOST__DEV_TIER_* (detected)
    uint8_t temporal_class;   // the temporal upscaler's device class (GFXHOST__TCLASS_*, ../nvn/temporal_class.h;
                              // gfxhost__dev_temporal_class below): keys its per-backend availability table (temporal.c)
} GfxhostDevInfo;
// The temporal upscaler's device class (asr-menu-gate, owner 11-29 mvs3-asr-menu; F3 table, owner 11-30 asr-opt-1129): the
// Arm ASR pass alone costs more than the game's whole frame on the mobile GPUs (one port, 1600x900 -> 1920x1080, ASR Quality:
// Mali-G610 libmali 15.5 ms against a 21.9 ms frame, Adreno 643 Turnip 21.6 ms against 21.0 ms; research/mv-s3-g / mv-s3-h
// 11-29). Arm (libmali, PanVK) and Qualcomm (Turnip, Qualcomm's driver) by PCI vendor id or driver id; any other integrated
// GPU on a host that is not x86 (Imagination, Broadcom, Apple, ...) and the CPU drivers are OTHER; discrete GPUs and x86
// integrated GPUs are DESKTOP. Device facts only, never names.
static inline uint8_t gfxhost__dev_temporal_class(uint32_t vendor, uint32_t driver_id, bool integrated, bool x86_host) {
    if (vendor == 0x13B5u || driver_id == VK_DRIVER_ID_ARM_PROPRIETARY || driver_id == VK_DRIVER_ID_MESA_PANVK)
        return GFXHOST__TCLASS_MALI;
    if (vendor == 0x5143u || driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY || driver_id == VK_DRIVER_ID_MESA_TURNIP)
        return GFXHOST__TCLASS_ADRENO;
    if (driver_id == VK_DRIVER_ID_MESA_LLVMPIPE || driver_id == VK_DRIVER_ID_GOOGLE_SWIFTSHADER) return GFXHOST__TCLASS_OTHER;
    if (integrated && !x86_host) return GFXHOST__TCLASS_OTHER;
    return GFXHOST__TCLASS_DESKTOP;
}
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
#define GFXHOST__X86_HOST 1
#else
#define GFXHOST__X86_HOST 0
#endif
// quirks: NXGLUE_DEBUG_FACT=quirks ("+id,-id", tests; NULL: none). Matches quirks.tsv once and fills the quirk fields.
void gfxhost__dev_info(VkPhysicalDevice phys, const char *quirks, GfxhostDevInfo *out);
// A Mesa driver: driverInfo starts with "Mesa " (how every Mesa Vulkan driver fills it), or the driver id is one of
// Mesa's (for a build whose driverInfo says something else).: the varying renumbering's row.
bool gfxhost__dev_is_mesa(uint32_t driver_id, const char *driver_info);
// NXGLUE_DEBUG_FEATURE=easu_fp16 as given (on / 1, off / 0, auto or unset: the device fact easu_fp16_default)
bool gfxhost__easu_fp16_want(const char *setting, const GfxhostDevInfo *info);
// (HOST_ABI 44) the device facts an outside renderer reads (gfxhost_vk_external_facts): the driver class (the values of
// GFXHOST_VK_DRIVER_*, include/gfxhost_vk_external.h) and the public quirk bits (GFXHOST_VK_QUIRK_*) from the resolved
// quirk fields, so ports decide by named facts, never by vendor ids.
#define GFXHOST__DRV_OTHER 0u
#define GFXHOST__DRV_LIBMALI 1u
#define GFXHOST__DRV_PANVK 2u
#define GFXHOST__DRV_TURNIP 3u
#define GFXHOST__DRV_QCOM 4u
#define GFXHOST__DRV_RADV 5u
#define GFXHOST__DRV_AMD 6u
#define GFXHOST__DRV_ANV 7u
#define GFXHOST__DRV_INTEL 8u
#define GFXHOST__DRV_NVK 9u
#define GFXHOST__DRV_NVIDIA 10u
#define GFXHOST__DRV_SOFTWARE 11u
#define GFXHOST__DRV_APPLE 12u
#define GFXHOST__PQ_DYN_VERTEX_OFF 0x1u        // dyn_vertex_off
#define GFXHOST__PQ_ASTC_5X5_CPU 0x2u          // astc_5x5_decode
#define GFXHOST__PQ_SRGB8_NO_CCS_E 0x4u        // intel_srgb_no_ccs_e
#define GFXHOST__PQ_PIPELINE_CACHE_EMPTY 0x8u  // pipeline_binary_default
uint32_t gfxhost__dev_driver_class(uint32_t driver_id);
void gfxhost__dev_public_facts(const GfxhostDevInfo *d, uint32_t *driver_class, uint32_t *vendor, uint32_t *device,
                               uint32_t *driver_id, uint32_t *driver_version, uint32_t *quirks, uint32_t *integrated);


// ---- shared Vulkan setup. Every log line goes through the caller's callback (one line, no trailing newline
// stripped: the text is what LASRecomp's LOG printed).
typedef void (*GfxhostVkLogFn)(void *ctx, const char *text);
// The host arrays the setup makes itself (device and queue lists, extension lists) come from alloc(ctx, n, size)
// when it is set, else from calloc; either way free() releases them. The B2 create passes its counted allocator,
// so GFXHOST_FAULT_ALLOC reaches the Vulkan setup.
typedef void *(*GfxhostVkCallocFn)(void *ctx, size_t n, size_t size);

// ---- the device-policy knob table (one table, with the name, the core default and the value per
// device class; CONTRACTS §1.2 r12). The features a row's mechanism needs come from the device itself, probed once:
// a class row that names a mechanism the device lacks falls to the row's fallback (forcing a device class in tests
// changes the class row, never the probed features).
typedef struct GfxhostDevFeat {
    bool cond_render;         // VK_EXT_conditional_rendering with conditionalRendering
    bool calibrated_ts;       // VK_KHR_ / VK_EXT_calibrated_timestamps, timestampComputeAndGraphics, queue timestamp bits
    bool geometry_shader;     // geometryShader
    bool dual_src_blend;      // dualSrcBlend
    bool bc;                  // textureCompressionBC
    bool vs_ballot;           // subgroup ballot and vote in the vertex stage (Vulkan 1.1 subgroup properties)
    bool fs_shuffle;          // subgroup shuffles in the fragment stage (Turnip on Adreno 6xx lists compute only)
    bool mesa;                // a Mesa driver (not a Vulkan feature, a driver fact): the
                              // floor of NXGLUE_DEBUG_FEATURE=varying_compact, so a class row never turns it on for another driver
    bool sparse;              // (sparse layout) sparseBinding, sparseResidencyBuffer, bufferDeviceAddress
                              // and a queue family with VK_QUEUE_SPARSE_BINDING_BIT: the floor of GFXHOST_GUEST_LAYOUT
} GfxhostDevFeat;
// The features of phys (ts_bits: the picked queue family's timestampValidBits). The extension list comes from
// alloc(ctx, n, size) when it is set, else calloc; it is released with free(). 0: done; -1: out of host memory.
int gfxhost__dev_features(VkPhysicalDevice phys, uint32_t ts_bits, GfxhostVkCallocFn alloc, void *ctx, GfxhostDevFeat *out);

#define GFXHOST__DEV_CLASSES 8u   // GFXHOST__DEV_* are 1..7; index 0 is unused
#define GFXHOST__FEAT_COND_RENDER     0
#define GFXHOST__FEAT_CALIBRATED_TS   1
#define GFXHOST__FEAT_GEOMETRY_SHADER 2
#define GFXHOST__FEAT_DUAL_SRC_BLEND  3
#define GFXHOST__FEAT_BC              4
#define GFXHOST__FEAT_VS_BALLOT       5
#define GFXHOST__FEAT_MESA            6
#define GFXHOST__FEAT_SPARSE          7
#define GFXHOST__FEAT_FS_SHUFFLE      8
#define GFXHOST__FEAT_COUNT           9
typedef struct GfxhostDevKnob {
    const char *key;                             // the GFXHOST_* setting name
    const char *def;                             // the core default
    const char *by_class[GFXHOST__DEV_CLASSES];  // the class row's value; NULL: the class sets none
    const char *fallback;                        // the value on a device without the row's feature (NULL: no floor)
    int need;                                    // the GFXHOST__FEAT_* the row's other values need, or -1
} GfxhostDevKnob;
bool gfxhost__dev_feat_has(const GfxhostDevFeat *f, int feat);
uint32_t gfxhost__dev_knob_count(void);
const GfxhostDevKnob *gfxhost__dev_knob_at(uint32_t i);
const GfxhostDevKnob *gfxhost__dev_knob_find(const char *key);   // NULL: not a device-policy knob
// The knob's device-policy value for this class and these features, or NULL when policy sets none (the core default
// applies): the class row's value, then the feature floor (on a device without the row's feature, any value other
// than the fallback becomes the fallback). f NULL: no floor.
const char *gfxhost__dev_policy(const GfxhostDevKnob *k, uint32_t devclass, const GfxhostDevFeat *f);
// The knob's value on this device, in precedence order: the user's value (env or ini; NULL or "" = unset), then the
// device policy (gfxhost__dev_policy), then a device fact (fact: the value the driver fact asks for, NULL = no fact
// here), then the row's core default. *src (may be NULL): which one, GFXHOST__DEV_SRC_*.
#define GFXHOST__DEV_SRC_USER    0
#define GFXHOST__DEV_SRC_POLICY  1
#define GFXHOST__DEV_SRC_FACT    2
#define GFXHOST__DEV_SRC_DEFAULT 3
const char *gfxhost__dev_resolve(const GfxhostDevKnob *k, const char *user, uint32_t devclass, const GfxhostDevFeat *f,
                                 const char *fact, int *src);

// Present modes the Vsync row's Auto never picks on this system (bit n: VkPresentModeKHR n; 0: none), and why (NULL
// when none): the known-bad table, by device class and the OS (os_id: /etc/os-release ID, NULL: read it). An explicit
// choice still gets them.
uint32_t gfxhost__dev_present_bad(uint32_t devclass, const char *os_id, const char **why);

// vkCreateInstance with the caller's extension and layer lists (the SDL path passes SDL's extensions and the
// validation layer; the headless path the port's list).
VkResult gfxhost__vk_create_instance(const char *app, const char *const *ext, uint32_t n_ext, const char *const *layers,
                                   uint32_t n_layers, VkInstance *out);

// What the library needs of a device (CONTRACTS §1.15, r48): no Vulkan version floor. One feature table
// (vk_setup.c g_rows): each feature the library uses names the core version that has it and the extension that
// gives it on an older device, and is REQUIRED (the device is not usable without it) or OPTIONAL (enabled when
// present; the library has a fallback). The device is used at api = min(its apiVersion, the instance's, 1.3, the
// NXGLUE_DEBUG_TEST=force_vk12 cap); a feature of a newer core than api comes from its extension (and its entry points by
// their KHR / EXT names). REQUIRED: timelineSemaphore, bufferDeviceAddress, storageBuffer16BitAccess,
// dynamicRendering, synchronization2, extendedDynamicState, extendedDynamicState2. OPTIONAL: shaderTerminateInvocation
// (fallback: discard = OpKill), maintenance4 (fallback: guest windows at most 1 GiB), shaderDemoteToHelperInvocation
// (unused today), the 8-bit, scalar-layout and descriptor-indexing bits, VK_KHR_spirv_1_4, creation feedback,
// VkFormatProperties3. The SPIR-V target is the highest the device takes (gfxhost__vk_spirv_pick).
#define GFXHOST__VK_PATH_NONE 0
#define GFXHOST__VK_PATH_12   12   // (names kept for the r24 callers: OK on a device used at 1.2 or 1.1)
#define GFXHOST__VK_PATH_13   13   // used at 1.3 (every 1.3 feature from core)
// Test settings that make a device look older (user only, §1.15): api_max caps the version the device is used at
// (NXGLUE_DEBUG_TEST=force_vk12: 1 or 12 = 1.2, 11 = 1.1); spirv_max caps the SPIR-V target (NXGLUE_DEBUG_TEST=spirv_max: 13..16, 0
// none); hide names table features to treat as absent (NXGLUE_DEBUG_FACT=vk_hide, comma-separated, e.g.
// "maintenance4,shaderTerminateInvocation"); spirv_above_api (NXGLUE_DEBUG_FEATURE=spirv_above_api) allows the device-fact rule.
typedef struct GfxhostVkForce {
    uint32_t api_max;            // 0: none, else VK_API_VERSION_1_1 / _1_2
    uint32_t spirv_max;          // 0: none, else 13..16
    const char *hide;            // NULL: none
    int spirv_above_api;         // 1: SPIR-V 1.5 on a Mesa-family driver used below 1.2, after a test compile (create)
} GfxhostVkForce;
// What the library uses of a device, in the core 1.1 / 1.2 / 1.3 structs' fields whatever the source (core or
// extension); the extras have no core bit (core in 1.3 / 1.2 with no feature bit).
typedef struct GfxhostVkFeat {
    VkPhysicalDeviceVulkan11Features v11;
    VkPhysicalDeviceVulkan12Features v12;
    VkPhysicalDeviceVulkan13Features v13;
    VkBool32 eds, eds2, creation_feedback, format_props3, spirv_1_4;
} GfxhostVkFeat;
#define GFXHOST__VK_SLOTS 20
typedef struct GfxhostVkCaps {
    uint32_t api;                // the version the device is used at (VK_API_VERSION_1_1 .. _1_3)
    uint32_t dev_api;            // the device's apiVersion
    bool usable;                 // every REQUIRED feature present
    GfxhostVkFeat have;          // what it has (after NXGLUE_DEBUG_FACT=vk_hide)
    bool listed[GFXHOST__VK_SLOTS];   // the table's extensions the device lists
    uint32_t spirv;              // the SPIR-V target by the spec rules and NXGLUE_DEBUG_TEST=spirv_max: 13 .. 16
    const char *spirv_rule;      // which rule picked it (logged)
    char missing[512];           // REQUIRED features absent, comma-separated ("VK_KHR_dynamic_rendering (dynamicRendering)")
    char optional_missing[512];  // OPTIONAL ones absent, each with its fallback
    char table[1536];            // every row: "name=core 1.2 | VK_KHR_x | absent", for the log
} GfxhostVkCaps;
// The instance version the library asks for: the loader's (vkEnumerateInstanceVersion), at most 1.3
uint32_t gfxhost__vk_instance_api(void);
// The table check for phys. 1 usable, 0 not (out->missing names what), -1 out of host memory. force may be NULL.
int gfxhost__vk_caps(VkPhysicalDevice phys, const GfxhostVkForce *force, GfxhostVkCallocFn alloc, void *ctx,
                     GfxhostVkCaps *out);
// The version phys is used at for property / feature queries outside device creation (min(device, instance, 1.3))
uint32_t gfxhost__vk_query_api(VkPhysicalDevice phys);
// Whether phys lists the device extension name
bool gfxhost__vk_has_dev_ext(VkPhysicalDevice phys, const char *name);
// The SPIR-V module header version word for target t (13 -> 0x00010300 .. 16 -> 0x00010600)
static inline uint32_t gfxhost__spirv_word(uint32_t t) { return 0x00010000u | ((t % 10u) << 8); }

// Device selection: a device gfxhost__vk_caps accepts, chosen by gfxhost__gpu_choose (src/device/gpu_select.h):
// discrete > integrated > other; want >= 0 picks that index first, else sel (NXGLUE_GPU: index, name substring,
// discrete / integrated; NULL: default); every device and the choice with its reason are logged; a queue family with graphics and compute that can present to surface (VK_NULL_HANDLE: no present check,
// headless). NO_CAPS: no device has what the library needs; GfxhostVkPick.why then names what each one lacks.
#define GFXHOST__VK_PICK_OK        0
#define GFXHOST__VK_PICK_NO_DEVICE 1   // no physical device at all
#define GFXHOST__VK_PICK_NO_CAPS   2   // none has what the library needs (gfxhost__vk_caps)
#define GFXHOST__VK_PICK_NO_13     GFXHOST__VK_PICK_NO_CAPS   // (the name before r24, when the check was "1.3")
#define GFXHOST__VK_PICK_NO_QUEUE  3   // no graphics + compute (+ present) queue
#define GFXHOST__VK_PICK_NO_MEMORY 4
typedef struct GfxhostVkPick {
    VkPhysicalDevice phys;
    VkPhysicalDeviceProperties props;
    uint32_t qfam, ts_bits;
    int path;                    // the picked device's GFXHOST__VK_PATH_*
    char why[1024];              // NO_CAPS: "gpu <i> <name> (driver <name> <info>, version <hex>): missing <what>, ...; gpu ..." for every device
    uint32_t ndev;               // the physical devices (all of them, usable or not), at most 8 named below
    int chosen;                  // the index picked
    int sel_matched;             // sel was given and matched a usable device
    char dev_name[8][256];       // their deviceName
} GfxhostVkPick;
// The one-line start-up failure texts (what is missing, by name; no Vulkan version wording) for the fatal paths
void gfxhost__vk_instance_message(int vkresult, char *out, size_t n);
void gfxhost__vk_pick_message(int pick, const GfxhostVkPick *pk, char *out, size_t n);
int gfxhost__vk_pick_device(VkInstance inst, VkSurfaceKHR surface, int want, const char *sel, const GfxhostVkForce *force,
                            GfxhostVkLogFn log, void *log_ctx, GfxhostVkCallocFn alloc, void *alloc_ctx,
                            GfxhostVkPick *out);

// The Vulkan 1.2 / 1.3 entry points the library calls, read from the device by gfxhost__vk_create_device: the core
// names where the device is used at that version, else the extension names (vkCmdBeginRenderingKHR,
// vkQueueSubmit2KHR, vkCmdSetCullModeEXT, vkWaitSemaphoresKHR, ...). All set once create succeeded; the library
// reaches these commands only through this table.
typedef struct GfxhostVkFn {
    PFN_vkCmdBeginRendering CmdBeginRendering;
    PFN_vkCmdEndRendering CmdEndRendering;
    PFN_vkCmdPipelineBarrier2 CmdPipelineBarrier2;
    PFN_vkCmdWriteTimestamp2 CmdWriteTimestamp2;
    PFN_vkQueueSubmit2 QueueSubmit2;
    PFN_vkCmdSetCullMode CmdSetCullMode;   // (extended dynamic state)
    PFN_vkCmdSetFrontFace CmdSetFrontFace;
    PFN_vkCmdSetPrimitiveTopology CmdSetPrimitiveTopology;
    PFN_vkCmdSetDepthTestEnable CmdSetDepthTestEnable;
    PFN_vkCmdSetDepthWriteEnable CmdSetDepthWriteEnable;
    PFN_vkCmdSetDepthCompareOp CmdSetDepthCompareOp;
    PFN_vkCmdSetStencilTestEnable CmdSetStencilTestEnable;
    PFN_vkCmdSetStencilOp CmdSetStencilOp;
    PFN_vkCmdSetDepthBiasEnable CmdSetDepthBiasEnable;   // (extended dynamic state 2)
    PFN_vkCmdSetPrimitiveRestartEnable CmdSetPrimitiveRestartEnable;
    PFN_vkWaitSemaphores WaitSemaphores;   // (r48: 1.2 core, VK_KHR_timeline_semaphore / _buffer_device_address)
    PFN_vkSignalSemaphore SignalSemaphore;
    PFN_vkGetSemaphoreCounterValue GetSemaphoreCounterValue;
    PFN_vkGetBufferDeviceAddress GetBufferDeviceAddress;
} GfxhostVkFn;

// Device creation with the extension and feature logic of LASRecomp's create_device. Inputs are the knob values
// the port's settings gave (as text where LASRecomp tested "set and non-empty"); outputs what was enabled.
// (HOST_ABI 34) an outside renderer's wants, the library's copy of GfxhostVkExternalWants (gfxhost_vk_external.h)
#define GFXHOST__VK_WANT_EXT 32
#define GFXHOST__VK_WANT_FEAT 8
#define GFXHOST__VK_WANT_FEAT_BYTES 512
typedef struct GfxhostVkWants {
    uint32_t n_ext, n_feat;
    char ext[GFXHOST__VK_WANT_EXT][VK_MAX_EXTENSION_NAME_SIZE];
    bool has10;
    VkPhysicalDeviceFeatures f10;
    struct {
        char ext[VK_MAX_EXTENSION_NAME_SIZE];   // "": a core struct
        uint32_t size;
        _Alignas(8) unsigned char bits[GFXHOST__VK_WANT_FEAT_BYTES];
    } feat[GFXHOST__VK_WANT_FEAT];
} GfxhostVkWants;
typedef struct GfxhostVkDev GfxhostVkDev;
struct GfxhostVkDev {
    // in
    VkPhysicalDevice phys;
    uint32_t qfam;
    const VkPhysicalDeviceProperties *props;
    bool swapchain;              // in: want VK_KHR_swapchain (the SDL path; a B2 instance always);
                                 // out: enabled (false when the device doesn't offer it)
    bool display_timing;         // in: want VK_GOOGLE_display_timing (a B2 instance, D24; stage A never); out: enabled
    bool hdr_metadata;           // in: want VK_EXT_hdr_metadata (stage A's window, HDR output stage 1); out: enabled
    bool f16_easu;               // in: want shaderFloat16 for the half-precision EASU (NXGLUE_DEBUG_FEATURE=easu_fp16); out: enabled
    bool temporal;               // in: want the temporal upscaler's features (CONTRACTS §1.38: shaderFloat16, shaderInt16,
                                 // shaderStorageImageExtendedFormats); out: all three enabled
    bool sparse;                 // in: want sparse buffers for the guest regions (a B2 instance whose GFXHOST_GUEST_LAYOUT
                                 // is sparse, D50; stage A never); out: sparseBinding, sparseResidencyBuffer
                                 // and bufferDeviceAddress enabled, with a queue that binds (sparse_queue)
    bool no_host_import;         // NXGLUE_DEBUG_TEST=no_host_import set
    bool shader_stats;           // NXGLUE_DEBUG_LOG=shader_stats nonzero
    bool gpl_probe;              // NXGLUE_DEBUG_TEST=gpl_probe nonzero
    const char *pipeline_binary; // NXGLUE_DEBUG_FEATURE=pipeline_binary as given (NULL: unset)
    const char *dyn_vertex;      // NXGLUE_DEBUG_FEATURE=dyn_vertex as given
    GfxhostVkForce force;        // the test settings (NXGLUE_DEBUG_TEST=force_vk12, NXGLUE_DEBUG_TEST=spirv_max, NXGLUE_DEBUG_FACT=vk_hide, ...)
    bool pool_textures;          // GFXHOST_POOL_TEXTURES nonzero (Tier C pool lookups: the descriptor-indexing features)
    int pool_uab_req;            // NXGLUE_DEBUG_FEATURE=pool_uab: 1 / 0 the pool set with / without update-after-bind, -1 (unset) by the limits
    const GfxhostDevInfo *info;
    const struct GfxhostVkWants *wants;   // an outside renderer's extra extensions and features (gfxhost_vk_external_want,
                                          // ext_present.c); NULL: none. Out: wants_granted
    // the port's guest-heap decision (LASRecomp's lazy_heap_predicted), after dmabuf / map_placed are known;
    // NULL: no lazy heap
    bool (*lazy_heap)(void *ctx, const GfxhostVkDev *d, bool *probe);
    void *lazy_ctx;
    GfxhostVkLogFn log;
    void *log_ctx;
    GfxhostVkCallocFn alloc;       // NULL: calloc
    void *alloc_ctx;
    // out
    VkDevice dev;
    VkQueue queue;
    bool custom_border, divisor, host_import, dmabuf, vids, gpl_probe_on, map_placed, unmap_reserve;
    bool ssbo_chunks, lazy_heap_on, heap_probe, bda, fault_ext, budget_ext, pb_on, shader_stats_on;
    bool cache_control;          // pipelineCreationCacheControl enabled (only with gpl_probe_on: NXGLUE_DEBUG_FEATURE=gpl's cache-only try)
    bool pool_on;                // pool_textures and the device has the pool set's features: enabled
    bool xfb;                    // VK_EXT_transform_feedback enabled (transformFeedback), its three commands below
    uint32_t xfb_buffers;        // ... maxTransformFeedbackBuffers, at most 4
    PFN_vkCmdBindTransformFeedbackBuffersEXT xfb_bind;
    PFN_vkCmdBeginTransformFeedbackEXT xfb_begin;
    PFN_vkCmdEndTransformFeedbackEXT xfb_end;
    bool pool_uab;               // the pool set is update-after-bind (its three binding features enabled too)
    PFN_vkCmdSetVertexInputEXT set_vertex_input;
    // (r48) api_eff is the version the library uses the device at (VK_API_VERSION_1_1 .. _1_3); khr13: below 1.3 (the
    // 1.3 functionality through extensions and their entry points), khr12: below 1.2 (timeline semaphores and
    // buffer addresses too)
    uint32_t api_eff;
    bool khr13, khr12;
    bool terminate;              // shaderTerminateInvocation enabled (else discard is OpKill: SPIR-V 1.5 and older)
    bool maint4;                 // maintenance4 enabled (VkPhysicalDeviceMaintenance4Properties may be queried)
    bool demote;                 // shaderDemoteToHelperInvocation enabled
    uint32_t spirv;              // the SPIR-V target: 13 .. 16 (the shader compilers' target, and in the cache keys)
    char spirv_rule[96];         // which rule picked it
    bool creation_feedback;      // VkPipelineCreationFeedbackCreateInfo may be chained (1.3, or the EXT enabled)
    bool format_props3;          // VkFormatProperties3 may be queried (1.3, or VK_KHR_format_feature_flags2)
    GfxhostVkFn fn;
    uint32_t sparse_qfam;       // (sparse) the queue family binds go on: qfam when it has sparse binding, else another
    VkQueue sparse_queue;        // (sparse) its queue: == queue when sparse_qfam == qfam (then under the same lock)
    bool sparse_strict;          // (sparse) residencyNonResidentStrict: unbound ranges read 0 (else undefined)
    // decoded video as DMA-BUFs (textures.c renderer_upload_dmabuf, movie zero-copy), each optional (Linux; dmabuf too):
    // VK_EXT_image_drm_format_modifier (+ its dependencies), VK_KHR_external_semaphore_fd, VK_EXT_queue_family_foreign,
    // VK_EXT_physical_device_drm (vid_render: the device's DRM render node major / minor, renderer_render_node)
    bool vid_modifier, vid_sem_fd, vid_foreign, vid_drm, vid_render;
    int64_t vid_render_major, vid_render_minor;
    // (backend split stage 3: gfxhost__be_caps_vk) shaderClipDistance, vertexPipelineStoresAndAtomics and
    // fragmentStoresAndAtomics enabled (each whenever the device has it)
    bool clip_distance, vtx_stores, frag_stores;
    // (NXGLUE_RT, gfxhost_rt.h, vulkan/exec_rt.c) in: want ray queries (asked for only when the setting is on for the
    // run: an RT-off run has the device of before); out: VK_KHR_acceleration_structure, VK_KHR_ray_query,
    // VK_KHR_deferred_host_operations, accelerationStructure, rayQuery, bufferDeviceAddress and
    // vertexPipelineStoresAndAtomics all enabled
    bool ray_tracing;
    uint32_t wants_granted;      // bit i: wants->ext[i] enabled
};
VkResult gfxhost__vk_create_device(GfxhostVkDev *d);
// (vk_setup.c) the physical device lists everything ray queries need (no device made; exec_rt.c caps)
bool gfxhost__vk_rt_listed(VkPhysicalDevice phys);
// (exec_rt.c) the probe cache key: vendor, device, driver version of phys (identity reads stay in src/device, N3.2)
void gfxhost__vk_rt_ids(VkPhysicalDevice phys, uint32_t ids[3]);
// The backend-neutral caps of a device gfxhost__vk_create_device made (src/nvn/be_caps.h; policy.c): the memory
// kinds, shader guest-memory modes, dynamic pipeline fields, transform feedback, pool lookups and clip facts it
// enabled. Called once at device init (vulkan/device.c adopt_device); out is overwritten.
void gfxhost__be_caps_vk(const GfxhostVkDev *d, BeCaps *out);
