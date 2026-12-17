// gfx-host: device facts and the device-policy row. With the driver quirk registry (quirks.tsv, quirks.c) the only
// place that compares vendor ids, driver ids or device names; everything else reads the named facts of GfxhostDevInfo.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "device.h"

#define VENDOR_ARM      0x13B5u
#define VENDOR_QUALCOMM 0x5143u
#define VENDOR_INTEL    0x8086u
#define VENDOR_AMD      0x1002u
#define VENDOR_NVIDIA   0x10DEu

static uint32_t devclass_of(const VkPhysicalDeviceProperties *p, uint32_t driver_id) {
    switch (driver_id) {
    case VK_DRIVER_ID_ARM_PROPRIETARY: return GFXHOST__DEV_LIBMALI;
    case VK_DRIVER_ID_MESA_PANVK: return GFXHOST__DEV_PANVK;
    case VK_DRIVER_ID_MESA_TURNIP: return GFXHOST__DEV_TURNIP;
    case VK_DRIVER_ID_QUALCOMM_PROPRIETARY: return GFXHOST__DEV_QCOM;
    case VK_DRIVER_ID_MOLTENVK: return GFXHOST__DEV_APPLE;
    case VK_DRIVER_ID_MESA_LLVMPIPE:
    case VK_DRIVER_ID_GOOGLE_SWIFTSHADER: return GFXHOST__DEV_SOFTWARE;
    default: break;
    }
    return p->deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? GFXHOST__DEV_SOFTWARE : GFXHOST__DEV_DESKTOP;
}

// (HOST_ABI 44) by VkDriverId (24 NVK and 26 AGXV by number: older Vulkan headers lack the names)
uint32_t gfxhost__dev_driver_class(uint32_t driver_id) {
    switch (driver_id) {
    case VK_DRIVER_ID_ARM_PROPRIETARY: return GFXHOST__DRV_LIBMALI;
    case VK_DRIVER_ID_MESA_PANVK: return GFXHOST__DRV_PANVK;
    case VK_DRIVER_ID_MESA_TURNIP: return GFXHOST__DRV_TURNIP;
    case VK_DRIVER_ID_QUALCOMM_PROPRIETARY: return GFXHOST__DRV_QCOM;
    case VK_DRIVER_ID_MESA_RADV: return GFXHOST__DRV_RADV;
    case VK_DRIVER_ID_AMD_PROPRIETARY: case VK_DRIVER_ID_AMD_OPEN_SOURCE: return GFXHOST__DRV_AMD;
    case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA: return GFXHOST__DRV_ANV;
    case VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS: return GFXHOST__DRV_INTEL;
    case 24u: return GFXHOST__DRV_NVK;
    case VK_DRIVER_ID_NVIDIA_PROPRIETARY: return GFXHOST__DRV_NVIDIA;
    case VK_DRIVER_ID_MESA_LLVMPIPE: case VK_DRIVER_ID_GOOGLE_SWIFTSHADER: return GFXHOST__DRV_SOFTWARE;
    case VK_DRIVER_ID_MOLTENVK: case 26u: return GFXHOST__DRV_APPLE;
    default: return GFXHOST__DRV_OTHER;
    }
}
void gfxhost__dev_public_facts(const GfxhostDevInfo *d, uint32_t *driver_class, uint32_t *vendor, uint32_t *device,
                               uint32_t *driver_id, uint32_t *driver_version, uint32_t *quirks, uint32_t *integrated) {
    *driver_class = gfxhost__dev_driver_class(d->driver_id);
    *vendor = d->vendor, *device = d->device, *driver_id = d->driver_id, *driver_version = d->driver_version;
    *quirks = (d->dyn_vertex_off ? GFXHOST__PQ_DYN_VERTEX_OFF : 0u) | (d->astc_5x5_decode ? GFXHOST__PQ_ASTC_5X5_CPU : 0u) |
              (d->intel_srgb_no_ccs_e ? GFXHOST__PQ_SRGB8_NO_CCS_E : 0u) |
              (d->pipeline_binary_default ? GFXHOST__PQ_PIPELINE_CACHE_EMPTY : 0u);
    *integrated = d->integrated ? 1u : 0u;
}

