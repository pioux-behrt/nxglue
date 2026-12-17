// tests/util/pc_build.h: pipelines into a VkPipelineCache, for the pipeline-cache tests (t_lib_cache,
// tests/cache_stress). One compute pipeline per seed (the shader's specialization constant), so each seed adds its
// own entry to the cache. Test-only, MIT.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "pc_fill_spv.h"

// builds (and destroys) the seed's pipeline into cache; VK_SUCCESS or the failing call's result
static inline VkResult pcb_build(VkDevice dev, VkPipelineCache cache, uint32_t seed) {
    VkDescriptorSetLayoutBinding b = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                      .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = 1, .pBindings = &b};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    VkShaderModule sm = VK_NULL_HANDLE;
    VkPipeline p = VK_NULL_HANDLE;
    VkResult r = vkCreateDescriptorSetLayout(dev, &dci, NULL, &dsl);
    VkPipelineLayoutCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &dsl};
    if (r == VK_SUCCESS) r = vkCreatePipelineLayout(dev, &pci, NULL, &pl);
    VkShaderModuleCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof gfxhost_test_pc_fill, .pCode = gfxhost_test_pc_fill};
    if (r == VK_SUCCESS) r = vkCreateShaderModule(dev, &sci, NULL, &sm);
    VkSpecializationMapEntry me = {.constantID = 0, .offset = 0, .size = 4};
    VkSpecializationInfo si = {.mapEntryCount = 1, .pMapEntries = &me, .dataSize = 4, .pData = &seed};
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = sm, .pName = "main", .pSpecializationInfo = &si},
        .layout = pl};
    if (r == VK_SUCCESS) r = vkCreateComputePipelines(dev, cache, 1, &ci, NULL, &p);
    if (p) vkDestroyPipeline(dev, p, NULL);
    if (sm) vkDestroyShaderModule(dev, sm, NULL);
    if (pl) vkDestroyPipelineLayout(dev, pl, NULL);
    if (dsl) vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    return r;
}

// the size of a cache's data (0 on failure)
static inline size_t pcb_size(VkDevice dev, VkPipelineCache cache) {
    size_t n = 0;
    return vkGetPipelineCacheData(dev, cache, &n, NULL) == VK_SUCCESS ? n : 0;
}
