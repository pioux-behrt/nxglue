// gfx-host: the present target and GfxhostHost.present_record (CONTRACTS §0 lane R, §1.13 gfxhost_vk_present_target,
// header present_record; decision D18). Each executed frame (frames.c "executed", on the thread that
// ran it) whose port set present_record gets one of the library's frame slots: its command buffer, recording, and an
// image of the presented texture's size holding a copy of that texture, layout COLOR_ATTACHMENT_OPTIMAL. The port
// draws on it from inside present_record (lane R), then the library ends the command buffer and submits it through
// its one submit wrapper (gfxhost__queue_submit: the fault point, device loss, the VkQueue lock). With no surface the
// target is where the frame ends (CONTRACTS §2.6 NONE: it executes without presenting); C3 adds the swapchain blit.
// SPDX-License-Identifier: MIT
#include "api.h"

#define GFXHOST__PT_WAIT_NS 5000000000ull   // a slot's fence: a GPU that takes longer is logged, the frame skipped

static void pt_warn(GfxhostInstance *inst, uint32_t bit, const char *fmt, const char *what, int code) {
    if (inst->pt_warned & bit) return;   // (once per kind per instance: a frame has no call to fail)
    inst->pt_warned |= bit;
    gfxhost__log(inst, GFXHOST_LOG_WARN, fmt, what, code);
}

static void slot_image_free(GfxhostInstance *inst, GfxhostPtSlot *s) {
    VkDevice d = inst->vk.dev;
    if (s->view) vkDestroyImageView(d, s->view, NULL);
    if (s->image) vkDestroyImage(d, s->image, NULL);
    if (s->mem) vkFreeMemory(d, s->mem, NULL);
    s->view = VK_NULL_HANDLE, s->image = VK_NULL_HANDLE, s->mem = VK_NULL_HANDLE;
    s->w = s->h = s->format = 0;
}

static void pt_free(GfxhostInstance *inst) {   // (under pt_mu, or before frames run)
    VkDevice d = inst->vk.dev;
    for (uint32_t i = 0; i < inst->pt_slots; i++) {
        GfxhostPtSlot *s = &inst->pt[i];
        if (s->busy) vkWaitForFences(d, 1, &s->fence, VK_TRUE, GFXHOST__PT_WAIT_NS);   // (lost: returns at once)
        slot_image_free(inst, s);
        gfxhost__rot_slot_free(inst, s);
        if (s->fence) vkDestroyFence(d, s->fence, NULL);
        if (s->acq) vkDestroySemaphore(d, s->acq, NULL);
        s->fence = VK_NULL_HANDLE, s->acq = VK_NULL_HANDLE, s->cb = VK_NULL_HANDLE, s->busy = 0;
    }
    if (inst->pt_pool) vkDestroyCommandPool(d, inst->pt_pool, NULL);   // (frees the command buffers)
    inst->pt_pool = VK_NULL_HANDLE;
    inst->pt_slots = 0;
}

// the slots: one command pool, and per slot a command buffer, a fence and an acquire semaphore. 0: made
static int pt_init(GfxhostInstance *inst) {
    VkDevice d = inst->vk.dev;
    uint32_t n = inst->frames_in_flight ? inst->frames_in_flight : 2u;   // (device policy: 2, D18)
    if (n > GFXHOST__PT_SLOTS_MAX) n = GFXHOST__PT_SLOTS_MAX;
    VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = inst->vk.qfam};
    VkResult r = vkCreateCommandPool(d, &pi, NULL, &inst->pt_pool);
    for (uint32_t i = 0; r == VK_SUCCESS && i < n; i++) {
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = inst->pt_pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        r = vkAllocateCommandBuffers(d, &ai, &inst->pt[i].cb);
        VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (r == VK_SUCCESS) r = vkCreateFence(d, &fi, NULL, &inst->pt[i].fence);
        if (r == VK_SUCCESS) r = vkCreateSemaphore(d, &si, NULL, &inst->pt[i].acq);   // (the swapchain acquire, D22)
        inst->pt_slots = i + 1;
    }
    if (r == VK_SUCCESS) return 0;
    pt_free(inst);
    inst->pt_failed = 1;
    pt_warn(inst, 1u, "frames: the %s couldn't be made (VkResult %d): present_record is not called on this instance",
            "present target's command pool, buffers or fences", (int)r);
    return -1;
}