bool gfxhost__dev_is_mesa(uint32_t driver_id, const char *driver_info) {
    if (driver_info && strncmp(driver_info, "Mesa ", 5) == 0) return true;
    switch (driver_id) {
    case VK_DRIVER_ID_MESA_RADV: case VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA: case VK_DRIVER_ID_MESA_LLVMPIPE:
    case VK_DRIVER_ID_MESA_TURNIP: case VK_DRIVER_ID_MESA_V3DV: case VK_DRIVER_ID_MESA_PANVK:
    case VK_DRIVER_ID_MESA_VENUS: case VK_DRIVER_ID_MESA_DOZEN: case VK_DRIVER_ID_MESA_NVK:
    case VK_DRIVER_ID_IMAGINATION_OPEN_SOURCE_MESA:
    case 26:   // VK_DRIVER_ID_MESA_HONEYKRISP (newer headers)
    case 28:   // VK_DRIVER_ID_MESA_KOSMICKRISP
        return true;
    default: return false;
    }
}

bool gfxhost__easu_fp16_want(const char *setting, const GfxhostDevInfo *info) {
    if (setting && (!strcmp(setting, "on") || !strcmp(setting, "1"))) return true;
    if (setting && (!strcmp(setting, "off") || !strcmp(setting, "0"))) return false;
    return info && info->easu_fp16_default;   // (auto, unset or another word)
}

void gfxhost__dev_info(VkPhysicalDevice phys, const char *quirks, GfxhostDevInfo *out) {
    memset(out, 0, sizeof *out);
    VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    // (r48) VkPhysicalDeviceDriverProperties: core 1.2, else VK_KHR_driver_properties (a 1.1 device without it: no
    // driver id, name or info)
    bool drv_ok = gfxhost__vk_query_api(phys) >= VK_API_VERSION_1_2 ||
                  gfxhost__vk_has_dev_ext(phys, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
    VkPhysicalDeviceProperties2 pr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = drv_ok ? &drv : NULL};
    vkGetPhysicalDeviceProperties2(phys, &pr);
    const VkPhysicalDeviceProperties *p = &pr.properties;
    snprintf(out->name, sizeof out->name, "%s", p->deviceName);
    snprintf(out->driver_name, sizeof out->driver_name, "%s", drv.driverName);
    snprintf(out->driver_info, sizeof out->driver_info, "%s", drv.driverInfo);
    out->vendor = p->vendorID;
    out->device = p->deviceID;
    out->driver_id = (uint32_t)drv.driverID;
    out->api_version = p->apiVersion;
    out->driver_version = p->driverVersion;
    out->integrated = p->deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    out->arm = p->vendorID == VENDOR_ARM;
    out->qualcomm = p->vendorID == VENDOR_QUALCOMM;
    out->intel = p->vendorID == VENDOR_INTEL;
    out->amd = p->vendorID == VENDOR_AMD;
    out->nvidia = p->vendorID == VENDOR_NVIDIA;
    out->radv = strstr(p->deviceName, "RADV") != NULL;
    out->amd_driver = drv.driverID == VK_DRIVER_ID_AMD_PROPRIETARY || drv.driverID == VK_DRIVER_ID_AMD_OPEN_SOURCE;
    out->mesa = gfxhost__dev_is_mesa((uint32_t)drv.driverID, drv.driverInfo);
    // every driver / vendor / device decision: the rows of quirks.tsv, matched here once (docs/QUIRKS.md); the code
    // reads the resolved fields (GFXHOST__QUIRK_FIELDS), never the identity facts above
    const GfxhostQuirkKey key = {.vendor = p->vendorID, .device = p->deviceID, .driver_id = (uint32_t)drv.driverID,
                                 .driver_version = p->driverVersion, .api_version = p->apiVersion, .name = p->deviceName,
                                 .driver_info = drv.driverInfo, .integrated = out->integrated,
                                 .discrete = p->deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, .mesa = out->mesa,
                                 .os = GFXHOST__QUIRK_OS_THIS};
    gfxhost__quirks_resolve(&key, quirks, &out->quirks);
#define QF_SET(f) out->f = out->quirks.v[GFXHOST__QF_##f];
    GFXHOST__QUIRK_FIELDS(QF_SET)
#undef QF_SET
    // the temporal upscaler device class (CONTRACTS §1.38, F3 table; a device fact, not a quirk row)
    out->temporal_class = gfxhost__dev_temporal_class(p->vendorID, (uint32_t)drv.driverID, out->integrated, GFXHOST__X86_HOST);
    out->devclass = devclass_of(p, out->driver_id);
    out->perf_tier = out->devclass == GFXHOST__DEV_SOFTWARE ? GFXHOST__DEV_TIER_LOW
                     : p->deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? GFXHOST__DEV_TIER_HIGH
                                                                            : GFXHOST__DEV_TIER_MID;
}

