// SPDX-License-Identifier: MIT
// The start-up failure text: a fake Vulkan device missing two extensions and one feature (and one with no GPU at all)
// goes through gfxhost__vk_pick_device; the message must name each missing extension / feature, the device, its
// driver name and version, and carry no Vulkan version wording and no "install a driver" advice. No GPU, no loader:
// the Vulkan entry points vk_setup.c calls are stubs here.
#define VK_NO_PROTOTYPES
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "../../src/device/device.h"

static int fails;
static void chk_(const char *what, int ok) { if (!ok) { printf("FAIL %s\n", what); fails++; } }
#define chk(w, c) chk_((w), (c) != 0)

static int n_devices = 1;   // the fake loader's GPU count
// a Vulkan 1.2 device (the extension path) listing every extension the library needs except the two named here
static const char *k_exts[] = {"VK_KHR_swapchain", "VK_KHR_timeline_semaphore", "VK_KHR_buffer_device_address", "VK_KHR_16bit_storage",
    "VK_KHR_depth_stencil_resolve", "VK_KHR_create_renderpass2", "VK_EXT_extended_dynamic_state", "VK_EXT_extended_dynamic_state2",
    "VK_KHR_driver_properties", "VK_KHR_dynamic_rendering_NOT", "VK_KHR_synchronization2_NOT"};

bool gfxhost__dev_is_mesa(uint32_t id, const char *info) { (void)id; (void)info; return false; }
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t *v) { *v = VK_API_VERSION_1_3; return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance i, uint32_t *n, VkPhysicalDevice *d) {
    (void)i;
    if (d) for (int k = 0; k < n_devices && k < (int)*n; k++) d[k] = (VkPhysicalDevice)(uintptr_t)(k + 1);
    *n = (uint32_t)n_devices;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice p, VkPhysicalDeviceProperties *o) {
    (void)p;
    memset(o, 0, sizeof *o);
    o->apiVersion = VK_API_VERSION_1_2, o->driverVersion = 0x1234567, o->vendorID = 0x10de, o->deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    snprintf(o->deviceName, sizeof o->deviceName, "Fake GPU 9000");
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2 *o) {
    (void)p;
    for (VkBaseOutStructure *b = (VkBaseOutStructure *)o->pNext; b; b = b->pNext)
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) {
            VkPhysicalDeviceDriverProperties *d = (VkPhysicalDeviceDriverProperties *)b;
            snprintf(d->driverName, sizeof d->driverName, "FakeDrv");
            snprintf(d->driverInfo, sizeof d->driverInfo, "1.2.3");
        }
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice p, const char *l, uint32_t *n, VkExtensionProperties *e) {
    (void)p; (void)l;
    uint32_t c = sizeof k_exts / sizeof *k_exts;
    if (e) for (uint32_t i = 0; i < c && i < *n; i++) memset(&e[i], 0, sizeof e[i]), snprintf(e[i].extensionName, sizeof e[i].extensionName, "%s", k_exts[i]);
    *n = c;
    return VK_SUCCESS;
}
// every feature bit on, except the one under test; slot structs (their size is not known here) get every bit
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice p, VkPhysicalDeviceFeatures2 *f) {
    (void)p;
    for (VkBaseOutStructure *b = (VkBaseOutStructure *)f->pNext; b; b = b->pNext) {
        size_t sz = b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES ? sizeof(VkPhysicalDeviceVulkan11Features) :
                    b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES ? sizeof(VkPhysicalDeviceVulkan12Features) :
                    b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES ? sizeof(VkPhysicalDeviceVulkan13Features) : 144 + 16;
        for (size_t o = 16; o + 4 <= sz; o += 4) *(VkBool32 *)((char *)b + o) = VK_TRUE;
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) ((VkPhysicalDeviceVulkan12Features *)b)->timelineSemaphore = VK_FALSE;
    }
}
// the rest vk_setup.c links against; never reached by the pick
#define UNUSED(n) void n(void) { abort(); }
UNUSED(vkCreateComputePipelines) UNUSED(vkCreateDevice) UNUSED(vkCreateInstance) UNUSED(vkCreatePipelineLayout) UNUSED(vkCreateShaderModule)
UNUSED(vkDestroyDevice) UNUSED(vkDestroyPipeline) UNUSED(vkDestroyPipelineLayout) UNUSED(vkDestroyShaderModule) UNUSED(vkGetDeviceProcAddr)
UNUSED(vkGetDeviceQueue) UNUSED(vkGetPhysicalDeviceQueueFamilyProperties) UNUSED(vkGetPhysicalDeviceSurfaceSupportKHR)

static void logfn(void *c, const char *t) { (void)c; (void)t; }

int main(void) {
    static GfxhostVkPick pk;
    char m[1400];
    // 1. two extensions and one feature missing
    n_devices = 1;
    int pr = gfxhost__vk_pick_device((VkInstance)1, VK_NULL_HANDLE, -1, NULL, NULL, logfn, NULL, NULL, NULL, &pk);
    gfxhost__vk_pick_message(pr, &pk, m, sizeof m);
    printf("%s\n", m);
    chk("NO_CAPS", pr == GFXHOST__VK_PICK_NO_CAPS);
    chk("names VK_KHR_dynamic_rendering", strstr(m, "VK_KHR_dynamic_rendering"));
    chk("names VK_KHR_synchronization2", strstr(m, "VK_KHR_synchronization2"));
    chk("names the timelineSemaphore feature", strstr(m, "VkPhysicalDeviceVulkan12Features.timelineSemaphore"));
    chk("names the device", strstr(m, "Fake GPU 9000"));
    chk("names the driver and its version", strstr(m, "FakeDrv 1.2.3") && strstr(m, "0x1234567"));
    chk("no extension named that is present", !strstr(m, "VK_KHR_buffer_device_address") && !strstr(m, "VK_EXT_extended_dynamic_state"));
    chk("no Vulkan version wording", !strstr(m, "Vulkan 1.") && !strstr(m, "1.3") && !strstr(m, "install"));
    chk("one line", !strchr(m, '\n'));
    // 2. no device at all
    n_devices = 0;
    pr = gfxhost__vk_pick_device((VkInstance)1, VK_NULL_HANDLE, -1, NULL, NULL, logfn, NULL, NULL, NULL, &pk);
    gfxhost__vk_pick_message(pr, &pk, m, sizeof m);
    printf("%s\n", m);
    chk("NO_DEVICE", pr == GFXHOST__VK_PICK_NO_DEVICE);
    chk("plain no-device text", strstr(m, "no Vulkan device") && !strstr(m, "Vulkan 1."));
    // 3. no instance (no loader driver)
    gfxhost__vk_instance_message(VK_ERROR_INCOMPATIBLE_DRIVER, m, sizeof m);
    printf("%s\n", m);
    chk("no driver text", strstr(m, "no Vulkan driver found") && strstr(m, "VK_ERROR_INCOMPATIBLE_DRIVER") && !strstr(m, "1.3"));
    printf(fails ? "t_core_vkcaps: %d FAIL\n" : "t_core_vkcaps: PASS\n", fails);
    return fails != 0;
}
