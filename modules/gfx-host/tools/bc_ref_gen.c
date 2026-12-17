// SPDX-License-Identifier: MIT
// bc_ref_gen: the reference for tests/core/t_core_texdec.c. A BC-capable Vulkan GPU decodes the synthetic blocks of
// tests/core/bc_blocks.h (an image of each BC format, blitted 1:1 with nearest filtering into RGBA32F and read back);
// the texels are rounded to the decoded image format of texdec (RGBA8 / R8 / RG8, SNORM bytes, RGB16F + alpha 1) and
// written to tests/data/bc_ref.bin. Run once on a desktop GPU (make bc-ref; VK_ICD_FILENAMES picks the driver).
// Usage: bc_ref_gen <out.bin>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "../tests/core/bc_blocks.h"

#define CK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "%s: %d\n", #x, r_); exit(1); } } while (0)
static VkPhysicalDevice phys;
static VkDevice dev;

static VkFormat vkfmt(uint32_t f) {
    switch (f) {
    case 0x42: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case 0x43: return VK_FORMAT_BC2_UNORM_BLOCK;
    case 0x44: return VK_FORMAT_BC3_UNORM_BLOCK;
    case 0x49: return VK_FORMAT_BC4_UNORM_BLOCK;
    case 0x4A: return VK_FORMAT_BC4_SNORM_BLOCK;
    case 0x4B: return VK_FORMAT_BC5_UNORM_BLOCK;
    case 0x4C: return VK_FORMAT_BC5_SNORM_BLOCK;
    case 0x4D: return VK_FORMAT_BC7_UNORM_BLOCK;
    case 0x4F: return VK_FORMAT_BC6H_SFLOAT_BLOCK;
    case 0x50: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static uint32_t memtype(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "no memory type\n");
    exit(1);
}

static VkDeviceMemory bind_image(VkImage img) {
    VkMemoryRequirements rq;
    vkGetImageMemoryRequirements(dev, img, &rq);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size,
                               .memoryTypeIndex = memtype(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    VkDeviceMemory m;
    CK(vkAllocateMemory(dev, &ai, NULL, &m));
    CK(vkBindImageMemory(dev, img, m, 0));
    return m;
}

static uint16_t f2h(float f) {  // round to nearest even, finite inputs (BC6H's range)
    uint32_t x;
    memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000;
    int e = (int)((x >> 23) & 0xFF) - 127 + 15;
    uint32_t m = x & 0x7FFFFF;
    if (e >= 31) return (uint16_t)(sign | 0x7C00);
    if (e <= 0) {  // subnormal half
        if (e < -10) return (uint16_t)sign;
        m |= 0x800000;
        uint32_t sh = (uint32_t)(14 - e), v = m >> sh, rem = m & ((1u << sh) - 1), half = 1u << (sh - 1);
        if (rem > half || (rem == half && (v & 1))) v++;
        return (uint16_t)(sign | v);
    }
    uint32_t v = ((uint32_t)e << 10) | (m >> 13), rem = m & 0x1FFF;
    if (rem > 0x1000 || (rem == 0x1000 && (v & 1))) v++;
    return (uint16_t)(sign | v);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: bc_ref_gen <out.bin>\n"); return 2; }
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    CK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t n = 1;
    VkResult er = vkEnumeratePhysicalDevices(inst, &n, &phys);
    if (er < 0 || !n) { fprintf(stderr, "no device\n"); return 1; }
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(phys, &pp);
    VkPhysicalDeviceFeatures have;
    vkGetPhysicalDeviceFeatures(phys, &have);
    if (!have.textureCompressionBC) { fprintf(stderr, "%s: no textureCompressionBC\n", pp.deviceName); return 1; }
    float prio = 1;
    VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1,
                                  .pQueuePriorities = &prio};
    VkPhysicalDeviceFeatures en = {.textureCompressionBC = VK_TRUE};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi,
                              .pEnabledFeatures = &en};
    CK(vkCreateDevice(phys, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, 0, 0, &q);
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0};
    VkCommandPool pool;
    CK(vkCreateCommandPool(dev, &pci, NULL, &pool));

    const uint32_t W = BC_REF_W, H = BC_REF_H;
    VkDeviceSize bsz = (VkDeviceSize)W * H * 16;  // (RGBA32F readback; the blocks need less)
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bsz,
                             .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buf;
    CK(vkCreateBuffer(dev, &bi, NULL, &buf));
    VkMemoryRequirements brq;
    vkGetBufferMemoryRequirements(dev, buf, &brq);
    VkMemoryAllocateInfo bai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = brq.size,
                                .memoryTypeIndex = memtype(brq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory bmem;
    CK(vkAllocateMemory(dev, &bai, NULL, &bmem));
    CK(vkBindBufferMemory(dev, buf, bmem, 0));
    void *map;
    CK(vkMapMemory(dev, bmem, 0, bsz, 0, &map));

    FILE *out = fopen(argv[1], "wb");
    if (!out) { perror(argv[1]); return 1; }
    fwrite("NHBCREF1", 1, 8, out);
    uint32_t hdr[2] = {(uint32_t)BC_NCASES, 0};
    fwrite(hdr, 4, 2, out);
    for (size_t k = 0; k < BC_NCASES; k++) {
        const BcCase *c = &bc_cases[k];
        VkFormat f = vkfmt(c->nvn);
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(phys, f, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) { fprintf(stderr, "%s: no blit source\n", c->name); return 1; }
        VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                                .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VkImage src, dst;
        CK(vkCreateImage(dev, &ci, NULL, &src));
        ci.format = VK_FORMAT_R32G32B32A32_SFLOAT;
        CK(vkCreateImage(dev, &ci, NULL, &dst));
        VkDeviceMemory sm = bind_image(src), dm = bind_image(dst);
        bc_make_blocks(c, map);
        VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkCommandBuffer cb;
        CK(vkAllocateCommandBuffers(dev, &cai, &cb));
        VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CK(vkBeginCommandBuffer(cb, &cbi));
        VkImageMemoryBarrier ib[2] = {
            {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
             .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
             .image = src, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}},
        };
        ib[1] = ib[0];
        ib[1].image = dst;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, ib);
        VkBufferImageCopy up = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
        vkCmdCopyBufferToImage(cb, buf, src, VK_IMAGE_LAYOUT_GENERAL, 1, &up);
        VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)W, (int32_t)H, 1}},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)W, (int32_t)H, 1}}};
        vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        vkCmdCopyImageToBuffer(cb, dst, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &up);
        VkMemoryBarrier hb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
        CK(vkEndCommandBuffer(cb));
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
        CK(vkQueueWaitIdle(q));
        const float *px = map;
        uint32_t ch = c->out_bpp == 8 ? 4 : c->out_bpp;
        bool sgn = c->nvn == 0x4A || c->nvn == 0x4C;
        uint32_t rec[4] = {c->nvn, W, H, c->out_bpp};
        fwrite(rec, 4, 4, out);
        for (uint32_t i = 0; i < W * H; i++)
            for (uint32_t k2 = 0; k2 < ch; k2++) {
                float v = px[i * 4 + k2];
                if (c->out_bpp == 8) {
                    uint16_t h = k2 == 3 ? 0x3C00 : f2h(v);
                    fwrite(&h, 2, 1, out);
                } else {
                    uint8_t b = sgn ? (uint8_t)(int8_t)lroundf(fmaxf(-1, fminf(1, v)) * 127) : (uint8_t)lroundf(fmaxf(0, fminf(1, v)) * 255);
                    fwrite(&b, 1, 1, out);
                }
            }
        vkDestroyImage(dev, src, NULL);
        vkDestroyImage(dev, dst, NULL);
        vkFreeMemory(dev, sm, NULL);
        vkFreeMemory(dev, dm, NULL);
        vkFreeCommandBuffers(dev, pool, 1, &cb);
        printf("%s: done\n", c->name);
    }
    fclose(out);
    printf("reference from %s (driver %u) -> %s\n", pp.deviceName, pp.driverVersion, argv[1]);
    return 0;
}