// ---- device features for the policy rows (CONTRACTS §1.2 r12)
static bool has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++)
        if (strcmp(e[i].extensionName, name) == 0) return true;
    return false;
}

int gfxhost__dev_features(VkPhysicalDevice phys, uint32_t ts_bits, GfxhostVkCallocFn alloc, void *ctx, GfxhostDevFeat *out) {
    memset(out, 0, sizeof *out);
    uint32_t n = 0;
    if (vkEnumerateDeviceExtensionProperties(phys, NULL, &n, NULL) < 0) n = 0;
    VkExtensionProperties *e = NULL;
    if (n) {
        e = alloc ? alloc(ctx, n, sizeof *e) : calloc(n, sizeof *e);
        if (!e) return -1;
        if (vkEnumerateDeviceExtensionProperties(phys, NULL, &n, e) < 0) n = 0;
    }
    bool cr_ext = has_ext(e, n, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
    uint32_t nq = 0;   // (D50) a queue family that binds sparse memory
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, NULL);
    VkQueueFamilyProperties qp[32];
    if (nq > 32) nq = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qp);
    bool sparse_q = false;
    for (uint32_t i = 0; i < nq; i++) sparse_q |= (qp[i].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) != 0;
    bool cal_ext = has_ext(e, n, "VK_KHR_calibrated_timestamps") || has_ext(e, n, "VK_EXT_calibrated_timestamps");
    // (r48) structs valid at the version the device is used at, or with their extension listed (a 1.1 device)
    const bool v12 = gfxhost__vk_query_api(phys) >= VK_API_VERSION_1_2;
    const bool bda_ok = v12 || has_ext(e, n, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
    const bool drv_ok = v12 || has_ext(e, n, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME);
    free(e);
    VkPhysicalDeviceConditionalRenderingFeaturesEXT cr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    VkPhysicalDeviceBufferDeviceAddressFeatures f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = bda_ok ? &f12 : NULL};
    if (cr_ext) cr.pNext = f2.pNext, f2.pNext = &cr;
    vkGetPhysicalDeviceFeatures2(phys, &f2);
    VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceSubgroupProperties p11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES,
                                              .pNext = drv_ok ? &drv : NULL};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p11};
    vkGetPhysicalDeviceProperties2(phys, &p2);
    out->cond_render = cr_ext && cr.conditionalRendering;
    out->calibrated_ts = cal_ext && p2.properties.limits.timestampComputeAndGraphics && ts_bits > 0;
    out->geometry_shader = f2.features.geometryShader != VK_FALSE;
    out->dual_src_blend = f2.features.dualSrcBlend != VK_FALSE;
    out->bc = f2.features.textureCompressionBC != VK_FALSE;
    const VkSubgroupFeatureFlags ops = VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT;
    out->vs_ballot = (p11.supportedStages & VK_SHADER_STAGE_VERTEX_BIT) && (p11.supportedOperations & ops) == ops;
    out->fs_shuffle = (p11.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) &&
                      (p11.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT);
    out->mesa = gfxhost__dev_is_mesa((uint32_t)drv.driverID, drv.driverInfo);
    out->sparse = f2.features.sparseBinding && f2.features.sparseResidencyBuffer && f12.bufferDeviceAddress && sparse_q;
    return 0;
}

