// SPDX-License-Identifier: MIT
// tests/core/pica_vk_dev.h: the Vulkan 1.3 device and the GLSL compile hook the PICA GPU tests share (pica_vk_gpu,
// pica_replay). Test-only, included by one .c file each. Picks the first device the loader lists (VK_ICD_FILENAMES /
// VK_DRIVER_FILES pick the driver); one graphics queue, dynamic rendering, logicOp where the device has it.
#ifndef PICA_VK_DEV_H
#define PICA_VK_DEV_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shaderc/shaderc.h>
#include <vulkan/vulkan.h>

#include "../../src/nvn/vulkan/spv_post.h"

#ifndef PVD_WHO
#define PVD_WHO "pica_vk"
#endif

static VkInstance inst;
static VkPhysicalDevice phys;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static shaderc_compiler_t sc;

static int setup(void)
{
    VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    if (vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS)
        return -1;
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, NULL);
    if (!n)
        return -1;
    VkPhysicalDevice pd[8];
    n = n > 8 ? 8 : n;
    vkEnumeratePhysicalDevices(inst, &n, pd);
    phys = pd[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys, &props);
    if (props.apiVersion < VK_API_VERSION_1_3)
        return -1;
    printf(PVD_WHO ": device %s\n", props.deviceName);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, NULL);
    VkQueueFamilyProperties qp[16];
    nq = nq > 16 ? 16 : nq;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qp);
    for (qfam = 0; qfam < nq && !(qp[qfam].queueFlags & VK_QUEUE_GRAPHICS_BIT); qfam++) {}
    if (qfam == nq)
        return -1;
    VkPhysicalDeviceFeatures have;
    vkGetPhysicalDeviceFeatures(phys, &have);
    VkPhysicalDeviceFeatures want = {.logicOp = have.logicOp};
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .dynamicRendering = VK_TRUE};
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam,
                                   .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f13, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci, .pEnabledFeatures = &want};
    if (vkCreateDevice(phys, &dci, NULL, &dev) != VK_SUCCESS)
        return -1;
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    sc = shaderc_compiler_initialize();
    return sc ? 0 : -1;
}

// as the library compiles (shaderc, Vulkan env, no optimisation, NoContraction on every float operation)
static int compile(void *user, uint32_t stage, const char *glsl, uint32_t **words, size_t *nwords)
{
    (void)user;
    shaderc_compile_options_t o = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(o, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_1);
    shaderc_compile_options_set_optimization_level(o, shaderc_optimization_level_zero);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(
        sc, glsl, strlen(glsl),
        stage == 2 ? shaderc_compute_shader : stage ? shaderc_fragment_shader : shaderc_vertex_shader, "pica", "main", o);
    shaderc_compile_options_release(o);
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
        fprintf(stderr, PVD_WHO ": GLSL compile failed: %s\n", shaderc_result_get_error_message(r));
        shaderc_result_release(r);
        return -1;
    }
    size_t nw = shaderc_result_get_length(r) / 4;
    uint32_t *spv = malloc(nw * 4);
    memcpy(spv, shaderc_result_get_bytes(r), nw * 4);
    shaderc_result_release(r);
    *words = gfxhost__spv_no_contraction(spv, &nw);
    *nwords = nw;
    return *words ? 0 : -1;
}

static void teardown(void)
{
    shaderc_compiler_release(sc);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
}

#endif
