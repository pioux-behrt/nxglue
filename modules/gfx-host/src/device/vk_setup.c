// gfx-host: Vulkan instance, device selection and device creation, shared by LASRecomp's SDL path
// (src/nvn/vulkan/device.c) and the headless B2 create (src/api/create.c). Moved here from device.c unchanged in
// behaviour: the extension and feature logic and every log line are LASRecomp's; what was read from the
// environment there now comes in as GfxhostVkDev fields, and the surface is optional.
// SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "device.h"
#include "gpu_select.h"

static void lg(GfxhostVkLogFn fn, void *ctx, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void lg(GfxhostVkLogFn fn, void *ctx, const char *fmt, ...) {
    if (!fn) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    fn(ctx, buf);
}
#define LOGD(...) lg(d->log, d->log_ctx, __VA_ARGS__)

static void *xcalloc(GfxhostVkCallocFn alloc, void *ctx, size_t n, size_t size) {
    return alloc ? alloc(ctx, n, size) : calloc(n, size);
}

static bool has_ext(VkExtensionProperties *e, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return true;
    return false;
}

static void miss(char *why, size_t n, const char *what) {
    size_t l = strnlen(why, n);
    if (l + 1 < n) snprintf(why + l, n - l, "%s%s", l ? ", " : "", what);
}

// ---- (r48) the feature table: no Vulkan version floor. From the Vulkan specification's feature,
// extension and promotion lists only: no driver names.
#define V(m) VK_API_VERSION_1_##m
// The extensions the table can take a feature from: name, its feature struct (sType, size; 0 = the extension has
// none: listing it is the feature), the core version it was promoted to (from then on the struct is usable without
// the extension listed) and the extensions it needs on an older device, with their own core versions.
typedef struct { const char *name; VkStructureType stype; uint32_t size, core; const char *dep[2]; uint32_t dep_core[2]; } Slot;
enum { S_TIMELINE, S_BDA, S_16BIT, S_8BIT, S_F16I8, S_SCALAR, S_DESCIDX, S_MIRROR, S_DR, S_SYNC2, S_DEMOTE, S_TERM,
       S_M4, S_EDS, S_EDS2, S_FEEDBACK, S_FMT2, S_SPV14, S_DRV, S_PCCC, S_NSLOT };
_Static_assert(S_NSLOT <= GFXHOST__VK_SLOTS, "GFXHOST__VK_SLOTS");
#define ST(x) VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_##x##_FEATURES
static const Slot g_slots[S_NSLOT] = {
    [S_TIMELINE] = {VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME, ST(TIMELINE_SEMAPHORE), sizeof(VkPhysicalDeviceTimelineSemaphoreFeatures), V(2)},
    [S_BDA] = {VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME, ST(BUFFER_DEVICE_ADDRESS), sizeof(VkPhysicalDeviceBufferDeviceAddressFeatures), V(2)},
    [S_16BIT] = {VK_KHR_16BIT_STORAGE_EXTENSION_NAME, ST(16BIT_STORAGE), sizeof(VkPhysicalDevice16BitStorageFeatures), V(1)},
    [S_8BIT] = {VK_KHR_8BIT_STORAGE_EXTENSION_NAME, ST(8BIT_STORAGE), sizeof(VkPhysicalDevice8BitStorageFeatures), V(2)},
    [S_F16I8] = {VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME, ST(SHADER_FLOAT16_INT8), sizeof(VkPhysicalDeviceShaderFloat16Int8Features), V(2)},
    [S_SCALAR] = {VK_EXT_SCALAR_BLOCK_LAYOUT_EXTENSION_NAME, ST(SCALAR_BLOCK_LAYOUT), sizeof(VkPhysicalDeviceScalarBlockLayoutFeatures), V(2)},
    [S_DESCIDX] = {VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME, ST(DESCRIPTOR_INDEXING), sizeof(VkPhysicalDeviceDescriptorIndexingFeatures), V(2)},
    [S_MIRROR] = {VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME, 0, 0, V(2)},
    [S_DR] = {VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME, ST(DYNAMIC_RENDERING), sizeof(VkPhysicalDeviceDynamicRenderingFeatures), V(3),
              {VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME}, {V(2), V(2)}},
    [S_SYNC2] = {VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME, ST(SYNCHRONIZATION_2), sizeof(VkPhysicalDeviceSynchronization2Features), V(3)},
    [S_DEMOTE] = {VK_EXT_SHADER_DEMOTE_TO_HELPER_INVOCATION_EXTENSION_NAME, ST(SHADER_DEMOTE_TO_HELPER_INVOCATION),
                  sizeof(VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures), V(3)},
    [S_TERM] = {VK_KHR_SHADER_TERMINATE_INVOCATION_EXTENSION_NAME, ST(SHADER_TERMINATE_INVOCATION),
                sizeof(VkPhysicalDeviceShaderTerminateInvocationFeatures), V(3)},
    [S_M4] = {VK_KHR_MAINTENANCE_4_EXTENSION_NAME, ST(MAINTENANCE_4), sizeof(VkPhysicalDeviceMaintenance4Features), V(3)},
    [S_EDS] = {VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, sizeof(VkPhysicalDeviceExtendedDynamicStateFeaturesEXT), V(3)},
    [S_EDS2] = {VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, sizeof(VkPhysicalDeviceExtendedDynamicState2FeaturesEXT), V(3)},
    [S_FEEDBACK] = {VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME, 0, 0, V(3)},
    [S_FMT2] = {VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME, 0, 0, V(3)},
    [S_SPV14] = {VK_KHR_SPIRV_1_4_EXTENSION_NAME, 0, 0, V(2), {VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME}, {V(2)}},
    [S_DRV] = {VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME, 0, 0, V(2)},   // (no row: VkPhysicalDeviceDriverProperties may be read)
    [S_PCCC] = {VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME, ST(PIPELINE_CREATION_CACHE_CONTROL),
                sizeof(VkPhysicalDevicePipelineCreationCacheControlFeatures), V(3)},
};
#undef ST
// One row per feature: its name, the core version that has it, REQUIRED or OPTIONAL (then what the library does
// without it), where it sits in GfxhostVkFeat (a Vulkan11/12/13Features field, or an extra with no core bit), the
// extension slot and the bit's offset in the slot's struct (-1: listing is the feature).
typedef struct { const char *name; uint32_t core; const char *fallback; uint16_t off; uint8_t slot; int16_t ext_off; } Row;
#define R11(f) offsetof(GfxhostVkFeat, v11.f)
#define R12(f) offsetof(GfxhostVkFeat, v12.f)
#define R13(f) offsetof(GfxhostVkFeat, v13.f)
#define RX(f) offsetof(GfxhostVkFeat, f)
#define REQ NULL
static const Row g_rows[] = {
    {"timelineSemaphore", V(2), REQ, R12(timelineSemaphore), S_TIMELINE, offsetof(VkPhysicalDeviceTimelineSemaphoreFeatures, timelineSemaphore)},
    {"bufferDeviceAddress", V(2), REQ, R12(bufferDeviceAddress), S_BDA, offsetof(VkPhysicalDeviceBufferDeviceAddressFeatures, bufferDeviceAddress)},
    {"storageBuffer16BitAccess", V(1), REQ, R11(storageBuffer16BitAccess), S_16BIT, offsetof(VkPhysicalDevice16BitStorageFeatures, storageBuffer16BitAccess)},
    {"dynamicRendering", V(3), REQ, R13(dynamicRendering), S_DR, offsetof(VkPhysicalDeviceDynamicRenderingFeatures, dynamicRendering)},
    {"synchronization2", V(3), REQ, R13(synchronization2), S_SYNC2, offsetof(VkPhysicalDeviceSynchronization2Features, synchronization2)},
    // (every pipeline lists cull mode .. primitive restart as dynamic state; core in 1.3 with no feature bit)
    {"extendedDynamicState", V(3), REQ, RX(eds), S_EDS, offsetof(VkPhysicalDeviceExtendedDynamicStateFeaturesEXT, extendedDynamicState)},
    {"extendedDynamicState2", V(3), REQ, RX(eds2), S_EDS2, offsetof(VkPhysicalDeviceExtendedDynamicState2FeaturesEXT, extendedDynamicState2)},
    {"shaderTerminateInvocation", V(3), "discard as OpKill (SPIR-V 1.5 or older)", R13(shaderTerminateInvocation), S_TERM,
     offsetof(VkPhysicalDeviceShaderTerminateInvocationFeatures, shaderTerminateInvocation)},
    {"maintenance4", V(3), "sparse guest windows at most 1 GiB", R13(maintenance4), S_M4, offsetof(VkPhysicalDeviceMaintenance4Features, maintenance4)},
    {"shaderDemoteToHelperInvocation", V(3), "not used", R13(shaderDemoteToHelperInvocation), S_DEMOTE,
     offsetof(VkPhysicalDeviceShaderDemoteToHelperInvocationFeatures, shaderDemoteToHelperInvocation)},
    {"pipelineCreationCacheControl", V(3), "NXGLUE_DEBUG_FEATURE=gpl builds every new pipeline from libraries", R13(pipelineCreationCacheControl), S_PCCC,
     offsetof(VkPhysicalDevicePipelineCreationCacheControlFeatures, pipelineCreationCacheControl)},
    {"shaderInt8", V(2), "off", R12(shaderInt8), S_F16I8, offsetof(VkPhysicalDeviceShaderFloat16Int8Features, shaderInt8)},
    {"shaderFloat16", V(2), "no temporal upscaler (Arm ASR)", R12(shaderFloat16), S_F16I8,
     offsetof(VkPhysicalDeviceShaderFloat16Int8Features, shaderFloat16)},
    {"storageBuffer8BitAccess", V(2), "off", R12(storageBuffer8BitAccess), S_8BIT, offsetof(VkPhysicalDevice8BitStorageFeatures, storageBuffer8BitAccess)},
    {"uniformAndStorageBuffer8BitAccess", V(2), "off", R12(uniformAndStorageBuffer8BitAccess), S_8BIT,
     offsetof(VkPhysicalDevice8BitStorageFeatures, uniformAndStorageBuffer8BitAccess)},
    {"scalarBlockLayout", V(2), "off", R12(scalarBlockLayout), S_SCALAR, offsetof(VkPhysicalDeviceScalarBlockLayoutFeatures, scalarBlockLayout)},
    {"samplerMirrorClampToEdge", V(2), "off", R12(samplerMirrorClampToEdge), S_MIRROR, -1},
    {"runtimeDescriptorArray", V(2), "pool lookups off", R12(runtimeDescriptorArray), S_DESCIDX,
     offsetof(VkPhysicalDeviceDescriptorIndexingFeatures, runtimeDescriptorArray)},
    {"shaderSampledImageArrayNonUniformIndexing", V(2), "pool lookups off", R12(shaderSampledImageArrayNonUniformIndexing), S_DESCIDX,
     offsetof(VkPhysicalDeviceDescriptorIndexingFeatures, shaderSampledImageArrayNonUniformIndexing)},
    {"descriptorBindingPartiallyBound", V(2), "plain pool set", R12(descriptorBindingPartiallyBound), S_DESCIDX,
     offsetof(VkPhysicalDeviceDescriptorIndexingFeatures, descriptorBindingPartiallyBound)},
    {"descriptorBindingSampledImageUpdateAfterBind", V(2), "plain pool set", R12(descriptorBindingSampledImageUpdateAfterBind), S_DESCIDX,
     offsetof(VkPhysicalDeviceDescriptorIndexingFeatures, descriptorBindingSampledImageUpdateAfterBind)},
    {"descriptorBindingUpdateUnusedWhilePending", V(2), "plain pool set", R12(descriptorBindingUpdateUnusedWhilePending), S_DESCIDX,
     offsetof(VkPhysicalDeviceDescriptorIndexingFeatures, descriptorBindingUpdateUnusedWhilePending)},
    {"pipelineCreationFeedback", V(3), "no cache-hit column in the slow-frame log", RX(creation_feedback), S_FEEDBACK, -1},
    {"formatFeatureFlags2", V(3), "depth-compare filter bit assumed", RX(format_props3), S_FMT2, -1},
    {"spirv_1_4", V(2), "SPIR-V 1.3", RX(spirv_1_4), S_SPV14, -1},
};
#undef REQ
#undef R11
#undef R12
#undef R13
#undef RX
#define NROWS (sizeof g_rows / sizeof g_rows[0])

// which core struct holds a row's bit (11 / 12 / 13), 0: an extra (no core bit)
static int core_struct(const Row *r) {
    if (r->off >= offsetof(GfxhostVkFeat, v11) && r->off < offsetof(GfxhostVkFeat, v11) + sizeof(VkPhysicalDeviceVulkan11Features)) return 11;
    if (r->off >= offsetof(GfxhostVkFeat, v12) && r->off < offsetof(GfxhostVkFeat, v12) + sizeof(VkPhysicalDeviceVulkan12Features)) return 12;
    if (r->off >= offsetof(GfxhostVkFeat, v13) && r->off < offsetof(GfxhostVkFeat, v13) + sizeof(VkPhysicalDeviceVulkan13Features)) return 13;
    return 0;
}
// how a row is reached at api: from a core VulkanNNFeatures struct, from its slot's struct promoted to core (no
// extension named), core with no bit, or through the extension
enum { M_CORE, M_PROMOTED, M_CORE_NOBIT, M_EXT };
static int row_mode(const Row *r, uint32_t api) {
    if (api < r->core) return M_EXT;
    int cs = core_struct(r);
    if (!cs) return M_CORE_NOBIT;
    if (api >= (cs == 13 ? V(3) : V(2))) return M_CORE;   // (VkPhysicalDeviceVulkan11/12Features are 1.2 structs)
    return M_PROMOTED;
}
static VkBool32 *bit_at(void *base, size_t off) { return (VkBool32 *)((char *)base + off); }
static bool hidden(const char *hide, const char *name) {
    if (!hide || !*hide) return false;
    size_t l = strlen(name);
    for (const char *p = hide; (p = strstr(p, name)); p += l)
        if ((p == hide || p[-1] == ',' || p[-1] == ' ') && (p[l] == 0 || p[l] == ',' || p[l] == ' ')) return true;
    return false;
}

uint32_t gfxhost__vk_query_api(VkPhysicalDevice phys) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(phys, &p);
    uint32_t inst = gfxhost__vk_instance_api(), api = p.apiVersion < inst ? p.apiVersion : inst;
    return VK_MAKE_API_VERSION(0, 1, VK_API_VERSION_MINOR(api), 0);
}

