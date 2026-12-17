// gfx-host: tickets and readbacks (CONTRACTS §1.7). A ticket is a slot in the
// instance's table (allocated at the first ticket) with a generation: bits 48..63 the slot's generation (from 1, so
// no ticket is 0), bits 0..47 the slot. A readback of the presented image takes one of GFXHOST_MAX_READBACKS
// readback slots: the next executed frame copies its presented image into the slot's host-visible buffer as RGBA8
// (gfxhost__readback_frame, on the thread that runs the frame), and the ticket is DONE when that copy's fence has
// signalled, seen at the next frame or by ticket_state / readback_take (EV_TICKET then). take copies the pixels out
// and retires the ticket (its slot's generation bumps, so the old value reads UNKNOWN). Texture tickets come with
// on_texture (M1b). Lock order: tk_mu, then the event queues' locks; tk_mu is never held while calling the port.
// SPDX-License-Identifier: MIT
#include <string.h>

#include "api.h"

#define LIVE(call) \
    do { if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL or not live"); } while (0)

#define TK_SLOT_BITS 48
#define TK_SLOT_MASK ((1ull << TK_SLOT_BITS) - 1u)
#define GFXHOST_FMT_RGBA8 0x25u        // the NVN formats of the pixels a readback gives (src/nvn/formats.c's table)
#define GFXHOST_FMT_RGBA8_SRGB 0x38u
#define RB_WAIT_NS 5000000000ull      // a readback slot's earlier copy, waited before the slot is reused or freed

static GfxhostTicketSlot *tk_find(GfxhostInstance *inst, GfxhostTicket t) {   // (tk_mu) NULL: never issued or retired
    uint64_t slot = t & TK_SLOT_MASK;
    if (!inst->tk || slot >= GFXHOST_MAX_TICKETS) return NULL;
    GfxhostTicketSlot *s = &inst->tk[slot];
    return s->state && s->gen == (uint16_t)(t >> TK_SLOT_BITS) ? s : NULL;
}

static void tk_retire(GfxhostInstance *inst, GfxhostTicketSlot *s) {   // (tk_mu) UNKNOWN from now on; the slot reusable
    if (s->rb) {
        GfxhostRb *b = &inst->rb[s->rb - 1];
        b->t = 0, b->assigned = 0;   // (inflight stays: its fence is waited before the buffer is written again)
    }
    s->state = 0, s->rb = 0, s->user = 0;
    if (++s->gen == 0) s->gen = 1;
    inst->tk_live--;
}

static void tk_final(GfxhostInstance *inst, GfxhostTicketSlot *s, GfxhostTicket t, uint8_t state) {   // (tk_mu)
    s->state = state;
    gfxhost__event_post(inst, GFXHOST__EV_TICKET_KIND, t, s->user);   // (lossless)
}

// (tk_mu) a readback whose copy the GPU has finished becomes DONE
static void rb_poll(GfxhostInstance *inst) {
    for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS; i++) {
        GfxhostRb *b = &inst->rb[i];
        if (!b->inflight || vkGetFenceStatus(inst->vk.dev, b->fence) != VK_SUCCESS) continue;
        b->inflight = 0;
        GfxhostTicketSlot *s = b->t ? tk_find(inst, b->t) : NULL;
        if (s && b->assigned && s->state == GFXHOST_TICKET_WAITING) tk_final(inst, s, b->t, GFXHOST_TICKET_DONE);
    }
}