static uint32_t mem_type(GfxhostInstance *inst, uint32_t bits) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(inst->vk.phys, &mp);
    for (int pass = 0; pass < 2; pass++)   // device-local first, then any type the image accepts
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((bits >> i & 1u) && (pass || (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
                return i;
    return UINT32_MAX;
}

// the target's format: the presented texture's when the port can render to it and the library copy into it, else
// RGBA8 (filled by a blit). *copy: 1 same format (vkCmdCopyImage), 0 blit, -1 neither (the target is cleared)
static uint32_t pick_format(GfxhostInstance *inst, uint32_t src, int *copy) {
    VkFormatProperties fp;
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                      VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    vkGetPhysicalDeviceFormatProperties(inst->vk.phys, (VkFormat)src, &fp);
    if ((fp.optimalTilingFeatures & need) == need) { *copy = 1; return src; }
    int blit = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) != 0;
    *copy = blit ? 0 : -1;
    return VK_FORMAT_R8G8B8A8_UNORM;
}

static int slot_image(GfxhostInstance *inst, GfxhostPtSlot *s, uint32_t format, uint32_t w, uint32_t h) {
    if (s->image && s->w == w && s->h == h && s->format == format) return 0;
    VkDevice d = inst->vk.dev;
    slot_image_free(inst, s);
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = (VkFormat)format, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,   // (sampled: D25)
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkResult r = vkCreateImage(d, &ci, NULL, &s->image);
    if (r == VK_SUCCESS) {
        VkMemoryRequirements mr;
        vkGetImageMemoryRequirements(d, s->image, &mr);
        VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                   .memoryTypeIndex = mem_type(inst, mr.memoryTypeBits)};
        r = ai.memoryTypeIndex == UINT32_MAX ? VK_ERROR_FEATURE_NOT_PRESENT : vkAllocateMemory(d, &ai, NULL, &s->mem);
    }
    if (r == VK_SUCCESS) r = vkBindImageMemory(d, s->image, s->mem, 0);
    if (r == VK_SUCCESS) {
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = s->image,
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = (VkFormat)format,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        r = vkCreateImageView(d, &vi, NULL, &s->view);
    }
    if (r != VK_SUCCESS) {
        slot_image_free(inst, s);
        pt_warn(inst, 2u, "frames: the present target's %s couldn't be made (VkResult %d): frames skip present_record "
                "until one can", "image", (int)r);
        return -1;
    }
    s->w = w, s->h = h, s->format = format;
    return 0;
}

static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags ss,
                    VkAccessFlags sa, VkPipelineStageFlags ds, VkAccessFlags da) {
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da,
                              .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                              .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
}

// Where the frame's crop of the presented image lands in a W x H output: fitted, centred, bars around (D22); turned
// q quarter turns (D25), so an odd q fits the crop's height to the output's width
typedef struct GfxhostPlace { int32_t sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1; } GfxhostPlace;
static GfxhostPlace place(const GfxhostOut *o, uint32_t w, uint32_t h, uint32_t W, uint32_t H, uint32_t q) {
    GfxhostPlace p;
    float c0 = o->crop[0], c1 = o->crop[1], c2 = o->crop[2], c3 = o->crop[3];
    if (!(c2 > 0.0f) || !(c3 > 0.0f) || c0 < 0.0f || c1 < 0.0f || c0 + c2 > 1.0001f || c1 + c3 > 1.0001f)
        c0 = c1 = 0.0f, c2 = c3 = 1.0f;   // (a crop outside [0,1]: the whole image)
    p.sx0 = (int32_t)(c0 * (float)w + 0.5f), p.sy0 = (int32_t)(c1 * (float)h + 0.5f);
    p.sx1 = (int32_t)((c0 + c2) * (float)w + 0.5f), p.sy1 = (int32_t)((c1 + c3) * (float)h + 0.5f);
    if (p.sx1 <= p.sx0) p.sx1 = p.sx0 + 1;
    if (p.sy1 <= p.sy0) p.sy1 = p.sy0 + 1;
    double cw = p.sx1 - p.sx0, ch = p.sy1 - p.sy0;
    if (q & 1u) { double t = cw; cw = ch, ch = t; }
    double k = (double)W / cw < (double)H / ch ? (double)W / cw : (double)H / ch;
    int32_t dw = (int32_t)(cw * k + 0.5), dh = (int32_t)(ch * k + 0.5);
    p.dx0 = ((int32_t)W - dw) / 2, p.dy0 = ((int32_t)H - dh) / 2, p.dx1 = p.dx0 + dw, p.dy1 = p.dy0 + dh;
    return p;
}

