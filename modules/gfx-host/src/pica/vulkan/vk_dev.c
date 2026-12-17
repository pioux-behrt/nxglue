// SPDX-License-Identifier: MIT
// gfx-host PICA200 Vulkan raster (pica-vk): the device side: create / destroy, the batch (one command buffer, one
// host-visible ring, one descriptor pool, submitted and waited on by pica_vk_flush), and the pica_sink hooks.
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs (MIT, (c) 2026 fearkov), re-implemented in C.
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

int pvk_mem_type(pica_vk *v, uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < v->memprops.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (v->memprops.memoryTypes[i].propertyFlags & want) == want)
            return (int)i;
    return -1;
}

static int buf_make(pica_vk *v, pvk_buf *b, VkDeviceSize size, VkBufferUsageFlags use)
{
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = use};
    if (vkCreateBuffer(v->cfg.dev, &bci, NULL, &b->buf) != VK_SUCCESS)
        return -1;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(v->cfg.dev, b->buf, &mr);
    int t = pvk_mem_type(v, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (t < 0)
        t = pvk_mem_type(v, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = (uint32_t)t};
    if (t < 0 || vkAllocateMemory(v->cfg.dev, &mai, NULL, &b->mem) != VK_SUCCESS ||
        vkBindBufferMemory(v->cfg.dev, b->buf, b->mem, 0) != VK_SUCCESS ||
        vkMapMemory(v->cfg.dev, b->mem, 0, VK_WHOLE_SIZE, 0, (void **)&b->map) != VK_SUCCESS)
        return -1;
    b->size = size;
    return 0;
}

static void buf_free(pica_vk *v, pvk_buf *b)
{
    if (b->buf)
        vkDestroyBuffer(v->cfg.dev, b->buf, NULL);
    if (b->mem)
        vkFreeMemory(v->cfg.dev, b->mem, NULL);
    memset(b, 0, sizeof *b);
}

int pvk_image_make(pica_vk *v, pvk_image *im, VkFormat fmt, uint32_t w, uint32_t h, VkImageUsageFlags use,
                   VkImageAspectFlags aspect)
{
    memset(im, 0, sizeof *im);
    VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                             .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                             .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = use,
                             .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(v->cfg.dev, &ici, NULL, &im->img) != VK_SUCCESS)
        return -1;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(v->cfg.dev, im->img, &mr);
    int t = pvk_mem_type(v, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (t < 0)
        t = pvk_mem_type(v, mr.memoryTypeBits, 0);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = (uint32_t)t};
    if (t < 0 || vkAllocateMemory(v->cfg.dev, &mai, NULL, &im->mem) != VK_SUCCESS ||
        vkBindImageMemory(v->cfg.dev, im->img, im->mem, 0) != VK_SUCCESS)
        goto fail;
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = im->img,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
                                 .subresourceRange = {aspect, 0, 1, 0, 1}};
    if (vkCreateImageView(v->cfg.dev, &vci, NULL, &im->view) != VK_SUCCESS)
        goto fail;
    im->format = fmt, im->w = w, im->h = h;
    // into GENERAL, where every image stays (one layout, the barriers order the work)
    if (pvk_begin(v))
        goto fail;
    pvk_end_rendering(v);
    VkImageAspectFlags all = aspect;
    if (fmt == VK_FORMAT_D24_UNORM_S8_UINT || fmt == VK_FORMAT_D32_SFLOAT_S8_UINT)
        all = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    VkImageMemoryBarrier ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0,
                               .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im->img,
                               .subresourceRange = {all, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(v->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                         NULL, 1, &ib);
    return 0;
fail:
    pvk_image_free(v, im);
    return -1;
}

void pvk_image_free(pica_vk *v, pvk_image *im)
{
    if (im->view)
        vkDestroyImageView(v->cfg.dev, im->view, NULL);
    if (im->img)
        vkDestroyImage(v->cfg.dev, im->img, NULL);
    if (im->mem)
        vkFreeMemory(v->cfg.dev, im->mem, NULL);
    memset(im, 0, sizeof *im);
}

uint8_t *pvk_scratch(pica_vk *v, size_t len)
{
    if (len > v->scratch_cap) {
        uint8_t *n = realloc(v->scratch, len);
        if (!n)
            return NULL;
        v->scratch = n, v->scratch_cap = len;
    }
    return v->scratch;
}