// the readback buffer type: host-cached first (the CPU reads it; coherent or not), then any coherent type. libmali has no
// cached+coherent type: requiring coherent took its uncached type 0, 1.3 GB/s against 9.0 GB/s for cached type 1
// (tools/driver-probes p3 on the Supernova and rock5, libmali g29p1, 11-25). *noncoh: readback_take invalidates first.
static uint32_t host_mem_type(GfxhostInstance *inst, uint32_t bits, int *noncoh) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(inst->vk.phys, &mp);
    for (int pass = 0; pass < 3; pass++)   // cached + coherent, cached, coherent
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
            int coh = !!(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), cached = !!(f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            if (!(bits >> i & 1u) || !(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
            if (f & (VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD)) continue;
            if ((pass == 0 && cached && coh) || (pass == 1 && cached) || (pass == 2 && coh)) { *noncoh = !coh; return i; }
        }
    return UINT32_MAX;
}

static void rb_free_gpu(GfxhostInstance *inst, GfxhostRb *b) {
    VkDevice d = inst->vk.dev;
    if (b->map) vkUnmapMemory(d, b->mem);
    if (b->buf) vkDestroyBuffer(d, b->buf, NULL);
    if (b->mem) vkFreeMemory(d, b->mem, NULL);
    if (b->tmp) vkDestroyImage(d, b->tmp, NULL);
    if (b->tmp_mem) vkFreeMemory(d, b->tmp_mem, NULL);
    if (b->fence) vkDestroyFence(d, b->fence, NULL);
    b->map = NULL, b->buf = VK_NULL_HANDLE, b->mem = VK_NULL_HANDLE, b->tmp = VK_NULL_HANDLE;
    b->tmp_mem = VK_NULL_HANDLE, b->fence = VK_NULL_HANDLE, b->cb = VK_NULL_HANDLE, b->cap = 0, b->tmp_w = b->tmp_h = 0;
}

// (tk_mu) the slot's command buffer, fence, a buffer of at least bytes and (blit) an RGBA8 image of w x h
static int rb_ready(GfxhostInstance *inst, GfxhostRb *b, uint64_t bytes, int blit, uint32_t w, uint32_t h) {
    VkDevice d = inst->vk.dev;
    VkResult r = VK_SUCCESS;
    if (!inst->rb_pool) {
        VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = inst->vk.qfam};
        r = vkCreateCommandPool(d, &pi, NULL, &inst->rb_pool);
        if (r != VK_SUCCESS) return -1;
    }
    if (!b->cb) {
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = inst->rb_pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        r = vkAllocateCommandBuffers(d, &ai, &b->cb);
        if (r == VK_SUCCESS) r = vkCreateFence(d, &fi, NULL, &b->fence);
        if (r != VK_SUCCESS) return -1;
    }
    if (b->cap < bytes) {
        if (b->map) vkUnmapMemory(d, b->mem);
        if (b->buf) vkDestroyBuffer(d, b->buf, NULL);
        if (b->mem) vkFreeMemory(d, b->mem, NULL);
        b->map = NULL, b->buf = VK_NULL_HANDLE, b->mem = VK_NULL_HANDLE, b->cap = 0;
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        r = vkCreateBuffer(d, &bi, NULL, &b->buf);
        VkMemoryRequirements mr;
        if (r == VK_SUCCESS) vkGetBufferMemoryRequirements(d, b->buf, &mr);
        uint32_t mt = r == VK_SUCCESS ? host_mem_type(inst, mr.memoryTypeBits, &b->noncoh) : UINT32_MAX;
        if (mt == UINT32_MAX) return -1;
        VkMemoryAllocateInfo ma = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
        r = vkAllocateMemory(d, &ma, NULL, &b->mem);
        if (r == VK_SUCCESS) r = vkBindBufferMemory(d, b->buf, b->mem, 0);
        if (r == VK_SUCCESS) r = vkMapMemory(d, b->mem, 0, VK_WHOLE_SIZE, 0, &b->map);
        if (r != VK_SUCCESS) return -1;
        b->cap = bytes;
    }
    if (blit && (b->tmp_w != w || b->tmp_h != h)) {
        if (b->tmp) vkDestroyImage(d, b->tmp, NULL);
        if (b->tmp_mem) vkFreeMemory(d, b->tmp_mem, NULL);
        b->tmp = VK_NULL_HANDLE, b->tmp_mem = VK_NULL_HANDLE, b->tmp_w = b->tmp_h = 0;
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        r = vkCreateImage(d, &ii, NULL, &b->tmp);
        VkMemoryRequirements mr;
        if (r == VK_SUCCESS) vkGetImageMemoryRequirements(d, b->tmp, &mr);
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(inst->vk.phys, &mp);
        uint32_t mt = UINT32_MAX;
        for (uint32_t i = 0; r == VK_SUCCESS && i < mp.memoryTypeCount && mt == UINT32_MAX; i++)
            if (mr.memoryTypeBits >> i & 1u) mt = i;
        if (mt == UINT32_MAX) return -1;
        VkMemoryAllocateInfo ma = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mt};
        r = vkAllocateMemory(d, &ma, NULL, &b->tmp_mem);
        if (r == VK_SUCCESS) r = vkBindImageMemory(d, b->tmp, b->tmp_mem, 0);
        if (r != VK_SUCCESS) return -1;
        b->tmp_w = w, b->tmp_h = h;
    }
    return 0;
}