bool gfxhost__vk_has_dev_ext(VkPhysicalDevice phys, const char *name) {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(phys, NULL, &n, NULL);
    VkExtensionProperties *e = calloc(n ? n : 1, sizeof *e);
    if (!e) return false;
    vkEnumerateDeviceExtensionProperties(phys, NULL, &n, e);
    bool r = has_ext(e, n, name);
    free(e);
    return r;
}

int gfxhost__vk_caps(VkPhysicalDevice phys, const GfxhostVkForce *force, GfxhostVkCallocFn alloc, void *ctx,
                     GfxhostVkCaps *out) {
    static const GfxhostVkForce none;
    if (!force) force = &none;
    memset(out, 0, sizeof *out);
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(phys, &p);
    out->dev_api = p.apiVersion;
    uint32_t api = gfxhost__vk_query_api(phys);
    if (force->api_max && api > force->api_max) api = force->api_max;
    out->api = api;
    if (api < V(1)) {   // (Vulkan 1.0: vkGetPhysicalDeviceFeatures2 is core from 1.1)
        miss(out->missing, sizeof out->missing, "vkGetPhysicalDeviceFeatures2 and subgroup operations (the device does not provide them)");
        return 0;
    }
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = xcalloc(alloc, ctx, ne ? ne : 1, sizeof *ep);
    if (!ep) return -1;
    vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, ep);
    bool deps_ok[S_NSLOT];
    for (int s = 0; s < S_NSLOT; s++) {
        out->listed[s] = has_ext(ep, ne, g_slots[s].name);
        deps_ok[s] = true;
        for (int k = 0; k < 2; k++)
            if (g_slots[s].dep[k] && api < g_slots[s].dep_core[k] && !has_ext(ep, ne, g_slots[s].dep[k])) deps_ok[s] = false;
    }
    free(ep);
    // query: the core structs the version has, and each slot struct some row reads
    GfxhostVkFeat *h = &out->have;
    h->v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    h->v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    h->v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    _Alignas(8) unsigned char sbuf[S_NSLOT][160];
    memset(sbuf, 0, sizeof sbuf);
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    if (api >= V(2)) h->v12.pNext = f.pNext, f.pNext = &h->v12, h->v11.pNext = f.pNext, f.pNext = &h->v11;
    if (api >= V(3)) h->v13.pNext = f.pNext, f.pNext = &h->v13;
    bool chained[S_NSLOT] = {0};
    for (size_t i = 0; i < NROWS; i++) {
        const Row *r = &g_rows[i];
        int m = row_mode(r, api), s = r->slot;
        bool usable = m == M_PROMOTED || (m == M_EXT && out->listed[s]);
        if (!usable || !g_slots[s].size || chained[s]) continue;
        VkBaseOutStructure *b = (VkBaseOutStructure *)sbuf[s];
        b->sType = g_slots[s].stype, b->pNext = f.pNext, f.pNext = b, chained[s] = true;
    }
    vkGetPhysicalDeviceFeatures2(phys, &f);
    h->v11.pNext = h->v12.pNext = h->v13.pNext = NULL;
    size_t tl = 0;
    for (size_t i = 0; i < NROWS; i++) {
        const Row *r = &g_rows[i];
        int m = row_mode(r, api), s = r->slot;
        VkBool32 on = VK_FALSE;
        char t[160];
        switch (m) {
        case M_CORE: on = *bit_at(h, r->off); break;
        case M_CORE_NOBIT: on = VK_TRUE; break;
        case M_PROMOTED: on = *bit_at(sbuf[s], (size_t)r->ext_off); break;
        case M_EXT:
            if (out->listed[s] && deps_ok[s]) on = r->ext_off < 0 ? VK_TRUE : *bit_at(sbuf[s], (size_t)r->ext_off);
            break;
        }
        bool hid = on && hidden(force->hide, r->name);
        if (hid) on = VK_FALSE;
        *bit_at(h, r->off) = on;
        if (!on) {
            // the names as the Vulkan registry has them: an extension, or VkPhysicalDeviceVulkanNNFeatures.<bit>
            int cs = core_struct(r);
            char sn[48];
            snprintf(sn, sizeof sn, "VkPhysicalDeviceVulkan%dFeatures", cs == 13 ? 13 : cs == 11 ? 11 : 12);
            const char *hs = hid ? " (hidden by NXGLUE_DEBUG_FACT=vk_hide)" : "";
            if (m == M_EXT && !out->listed[s]) snprintf(t, sizeof t, "%s (extension not listed; feature %s)%s", g_slots[s].name, r->name, hs);
            else if (m == M_EXT && !deps_ok[s]) snprintf(t, sizeof t, "%s (its dependencies %s%s%s are not listed; feature %s)", g_slots[s].name,
                g_slots[s].dep[0], g_slots[s].dep[1] ? " / " : "", g_slots[s].dep[1] ? g_slots[s].dep[1] : "", r->name);
            else if (m == M_EXT) snprintf(t, sizeof t, "%s.%s (%s)%s", g_slots[s].name, r->name, g_slots[s].stype ? "feature off" : "not offered", hs);
            else if (cs) snprintf(t, sizeof t, "%s.%s%s", sn, r->name, hs);
            else snprintf(t, sizeof t, "%s%s", r->name, hs);
            if (r->fallback) {
                size_t l = strlen(t);
                snprintf(t + l, sizeof t - l, ": %s", r->fallback);
                miss(out->optional_missing, sizeof out->optional_missing, t);
            } else miss(out->missing, sizeof out->missing, t);
        }
        char lab[64];
        if (!on) snprintf(lab, sizeof lab, "%s", hid ? "hidden" : "no");
        else if (m == M_EXT) snprintf(lab, sizeof lab, "%s", g_slots[s].name);
        else snprintf(lab, sizeof lab, "core 1.%u", VK_API_VERSION_MINOR(r->core));
        if (tl + 1 < sizeof out->table)
            tl += (size_t)snprintf(out->table + tl, sizeof out->table - tl, "%s%s=%s", tl ? ", " : "", r->name, lab);
        if (tl >= sizeof out->table) tl = sizeof out->table - 1;
    }
    out->usable = !out->missing[0];
    // the SPIR-V target, by the specification: Vulkan 1.3 takes SPIR-V 1.6, 1.2 takes 1.5, a device with
    // VK_KHR_spirv_1_4 takes 1.4, Vulkan 1.1 takes 1.3; NXGLUE_DEBUG_TEST=spirv_max lowers it (tests)
    out->spirv = api >= V(3) ? 16 : api >= V(2) ? 15 : h->spirv_1_4 ? 14 : 13;
    out->spirv_rule = api >= V(3) ? "Vulkan 1.3 core" : api >= V(2) ? "Vulkan 1.2 core" : h->spirv_1_4 ? "VK_KHR_spirv_1_4"
                                                                                                    : "Vulkan 1.1 core";
    if (force->spirv_max >= 13 && force->spirv_max < out->spirv) out->spirv = force->spirv_max, out->spirv_rule = "NXGLUE_DEBUG_TEST:spirv_max";
    return out->usable ? 1 : 0;
}
#undef V

