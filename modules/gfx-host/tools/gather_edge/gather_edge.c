// gather_edge: which 2x2 footprint textureGather picks at coordinates within a hair of a texel centre, per driver.
// A 16x16 R32F texture holds x + 32 y; a compute shader gathers at x (or y) = 8.5 + d texels for d over a range,
// with and without a +1/512-texel nudge, and reports the d at which the footprint's low texel moves from 7 to 8.
// Maxwell (per the Ryujinx Neo note, MIT) rounds the coordinate to 1/256 texel first: the move at d = -1/512.
// Build: glslangValidator -V --target-env vulkan1.1 gather_edge.comp -o ge.spv; python3 mkspvh.py ge.spv >
// gather_edge_spv.h; cc -O2 gather_edge.c -ldl -lm -o gather_edge. Run: ./gather_edge [device index]. Vulkan through
// dlopen (no loader at link time: a cross build needs no libvulkan).
// SPDX-License-Identifier: MIT
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gather_edge_spv.h"

static PFN_vkGetInstanceProcAddr gipa;
#define F(n) static PFN_##n n;
#define FNS F(vkCreateInstance) F(vkEnumeratePhysicalDevices) F(vkGetPhysicalDeviceProperties) F(vkGetPhysicalDeviceProperties2) \
  F(vkGetPhysicalDeviceQueueFamilyProperties) F(vkGetPhysicalDeviceMemoryProperties) F(vkCreateDevice) F(vkGetDeviceQueue) \
  F(vkCreateBuffer) F(vkGetBufferMemoryRequirements) F(vkAllocateMemory) F(vkBindBufferMemory) F(vkMapMemory) \
  F(vkCreateImage) F(vkGetImageMemoryRequirements) F(vkBindImageMemory) F(vkCreateImageView) F(vkCreateSampler) \
  F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateShaderModule) F(vkCreateComputePipelines) \
  F(vkCreateDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkCreateCommandPool) \
  F(vkAllocateCommandBuffers) F(vkBeginCommandBuffer) F(vkEndCommandBuffer) F(vkCmdPipelineBarrier) \
  F(vkCmdCopyBufferToImage) F(vkCmdBindPipeline) F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) \
  F(vkQueueSubmit) F(vkQueueWaitIdle) F(vkResetCommandBuffer) F(vkInvalidateMappedMemoryRanges)
FNS
#undef F
#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s: %d\n", #x, r_); exit(1); } } while (0)

static VkPhysicalDeviceMemoryProperties mp;
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "no memory type\n"); exit(1);
}

int main(int argc, char **argv) {
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
    if (!lib) { fprintf(stderr, "no libvulkan.so.1\n"); return 1; }
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "gather_edge", 1, NULL, 0, VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai};
    VkInstance inst;
    CK(vkCreateInstance(&ici, NULL, &inst));
#define F(n) n = (PFN_##n)gipa(inst, #n);
    FNS