static void img_barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags sa,
                        VkAccessFlags da, VkPipelineStageFlags ss) {
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da,
                              .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                              .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, ss, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// (tk_mu) one readback's copy of src (layout GENERAL, as the core keeps every image) into its buffer; 0 submitted
static int rb_record(GfxhostInstance *inst, GfxhostRb *b, VkImage src, uint32_t format, uint32_t w, uint32_t h) {
    VkDevice d = inst->vk.dev;
    int direct = format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB;
    if (!direct) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(inst->vk.phys, (VkFormat)format, &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return 1;   // (can't be converted: cancelled)
    }
    if (b->inflight) {   // (the slot's last copy, of a ticket taken or cancelled since)
        if (vkWaitForFences(d, 1, &b->fence, VK_TRUE, RB_WAIT_NS) != VK_SUCCESS) return -1;
        b->inflight = 0;
    }
    if (rb_ready(inst, b, (uint64_t)w * h * 4u, !direct, w, h)) return -1;
    vkResetFences(d, 1, &b->fence);
    vkResetCommandBuffer(b->cb, 0);
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkBeginCommandBuffer(b->cb, &bi) != VK_SUCCESS) return -1;
    // (after every earlier submission's writes to the image; it stays GENERAL for the core's later ones)
    img_barrier(b->cb, src, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_MEMORY_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkImage from = src;
    VkImageLayout from_layout = VK_IMAGE_LAYOUT_GENERAL;
    if (!direct) {   // converted to RGBA8 by a blit
        img_barrier(b->cb, b->tmp, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
        VkImageBlit r = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}},
                         .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}}};
        vkCmdBlitImage(b->cb, src, VK_IMAGE_LAYOUT_GENERAL, b->tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, VK_FILTER_NEAREST);
        img_barrier(b->cb, b->tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        from = b->tmp, from_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyImageToBuffer(b->cb, from, from_layout, b->buf, 1, &c);
    VkBufferMemoryBarrier hb = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .buffer = b->buf, .size = VK_WHOLE_SIZE};
    vkCmdPipelineBarrier(b->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
    if (vkEndCommandBuffer(b->cb) != VK_SUCCESS) return -1;
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &b->cb};
    if (gfxhost__queue_submit(inst, 1, &si, b->fence) != VK_SUCCESS) return -1;
    b->inflight = 1;
    b->w = w, b->h = h, b->nvn_format = format == VK_FORMAT_R8G8B8A8_SRGB ? GFXHOST_FMT_RGBA8_SRGB : GFXHOST_FMT_RGBA8;
    return 0;
}

// The executing frame's presented image (its thread, the queue the library's: D18), for every readback still waiting
// for a frame. A copy that can't be made cancels its ticket (logged).
void gfxhost__readback_frame(GfxhostInstance *inst, VkImage src, uint32_t format, uint32_t w, uint32_t h) {
    pthread_mutex_lock(&inst->tk_mu);
    if (!inst->tk || gfxhost__is_lost(inst)) {
        pthread_mutex_unlock(&inst->tk_mu);
        return;
    }
    rb_poll(inst);
    uint64_t frame = 0;
    pthread_mutex_lock(&inst->lock);
    if (inst->fr_pend_n) frame = inst->fr_pend[inst->fr_pend_head].frame;   // (the frame this present executes)
    pthread_mutex_unlock(&inst->lock);
    for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS; i++) {
        GfxhostRb *b = &inst->rb[i];
        GfxhostTicketSlot *s = b->t && !b->assigned ? tk_find(inst, b->t) : NULL;
        if (!s || s->state != GFXHOST_TICKET_WAITING) continue;
        int r = w && h ? rb_record(inst, b, src, format, w, h) : -1;
        if (r == 0) {
            b->assigned = 1, b->frame = frame;
            continue;
        }
        gfxhost__log(inst, GFXHOST_LOG_WARN, "gfxhost_readback_request: ticket 0x%llx is cancelled: the presented image "
                     "(VkFormat %u, %u x %u) %s", (unsigned long long)b->t, format, w, h,
                     r > 0 ? "can't be converted to RGBA8" : "couldn't be copied");
        tk_final(inst, s, b->t, GFXHOST_TICKET_CANCELLED);
    }
    pthread_mutex_unlock(&inst->tk_mu);
}