// (r48) the enable side: the core structs the version has and the slot structs of the rows served by an extension
// (or by a struct promoted to core), each wanted bit set where the device takes it; the extensions (and their
// dependencies) such rows need are added to ext. Returns the chain's head (NULL: nothing to chain).
typedef struct { GfxhostVkFeat en; _Alignas(8) unsigned char slot[S_NSLOT][160]; } FeatChain;
static void add_ext(const char **ext, uint32_t *n, uint32_t cap, const char *name) {
    for (uint32_t i = 0; i < *n; i++) if (!strcmp(ext[i], name)) return;
    if (*n < cap) ext[(*n)++] = name;
}
static void *feat_chain(FeatChain *c, const GfxhostVkFeat *want, uint32_t api, const char **ext, uint32_t *n_ext, uint32_t cap) {
    memset(c, 0, sizeof *c);
    bool used[S_NSLOT] = {0};
    for (size_t i = 0; i < NROWS; i++) {
        const Row *r = &g_rows[i];
        if (!*bit_at((void *)want, r->off)) continue;
        int m = row_mode(r, api), s = r->slot;
        if (m == M_CORE) *bit_at(&c->en, r->off) = VK_TRUE;
        else if (m == M_PROMOTED || m == M_EXT) {
            if (r->ext_off >= 0) *bit_at(c->slot[s], (size_t)r->ext_off) = VK_TRUE, used[s] = g_slots[s].size != 0;
            if (m == M_EXT) {
                add_ext(ext, n_ext, cap, g_slots[s].name);
                for (int k = 0; k < 2; k++)
                    if (g_slots[s].dep[k] && api < g_slots[s].dep_core[k]) add_ext(ext, n_ext, cap, g_slots[s].dep[k]);
            }
        }
    }
    void *head = NULL;
    for (int s = S_NSLOT - 1; s >= 0; s--) {
        if (!used[s]) continue;
        VkBaseOutStructure *b = (VkBaseOutStructure *)c->slot[s];
        b->sType = g_slots[s].stype, b->pNext = head, head = b;
    }
    if (api >= VK_API_VERSION_1_3) {
        c->en.v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, c->en.v13.pNext = head, head = &c->en.v13;
    }
    if (api >= VK_API_VERSION_1_2) {
        c->en.v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, c->en.v12.pNext = head, head = &c->en.v12;
        c->en.v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, c->en.v11.pNext = head, head = &c->en.v11;
    }
    return head;
}

uint32_t gfxhost__vk_instance_api(void) {
    uint32_t v = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion(&v) != VK_SUCCESS) v = VK_API_VERSION_1_0;
    return v > VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : v;
}

VkResult gfxhost__vk_create_instance(const char *app, const char *const *ext, uint32_t n_ext, const char *const *layers,
                                   uint32_t n_layers, VkInstance *out) {
    // (r24) the loader's version up to 1.3: an older loader still lists a 1.2 device (gfxhost__vk_caps)
    VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = app,
                            .pEngineName = app, .apiVersion = gfxhost__vk_instance_api()};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai,
                               .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext,
                               .enabledLayerCount = n_layers, .ppEnabledLayerNames = layers};
    // MoltenVK is a portability driver: the loader lists it only with this flag and its extension enabled
    for (uint32_t i = 0; i < n_ext; i++)
        if (strcmp(ext[i], VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0)
            ci.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    return vkCreateInstance(&ci, NULL, out);
}

int gfxhost__vk_pick_device(VkInstance inst, VkSurfaceKHR surface, int want, const char *sel, const GfxhostVkForce *force,
                            GfxhostVkLogFn log, void *log_ctx, GfxhostVkCallocFn alloc, void *alloc_ctx,
                            GfxhostVkPick *out) {
    memset(out, 0, sizeof *out);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, NULL);
    if (!n) return GFXHOST__VK_PICK_NO_DEVICE;
    VkPhysicalDevice *pd = xcalloc(alloc, alloc_ctx, n, sizeof *pd);
    if (!pd) return GFXHOST__VK_PICK_NO_MEMORY;
    vkEnumeratePhysicalDevices(inst, &n, pd);
    GfxhostGpuCand *cand = xcalloc(alloc, alloc_ctx, n, sizeof *cand);
    VkPhysicalDeviceProperties *props = xcalloc(alloc, alloc_ctx, n, sizeof *props);
    int *paths = xcalloc(alloc, alloc_ctx, n, sizeof *paths);
    if (!cand || !props || !paths) {
        free(pd), free(cand), free(props), free(paths);
        return GFXHOST__VK_PICK_NO_MEMORY;
    }
    for (uint32_t i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        props[i] = p;
        cand[i].name = props[i].deviceName, cand[i].type = (int)p.deviceType;
        if (i < 8) snprintf(out->dev_name[i], sizeof out->dev_name[i], "%s", p.deviceName);
        static __thread GfxhostVkCaps caps;   // (4 KB)
        int ok = gfxhost__vk_caps(pd[i], force, alloc, alloc_ctx, &caps);
        if (ok < 0) {
            free(pd), free(cand), free(props), free(paths);
            return GFXHOST__VK_PICK_NO_MEMORY;
        }
        VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        if (caps.api >= VK_API_VERSION_1_2 || caps.listed[S_DRV]) {
            VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv};
            vkGetPhysicalDeviceProperties2(pd[i], &p2);
        }
        lg(log, log_ctx, "[vk] gpu %u: %s, %s, vendor %#x, driver %s%s%s (%#x)\n", i, p.deviceName,
           gfxhost__gpu_type_name((int)p.deviceType), p.vendorID, drv.driverName[0] ? drv.driverName : "?",
           drv.driverInfo[0] ? " " : "", drv.driverInfo, p.driverVersion);
        // (r48) the whole table, then the verdict with what is missing by name and the SPIR-V target
        lg(log, log_ctx, "[vk] gpu %u features (used at Vulkan 1.%u): %s\n", i, VK_API_VERSION_MINOR(caps.api), caps.table);
        if (caps.optional_missing[0]) lg(log, log_ctx, "[vk] gpu %u optional, absent: %s\n", i, caps.optional_missing);
        lg(log, log_ctx, "[vk] gpu %u: %s (api %u.%u.%u): %s%s; SPIR-V 1.%u (%s)\n", i, p.deviceName,
           VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion),
           ok ? "usable" : "not usable, missing required ", ok ? "" : caps.missing, caps.spirv % 10u, caps.spirv_rule);
        if (!ok) {
            size_t l = strnlen(out->why, sizeof out->why);
            if (l + 1 < sizeof out->why)
                snprintf(out->why + l, sizeof out->why - l, "%sgpu %u %s (driver %s%s%s, version %#x): missing %s", l ? "; " : "", i,
                         p.deviceName, drv.driverName[0] ? drv.driverName : "unknown", drv.driverInfo[0] ? " " : "", drv.driverInfo,
                         p.driverVersion, caps.missing);
            continue;
        }
        int path = caps.api >= VK_API_VERSION_1_3 ? GFXHOST__VK_PATH_13 : GFXHOST__VK_PATH_12;
        cand[i].usable = 1, paths[i] = path;
    }
    char reason[160];
    int best = gfxhost__gpu_choose(cand, (int)n, want, sel, reason, sizeof reason);
    if (best < 0) {
        free(pd), free(cand), free(props), free(paths);
        return GFXHOST__VK_PICK_NO_CAPS;
    }
    lg(log, log_ctx, "[vk] chosen gpu %d: %s (%s)\n", best, props[best].deviceName, reason);
    out->ndev = n, out->chosen = best;
    out->sel_matched = sel && *sel && want < 0 && !strstr(reason, "matches no usable");  // (gpu_choose's fallback reason)
    out->why[0] = 0;
    out->path = paths[best];
    out->phys = pd[best];
    free(pd), free(cand), free(props), free(paths);
    vkGetPhysicalDeviceProperties(out->phys, &out->props);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(out->phys, &nq, NULL);
    VkQueueFamilyProperties *qp = xcalloc(alloc, alloc_ctx, nq ? nq : 1, sizeof *qp);
    if (!qp) return GFXHOST__VK_PICK_NO_MEMORY;
    vkGetPhysicalDeviceQueueFamilyProperties(out->phys, &nq, qp);
    out->qfam = UINT32_MAX;
    for (uint32_t i = 0; i < nq; i++) {
        VkBool32 present = VK_TRUE;
        if (surface != VK_NULL_HANDLE) {
            present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(out->phys, i, surface, &present);
        }
        if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && present) {
            out->qfam = i, out->ts_bits = qp[i].timestampValidBits;
            break;
        }
    }
    free(qp);
    return out->qfam == UINT32_MAX ? GFXHOST__VK_PICK_NO_QUEUE : GFXHOST__VK_PICK_OK;
}