// ---- present modes Auto avoids (the Vsync row, vulkan/device.c)
static void os_release_id(char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen("/etc/os-release", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "ID=", 3)) continue;
        char *v = line + 3;
        if (*v == '"') v++;
        size_t k = strcspn(v, "\"\n");
        v[k] = 0;
        snprintf(out, n, "%s", v);
        break;
    }
    fclose(f);
}
static const struct { uint32_t devclass; const char *os_id; uint32_t bad; const char *why; } g_present_bad[] = {
    // ROCKNIX Weston + libmali: ARM's vulkan-wsi-layer (implicit there) asks for a wl_surface.frame per FIFO commit and
    // Weston (kiosk-shell) never sends wl_callback.done; the layer times out after ~1 s: FIFO / FIFO_RELAXED ~1 fps
    // (vkcube too, 2026-10-31). MAILBOX / IMMEDIATE never ask for frame callbacks.
    {GFXHOST__DEV_LIBMALI, "rocknix", (1u << VK_PRESENT_MODE_FIFO_KHR) | (1u << VK_PRESENT_MODE_FIFO_RELAXED_KHR),
     "ROCKNIX Weston + libmali: FIFO waits ~1 s per frame for a frame callback (wsi-layer)"},
};
uint32_t gfxhost__dev_present_bad(uint32_t devclass, const char *os_id, const char **why) {
    char id[64];
    if (!os_id) os_release_id(id, sizeof id), os_id = id;
    if (why) *why = NULL;
    for (size_t i = 0; i < sizeof g_present_bad / sizeof g_present_bad[0]; i++)
        if (g_present_bad[i].devclass == devclass && !strcmp(g_present_bad[i].os_id, os_id)) {
            if (why) *why = g_present_bad[i].why;
            return g_present_bad[i].bad;
        }
    return 0;
}

bool gfxhost__dev_feat_has(const GfxhostDevFeat *f, int feat) {
    switch (feat) {
    case GFXHOST__FEAT_COND_RENDER: return f->cond_render;
    case GFXHOST__FEAT_CALIBRATED_TS: return f->calibrated_ts;
    case GFXHOST__FEAT_GEOMETRY_SHADER: return f->geometry_shader;
    case GFXHOST__FEAT_DUAL_SRC_BLEND: return f->dual_src_blend;
    case GFXHOST__FEAT_BC: return f->bc;
    case GFXHOST__FEAT_VS_BALLOT: return f->vs_ballot;
    case GFXHOST__FEAT_MESA: return f->mesa;
    case GFXHOST__FEAT_SPARSE: return f->sparse;
    case GFXHOST__FEAT_FS_SHUFFLE: return f->fs_shuffle;
    default: return true;
    }
}