GfxhostResult gfxhost_readback_request(GfxhostInstance *inst, const GfxhostReadbackDesc *d, uint64_t user, GfxhostTicket *out) {
    GFXHOST__LANE("gfxhost_readback_request", GFXHOST__ON_PR);
    static const char *call = "gfxhost_readback_request";
    LIVE(call);
    if (!d || !out) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s is NULL", d ? "out" : "d");
    if (d->size < sizeof *d) return gfxhost__fail(GFXHOST_E_INVALID, call, "d->size %u too small", d->size);
    GFXHOST__ALIVE(call);
    if (d->what != 1u && d->what != 2u) return gfxhost__fail(GFXHOST_E_INVALID, call, "unknown what %u", d->what);
    if (d->what == 2u)   // (target ids come from on_target_create and target identity, M1b: D29)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "unknown target_id %u", d->target_id);
    pthread_mutex_lock(&inst->tk_mu);
    if (!inst->tk) inst->tk = gfxhost__calloc(&inst->fs, GFXHOST_MAX_TICKETS, sizeof *inst->tk);
    if (!inst->tk) {
        pthread_mutex_unlock(&inst->tk_mu);
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "the ticket table");
    }
    rb_poll(inst);
    uint32_t rb = GFXHOST_MAX_READBACKS;
    for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS && rb == GFXHOST_MAX_READBACKS; i++)
        if (!inst->rb[i].t) rb = i;
    if (rb == GFXHOST_MAX_READBACKS || inst->tk_live >= GFXHOST_MAX_TICKETS) {
        pthread_mutex_unlock(&inst->tk_mu);
        return rb == GFXHOST_MAX_READBACKS
            ? gfxhost__fail(GFXHOST_E_LIMIT, call, "GFXHOST_MAX_READBACKS (%u) readbacks not taken yet", GFXHOST_MAX_READBACKS)
            : gfxhost__fail(GFXHOST_E_LIMIT, call, "GFXHOST_MAX_TICKETS (%u) tickets outstanding", GFXHOST_MAX_TICKETS);
    }
    uint32_t slot = inst->tk_hint;
    while (inst->tk[slot].state) slot = (slot + 1) % GFXHOST_MAX_TICKETS;   // (a free one exists: tk_live < max)
    inst->tk_hint = (slot + 1) % GFXHOST_MAX_TICKETS;
    GfxhostTicketSlot *s = &inst->tk[slot];
    if (!s->gen) s->gen = 1;
    s->state = GFXHOST_TICKET_WAITING, s->user = user, s->rb = (uint8_t)(rb + 1);
    inst->tk_live++;
    GfxhostTicket t = (uint64_t)s->gen << TK_SLOT_BITS | slot;
    inst->rb[rb].t = t, inst->rb[rb].assigned = 0;
    pthread_mutex_unlock(&inst->tk_mu);
    *out = t;
    return gfxhost__ok(GFXHOST_PENDING);
}

GfxhostResult gfxhost_ticket_state(GfxhostInstance *inst, GfxhostTicket t, uint32_t *state, uint64_t *user) {
    GFXHOST__LANE("gfxhost_ticket_state", GFXHOST__ON_PR);
    static const char *call = "gfxhost_ticket_state";
    LIVE(call);
    if (!state) return gfxhost__fail(GFXHOST_E_INVALID, call, "state is NULL");
    if (t == GFXHOST_TICKET_NONE) return gfxhost__fail(GFXHOST_E_INVALID, call, "t is GFXHOST_TICKET_NONE");
    // (survives loss: a read)
    pthread_mutex_lock(&inst->tk_mu);
    if (inst->tk && !gfxhost__is_lost(inst)) rb_poll(inst);
    GfxhostTicketSlot *s = tk_find(inst, t);
    *state = s ? s->state : GFXHOST_TICKET_UNKNOWN;
    if (user) *user = s ? s->user : 0;
    pthread_mutex_unlock(&inst->tk_mu);
    return gfxhost__ok(GFXHOST_OK);
}