// (r24) the 1.3 entry points, by their core or their extension name (GfxhostVkFn); r48: and the 1.2 ones (v12)
static const struct { size_t off; const char *core, *ext; bool v12; } g_fns[] = {
#define F(f, sfx) {offsetof(GfxhostVkFn, f), "vk" #f, "vk" #f #sfx, false}
#define F12(f) {offsetof(GfxhostVkFn, f), "vk" #f, "vk" #f "KHR", true}
    F(CmdBeginRendering, KHR), F(CmdEndRendering, KHR), F(CmdPipelineBarrier2, KHR), F(CmdWriteTimestamp2, KHR),
    F(QueueSubmit2, KHR), F(CmdSetCullMode, EXT), F(CmdSetFrontFace, EXT), F(CmdSetPrimitiveTopology, EXT),
    F(CmdSetDepthTestEnable, EXT), F(CmdSetDepthWriteEnable, EXT), F(CmdSetDepthCompareOp, EXT),
    F(CmdSetStencilTestEnable, EXT), F(CmdSetStencilOp, EXT), F(CmdSetDepthBiasEnable, EXT),
    F(CmdSetPrimitiveRestartEnable, EXT), F12(WaitSemaphores), F12(SignalSemaphore), F12(GetSemaphoreCounterValue),
    F12(GetBufferDeviceAddress),
#undef F
#undef F12
};

// (r48) the device-fact rule, NXGLUE_DEBUG_FEATURE=spirv_above_api=1 only (default off; not in the specification): on a
// Mesa-family driver used below Vulkan 1.2 (so the spec rules gave SPIR-V 1.3 / 1.4), SPIR-V 1.5 if a test compile
// at 1.5 (a shader module and a compute pipeline from it) succeeds. 1.5, not 1.6: glslang's 1.6 discard is
// OpTerminateInvocation. The validation layer reports such modules (the SPIR-V version above the device's).
static const uint32_t g_probe15[] = {
    0x07230203u, 0x00010500u, 0, 5, 0,
    (2u << 16) | 17, 1,                                   // OpCapability Shader
    (3u << 16) | 14, 0, 1,                                // OpMemoryModel Logical GLSL450
    (5u << 16) | 15, 5, 1, 0x6E69616Du, 0,                // OpEntryPoint GLCompute %1 "main"
    (6u << 16) | 16, 1, 17, 1, 1, 1,                      // OpExecutionMode %1 LocalSize 1 1 1
    (2u << 16) | 19, 2,                                   // %2 = OpTypeVoid
    (3u << 16) | 33, 3, 2,                                // %3 = OpTypeFunction %2
    (5u << 16) | 54, 2, 1, 0, 3,                          // %1 = OpFunction %2 None %3
    (2u << 16) | 248, 4,                                  // %4 = OpLabel
    (1u << 16) | 253, (1u << 16) | 56,                    // OpReturn, OpFunctionEnd
};
static void spirv_above_api(GfxhostVkDev *d, bool mesa_family) {
    if (d->force.spirv_above_api != 1 || d->spirv >= 15 || (d->force.spirv_max && d->force.spirv_max < 15)) return;
    if (!mesa_family) {
        LOGD("[vk] SPIR-V: NXGLUE_DEBUG_FEATURE=spirv_above_api=1, but not a Mesa-family driver: SPIR-V 1.%u (%s)\n", d->spirv % 10u, d->spirv_rule);
        return;
    }
    VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof g_probe15,
                                   .pCode = g_probe15};
    VkShaderModule m = VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkPipeline pp = VK_NULL_HANDLE;
    VkResult r = vkCreateShaderModule(d->dev, &mi, NULL, &m);
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if (r == VK_SUCCESS) r = vkCreatePipelineLayout(d->dev, &li, NULL, &pl);
    if (r == VK_SUCCESS) {
        VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
            .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                      .module = m, .pName = "main"}};
        r = vkCreateComputePipelines(d->dev, VK_NULL_HANDLE, 1, &ci, NULL, &pp);
    }
    if (pp) vkDestroyPipeline(d->dev, pp, NULL);
    if (pl) vkDestroyPipelineLayout(d->dev, pl, NULL);
    if (m) vkDestroyShaderModule(d->dev, m, NULL);
    if (r == VK_SUCCESS) {
        d->spirv = 15;
        snprintf(d->spirv_rule, sizeof d->spirv_rule, "NXGLUE_DEBUG_FEATURE=spirv_above_api: Mesa-family driver, 1.5 test compile passed");
    }
    LOGD("[vk] SPIR-V: NXGLUE_DEBUG_FEATURE=spirv_above_api=1, Mesa-family driver: the 1.5 test compile %s (%d): SPIR-V 1.%u (%s)\n",
         r == VK_SUCCESS ? "passed" : "failed", (int)r, d->spirv % 10u, d->spirv_rule);
}

// (HOST_ABI 38, CONTRACTS §1.47) an outside renderer's wants (d->wants, gfxhost_vk_external_want): each extension the
// device lists is added (d->wants_granted bit i); each wanted VkPhysicalDeviceFeatures bit the device has is set in
// b; each wanted feature struct's bits the device reports are ORed into the chain's struct of the same sType (the
// library's own) or into a copy appended to it - a core VulkanNN struct only where the chain has it (the effective
// API version), an extension's only when that extension is on the list. Never a reason for the create to fail.
typedef struct { _Alignas(8) unsigned char s[GFXHOST__VK_WANT_FEAT][GFXHOST__VK_WANT_FEAT_BYTES]; } WantChain;
static void want_chain(GfxhostVkDev *d, WantChain *wc, VkPhysicalDeviceFeatures2 *f, const char **ext, uint32_t *n_ext,
                       uint32_t cap) {
    const GfxhostVkWants *w = d->wants;
    d->wants_granted = 0;
    if (!w) return;
    for (uint32_t i = 0; i < w->n_ext; i++) {
        if (!gfxhost__vk_has_dev_ext(d->phys, w->ext[i])) { LOGD("[ext] wanted extension %s: not on this device\n", w->ext[i]); continue; }
        uint32_t before = *n_ext;
        add_ext(ext, n_ext, cap, w->ext[i]);
        bool listed = *n_ext > before;
        for (uint32_t k = 0; k < before && !listed; k++) listed = !strcmp(ext[k], w->ext[i]);
        if (listed) d->wants_granted |= 1u << i;
    }
    if (w->has10) {
        VkPhysicalDeviceFeatures2 h2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };   // (1.1 core, as the rest of this file; no 1.0 entry point)
        vkGetPhysicalDeviceFeatures2(d->phys, &h2);
        const VkPhysicalDeviceFeatures have = h2.features;
        const VkBool32 *wb = (const VkBool32 *)&w->f10, *hb = (const VkBool32 *)&have;
        VkBool32 *eb = (VkBool32 *)&f->features;
        for (size_t k = 0; k < sizeof have / sizeof(VkBool32); k++)
            if (wb[k] && hb[k]) eb[k] = VK_TRUE;
    }
    memset(wc, 0, sizeof *wc);
    for (uint32_t i = 0; i < w->n_feat; i++) {
        const unsigned char *bits = w->feat[i].bits;
        uint32_t size = w->feat[i].size;
        VkStructureType st = ((const VkBaseInStructure *)bits)->sType;
        bool core = !w->feat[i].ext[0], on = core;
        for (uint32_t k = 0; k < *n_ext && !on; k++) on = !strcmp(ext[k], w->feat[i].ext);
        VkBaseOutStructure *same = NULL;
        for (VkBaseOutStructure *t = (VkBaseOutStructure *)f->pNext; t && !same; t = t->pNext)
            if (t->sType == st) same = t;
        if (!on || (core && !same)) {
            LOGD("[ext] wanted features (sType %d): %s\n", (int)st, core ? "the core struct is not used at this API version" :
                 "its extension is not enabled");
            continue;
        }
        unsigned char *q = wc->s[i];   // the device's bits for this struct
        ((VkBaseOutStructure *)q)->sType = st;
        VkPhysicalDeviceFeatures2 qf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = q};
        vkGetPhysicalDeviceFeatures2(d->phys, &qf);
        ((VkBaseOutStructure *)q)->pNext = NULL;
        uint32_t got = 0;
        VkBool32 *dst = same ? (VkBool32 *)(void *)same : (VkBool32 *)(void *)q;
        const VkBool32 *wb = (const VkBool32 *)(const void *)bits, *hb = (const VkBool32 *)(void *)q;
        for (uint32_t k = sizeof(VkBaseOutStructure) / sizeof(VkBool32); k < size / sizeof(VkBool32); k++) {
            VkBool32 v = wb[k] && hb[k] ? VK_TRUE : VK_FALSE;
            if (v) got++;
            if (same) { if (v) dst[k] = VK_TRUE; }
            else dst[k] = v;
        }
        if (!same && got) {   // (appended: a struct of the port's sType the chain did not have)
            VkBaseOutStructure *t = (VkBaseOutStructure *)f;
            while (t->pNext) t = t->pNext;
            t->pNext = (VkBaseOutStructure *)q;
        }
        LOGD("[ext] wanted features (sType %d): %u enabled%s\n", (int)st, got, same ? " (in the library's struct)" : "");
    }
}

