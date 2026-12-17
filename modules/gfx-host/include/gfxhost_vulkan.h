// gfx-host: the Vulkan-specific part of the target API (CONTRACTS §1.13).
// SPDX-License-Identifier: MIT
//
// DRAFT, like gfxhost_next.h. The core header is backend-neutral (Option C): it names no
// Vulkan type and compiles without <vulkan/vulkan.h>. Everything a port needs that is Vulkan by nature lives here:
//  - GfxhostVkConfig, the instance / loader / surface handshake, linked from GfxhostConfig.vk;
//  - the runtime calls that take or return Vulkan handles (gfxhost_vk_*);
//  - the Vulkan view of the present target (gfxhost_vk_present_target), for port drawing in present_record.
// Vulkan is the only backend. The split exists so a second backend could be added later with
// its own header and its own config pointer appended to GfxhostConfig, without changing a core struct.
//
// The ABI rules of gfxhost_next.h apply here too (size first, fields only appended, fixed-width types; Vulkan
// handles are allowed in this header's structs only). The layout is pinned with the core's (tests/abi/layout_*.h).
#pragma once
#include <vulkan/vulkan.h>
#include "gfxhost_next.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- config: GfxhostConfig.vk (optional; NULL = all defaults). Copied by gfxhost_create like the rest of the config.
typedef struct GfxhostVkConfig {
    uint32_t size;                       // sizeof(GfxhostVkConfig)
    uint32_t instance_extension_count;
    const char *const *instance_extensions;  // the port's surface needs them; copied
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;   // optional loader (Android); NULL = the system's
    // Optional: a VkInstance the port made (with gfxhost_vk_instance_extensions() enabled) and a surface on it. With
    // a surface, create picks a device that can present to it, or fails with GFXHOST_E_NO_PRESENT (hybrid laptops);
    // without one, create picks headless and a later gfxhost_vk_surface_set may return GFXHOST_E_NO_PRESENT.
    VkInstance instance;
    VkSurfaceKHR surface;
} GfxhostVkConfig;

// The instance extensions the library needs, for ports that create the VkInstance themselves. Callable before
// create; returns the count and fills up to max names (static strings). Never fails. On Apple the list has
// VK_KHR_portability_enumeration: MoltenVK is a portability driver, so a port-made instance there must also set
// VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR in VkInstanceCreateInfo.flags, or no device is listed (the
// library's own instance does both). The device-side VK_KHR_portability_subset is the library's business.
GFXHOST_API uint32_t gfxhost_vk_instance_extensions(const char **out, uint32_t max);

// ---- runtime calls after create
GFXHOST_API VkInstance gfxhost_vk_instance(GfxhostInstance *inst);
// NULL: detach (Android pause, a closed window). GFXHOST_E_NO_PRESENT: the device picked at create can't present to
// it (destroy, create with GfxhostVkConfig.surface). The port always owns its surfaces; the library never destroys
// one. Release point (CONTRACTS §1.4 r10): when this call returns, the library has destroyed every swapchain it
// made on the previous surface and will never use that surface again, so the port may vkDestroySurfaceKHR it
// right away (Android: inside surfaceDestroyed). To get there the call waits for the frames in flight on the old
// swapchain (at most frames_in_flight), never for the whole GPU. The surface passed at create
// (GfxhostVkConfig.surface) is released the same way by the first surface_set, or by gfxhost_destroy. Lane P only.
GFXHOST_API GfxhostResult gfxhost_vk_surface_set(GfxhostInstance *inst, VkSurfaceKHR surface, uint32_t w, uint32_t h);