// ---- the knob table (CONTRACTS §1.2 r12). Class rows come from the measured captures in tests/profiles and
//. A class whose devices differ (libmali's dual-source blending and BC, Qualcomm's conditional
// rendering and calibrated timestamps) sets no row and leaves the choice to the feature floor. A row whose mechanism
// the core doesn't have yet (B3 / M1b) still reports the choice; the core reads the value once it has the mechanism.
#define LM GFXHOST__DEV_LIBMALI
#define PV GFXHOST__DEV_PANVK
#define TU GFXHOST__DEV_TURNIP
#define AP GFXHOST__DEV_APPLE
#define SW GFXHOST__DEV_SOFTWARE
#define QC GFXHOST__DEV_QCOM
static const GfxhostDevKnob g_knobs[] = {
    // constant buffers as vec4 arrays (the B2 policy knob, r5)
    { "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", { [LM] = "1" }, NULL, -1 },
    // (X1, D36) the translator's forms, as the stage-A core picks them (exec.c vk_exec_init): static branch stacks
    // with structured control flow, and c1 inlined with the hot constant-buffer words as push constants, on Mali
    // (libmali, PanVK) and Adreno (Turnip, Qualcomm's driver); fragment / compute SPIR-V optimised on Mali
    { "GFXHOST_SHADER_STRUCTURE", "0", { [LM] = "1", [PV] = "1", [TU] = "1", [QC] = "1" }, NULL, -1 },
    { "GFXHOST_SHADER_PUSH", "0", { [LM] = "1", [PV] = "1", [TU] = "1", [QC] = "1" }, NULL, -1 },
    { "GFXHOST_SHADER_OPT_FS", "0", { [LM] = "1", [PV] = "1" }, NULL, -1 },
    // NVN conditional rendering: "gpu" (VK_EXT_conditional_rendering) or "cpu" (wait for the query result, then
    // record or drop the draws). libmali and MoltenVK have no conditional rendering
    { "GFXHOST_COND_RENDER", "gpu", { [LM] = "cpu", [AP] = "cpu" }, "cpu", GFXHOST__FEAT_COND_RENDER },
    // the source of NVN timestamps: "gpu" (timestamp queries mapped to host time with calibrated timestamps) or
    // "host" (the host clock at submit and retire). Turnip has no calibrated timestamps
    { "GFXHOST_TIMESTAMP_SOURCE", "gpu", { [TU] = "host" }, "host", GFXHOST__FEAT_CALIBRATED_TS },
    // geometry shaders, passthrough GS included: "native" (a Vulkan geometry stage; a passthrough GS becomes an
    // ordinary generated one) or "emulate" (no geometry stage). PanVK and MoltenVK have no geometryShader
    { "GFXHOST_GEOMETRY", "native", { [PV] = "emulate", [AP] = "emulate" }, "emulate", GFXHOST__FEAT_GEOMETRY_SHADER },
    // dual-source blending: "native" (dualSrcBlend) or "emulate". libmali differs per GPU (G57, G615: none)
    { "GFXHOST_DUAL_SRC_BLEND", "native", { 0 }, "emulate", GFXHOST__FEAT_DUAL_SRC_BLEND },
    // rendering into a BC texture through an unsigned-integer alias: "view" (the BC image with a block-sized uint
    // view) or "decode" (no BC: the texture is held decoded; the render writes a uint shadow decoded into it)
    { "GFXHOST_COMPRESSED_ALIAS", "view", { 0 }, "decode", GFXHOST__FEAT_BC },
    // subgroup vote / ballot in vertex shaders: "native" or "emulate" (per-invocation results: a subgroup of one).
    // None of the Mali, Qualcomm or lavapipe captures has subgroup operations in the vertex stage
    { "GFXHOST_VS_BALLOT", "native", { [LM] = "emulate", [PV] = "emulate", [QC] = "emulate", [SW] = "emulate" }, "emulate",
      GFXHOST__FEAT_VS_BALLOT },
    // the varyings between the last pre-rasterization stage and the fragment shader renumbered from
    // 0 at pipeline build: "1" or "0". On for every Mesa driver: PanVK before Mesa 26.1
    // (0f0a3225a599) misreads fragment inputs at Location 16 and up on Valhall, and forcing it on cost nothing on
    // PanVK 26.2.4, Turnip or RADV (device/README). No version check. The class rows name the classes that can be
    // Mesa; the floor (a Mesa driver) keeps it off on NVIDIA's, AMD's, Intel's Windows and other drivers of the
    // desktop class. libmali, Qualcomm and MoltenVK set none: the core default "0"
    { "NXGLUE_DEBUG_FEATURE:varying_compact", "0", { [GFXHOST__DEV_DESKTOP] = "1", [PV] = "1", [TU] = "1", [SW] = "1" }, "0",
      GFXHOST__FEAT_MESA },
    // (sparse layout) how GPU guest regions reach the GPU: "chunks" (a buffer per backed chunk and the
    // shader chunk table) or "sparse" (one sparse buffer per region window, chunks bound as pools need them,
    // shaders by buffer device address). The floor is the sparse features with a binding queue (libmali has none).
    // No class sets "sparse" until a second PanVK board has measured it (2026-11-08: sparse is opt-in)
    { "GFXHOST_GUEST_LAYOUT", "chunks", { 0 }, "chunks", GFXHOST__FEAT_SPARSE },
    // (D51) the sparse layout's bind unit in MB: a power of two, never below the window's sparse block (rounded up).
    // 4 until a second-board run picks between 2 and 4; the chunk table keeps its 64 MB chunks
    { "GFXHOST_GUEST_CHUNK_MB", "4", { 0 }, NULL, -1 },
    // (stage-A core, exec.c vk_exec_init) fragment quad xor shuffles through fine derivatives instead of subgroup
    // shuffles: "1" where the driver has no subgroup shuffles in fragment shaders (the floor). Turnip on Adreno 6xx
    // lists subgroups for compute only, and the shuffles hung an Adreno 650 (same approach as LAS Recomp 786d9e9)
    { "NXGLUE_DEBUG_FEATURE:quad_deriv", "0", { 0 }, "1", GFXHOST__FEAT_FS_SHUFFLE },
    // (stage-A core, exec.c begin_pass) render passes per submission with the render thread: one submission per
    // command list on Adreno, where 8-pass chunks hung Turnip on an Adreno 650 and every submission ends in an idle
    // gap (same approach as LAS Recomp ada688d)
    { "NXGLUE_DEBUG_TUNE:chunk_passes", "8", { [TU] = "0", [QC] = "0" }, NULL, -1 },
    // (stage-A core, exec.c build_compute) 1x1x1 compute workgroups packed into 64-wide ones when they share nothing:
    // Mali and Adreno, whose waves ran one lane per workgroup (same approach as LAS Recomp 482d678)
    { "NXGLUE_DEBUG_FEATURE:cs_fold", "0", { [LM] = "1", [PV] = "1", [TU] = "1", [QC] = "1" }, NULL, -1 },
    // (exec.c feedback_blit) snapshots of more than one level of a colour texture (NXGLUE_DEBUG_TEST=feedback_levels=1) taken
    // with blits instead of vkCmdCopyImage: on Arm's driver the level copies left black and saturated tiles over a
    // bloom chain (RK3588, g29p1), the blits none
    { "NXGLUE_DEBUG_FEATURE:feedback_blit", "0", { [LM] = "1" }, NULL, -1 },
    // (stage-A core, exec.c vk_exec_init; the B2 translator) gathers + half a subtexel (1/512 texel at 8 bits), as
    // Maxwell rounds gather coordinates before it picks the 2x2 footprint (Ryujinx's gather bias, MIT). Measured with
    // tools/gather_edge (device/README): Turnip moves the footprint at the texel centre; RADV, libmali and PanVK
    // already round as Maxwell, and the bias would move theirs a whole subtexel early. Qualcomm's driver: unmeasured
    { "NXGLUE_DEBUG_FEATURE:gather_nudge", "0", { [TU] = "1" }, NULL, -1 },
    // (stage-A core, exec.c region_import_on) vertex / index data read in place through one host import per memory
    // pool instead of copied every submission, where VK_EXT_external_memory_host exists (checked there, not a floor).
    // Off on PanVK, which has no host import; on for Arm's driver: with the pools imported a libmali title scene ran
    // at 59.6 fps against 55.0 with copies, uploads 25 against 974 MB per 2 s, the same memory
    { "NXGLUE_DEBUG_FEATURE:region_import", "1", { [PV] = "0" }, NULL, -1 },
    // (stage-A core, exec.c fb_skip) a draw that samples the one level of an attachment it renders into samples the
    // attachment itself instead of a snapshot copy taken in a pass break. Undefined by the spec; on the tilers it was
    // measured clean on (Arm's driver, Turnip) the read sees the image as the pass found it, and the copies and pass
    // breaks go: GPU -15% (libmali) and -8% (Turnip) on a level scene. Off on PanVK (coloured blocks in a title scene)
    { "NXGLUE_DEBUG_FEATURE:feedback_skip", "0", { [LM] = "1", [TU] = "1" }, NULL, -1 },
    // (textures.c overlap_drop) a texture made over a parked heir image that is not the same texture drops that image
    // instead of keeping it parked. On for Arm's driver: with FEEDBACK_SKIP's in-place reads, the kept images gave
    // one port's bloom stale mips that fed back into a white washout (2 of 7 burst runs); dropped, 0 of 7, GPU 11.28 against
    // 10.74 ms/frame (Rock 5B libmali). Turnip/PanVK/desktop: unchanged (off)
    // (exec.c, translator) fmin / fmax / saturate as the GPU own min / max / clamp instead of the NaN-exact helpers. On
    // for Turnip: Adreno 643 lit pass 1717 -> 1637 instructions, Dragon Q6A GPU 15.32 -> 14.69 ms; the
    // cost is a one-time shader recompile (the spirv cache is content-keyed). Others unchanged (off)
    { "NXGLUE_DEBUG_FEATURE:fast_minmax", "0", { [TU] = "1" }, NULL, -1 },
    { "NXGLUE_DEBUG_FEATURE:tex_heir_overlap_drop", "0", { [LM] = "1" }, NULL, -1 },
    // (vulkan/dmapool.c) CPU_CACHED memory pools moved onto dma-bufs, the census (3) picking the ones read in place.
    // On for Arm's driver (v0.2.3): one 299 MB pool 42.5 -> 60 fps and a render thread -2.2 to -2.8 ms
    // on Rock 5B libmali, six games neutral. The core checks the rest: the
    // system heap, the dma-buf import, MemTotal >= 6144 MB, pools read in place at all. PanVK refuses it (nothing in
    // place); Turnip, desktop and the others: off
    { "GFXHOST_POOL_DMAHEAP", "0", { [LM] = "3" }, NULL, -1 },
};
#undef LM
#undef PV
#undef TU
#undef AP
#undef SW
#undef QC