VkResult gfxhost__vk_create_device(GfxhostVkDev *d) {
    static __thread GfxhostVkCaps caps;   // (4 KB)
    int ok = gfxhost__vk_caps(d->phys, &d->force, d->alloc, d->alloc_ctx, &caps);
    if (ok < 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (!ok) {   // (the pick checked it: only a caller that picked otherwise gets here)
        LOGD("[vk] device not usable, missing %s\n", caps.missing);
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    const GfxhostVkFeat *H = &caps.have;
    d->api_eff = caps.api;
    d->khr13 = caps.api < VK_API_VERSION_1_3, d->khr12 = caps.api < VK_API_VERSION_1_2;
    d->terminate = H->v13.shaderTerminateInvocation, d->maint4 = H->v13.maintenance4;
    d->demote = H->v13.shaderDemoteToHelperInvocation;
    d->creation_feedback = H->creation_feedback, d->format_props3 = H->format_props3;
    d->spirv = caps.spirv;
    snprintf(d->spirv_rule, sizeof d->spirv_rule, "%s", caps.spirv_rule);
    LOGD("[vk] device used at Vulkan 1.%u (its apiVersion %u.%u.%u); SPIR-V 1.%u (%s)\n", VK_API_VERSION_MINOR(caps.api),
         VK_API_VERSION_MAJOR(caps.dev_api), VK_API_VERSION_MINOR(caps.dev_api), VK_API_VERSION_PATCH(caps.dev_api),
         d->spirv % 10u, d->spirv_rule);
    if (caps.optional_missing[0]) LOGD("[vk] optional features absent: %s\n", caps.optional_missing);
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(d->phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = xcalloc(d->alloc, d->alloc_ctx, ne ? ne : 1, sizeof *ep);
    if (!ep) return VK_ERROR_OUT_OF_HOST_MEMORY;
    vkEnumerateDeviceExtensionProperties(d->phys, NULL, &ne, ep);
    const char *ext[64];
    const uint32_t ext_cap = (uint32_t)(sizeof ext / sizeof ext[0]);
    uint32_t n_ext = 0;
    if (d->swapchain && !has_ext(ep, ne, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) d->swapchain = false;  // (a compute-only driver)
    if (d->swapchain) ext[n_ext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    d->display_timing = d->swapchain && d->display_timing && has_ext(ep, ne, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
    if (d->display_timing) ext[n_ext++] = VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
    // HDR output (stage 1, hdr_out.h): the metadata call, optional; a device without it shows HDR with the display's defaults
    d->hdr_metadata = d->swapchain && d->hdr_metadata && has_ext(ep, ne, VK_EXT_HDR_METADATA_EXTENSION_NAME);
    if (d->hdr_metadata) ext[n_ext++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
    d->custom_border = has_ext(ep, ne, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
    if (d->custom_border) ext[n_ext++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    d->divisor = has_ext(ep, ne, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
    if (d->divisor) ext[n_ext++] = VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
    d->host_import = has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);  // guest heap as a GPU buffer (exec.c)
    if (d->no_host_import) d->host_import = false;  // (tests the copies, exec.c gmir_, on any GPU)
    if (d->host_import) ext[n_ext++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    bool fault = has_ext(ep, ne, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);  // device-lost diagnostics (vk_device_fault_report)
    if (fault) ext[n_ext++] = VK_EXT_DEVICE_FAULT_EXTENSION_NAME;
    d->fault_ext = fault;
    bool budget = has_ext(ep, ne, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);  // (real per-heap budgets: vk_log_memory)
    if (budget) ext[n_ext++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    d->budget_ext = budget;
    // pipeline-building features: logged below (issue #92); dynamic vertex input used, the library one only measured
    bool vids_ext = has_ext(ep, ne, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
    bool xfb_ext = has_ext(ep, ne, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);  // (transform feedback: exec.c xfb_*)
#ifdef VK_EXT_graphics_pipeline_library
    bool gpl_ext = has_ext(ep, ne, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME) &&
                   has_ext(ep, ne, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME);
#endif
#ifdef VK_EXT_extended_dynamic_state3
    bool eds3_ext = has_ext(ep, ne, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
#endif
#ifdef VK_KHR_pipeline_binary
    bool pbin_ext = has_ext(ep, ne, VK_KHR_PIPELINE_BINARY_EXTENSION_NAME) && has_ext(ep, ne, VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
#endif
#ifdef __linux__
    // the guest heap as driver memory mapped at HEAP_BASE (exec.c backend_guest_heap_prepare)
    d->dmabuf = has_ext(ep, ne, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
                has_ext(ep, ne, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    if (d->dmabuf) {
        ext[n_ext++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        ext[n_ext++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    }
    // decoded video as DMA-BUFs (textures.c renderer_upload_dmabuf, movie zero-copy), each optional; NXGLUE_DEBUG_FACT=vk_hide
    // takes the extension names too (tests). The modifier extension's dependencies are core at 1.1 (bind_memory2,
    // sampler_ycbcr_conversion, get_physical_device_properties2) and 1.2 (image_format_list, else listed and enabled).
    {
        const char *hide = d->force.hide;
#define VID_EXT(n) (has_ext(ep, ne, n) && !hidden(hide, n))
        bool fl = caps.api >= VK_API_VERSION_1_2 || has_ext(ep, ne, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);
        d->vid_modifier = d->dmabuf && caps.api >= VK_API_VERSION_1_1 && fl && VID_EXT(VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
        d->vid_sem_fd = d->vid_modifier && VID_EXT(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
        d->vid_foreign = d->vid_modifier && VID_EXT(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);
        d->vid_drm = caps.api >= VK_API_VERSION_1_1 && VID_EXT(VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME);
#undef VID_EXT
        if (n_ext + 5 > ext_cap) d->vid_modifier = d->vid_sem_fd = d->vid_foreign = d->vid_drm = false;
        if (d->vid_modifier) {
            ext[n_ext++] = VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;
            if (caps.api < VK_API_VERSION_1_2) ext[n_ext++] = VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME;
        }
        if (d->vid_sem_fd) ext[n_ext++] = VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME;
        if (d->vid_foreign) ext[n_ext++] = VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME;
        if (d->vid_drm) {
            ext[n_ext++] = VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME;
            VkPhysicalDeviceDrmPropertiesEXT dp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 pp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dp};
            vkGetPhysicalDeviceProperties2(d->phys, &pp);
            d->vid_render = dp.hasRender, d->vid_render_major = dp.renderMajor, d->vid_render_minor = dp.renderMinor;
        }
    }
    // ... mapped there by the driver itself (its own DRM file, as every vkMapMemory), not through the dma-buf (issue #92)
    // (older Vulkan headers, e.g. a distro's, lack it: then the dma-buf mapping only)
#ifdef VK_EXT_map_memory_placed
    bool placed_ext = has_ext(ep, ne, VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME) && has_ext(ep, ne, VK_KHR_MAP_MEMORY_2_EXTENSION_NAME);
#endif
#endif
    // NXGLUE_DEBUG_LOG=shader_stats=1: each pipeline's statistics from the driver (registers, spills, cycles: tuning shaders)
    bool pexec_ext = d->shader_stats && has_ext(ep, ne, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
    // (NXGLUE_RT, exec_rt.c) ray queries: the three extensions, asked for only when the setting is on for the run
    bool rt_ext = d->ray_tracing && has_ext(ep, ne, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) &&
                  has_ext(ep, ne, VK_KHR_RAY_QUERY_EXTENSION_NAME) && has_ext(ep, ne, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    d->ray_tracing = false;
    free(ep);

    // features the backend relies on (all present on current desktop drivers)
    // (r48) the table's features come from gfxhost__vk_caps (H); this query reads the other extensions' structs
    const VkPhysicalDeviceVulkan12Features *have12 = &H->v12;
    VkPhysicalDeviceFeatures2 have = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
#if defined(__linux__) && defined(VK_EXT_map_memory_placed)
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT have_placed = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT};
    if (placed_ext) have.pNext = &have_placed;
#endif
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT have_vids = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    if (vids_ext) have_vids.pNext = have.pNext, have.pNext = &have_vids;
    VkPhysicalDeviceTransformFeedbackFeaturesEXT have_xfb = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    if (xfb_ext) have_xfb.pNext = have.pNext, have.pNext = &have_xfb;
#ifdef VK_EXT_graphics_pipeline_library
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT have_gpl = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT};
    if (gpl_ext) have_gpl.pNext = have.pNext, have.pNext = &have_gpl;
#endif
#ifdef VK_EXT_extended_dynamic_state3
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT have_eds3 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    if (eds3_ext) have_eds3.pNext = have.pNext, have.pNext = &have_eds3;
#endif
#ifdef VK_KHR_pipeline_binary
    VkPhysicalDevicePipelineBinaryFeaturesKHR have_pbin = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR};
    VkPhysicalDeviceMaintenance5FeaturesKHR have_m5 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR};
    if (pbin_ext) have_pbin.pNext = &have_m5, have_m5.pNext = have.pNext, have.pNext = &have_pbin;
#endif
    vkGetPhysicalDeviceFeatures2(d->phys, &have);
    bool mesa_family = false;
    {   // what the driver offers for building pipelines (one line, for #92 reports)
        VkPhysicalDeviceDriverProperties drv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 pr = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                          .pNext = caps.api >= VK_API_VERSION_1_2 || caps.listed[S_DRV] ? &drv : NULL};
        char gpl[96] = "no extension", eds3[160] = "no extension";
#ifdef VK_EXT_graphics_pipeline_library
        VkPhysicalDeviceGraphicsPipelineLibraryPropertiesEXT gplp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_PROPERTIES_EXT};
        if (gpl_ext) gplp.pNext = pr.pNext, pr.pNext = &gplp;
#else
        snprintf(gpl, sizeof gpl, "not in this build's headers");
#endif
#ifndef VK_EXT_extended_dynamic_state3
        snprintf(eds3, sizeof eds3, "not in this build's headers");
#endif
#ifdef VK_KHR_pipeline_binary
        VkPhysicalDevicePipelineBinaryPropertiesKHR pbp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_PROPERTIES_KHR};
        if (pbin_ext) pbp.pNext = pr.pNext, pr.pNext = &pbp;
#endif
        vkGetPhysicalDeviceProperties2(d->phys, &pr);
        // (r48) a driver built on Mesa's runtime (its shader front end, spirv_to_nir, takes SPIR-V up to 1.6
        // whatever apiVersion says): a Mesa driver ID or "Mesa" driverInfo, or malisx2 (Mesa-based; reports Arm's
        // driver ID, its driverInfo says malisx2). Only the NXGLUE_DEBUG_FEATURE=spirv_above_api rule reads it.
        mesa_family = gfxhost__dev_is_mesa((uint32_t)drv.driverID, drv.driverInfo) || strstr(drv.driverInfo, "malisx2");
#ifdef VK_EXT_graphics_pipeline_library
        if (gpl_ext)
            snprintf(gpl, sizeof gpl, "%s (fast linking %s, independent interpolation decoration %s)",
                     have_gpl.graphicsPipelineLibrary ? "yes" : "no", gplp.graphicsPipelineLibraryFastLinking ? "yes" : "no",
                     gplp.graphicsPipelineLibraryIndependentInterpolationDecoration ? "yes" : "no");
#endif
#ifdef VK_EXT_extended_dynamic_state3
        if (eds3_ext)
            snprintf(eds3, sizeof eds3, "polygon mode %d, samples %d, alpha to coverage %d, blend enable %d, "
                     "blend equation %d, write mask %d", have_eds3.extendedDynamicState3PolygonMode,
                     have_eds3.extendedDynamicState3RasterizationSamples, have_eds3.extendedDynamicState3AlphaToCoverageEnable,
                     have_eds3.extendedDynamicState3ColorBlendEnable, have_eds3.extendedDynamicState3ColorBlendEquation,
                     have_eds3.extendedDynamicState3ColorWriteMask);
#endif
        LOGD("[vk] driver %s %s; graphics pipeline library: %s; vertex input dynamic state: %s; extended dynamic state 3: %s\n",
             drv.driverName, drv.driverInfo, gpl, vids_ext ? (have_vids.vertexInputDynamicState ? "yes" : "no") : "no extension",
             eds3);
#ifdef VK_KHR_pipeline_binary
        // our own pipeline binaries (pb_make, #509): by default on AMD's drivers only, whose own cache kept nothing
        // between launches; NXGLUE_DEBUG_FEATURE=pipeline_binary=0 / =1 turns them off / on
        const char *e = d->pipeline_binary;
        bool amd = d->info && d->info->pipeline_binary_default;
        bool can = pbin_ext && have_pbin.pipelineBinaries && have_m5.maintenance5;
        d->pb_on = can && (e && *e ? atoi(e) != 0 : amd);
        if (pbin_ext)
            LOGD("[vk] pipeline binaries: feature %s, internal cache %d (control %d, prefers it %d, precompiled %d), "
                 "compressed %d -> %s\n", have_pbin.pipelineBinaries ? "yes" : "no", pbp.pipelineBinaryInternalCache,
                 pbp.pipelineBinaryInternalCacheControl, pbp.pipelineBinaryPrefersInternalCache,
                 pbp.pipelineBinaryPrecompiledInternalCache, pbp.pipelineBinaryCompressedData,
                 d->pb_on ? "stored by us (cache/vk_binaries)" : !can ? "pipeline cache (not supported)" :
                 e && *e ? "pipeline cache (NXGLUE_DEBUG_FEATURE=pipeline_binary=0)" : "pipeline cache (not an AMD driver)");
        else if (e && atoi(e)) LOGD("[vk] pipeline binaries: no VK_KHR_pipeline_binary; pipeline cache\n");
        if (d->pb_on) {
            ext[n_ext++] = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
            ext[n_ext++] = VK_KHR_PIPELINE_BINARY_EXTENSION_NAME;
        }
#endif
    }
    {   // dynamic vertex input (exec.c): fewer pipelines; NXGLUE_DEBUG_FEATURE=dyn_vertex=0 keeps the layout in each pipeline
        const char *e = d->dyn_vertex;
        bool off = e && *e && !atoi(e);
        // Intel's frozen Windows driver for its older integrated GPUs (UHD 630, Ice Lake...: Vulkan 1.3.215 and older)
        // draws nothing with it - a black picture (#8, #357); NXGLUE_DEBUG_FEATURE=dyn_vertex=1 still turns it on there
        bool intel_legacy = d->info && d->info->dyn_vertex_off;
        if (intel_legacy && !(e && *e)) off = true;
        d->vids = vids_ext && have_vids.vertexInputDynamicState && !off;
        if (d->vids) ext[n_ext++] = VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME;
        else LOGD("[vk] vertex input: in each pipeline (%s)\n",
                  intel_legacy && !(e && *e) ? "Intel's older Windows driver: drew nothing with it" :
                  off ? "NXGLUE_DEBUG_FEATURE=dyn_vertex=0" :
                  !vids_ext ? "no VK_EXT_vertex_input_dynamic_state" : "vertexInputDynamicState not supported");
    }
#ifdef VK_EXT_graphics_pipeline_library
    {   // NXGLUE_DEBUG_TEST=gpl_probe=1: library builds timed after shader preparation (exec.c gpl_probe); nothing else uses it
        if (d->gpl_probe) {
            d->gpl_probe_on = gpl_ext && have_gpl.graphicsPipelineLibrary;
            if (d->gpl_probe_on) {
                ext[n_ext++] = VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME;
                ext[n_ext++] = VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME;
            } else LOGD("[gpl] probe: the driver has no graphics pipeline library; skipped\n");
        }
    }
#else
    if (d->gpl_probe) LOGD("[gpl] probe: this build's Vulkan headers have no graphics pipeline library; skipped\n");
#endif
#if defined(__linux__) && defined(VK_EXT_map_memory_placed)
    d->map_placed = placed_ext && have_placed.memoryMapPlaced;
    d->unmap_reserve = d->map_placed && have_placed.memoryUnmapReserve;
    if (d->map_placed) {
        ext[n_ext++] = VK_KHR_MAP_MEMORY_2_EXTENSION_NAME;
        ext[n_ext++] = VK_EXT_MAP_MEMORY_PLACED_EXTENSION_NAME;
    }
#endif
    bool probe = false;
    d->lazy_heap_on = d->lazy_heap ? d->lazy_heap(d->lazy_ctx, d, &probe) : false;
    // transform feedback (exec.c xfb_*: the game's Begin / EndTransformFeedback captures): where the driver has it
    // (RADV, Turnip, Arm's driver; not PanVK). Off: those captures are not made (exec.c xfb_log_missing).
    d->xfb = xfb_ext && have_xfb.transformFeedback;
    if (d->xfb) {
        VkPhysicalDeviceTransformFeedbackPropertiesEXT xp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &xp};
        vkGetPhysicalDeviceProperties2(d->phys, &p2);
        d->xfb_buffers = xp.maxTransformFeedbackBuffers < 4 ? xp.maxTransformFeedbackBuffers : 4;
        if (!d->xfb_buffers) d->xfb = false;
        else ext[n_ext++] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
        if (d->log) {
            char line[200];
            snprintf(line, sizeof line, "[vk] transform feedback: %s (%u buffers, stride up to %u bytes)\n", d->xfb ? "on" : "off",
                     xp.maxTransformFeedbackBuffers, xp.maxTransformFeedbackBufferDataStride);
            d->log(d->log_ctx, line);
        }
    }
    d->heap_probe = !d->lazy_heap_on && probe && d->host_import && have12->bufferDeviceAddress;
    d->bda = (d->lazy_heap_on || d->heap_probe) && have12->bufferDeviceAddress;
    // pool lookups (GFXHOST_POOL_TEXTURES=1, translate.c maxwell_pool_textures): the pool set's descriptor arrays,
    // indexed per lane (exec.c pool.c). Two ways to keep the set (pool.c): plain - only runtimeDescriptorArray and
    // non-uniform indexing, a set is written only while no command buffer, open or submitted, uses it - or
    // update-after-bind (partially bound, update unused while pending as well). Plain is the default wherever the
    // device's plain per-stage limits hold a pool set, because enabling any of the three binding features costs every
    // submission on RADV before 26 (radv_device.c use_global_bo_list: every buffer object of the device goes into
    // each submission's list) even when nothing draws through the set. NXGLUE_DEBUG_FEATURE=pool_uab=1 / =0 picks one.
    // Bifrost (PanVK v7, Arm's G52) lacks update-after-bind.
    {
        bool base = have12->runtimeDescriptorArray && have12->shaderSampledImageArrayNonUniformIndexing;
        bool uab = base && have12->descriptorBindingPartiallyBound && have12->descriptorBindingSampledImageUpdateAfterBind &&
                   have12->descriptorBindingUpdateUnusedWhilePending;
        VkPhysicalDeviceProperties pp;
        vkGetPhysicalDeviceProperties(d->phys, &pp);
        // (a 4096-entry pool: GFXHOST_POOL_PLAIN_IMAGES views of each entry, two sampler arrays, the meta buffer)
        const uint32_t ent = 4352, nimg = GFXHOST_POOL_PLAIN_IMAGES;
        const VkPhysicalDeviceLimits *l = &pp.limits;
        bool plain_fits = l->maxPerStageDescriptorSampledImages >= ent * nimg && l->maxDescriptorSetSampledImages >= ent * nimg &&
                          l->maxPerStageDescriptorSamplers >= ent * 2 && l->maxDescriptorSetSamplers >= ent * 2 &&
                          l->maxPerStageResources >= ent * (nimg + 2) + 1;
        bool want_uab = d->pool_uab_req >= 0 ? d->pool_uab_req != 0 : !plain_fits;
        if (want_uab && !uab && d->pool_uab_req < 0) want_uab = false;  // (auto, no update-after-bind: plain, capped by the limits)
        d->pool_on = d->pool_textures && base && (!want_uab || uab);
        d->pool_uab = d->pool_on && want_uab;
        if (d->pool_textures && !d->pool_on && d->log) {
            char line[400];
            snprintf(line, sizeof line, "[vk] pool textures: the device lacks%s%s%s%s%s: pool lookups off\n",
                     have12->runtimeDescriptorArray ? "" : " runtimeDescriptorArray",
                     have12->shaderSampledImageArrayNonUniformIndexing ? "" : " shaderSampledImageArrayNonUniformIndexing",
                     !want_uab || have12->descriptorBindingPartiallyBound ? "" : " descriptorBindingPartiallyBound",
                     !want_uab || have12->descriptorBindingSampledImageUpdateAfterBind ? "" : " descriptorBindingSampledImageUpdateAfterBind",
                     !want_uab || have12->descriptorBindingUpdateUnusedWhilePending ? "" : " descriptorBindingUpdateUnusedWhilePending");
            d->log(d->log_ctx, line);
        }
    }
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT div = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT,
        .vertexAttributeInstanceRateDivisor = VK_TRUE, .vertexAttributeInstanceRateZeroDivisor = VK_FALSE};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT cbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, .customBorderColors = VK_TRUE,
        .customBorderColorWithoutFormat = VK_TRUE, .pNext = d->divisor ? &div : NULL};
    // (r48) what the library enables from the feature table: the REQUIRED rows, the OPTIONAL ones the device has
    // (as supported: Turnip on an Adreno 643 has no 8-bit storage, and asking for a missing feature fails the whole
    // device; the translated shaders don't use it), the pool set's as decided above; gfxhost__vk_caps' table says
    // where each comes from (core struct, promoted struct or extension)
    GfxhostVkFeat want = {0};
    want.v12.timelineSemaphore = want.v11.storageBuffer16BitAccess = VK_TRUE;
    want.v13.dynamicRendering = want.v13.synchronization2 = want.eds = want.eds2 = VK_TRUE;
    want.v13.shaderTerminateInvocation = H->v13.shaderTerminateInvocation;
    want.v13.maintenance4 = H->v13.maintenance4;
    want.v13.shaderDemoteToHelperInvocation = H->v13.shaderDemoteToHelperInvocation;
    // (NXGLUE_DEBUG_FEATURE=gpl: a pipeline is first asked of the cache alone, FAIL_ON_PIPELINE_COMPILE_REQUIRED; only with the library extension on)
    want.v13.pipelineCreationCacheControl = d->gpl_probe_on && H->v13.pipelineCreationCacheControl;
    d->cache_control = want.v13.pipelineCreationCacheControl;
    want.v12.shaderInt8 = H->v12.shaderInt8, want.v12.samplerMirrorClampToEdge = H->v12.samplerMirrorClampToEdge;
    want.v12.uniformAndStorageBuffer8BitAccess = H->v12.uniformAndStorageBuffer8BitAccess;
    want.v12.storageBuffer8BitAccess = H->v12.storageBuffer8BitAccess, want.v12.scalarBlockLayout = H->v12.scalarBlockLayout;
    want.v12.bufferDeviceAddress = d->bda;
    // (CONTRACTS §1.38, the temporal upscaler, asked for only when it is on for the run) its shaders' 16-bit types
    // and storage formats; the default device is unchanged
    if (d->temporal) d->temporal = H->v12.shaderFloat16 && have.features.shaderInt16 && have.features.shaderStorageImageExtendedFormats;
    if (d->f16_easu) d->f16_easu = H->v12.shaderFloat16;   // (NXGLUE_DEBUG_FEATURE=easu_fp16: the input upscale's half-precision EASU)
    want.v12.shaderFloat16 = d->temporal || d->f16_easu;
    want.v12.shaderSubgroupExtendedTypes = d->temporal && H->v12.shaderSubgroupExtendedTypes;   // (FSR 3.1: quad operations on fp16 values)
    want.v12.runtimeDescriptorArray = want.v12.shaderSampledImageArrayNonUniformIndexing = d->pool_on;
    want.v12.descriptorBindingPartiallyBound = want.v12.descriptorBindingSampledImageUpdateAfterBind = d->pool_uab;
    want.v12.descriptorBindingUpdateUnusedWhilePending = d->pool_uab;
    want.creation_feedback = H->creation_feedback, want.format_props3 = H->format_props3;
    want.spirv_1_4 = H->spirv_1_4 && d->spirv == 14;
    VkPhysicalDeviceFaultFeaturesEXT ff = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT, .deviceFault = VK_TRUE,
                                           .pNext = d->custom_border ? (void *)&cbc : d->divisor ? (void *)&div : NULL};
    VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = fault ? (void *)&ff : ff.pNext};
#if defined(__linux__) && defined(VK_EXT_map_memory_placed)
    VkPhysicalDeviceMapMemoryPlacedFeaturesEXT placed = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAP_MEMORY_PLACED_FEATURES_EXT,
                                                         .memoryMapPlaced = VK_TRUE, .memoryUnmapReserve = d->unmap_reserve,
                                                         .pNext = f.pNext};
    if (d->map_placed) f.pNext = &placed;
#endif
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT en_vids = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT, .vertexInputDynamicState = VK_TRUE};
    if (d->vids) en_vids.pNext = f.pNext, f.pNext = &en_vids;
    VkPhysicalDeviceTransformFeedbackFeaturesEXT en_xfb = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
                                                           .transformFeedback = VK_TRUE};
    if (d->xfb) en_xfb.pNext = f.pNext, f.pNext = &en_xfb;
#ifdef VK_KHR_pipeline_binary
    VkPhysicalDeviceMaintenance5FeaturesKHR en_m5 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
                                                     .maintenance5 = VK_TRUE};
    VkPhysicalDevicePipelineBinaryFeaturesKHR en_pbin = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR,
                                                         .pipelineBinaries = VK_TRUE, .pNext = &en_m5};
    if (d->pb_on) en_m5.pNext = f.pNext, f.pNext = &en_pbin;
#endif
#ifdef VK_EXT_graphics_pipeline_library
    VkPhysicalDeviceGraphicsPipelineLibraryFeaturesEXT en_gpl = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT, .graphicsPipelineLibrary = VK_TRUE};
    if (d->gpl_probe_on) en_gpl.pNext = f.pNext, f.pNext = &en_gpl;
#endif
    VkPhysicalDeviceFeatures *b = &f.features, *h = &have.features;
    b->independentBlend = h->independentBlend;
    b->dualSrcBlend = h->dualSrcBlend;
    b->fillModeNonSolid = h->fillModeNonSolid;
    b->samplerAnisotropy = h->samplerAnisotropy;
    b->textureCompressionBC = h->textureCompressionBC;
    b->shaderInt64 = h->shaderInt64;
    b->depthBiasClamp = h->depthBiasClamp;
    b->depthClamp = h->depthClamp;
    b->largePoints = h->largePoints;
    b->wideLines = h->wideLines;
    b->imageCubeArray = h->imageCubeArray;
    b->sampleRateShading = h->sampleRateShading;
    b->fragmentStoresAndAtomics = h->fragmentStoresAndAtomics;
    b->vertexPipelineStoresAndAtomics = h->vertexPipelineStoresAndAtomics;
    b->shaderStorageImageWriteWithoutFormat = h->shaderStorageImageWriteWithoutFormat;  // (SUST.B: exec.c)
    b->robustBufferAccess = h->robustBufferAccess;  // guest shaders index cbufs freely: keep OOB reads harmless
    if (d->temporal) b->shaderInt16 = b->shaderStorageImageExtendedFormats = VK_TRUE;   // (§1.38: d->temporal above)
    d->ssbo_chunks = h->fragmentStoresAndAtomics && h->vertexPipelineStoresAndAtomics && h->robustBufferAccess;
    d->vtx_stores = h->vertexPipelineStoresAndAtomics, d->frag_stores = h->fragmentStoresAndAtomics;  // (BeCaps)
    d->clip_distance = h->shaderClipDistance;
    b->shaderClipDistance = h->shaderClipDistance;
    b->drawIndirectFirstInstance = h->drawIndirectFirstInstance;  // (indirect draws on the GPU: exec.c ind_draw)
    if (!h->shaderInt64) LOGD("[vk] warning: no shaderInt64 (64-bit address math in shaders)\n");
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR en_pexec = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, .pipelineExecutableInfo = VK_TRUE};
    if (pexec_ext) {
        en_pexec.pNext = f.pNext, f.pNext = &en_pexec;
        ext[n_ext++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
        d->shader_stats_on = true;
        LOGD("[vk] shader statistics on (NXGLUE_DEBUG_LOG=shader_stats): one [stats] line per pipeline stage, pipelines not cached\n");
    }
    VkPhysicalDeviceAccelerationStructureFeaturesKHR en_as = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
    VkPhysicalDeviceRayQueryFeaturesKHR en_rq = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    if (rt_ext) {   // (NXGLUE_RT) the features too, else nothing of it is enabled
        en_as.pNext = &en_rq;
        VkPhysicalDeviceFeatures2 q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &en_as};
        vkGetPhysicalDeviceFeatures2(d->phys, &q);
        bool ok = en_as.accelerationStructure && en_rq.rayQuery && have12->bufferDeviceAddress && h->vertexPipelineStoresAndAtomics;
        if (ok) {
            en_as = (VkPhysicalDeviceAccelerationStructureFeaturesKHR){.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
                                                                       .accelerationStructure = VK_TRUE};
            en_rq = (VkPhysicalDeviceRayQueryFeaturesKHR){.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, .rayQuery = VK_TRUE};
            en_as.pNext = &en_rq, en_rq.pNext = f.pNext, f.pNext = &en_as;
            ext[n_ext++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
            ext[n_ext++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
            ext[n_ext++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
            want.v12.bufferDeviceAddress = VK_TRUE;
            d->ray_tracing = true;
        }
        LOGD("[vk] ray tracing (NXGLUE_RT): %s\n", ok ? "ray queries on" : "the device lacks accelerationStructure, rayQuery, "
             "bufferDeviceAddress or vertexPipelineStoresAndAtomics: off");
    }
    // (sparse layout) sparse buffers over the guest regions, asked for by a B2 create only: the
    // two features, buffer device addresses (shaders reach a window by its address) and a queue that binds, the main
    // one when its family has VK_QUEUE_SPARSE_BINDING_BIT (lavapipe, Turnip, RADV), else the first family that has it
    // (PanVK 26.2: a separate family)
    d->sparse_qfam = d->qfam, d->sparse_queue = VK_NULL_HANDLE, d->sparse_strict = false;
    if (d->sparse) {
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &nq, NULL);
        VkQueueFamilyProperties *qp = xcalloc(d->alloc, d->alloc_ctx, nq ? nq : 1, sizeof *qp);
        if (!qp) return VK_ERROR_OUT_OF_HOST_MEMORY;
        vkGetPhysicalDeviceQueueFamilyProperties(d->phys, &nq, qp);
        uint32_t sq = d->qfam < nq && (qp[d->qfam].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) ? d->qfam : UINT32_MAX;
        for (uint32_t i = 0; i < nq && sq == UINT32_MAX; i++)
            if (qp[i].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) sq = i;
        free(qp);
        d->sparse = sq != UINT32_MAX && have.features.sparseBinding && have.features.sparseResidencyBuffer &&
                    have12->bufferDeviceAddress;
        if (d->sparse) d->sparse_qfam = sq, d->sparse_strict = d->props && d->props->sparseProperties.residencyNonResidentStrict;
        LOGD("[vk] sparse guest layout: %s\n", !d->sparse ? "not available (sparseBinding, sparseResidencyBuffer, "
             "bufferDeviceAddress and a sparse-binding queue needed)" : sq == d->qfam ? "binds on the main queue" :
             "binds on a separate queue family");
    }
    b->sparseBinding = b->sparseResidencyBuffer = d->sparse;
    if (d->sparse) want.v12.bufferDeviceAddress = VK_TRUE;
    static __thread FeatChain fc;
    void *fhead = feat_chain(&fc, &want, d->api_eff, ext, &n_ext, ext_cap);
    {   // (append the table's chain after the structs above)
        VkBaseOutStructure *t = (VkBaseOutStructure *)&f;
        while (t->pNext) t = t->pNext;
        t->pNext = fhead;
    }
    static __thread WantChain wc;   // (HOST_ABI 38: an outside renderer's wants, after the library's own)
    want_chain(d, &wc, &f, ext, &n_ext, ext_cap);
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi[2] = {{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = d->qfam,
                                      .queueCount = 1, .pQueuePriorities = &prio},
                                     {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = d->sparse_qfam,
                                      .queueCount = 1, .pQueuePriorities = &prio}};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f,
                             .queueCreateInfoCount = d->sparse && d->sparse_qfam != d->qfam ? 2u : 1u,
                             .pQueueCreateInfos = qi, .enabledExtensionCount = n_ext, .ppEnabledExtensionNames = ext};
    {   // (r48) the extensions asked for, logged so a refusal or a missing entry point can be named
        char el[2048];
        size_t l = 0;
        el[0] = 0;
        for (uint32_t i = 0; i < n_ext && l + 1 < sizeof el; i++)
            l += (size_t)snprintf(el + l, sizeof el - l, "%s%s", i ? " " : "", ext[i]);
        LOGD("[vk] device extensions (%u%s): %s\n", n_ext, n_ext >= ext_cap ? ", list full" : "", el);
    }
    VkResult r = vkCreateDevice(d->phys, &di, NULL, &d->dev);
    if (r != VK_SUCCESS) {
        LOGD("[vk] vkCreateDevice: %d (used at Vulkan 1.%u)\n", (int)r, VK_API_VERSION_MINOR(d->api_eff));
        d->dev = VK_NULL_HANDLE;
        return r;
    }
    for (size_t i = 0; i < sizeof g_fns / sizeof g_fns[0]; i++) {   // (r24) the 1.3 entry points
        const char *name = (g_fns[i].v12 ? d->khr12 : d->khr13) ? g_fns[i].ext : g_fns[i].core;
        PFN_vkVoidFunction fp = vkGetDeviceProcAddr(d->dev, name);
        // (r48) buffer addresses are enabled only when used (bda): without them the KHR entry point may be absent
        if (!fp && g_fns[i].off == offsetof(GfxhostVkFn, GetBufferDeviceAddress) && !d->bda && !d->sparse) continue;
        if (!fp) {
            LOGD("[vk] the device has no %s\n", name);
            vkDestroyDevice(d->dev, NULL);
            d->dev = VK_NULL_HANDLE;
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
        memcpy((char *)&d->fn + g_fns[i].off, &fp, sizeof fp);
    }
    vkGetDeviceQueue(d->dev, d->qfam, 0, &d->queue);
    spirv_above_api(d, mesa_family);
    if (d->sparse) {
        if (d->sparse_qfam == d->qfam) d->sparse_queue = d->queue;
        else vkGetDeviceQueue(d->dev, d->sparse_qfam, 0, &d->sparse_queue);
    }
    if (d->xfb) {
        d->xfb_bind = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(d->dev, "vkCmdBindTransformFeedbackBuffersEXT");
        d->xfb_begin = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(d->dev, "vkCmdBeginTransformFeedbackEXT");
        d->xfb_end = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(d->dev, "vkCmdEndTransformFeedbackEXT");
        if (!d->xfb_bind || !d->xfb_begin || !d->xfb_end) d->xfb = false;
    }
    if (d->vids) {
        d->set_vertex_input = (PFN_vkCmdSetVertexInputEXT)vkGetDeviceProcAddr(d->dev, "vkCmdSetVertexInputEXT");
        if (!d->set_vertex_input) d->vids = false;
        LOGD("[vk] vertex input: %s\n", d->vids ? "dynamic (VK_EXT_vertex_input_dynamic_state)" :
             "in each pipeline (vkCmdSetVertexInputEXT missing)");
    }
    return VK_SUCCESS;
}

// The one start-up failure message, a single line (a port's fatal box shows the last FATAL line): what is missing by
// name, per device, with its driver. No Vulkan version wording: the check is by extension and feature.
void gfxhost__vk_instance_message(int vkresult, char *out, size_t n) {
    const char *nm = vkresult == VK_ERROR_INCOMPATIBLE_DRIVER ? "VK_ERROR_INCOMPATIBLE_DRIVER" :
                     vkresult == VK_ERROR_INITIALIZATION_FAILED ? "VK_ERROR_INITIALIZATION_FAILED" :
                     vkresult == VK_ERROR_EXTENSION_NOT_PRESENT ? "VK_ERROR_EXTENSION_NOT_PRESENT" :
                     vkresult == VK_ERROR_LAYER_NOT_PRESENT ? "VK_ERROR_LAYER_NOT_PRESENT" : "error";
    if (vkresult == VK_ERROR_INCOMPATIBLE_DRIVER || vkresult == VK_ERROR_INITIALIZATION_FAILED)
        snprintf(out, n, "no Vulkan driver found: vkCreateInstance returned %s (%d); the Vulkan loader found no installed GPU driver "
                 "that works", nm, vkresult);
    else if (vkresult == VK_ERROR_EXTENSION_NOT_PRESENT)
        snprintf(out, n, "vkCreateInstance failed: an instance extension the library needs is not offered by the Vulkan loader "
                 "(%s, %d)", nm, vkresult);
    else snprintf(out, n, "vkCreateInstance failed: %s (%d)", nm, vkresult);
}

void gfxhost__vk_pick_message(int pick, const GfxhostVkPick *pk, char *out, size_t n) {
    switch (pick) {
    case GFXHOST__VK_PICK_NO_DEVICE:
        snprintf(out, n, "no Vulkan device: the Vulkan loader lists no GPU (no Vulkan-capable GPU driver is installed, or the "
                 "installed one does not support this GPU)");
        break;
    case GFXHOST__VK_PICK_NO_CAPS:
        snprintf(out, n, "no usable Vulkan device: %s", pk->why);
        break;
    case GFXHOST__VK_PICK_NO_QUEUE: snprintf(out, n, "no Vulkan device has a graphics + compute (+ present) queue"); break;
    case GFXHOST__VK_PICK_NO_MEMORY: snprintf(out, n, "out of memory picking a Vulkan device"); break;
    default: snprintf(out, n, "Vulkan device pick failed (%d)", pick);
    }
}

// (exec_rt.c caps, no device made) the physical device lists the three extensions and the features ray queries need
bool gfxhost__vk_rt_listed(VkPhysicalDevice phys) {
    uint32_t ne = 0;
    if (vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, NULL) != VK_SUCCESS || !ne) return false;
    VkExtensionProperties *ep = calloc(ne, sizeof *ep);
    if (!ep) return false;
    bool ok = vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, ep) == VK_SUCCESS &&
              has_ext(ep, ne, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) && has_ext(ep, ne, VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
              has_ext(ep, ne, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    free(ep);
    if (!ok) return false;
    VkPhysicalDeviceRayQueryFeaturesKHR rq = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &rq};
    VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &as};
    VkPhysicalDeviceFeatures2 q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v12};
    vkGetPhysicalDeviceFeatures2(phys, &q);
    return as.accelerationStructure && rq.rayQuery && v12.bufferDeviceAddress && q.features.vertexPipelineStoresAndAtomics;
}

void gfxhost__vk_rt_ids(VkPhysicalDevice phys, uint32_t ids[3]) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(phys, &p);
    ids[0] = p.vendorID, ids[1] = p.deviceID, ids[2] = p.driverVersion;
}