#undef F
    uint32_t nd = 8;
    VkPhysicalDevice pds[8];
    CK(vkEnumeratePhysicalDevices(inst, &nd, pds));
    int want = argc > 1 ? atoi(argv[1]) : 0;
    if (want >= (int)nd) { fprintf(stderr, "device %d of %u\n", want, nd); return 1; }
    VkPhysicalDevice pd = pds[want];
    VkPhysicalDeviceDriverProperties dp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &dp};
    vkGetPhysicalDeviceProperties2(pd, &p2);
    printf("device: %s | driver %s %s | subTexelPrecisionBits %u\n", p2.properties.deviceName, dp.driverName, dp.driverInfo,
           p2.properties.limits.subTexelPrecisionBits);
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t nq = 16, qf = ~0u;
    VkQueueFamilyProperties qp[16];
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    for (uint32_t i = 0; i < nq && qf == ~0u; i++) if (qp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) qf = i;
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, qf, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci};
    VkDevice dev;
    CK(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, qf, 0, &q);

    enum { N = 2049 };
    VkDeviceSize obytes = N * 16, ubytes = 16 * 16 * 4;
    VkBuffer ob, ub;
    VkDeviceMemory om, um;
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, obytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    CK(vkCreateBuffer(dev, &bci, NULL, &ob));
    bci.size = ubytes, bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    CK(vkCreateBuffer(dev, &bci, NULL, &ub));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, ob, &mr);
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
                                mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    CK(vkAllocateMemory(dev, &mai, NULL, &om));
    CK(vkBindBufferMemory(dev, ob, om, 0));
    vkGetBufferMemoryRequirements(dev, ub, &mr);
    mai.allocationSize = mr.size, mai.memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CK(vkAllocateMemory(dev, &mai, NULL, &um));
    CK(vkBindBufferMemory(dev, ub, um, 0));
    float *up, *op;
    CK(vkMapMemory(dev, um, 0, VK_WHOLE_SIZE, 0, (void **)&up));
    CK(vkMapMemory(dev, om, 0, VK_WHOLE_SIZE, 0, (void **)&op));
    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) up[y * 16 + x] = (float)(x + 32 * y);

    VkImageCreateInfo imci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R32_SFLOAT, {16, 16, 1}, 1, 1,
                              VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkImage img;
    CK(vkCreateImage(dev, &imci, NULL, &img));
    VkDeviceMemory im;
    vkGetImageMemoryRequirements(dev, img, &mr);
    mai.allocationSize = mr.size, mai.memoryTypeIndex = mem_type(mr.memoryTypeBits, 0);
    CK(vkAllocateMemory(dev, &mai, NULL, &im));
    CK(vkBindImageMemory(dev, img, im, 0));
    VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R32_SFLOAT,
                                 {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView iv;
    CK(vkCreateImageView(dev, &vci, NULL, &iv));
    VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR,
                               VK_SAMPLER_MIPMAP_MODE_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    VkSampler smp;
    CK(vkCreateSampler(dev, &sci, NULL, &smp));

    VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
                                          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, lb};
    VkDescriptorSetLayout dsl;
    CK(vkCreateDescriptorSetLayout(dev, &lci, NULL, &dsl));
    VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo plci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 1, &pcr};
    VkPipelineLayout pl;
    CK(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkShaderModuleCreateInfo smci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof gather_edge_spv, gather_edge_spv};
    VkShaderModule sm;
    CK(vkCreateShaderModule(dev, &smci, NULL, &sm));
    VkComputePipelineCreateInfo cpci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
                                        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main"}, pl};
    VkPipeline pipe;
    CK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe));
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo dpci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 2, ps};
    VkDescriptorPool dpool;
    CK(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool));
    VkDescriptorSetAllocateInfo dsai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dpool, 1, &dsl};
    VkDescriptorSet ds;
    CK(vkAllocateDescriptorSets(dev, &dsai, &ds));
    VkDescriptorImageInfo dii = {smp, iv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo dbi = {ob, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &dii},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi}};
    vkUpdateDescriptorSets(dev, 2, w, 0, NULL);
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, qf};
    VkCommandPool cp;
    CK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    CK(vkAllocateCommandBuffers(dev, &cbai, &cb));
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb};
    // upload
    CK(vkBeginCommandBuffer(cb, &bi));
    VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img,
                               {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    VkBufferImageCopy bic = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {16, 16, 1}};
    vkCmdCopyBufferToImage(cb, ub, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, ib.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ib.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    CK(vkEndCommandBuffer(cb));
    CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
    CK(vkQueueWaitIdle(q));

    const float steps[2] = {1.0f / 16384, 1.0f / 1048576};
    const char *const sname[2] = {"2^-14", "2^-20"};
    int fails = 0;
    for (int axis = 0; axis < 2; axis++)
        for (int nudge = 0; nudge < 2; nudge++)
            for (int s = 0; s < 2; s++) {
                struct { float nudge, step; int n, axis; } pc = {nudge ? 1.0f / 512 : 0.0f, steps[s], N, axis};
                CK(vkResetCommandBuffer(cb, 0));
                CK(vkBeginCommandBuffer(cb, &bi));
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
                vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
                vkCmdDispatch(cb, (N + 63) / 64, 1, 1);
                VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
                CK(vkEndCommandBuffer(cb));
                CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
                CK(vkQueueWaitIdle(q));
                // the low texel of the footprint along the axis, per d; the move from 7 to 8
                int first8 = -1, last7 = -1, odd = 0;
                for (int k = 0; k < N; k++) {
                    float wv = op[k * 4 + 3];   // (i0, j0)
                    int x0 = (int)wv % 32, y0 = (int)wv / 32, lo = axis ? y0 : x0, other = axis ? x0 : y0;
                    if (other != 7) odd++;
                    if (lo == 8 && first8 < 0) first8 = k;
                    if (lo == 7) last7 = k;
                    if (lo != 7 && lo != 8) odd++;
                }
                double dmove = first8 < 0 ? NAN : (first8 - N / 2) * (double)steps[s];
                if (first8 == 0) dmove = -(N / 2) * (double)steps[s];   // (before the range: its start, printed as "<=")
                bool mono = first8 > 0 && last7 == first8 - 1, before = first8 == 0 && last7 < 0;
                printf("axis %c nudge %-5s step %s: footprint moves 7->8 at d %s %+.8f texel (%+.3f/512)%s%s\n", axis ? 'y' : 'x',
                       nudge ? "1/512" : "0", sname[s], before ? "<=" : "=", dmove, dmove * 512, before ? " (all 8 in the range)" : mono ? "" : " (not monotonic)",
                       odd ? " (unexpected texels)" : "");
                if ((!mono && !before) || odd) fails++;
            }
    printf("Maxwell (round to 1/256 texel first): the move at d = -1/512 texel; without rounding: at d = 0\n");
    return fails ? 2 : 0;
}