uint32_t gfxhost__dev_knob_count(void) { return (uint32_t)(sizeof g_knobs / sizeof g_knobs[0]); }
const GfxhostDevKnob *gfxhost__dev_knob_at(uint32_t i) { return i < gfxhost__dev_knob_count() ? &g_knobs[i] : NULL; }
const GfxhostDevKnob *gfxhost__dev_knob_find(const char *key) {
    for (uint32_t i = 0; i < gfxhost__dev_knob_count(); i++)
        if (strcmp(g_knobs[i].key, key) == 0) return &g_knobs[i];
    return NULL;
}

// (device.h) user > device policy > device fact > core default. A fact is a driver fact that is no class (Intel ANV
// is the desktop class), so a class row still wins over it; the core default only applies when neither speaks
const char *gfxhost__dev_resolve(const GfxhostDevKnob *k, const char *user, uint32_t devclass, const GfxhostDevFeat *f,
                                 const char *fact, int *src) {
    int s = GFXHOST__DEV_SRC_USER;
    const char *v = user && *user ? user : NULL;
    if (!v && k && (v = gfxhost__dev_policy(k, devclass, f))) s = GFXHOST__DEV_SRC_POLICY;
    if (!v && fact) v = fact, s = GFXHOST__DEV_SRC_FACT;
    if (!v) v = k ? k->def : NULL, s = GFXHOST__DEV_SRC_DEFAULT;
    if (src) *src = s;
    return v;
}
const char *gfxhost__dev_policy(const GfxhostDevKnob *k, uint32_t devclass, const GfxhostDevFeat *f) {
    const char *v = devclass < GFXHOST__DEV_CLASSES ? k->by_class[devclass] : NULL;
    if (k->fallback && f && !gfxhost__dev_feat_has(f, k->need) && strcmp(v ? v : k->def, k->fallback) != 0) v = k->fallback;
    return v;
}

