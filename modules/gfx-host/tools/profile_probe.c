// tools/profile_probe.c: print what the first Vulkan device reports, as key=value lines, for make profiles-check
// (tools/profiles_check.sh). Run under the Khronos Profiles layer with an intersected profile, or without it for
// the host's own values. No gfx-host code: plain Vulkan 1.0 queries.
#include <stdio.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>

static int sampled(VkPhysicalDevice pd, VkFormat f) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(pd, f, &p);
    return (p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

int main(void) {
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "profile_probe",
                              .apiVersion = VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance inst;
    VkResult r = vkCreateInstance(&ici, NULL, &inst);
    if (r != VK_SUCCESS) { fprintf(stderr, "profile_probe: vkCreateInstance %d\n", r); return 2; }
    uint32_t n = 1;
    VkPhysicalDevice pd;
    r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || n == 0) { fprintf(stderr, "profile_probe: no device\n"); return 2; }

    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(pd, &p);
    VkPhysicalDeviceFeatures f;
    vkGetPhysicalDeviceFeatures(pd, &f);
    uint32_t ext = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &ext, NULL);

    printf("device=%s\n", p.deviceName);
    printf("api=%u.%u.%u\n", VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion),
           VK_API_VERSION_PATCH(p.apiVersion));
    printf("extensions=%u\n", ext);
    printf("feature_bc=%u\nfeature_etc2=%u\nfeature_astc=%u\n", f.textureCompressionBC, f.textureCompressionETC2,
           f.textureCompressionASTC_LDR);
    printf("format_bc=%d\nformat_etc2=%d\nformat_astc=%d\n", sampled(pd, VK_FORMAT_BC1_RGBA_UNORM_BLOCK),
           sampled(pd, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK), sampled(pd, VK_FORMAT_ASTC_4x4_UNORM_BLOCK));
    printf("maxImageDimension2D=%u\nmaxPushConstantsSize=%u\n", p.limits.maxImageDimension2D,
           p.limits.maxPushConstantsSize);
    vkDestroyInstance(inst, NULL);
    return 0;
}