// ---- the batch ---------------------------------------------------------------------------------------------------
int pvk_begin(pica_vk *v)
{
    if (v->recording)
        return 0;
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkBeginCommandBuffer(v->cmd, &bi) != VK_SUCCESS)
        return -1;
    v->recording = 1;
    v->bound = VK_NULL_HANDLE;
    return 0;
}

void pvk_end_rendering(pica_vk *v)
{
    if (!v->rendering)
        return;
    vkCmdEndRendering(v->cmd);
    v->rendering = 0;
    v->r_color = v->r_depth = -1;
    v->bound = VK_NULL_HANDLE;
    pvk_barrier(v);
}

void pvk_barrier(pica_vk *v)
{
    VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                          .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(v->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                         NULL, 0, NULL);
}

int pica_vk_flush(pica_vk *v)
{
    if (!v || !v->recording)
        return 0;
    pvk_end_rendering(v);
    // what the host reads back after the wait
    VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(v->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                         NULL);
    int rc = vkEndCommandBuffer(v->cmd) == VK_SUCCESS ? 0 : -1;
    v->recording = 0;
    if (!rc) {
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &v->cmd};
        vkResetFences(v->cfg.dev, 1, &v->fence);
        VkResult r;
        if (v->cfg.submit) {   // (G4) the library's submission: its lock and its device-loss path
            r = (VkResult)v->cfg.submit(v->cfg.user, v->cmd, v->fence);
        } else {
            if (v->cfg.lock)
                v->cfg.lock(v->cfg.user);
            r = vkQueueSubmit(v->cfg.queue, 1, &si, v->fence);
            if (v->cfg.unlock)
                v->cfg.unlock(v->cfg.user);
            if (r != VK_SUCCESS && v->cfg.lost)
                v->cfg.lost(v->cfg.user, r, "pica submit");
        }
        rc = r == VK_SUCCESS ? 0 : -1;
        if (!rc) {
            r = vkWaitForFences(v->cfg.dev, 1, &v->fence, VK_TRUE, 10ull * 1000000000ull);
            rc = r == VK_SUCCESS ? 0 : -1;
            if (rc && v->cfg.lost)
                v->cfg.lost(v->cfg.user, r, "pica fence");
        }
        v->stats.submits++;
    }
    vkResetCommandPool(v->cfg.dev, v->cpool, 0);
    vkResetDescriptorPool(v->cfg.dev, v->dpool, 0);
    v->sets_used = 0;
    v->ring_at = 0;
    v->tables_staged = 0;
    return rc;
}

int pvk_ring(pica_vk *v, VkDeviceSize len, VkDeviceSize align, VkDeviceSize *at)
{
    if (len > v->ring.size)
        return -1;
    VkDeviceSize a = (v->ring_at + align - 1) & ~(align - 1);
    if (a + len > v->ring.size) {
        if (pica_vk_flush(v))
            return -1;
        a = 0;
    }
    if (pvk_begin(v))
        return -1;
    v->ring_at = a + len;
    *at = a;
    return 0;
}

// ---- the sink ------------------------------------------------------------------------------------------------------
static void sink_sync(void *user, uint32_t paddr, uint32_t len, int write) { pvk_surf_sync(user, paddr, len, write); }
static void sink_wrote(void *user, uint32_t paddr, uint32_t len) { pvk_surf_wrote(user, paddr, len); }
static int sink_fill(void *user, uint32_t start, uint32_t end, uint32_t value, uint32_t width)
{
    return pvk_surf_fill(user, start, end, value, width);
}

static void sink_release(void *user)
{
    pica_vk *v = user;
    v->p = NULL;   // (the pica clears its sink itself)
    v->cfg.release(v->cfg.user);
}

void pica_vk_attach(gfxhost_pica *p, pica_vk *v)
{
    if (!p)
        return;
    if (!v) {
        pica_set_sink(p, NULL);
        return;
    }
    v->p = p;
    // display transfer from a cached colour surface into linear rows on the GPU (G4), else (and texture copy) the
    // CPU path after sync
    pica_sink s = {.user = v, .draw = pvk_draw, .sync = sink_sync, .wrote = sink_wrote, .fill = sink_fill,
                   .transfer = pvk_transfer, .release = v->cfg.release ? sink_release : NULL};
    pica_set_sink(p, &s);
}

VkFormat pica_vk_depth_format(const pica_vk *v) { return v ? v->d24 : VK_FORMAT_UNDEFINED; }