// The copy into the target: the presented image after every earlier submission on the queue (the core's frame), and
// back to GENERAL for the core's later ones; the target ends COLOR_ATTACHMENT_OPTIMAL, as §1.13 hands it out.
// copy 1: same format and size (vkCmdCopyImage); 0: a blit of pl (bars cleared first when pl doesn't cover it),
// flipped on both axes for a half turn; 2: the rotation draw of pl (srcv, an odd q; bars cleared first); -1: cleared
static void clear_bars(VkCommandBuffer cb, const GfxhostPtSlot *s, uint32_t bars) {
    VkClearColorValue c = {.float32 = {(float)(bars >> 24) / 255.0f, (float)(bars >> 16 & 0xFFu) / 255.0f,
                                       (float)(bars >> 8 & 0xFFu) / 255.0f, (float)(bars & 0xFFu) / 255.0f}};
    VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &rr);
}
static void record_copy(GfxhostInstance *inst, GfxhostPtSlot *s, VkImage src, VkImageView srcv, uint32_t w, uint32_t h,
                        int copy, const GfxhostPlace *pl, VkFilter filter, uint32_t bars, uint32_t q) {
    VkCommandBuffer cb = s->cb;
    const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, xfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    const VkPipelineStageFlags cao = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier(cb, s->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, all, 0, xfer,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    if (copy == 2) {   // (D25) an odd quarter turn: drawn
        clear_bars(cb, s, bars);
        barrier(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, xfer,
                VK_ACCESS_TRANSFER_WRITE_BIT, cao, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        barrier(cb, src, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, all, VK_ACCESS_MEMORY_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        const int32_t sr[4] = {pl->sx0, pl->sy0, pl->sx1, pl->sy1}, dr[4] = {pl->dx0, pl->dy0, pl->dx1, pl->dy1};
        gfxhost__rot_draw(inst, s, cb, srcv, VK_IMAGE_LAYOUT_GENERAL, w, h, sr, s->view, s->format, dr, q, filter);
        barrier(cb, src, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, all, 0);
        barrier(cb, s->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, cao,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, cao, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        return;
    }
    if (copy >= 0) {
        barrier(cb, src, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, all, VK_ACCESS_MEMORY_WRITE_BIT, xfer,
                VK_ACCESS_TRANSFER_READ_BIT);
        VkImageSubresourceLayers sl = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        if (copy) {
            VkImageCopy rg = {.srcSubresource = sl, .dstSubresource = sl, .extent = {w, h, 1}};
            vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
        } else {
            if (pl->dx0 > 0 || pl->dy0 > 0 || pl->dx1 < (int32_t)s->w || pl->dy1 < (int32_t)s->h) {
                clear_bars(cb, s, bars);
                barrier(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, xfer,
                        VK_ACCESS_TRANSFER_WRITE_BIT, xfer, VK_ACCESS_TRANSFER_WRITE_BIT);
            }
            int half = (q & 3u) == 2;   // (D25) a half turn: both axes flipped
            VkImageBlit rg = {.srcSubresource = sl, .srcOffsets = {{pl->sx0, pl->sy0, 0}, {pl->sx1, pl->sy1, 1}},
                              .dstSubresource = sl,
                              .dstOffsets = {{half ? pl->dx1 : pl->dx0, half ? pl->dy1 : pl->dy0, 0},
                                             {half ? pl->dx0 : pl->dx1, half ? pl->dy0 : pl->dy1, 1}}};
            vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg, filter);
        }
        barrier(cb, src, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, xfer, 0, all, 0);   // (the core's writes after)
    } else {
        static const VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
        VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rr);
    }
    barrier(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, xfer,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
}

// The frame's end on the executing thread (D18, D22), under pt_mu (vk_surface_set takes it to release a surface):
// pace, then with a present_record or a swapchain, a slot: its image filled from the presented one, present_record
// on it, then (attached) copied into the acquired swapchain image and presented.
void gfxhost__present_frame(GfxhostInstance *inst, VkImage src, uint32_t format, uint32_t w, uint32_t h) {
    GfxhostOut o;
    gfxhost__frame_pace(inst, &o);   // (the frame's pacing wait comes before its target goes to the queue, D20)
    gfxhost__readback_frame(inst, src, format, w, h);   // (C5: the presented image, before the port draws on its target)
    pthread_mutex_lock(&inst->pt_mu);
    if ((!inst->host.present_record && (!inst->sc_surface || inst->sc_lost)) || inst->pt_failed || !w || !h ||
        gfxhost__is_lost(inst) ||
        (!inst->pt_pool && pt_init(inst))) {
        pthread_mutex_unlock(&inst->pt_mu);
        return;   // (a lost device takes no work: the frame executes without a target)
    }
    VkDevice d = inst->vk.dev;
    uint32_t idx = inst->pt_next;
    GfxhostPtSlot *s = &inst->pt[idx];
    if (s->busy) {
        VkResult r = vkWaitForFences(d, 1, &s->fence, VK_TRUE, GFXHOST__PT_WAIT_NS);
        if (r != VK_SUCCESS) {
            if (r == VK_ERROR_DEVICE_LOST) gfxhost__device_lost(inst, "vkWaitForFences returned VK_ERROR_DEVICE_LOST");
            else gfxhost__log(inst, GFXHOST_LOG_WARN, "frames: present target slot %u still busy after %llu ms: this "
                              "frame skips its target", idx, (unsigned long long)(GFXHOST__PT_WAIT_NS / 1000000u));
            pthread_mutex_unlock(&inst->pt_mu);
            return;
        }
        s->busy = 0;
    }
    gfxhost__rot_slot_reset(inst, s);   // (D25: the GPU is done with the slot's last frame)
    uint32_t img = 0;
    inst->sc_frame_w = w, inst->sc_frame_h = h;   // (the extent of a swapchain whose surface gives none, D23)
    int have = gfxhost__sc_acquire(inst, s->acq, &img);   // (attached: the swapchain image this frame presents to)
    int copy;
    // (D25) q: the content's quarter turns. Without a surface the target is the presented texture's size, turned
    // with it; attached, it is the output as the user sees it: the swapchain's size, turned back by its preTransform
    const uint32_t q = o.rotation & 3u;
    uint32_t tf = pick_format(inst, format, &copy), tw = q & 1u ? h : w, th = q & 1u ? w : h;
    if (have) {   // the target is the output: the swapchain's size and format, the frame placed in it
        tf = inst->sc_format;
        tw = inst->sc_turns & 1u ? inst->sc_h : inst->sc_w, th = inst->sc_turns & 1u ? inst->sc_w : inst->sc_h;
    }
    GfxhostPlace pl = place(&o, w, h, tw, th, q);
    VkFilter filter = o.filter == GFXHOST_FILTER_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    if (have) {
        copy = gfxhost__blit_ok(inst, format, tf, &filter) ? 0 : -1;
    } else if (copy == 1 && (q || pl.sx0 || pl.sy0 || pl.sx1 != (int32_t)w || pl.sy1 != (int32_t)h)) {
        copy = gfxhost__blit_ok(inst, format, tf, &filter) ? 0 : q ? -1 : 1;   // (a crop or a turn: blitted)
    } else if (copy == 0) {
        gfxhost__blit_ok(inst, format, tf, &filter);
    }
    VkImageView srcv = VK_NULL_HANDLE;
    if (copy >= 0 && (q & 1u)) {   // (D25) an odd turn is the rotation draw: it samples the presented image
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(inst->vk.phys, (VkFormat)format, &fp);
        srcv = fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT ? gfxhost__rot_view(inst, s, src, format)
                                                                              : VK_NULL_HANDLE;
        copy = srcv ? 2 : -1;
    }
    if (copy < 0) pt_warn(inst, 4u, "frames: the presented %s %d can't be copied or blitted: the present target "
                          "is cleared to black instead", "VkFormat", (int)format);
    if (slot_image(inst, s, tf, tw, th)) {
        if (have) gfxhost__sc_stale(inst);   // (an acquired image not presented: the swapchain is remade)
        pthread_mutex_unlock(&inst->pt_mu);
        return;
    }
    if (tf != inst->pt_format || !inst->pt_gen) inst->pt_format = tf, inst->pt_gen++;   // (the first target: 1)
    inst->pt_next = (idx + 1) % inst->pt_slots;
    vkResetFences(d, 1, &s->fence);
    vkResetCommandBuffer(s->cb, 0);
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkResult r = vkBeginCommandBuffer(s->cb, &bi);
    if (r != VK_SUCCESS) {
        pt_warn(inst, 8u, "frames: %s failed (VkResult %d): this frame skips its target", "vkBeginCommandBuffer", (int)r);
        if (have) gfxhost__sc_stale(inst);
        pthread_mutex_unlock(&inst->pt_mu);
        return;
    }
    record_copy(inst, s, src, srcv, w, h, copy, &pl, filter, o.bars_rgba, q);
    if (inst->host.present_record) {
        struct GfxhostPresentNative nat = {.backend = GFXHOST_BACKEND_VULKAN, .format = tf, .cb = s->cb,
                                           .image = s->image, .view = s->view};
        GfxhostPresentTarget t = {.size = (uint32_t)sizeof t, .backend = GFXHOST_BACKEND_VULKAN, .width = tw,
                                  .height = th, .frame_slot = idx, .frame_slots = inst->pt_slots,
                                  .format_generation = inst->pt_gen, .native = &nat};
        uint32_t was = gfxhost__lane_enter(GFXHOST__LANE_R);
        inst->host.present_record(inst->host.host_ctx, &t);
        gfxhost__lane_leave(was);
    }
    if (have) gfxhost__sc_record(inst, s, s->cb, img);   // the target into the swapchain image, PRESENT_SRC
    r = vkEndCommandBuffer(s->cb);
    if (r != VK_SUCCESS) {
        pt_warn(inst, 16u, "frames: %s failed (VkResult %d): the frame's target is not submitted", "vkEndCommandBuffer", (int)r);
        if (have) gfxhost__sc_stale(inst);
        pthread_mutex_unlock(&inst->pt_mu);
        return;
    }
    const VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSemaphore done = have ? inst->sc_done[img] : VK_NULL_HANDLE;
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = have ? 1u : 0u,
                       .pWaitSemaphores = &s->acq, .pWaitDstStageMask = &ws, .commandBufferCount = 1,
                       .pCommandBuffers = &s->cb, .signalSemaphoreCount = have ? 1u : 0u, .pSignalSemaphores = &done};
    r = gfxhost__queue_submit(inst, 1, &si, s->fence);
    s->busy = r == VK_SUCCESS;
    if (r != VK_SUCCESS && r != VK_ERROR_DEVICE_LOST)
        pt_warn(inst, 32u, "frames: %s failed (VkResult %d): the frame's target is dropped", "the present target's submit", (int)r);
    if (have && r == VK_SUCCESS) gfxhost__sc_present(inst, img);
    else if (have) gfxhost__sc_stale(inst);
    pthread_mutex_unlock(&inst->pt_mu);
}

void gfxhost__present_fini(GfxhostInstance *inst) {
    if (!inst->vk.dev) return;
    pthread_mutex_lock(&inst->pt_mu);
    gfxhost__sc_release(inst);   // (waits the slots; the last surface set is released here)
    pt_free(inst);
    gfxhost__rot_fini(inst);
    pthread_mutex_unlock(&inst->pt_mu);
}

int gfxhost__blit_ok(GfxhostInstance *inst, uint32_t src, uint32_t dst, VkFilter *filter) {
    VkFormatProperties a, b;
    vkGetPhysicalDeviceFormatProperties(inst->vk.phys, (VkFormat)src, &a);
    vkGetPhysicalDeviceFormatProperties(inst->vk.phys, (VkFormat)dst, &b);
    if (!(a.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)) *filter = VK_FILTER_NEAREST;
    return (a.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (b.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
}

// (attached, under pt_mu) the slot's target, COLOR_ATTACHMENT_OPTIMAL after present_record, copied into swapchain
// image img, which ends PRESENT_SRC; turned by the swapchain's preTransform (D25: a half turn is a flipped blit, a
// quarter turn the rotation draw)
void gfxhost__sc_record(GfxhostInstance *inst, GfxhostPtSlot *s, VkCommandBuffer cb, uint32_t img) {
    const VkPipelineStageFlags xfer = VK_PIPELINE_STAGE_TRANSFER_BIT, cao = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkPipelineStageFlags frag = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    VkImage target = s->image;
    const uint32_t c = inst->sc_turns & 3u;
    VkImageView dv = c & 1u ? gfxhost__rot_view(inst, s, inst->sc_img[img], inst->sc_format) : VK_NULL_HANDLE;
    if (dv) {
        barrier(cb, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, cao,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, frag, VK_ACCESS_SHADER_READ_BIT);
        barrier(cb, inst->sc_img[img], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, cao, 0, cao,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        const int32_t sr[4] = {0, 0, (int32_t)s->w, (int32_t)s->h}, dr[4] = {0, 0, (int32_t)inst->sc_w, (int32_t)inst->sc_h};
        gfxhost__rot_draw(inst, s, cb, s->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, s->w, s->h, sr, dv,
                          inst->sc_format, dr, c, VK_FILTER_NEAREST);
        barrier(cb, inst->sc_img[img], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, cao,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
        return;
    }
    if (c & 1u) {   // (no view for the image: cleared rather than shown sideways; logged once)
        pt_warn(inst, 64u, "frames: the %s couldn't be made (VkResult %d): the swapchain image is cleared instead",
                "rotation draw's view of the swapchain image", 0);
        static const VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
        VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier(cb, inst->sc_img[img], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, xfer, 0, xfer,
                VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdClearColorImage(cb, inst->sc_img[img], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rr);
        barrier(cb, inst->sc_img[img], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, xfer,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
        return;
    }
    barrier(cb, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, xfer, VK_ACCESS_TRANSFER_READ_BIT);
    barrier(cb, inst->sc_img[img], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, xfer, 0, xfer,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageSubresourceLayers sl = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    if (c == 2) {   // (a half turn: both axes flipped; the swapchain's format allows blits when sc_make chose it)
        const int32_t W = (int32_t)inst->sc_w, H = (int32_t)inst->sc_h;
        VkImageBlit bl = {.srcSubresource = sl, .srcOffsets = {{0, 0, 0}, {W, H, 1}},
                          .dstSubresource = sl, .dstOffsets = {{W, H, 0}, {0, 0, 1}}};
        vkCmdBlitImage(cb, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, inst->sc_img[img],
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
    } else {
        VkImageCopy rg = {.srcSubresource = sl, .dstSubresource = sl, .extent = {inst->sc_w, inst->sc_h, 1}};
        vkCmdCopyImage(cb, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, inst->sc_img[img], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
    }
    barrier(cb, inst->sc_img[img], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, xfer,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
}