GfxhostResult gfxhost_readback_take(GfxhostInstance *inst, GfxhostTicket t, void *dst, uint64_t cap, GfxhostReadbackInfo *info) {
    GFXHOST__LANE("gfxhost_readback_take", GFXHOST__ON_PR);
    static const char *call = "gfxhost_readback_take";
    LIVE(call);
    if (!dst) return gfxhost__fail(GFXHOST_E_INVALID, call, "dst is NULL");
    if (t == GFXHOST_TICKET_NONE) return gfxhost__fail(GFXHOST_E_INVALID, call, "t is GFXHOST_TICKET_NONE");
    if (info && info->size < sizeof *info) return gfxhost__fail(GFXHOST_E_INVALID, call, "info->size %u too small", info->size);
    GFXHOST__ALIVE(call);
    pthread_mutex_lock(&inst->tk_mu);
    if (inst->tk) rb_poll(inst);
    GfxhostTicketSlot *s = tk_find(inst, t);
    GfxhostResult r;
    if (!s || !s->rb) {
        r = gfxhost__fail(GFXHOST_E_STALE, call, "ticket 0x%llx was never issued or is taken already", (unsigned long long)t);
    } else if (s->state == GFXHOST_TICKET_CANCELLED) {
        tk_retire(inst, s);
        r = gfxhost__fail(GFXHOST_E_STALE, call, "ticket 0x%llx was cancelled", (unsigned long long)t);
    } else if (s->state == GFXHOST_TICKET_WAITING) {
        r = gfxhost__ok(GFXHOST_PENDING);
    } else {
        GfxhostRb *b = &inst->rb[s->rb - 1];
        uint64_t pitch = (uint64_t)b->w * 4u, need = pitch * b->h;
        if (info) {
            memset(info, 0, sizeof *info);
            info->size = (uint32_t)sizeof *info;
            info->nvn_format = b->nvn_format, info->width = b->w, info->height = b->h, info->row_pitch = (uint32_t)pitch;
            info->frame = b->frame;
        }
        if (cap < need) {
            r = gfxhost__fail(GFXHOST_E_INVALID, call, "cap %llu < row_pitch * height (%llu)", (unsigned long long)cap,
                              (unsigned long long)need);
        } else {
            if (b->noncoh) {   // host-cached, not coherent: drop CPU cache lines older than the GPU copy (fence already signalled)
                VkMappedMemoryRange mr = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = b->mem, .size = VK_WHOLE_SIZE};
                vkInvalidateMappedMemoryRanges(inst->vk.dev, 1, &mr);
            }
            memcpy(dst, b->map, (size_t)need);
            tk_retire(inst, s);
            r = gfxhost__ok(GFXHOST_OK);
        }
    }
    pthread_mutex_unlock(&inst->tk_mu);
    return r;
}

// reset and destroy: every WAITING ticket becomes CANCELLED (EV_TICKET); its copy, if made, finishes unseen
void gfxhost__tickets_cancel(GfxhostInstance *inst) {
    pthread_mutex_lock(&inst->tk_mu);
    for (uint32_t i = 0; inst->tk && i < GFXHOST_MAX_READBACKS; i++) {
        GfxhostRb *b = &inst->rb[i];
        GfxhostTicketSlot *s = b->t ? tk_find(inst, b->t) : NULL;
        if (s && s->state == GFXHOST_TICKET_WAITING) {
            b->assigned = 0;
            tk_final(inst, s, b->t, GFXHOST_TICKET_CANCELLED);
        }
    }
    pthread_mutex_unlock(&inst->tk_mu);
}

// destroy, after every thread that runs frames is joined: fast leaves the GPU objects with the device (D7)
void gfxhost__tickets_fini(GfxhostInstance *inst, int fast) {
    pthread_mutex_lock(&inst->tk_mu);
    for (uint32_t i = 0; !fast && inst->vk.dev && i < GFXHOST_MAX_READBACKS; i++) {
        GfxhostRb *b = &inst->rb[i];
        if (b->inflight) vkWaitForFences(inst->vk.dev, 1, &b->fence, VK_TRUE, RB_WAIT_NS);
        rb_free_gpu(inst, b);
    }
    if (!fast && inst->rb_pool) vkDestroyCommandPool(inst->vk.dev, inst->rb_pool, NULL);
    inst->rb_pool = VK_NULL_HANDLE;
    gfxhost__free(inst->tk);
    inst->tk = NULL;
    pthread_mutex_unlock(&inst->tk_mu);
}