// ---- backend caps (backend split stage 3, src/nvn/be_caps.h): what device creation enabled, in neutral terms.
// No vendor or driver test here: every value follows from an enabled feature or a fact of the Vulkan backend.
void gfxhost__be_caps_vk(const GfxhostVkDev *d, BeCaps *out) {
    memset(out, 0, sizeof *out);
    // (sparse: after creation the field says whether sparse buffers were enabled, not whether they were asked for)
    out->mem_kinds = BE_MEM_SHADOW | (d->host_import ? BE_MEM_IMPORT_HOST : 0) | (d->dmabuf ? BE_MEM_IMPORT_FD : 0) |
                     (d->map_placed ? BE_MEM_PLACED : 0) | (d->sparse ? BE_MEM_SPARSE : 0);
    // storage buffers in every stage; GPU addresses only where buffer device addresses were enabled (the lazy heap
    // or its probe asked for them)
    const uint8_t gm = BE_GMEM_ONE | BE_GMEM_WINDOWS | (d->bda ? BE_GMEM_POINTER : 0);
    for (int s = 0; s < BE_STAGES; s++) out->shader_gmem[s] = gm;
    out->shader_gmem_write = (uint8_t)(1u << BE_STAGE_CS);
    if (d->vtx_stores) out->shader_gmem_write |= (uint8_t)((1u << BE_STAGE_VS) | (1u << BE_STAGE_TCS) | (1u << BE_STAGE_TES) | (1u << BE_STAGE_GS));
    if (d->frag_stores) out->shader_gmem_write |= (uint8_t)(1u << BE_STAGE_FS);
    // the pipelines' dynamic state (vulkan/exec_int.h DYN: extended dynamic state 1 and 2 are REQUIRED features), plus
    // the vertex layout with dynamic vertex input
    out->dyn_mask = BE_DYN_VIEWPORT | BE_DYN_SCISSOR | BE_DYN_DEPTH_BIAS | BE_DYN_BLEND_CONSTANTS | BE_DYN_STENCIL_MASKS |
                    BE_DYN_STENCIL_REF | BE_DYN_CULL | BE_DYN_FRONT_FACE | BE_DYN_TOPOLOGY | BE_DYN_DEPTH_TEST |
                    BE_DYN_DEPTH_WRITE | BE_DYN_DEPTH_COMPARE | BE_DYN_STENCIL_TEST | BE_DYN_STENCIL_OP |
                    BE_DYN_DEPTH_BIAS_ENABLE | BE_DYN_PRIMITIVE_RESTART | (d->vids ? BE_DYN_VERTEX_INPUT : 0);
    out->xfb = d->xfb;
    out->xfb_buffers = d->xfb ? d->xfb_buffers : 0;
    out->bindless = d->pool_on;
    out->bindless_update_after_bind = d->pool_on && d->pool_uab;
    // Vulkan's framebuffer origin is the top-left; clip z is [0, 1] (the library enables no depth_clip_control, so
    // NVN's [-1, 1] mode is a vertex-stage remap)
    out->fb_origin_upper_left = true;
    out->depth_minus_one_native = false;
    out->clip_distances = d->clip_distance && d->props ? d->props->limits.maxClipDistances : 0;
    out->filled = true;
}