typedef struct GfxhostVkHandles {          // for port code with its own Vulkan renderer (menus)
    uint32_t size;
    uint32_t api_version;                // the device's own apiVersion (VkPhysicalDeviceProperties)
    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice device;
    VkQueue queue;
    uint32_t queue_family;
    uint32_t present_format;             // VkFormat; see GfxhostPresentTarget.format_generation
    // ---- HOST_ABI 8 (CONTRACTS r24, §1.15): how the library uses the device. Read them only when
    // GFXHOST_HAS(out, GfxhostVkHandles, vk_flags) (a library before HOST_ABI 8 writes a shorter struct: then 1.3).
    // effective_api_version: VK_API_VERSION_1_3, or VK_API_VERSION_1_2 when the 1.3 functionality the library uses
    // (dynamic rendering, synchronization2, ...) comes from extensions; then GFXHOST_VK_KHR_ENTRY_POINTS is set and
    // port code recording into the library's command buffers (present_record, a stage-A overlay) must call the
    // extension names (vkCmdBeginRenderingKHR, vkCmdPipelineBarrier2KHR, ...): the core names may be NULL. For Dear
    // ImGui: ImGui_ImplVulkan_InitInfo.ApiVersion = effective_api_version.
    // HOST_ABI 19 (CONTRACTS r48): no version floor, effective_api_version may also be VK_API_VERSION_1_1; then
    // GFXHOST_VK_KHR12_ENTRY_POINTS is set too and the 1.2 commands are the KHR names (vkWaitSemaphoresKHR, ...).
    uint32_t effective_api_version;
    uint32_t vk_flags;                   // GFXHOST_VK_*
    // ---- HOST_ABI 19 (CONTRACTS r48). Read them only when GFXHOST_HAS(out, GfxhostVkHandles, vk_features).
    // spirv_version: the SPIR-V version the library's shaders are made for, as the module header's word
    // (0x00010300 = 1.3 .. 0x00010600 = 1.6): what a port's own shaders may use at most on this device.
    uint32_t spirv_version;
    uint32_t vk_features;                // GFXHOST_VK_FEAT_*: the optional features the library enabled
} GfxhostVkHandles;
#define GFXHOST_VK_KHR_ENTRY_POINTS   0x1u   // GfxhostVkHandles.vk_flags: the 1.3 commands by their KHR / EXT names
#define GFXHOST_VK_KHR12_ENTRY_POINTS 0x2u   // (HOST_ABI 19) the 1.2 commands by their KHR names (used at 1.1)
#define GFXHOST_VK_FEAT_TERMINATE     0x1u   // shaderTerminateInvocation
#define GFXHOST_VK_FEAT_DEMOTE        0x2u   // shaderDemoteToHelperInvocation
#define GFXHOST_VK_FEAT_MAINTENANCE4  0x4u   // maintenance4
// OK; E_INVALID: C1 (out->size below the version-1 size, the struct up to present_format). The library writes the
// fields that fit out->size (a port built before HOST_ABI 8 gets what it had) and sets out->size to what it wrote.
GFXHOST_API GfxhostResult gfxhost_vk_handles(GfxhostInstance *inst, GfxhostVkHandles *out);

// ---- the present target's Vulkan view (inside GfxhostHost.present_record)
typedef struct GfxhostVkPresentTarget {
    uint32_t size;
    uint32_t format;                     // VkFormat of image (changes on swapchain recreation: format_generation)
    VkCommandBuffer cb;                  // recording, outside any render pass
    VkImage image;
    VkImageView view;                    // the final image, layout COLOR_ATTACHMENT_OPTIMAL
} GfxhostVkPresentTarget;
// Fills *out from t, the target present_record was handed. OK; E_INVALID: t or out NULL, out->size too small,
// t->size too small, t->backend is not GFXHOST_BACKEND_VULKAN, or t->native NULL. The handles are valid only during
// that present_record call. Lanes P and R (it reads t only; outside present_record no valid t exists).
GFXHOST_API GfxhostResult gfxhost_vk_present_target(GfxhostInstance *inst, const GfxhostPresentTarget *t,
                                              GfxhostVkPresentTarget *out);

#ifdef __cplusplus
}
#endif