void pica_vk_get_stats(const pica_vk *v, pica_vk_stats *out)
{
    if (v && out)
        *out = v->stats;
}

static int depth_ok(pica_vk *v, VkFormat f)
{
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(v->cfg.phys, f, &fp);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
                                VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return (fp.optimalTilingFeatures & need) == need;
}

pica_vk *pica_vk_create(const pica_vk_cfg *cfg)
{
    if (!cfg || !cfg->dev || !cfg->phys || !cfg->queue || !cfg->compile)
        return NULL;
    pica_vk *v = calloc(1, sizeof *v);
    if (!v)
        return NULL;
    v->cfg = *cfg;
    v->scale = cfg->scale < 1 ? 1 : cfg->scale > 4 ? 4 : cfg->scale;
    v->r_color = v->r_depth = -1;
    vkGetPhysicalDeviceMemoryProperties(cfg->phys, &v->memprops);
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(cfg->phys, &props);
    v->ubo_align = props.limits.minUniformBufferOffsetAlignment;
    v->ssbo_align = props.limits.minStorageBufferOffsetAlignment;
    VkPhysicalDeviceFeatures feats;
    vkGetPhysicalDeviceFeatures(cfg->phys, &feats);
    v->logic_ops = feats.logicOp;
    // D24S8 where the device has it as an attachment it can copy, else D32F_S8 (a device fact: libmali, some Mesa)
    if (!cfg->force_d32s8 && depth_ok(v, VK_FORMAT_D24_UNORM_S8_UINT))
        v->d24 = VK_FORMAT_D24_UNORM_S8_UINT;
    else if (depth_ok(v, VK_FORMAT_D32_SFLOAT_S8_UINT))
        v->d24 = VK_FORMAT_D32_SFLOAT_S8_UINT;
    else
        goto fail;
    v->prog = malloc(sizeof *v->prog);
    v->pipes = calloc(PVK_PIPELINES, sizeof *v->pipes);
    if (!v->prog || !v->pipes)
        goto fail;
    VkCommandPoolCreateInfo cpci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = cfg->qfam};
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateCommandPool(cfg->dev, &cpci, NULL, &v->cpool) != VK_SUCCESS)
        goto fail;
    cai.commandPool = v->cpool;
    if (vkAllocateCommandBuffers(cfg->dev, &cai, &v->cmd) != VK_SUCCESS ||
        vkCreateFence(cfg->dev, &fci, NULL, &v->fence) != VK_SUCCESS)
        goto fail;
    if (buf_make(v, &v->ring, PVK_RING_BYTES,
                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                     VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        goto fail;
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, PVK_SETS * 3},
                                  {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, PVK_SETS * 2},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, PVK_SETS},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, PVK_SETS}};   // (G4) screen passes
    VkDescriptorPoolCreateInfo dpci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = PVK_SETS,
                                       .poolSizeCount = 4, .pPoolSizes = ps};
    if (vkCreateDescriptorPool(cfg->dev, &dpci, NULL, &v->dpool) != VK_SUCCESS)
        goto fail;
    if (pvk_pipe_init(v) || pvk_screen_init(v))
        goto fail;
    if (pica_vk_flush(v))   // the dummy texture's layout change
        goto fail;
    return v;
fail:
    pica_vk_destroy(v);
    return NULL;
}

void pica_vk_destroy(pica_vk *v)
{
    if (!v)
        return;
    if (v->recording)
        pica_vk_flush(v);
    if (v->cfg.lock)   // (the library's rule: every vkDeviceWaitIdle under its queue lock)
        v->cfg.lock(v->cfg.user);
    vkDeviceWaitIdle(v->cfg.dev);
    if (v->cfg.unlock)
        v->cfg.unlock(v->cfg.user);
    if (v->p)
        pica_set_sink(v->p, NULL);
    pvk_surf_free_all(v);
    pvk_screen_free(v);
    pvk_pipe_free(v);
    if (v->dpool)
        vkDestroyDescriptorPool(v->cfg.dev, v->dpool, NULL);
    buf_free(v, &v->ring);
    if (v->fence)
        vkDestroyFence(v->cfg.dev, v->fence, NULL);
    if (v->cpool)
        vkDestroyCommandPool(v->cfg.dev, v->cpool, NULL);
    free(v->pipes);
    free(v->prog);
    free(v->scratch);
    free(v);
}
