// gfx-host: the surface and the library's swapchain (CONTRACTS §1.4 vk_surface_set, §2.6; decisions
// D17, D22, D24). The port owns every surface; the library makes the swapchain on it (the GFXHOST_VK_PRESENT mode,
// MAILBOX by default; the library's format pick)
// and presents the frame's target into it (present.c). vk_surface_set releases the previous surface before it
// returns, OK or not: the frames in flight (the present target's slots, at most frames_in_flight) are waited, never
// the whole GPU, and the swapchain on it is destroyed. Everything here runs under inst->pt_mu, the lock the frame's
// end holds (present.c), so a surface change and a frame never overlap.
// SPDX-License-Identifier: MIT
#include "api.h"

#define CALL "gfxhost_vk_surface_set"
#define GFXHOST__SC_ACQUIRE_NS 1000000000ull   // an acquire that takes longer: the frame isn't presented (logged)

static void wait_slots(GfxhostInstance *inst) {
    for (uint32_t i = 0; i < inst->pt_slots; i++) {
        GfxhostPtSlot *s = &inst->pt[i];
        if (!s->busy) continue;
        vkWaitForFences(inst->vk.dev, 1, &s->fence, VK_TRUE, 5000000000ull);   // (lost: returns at once)
        s->busy = 0;
    }
}

static void sc_destroy(GfxhostInstance *inst) {
    VkDevice d = inst->vk.dev;
    for (uint32_t i = 0; i < inst->sc_count; i++)
        if (inst->sc_done[i]) vkDestroySemaphore(d, inst->sc_done[i], NULL), inst->sc_done[i] = VK_NULL_HANDLE;
    if (inst->sc) vkDestroySwapchainKHR(d, inst->sc, NULL);
    inst->sc = VK_NULL_HANDLE;
    inst->sc_count = 0, inst->sc_stale = 0;
    __atomic_store_n(&inst->sc_format, 0u, __ATOMIC_RELAXED);   // (gfxhost_vk_handles' present_format)
    inst->sc_mode = 0;
    gfxhost__refresh_set(inst, 0);   // (no display: the nominal refresh, D20)
}

void gfxhost__sc_release(GfxhostInstance *inst) {
    wait_slots(inst);
    sc_destroy(inst);
    inst->sc_surface = VK_NULL_HANDLE;
    inst->sc_lost = 0;
}

static GfxhostResult vk_fail(const char *call, VkResult r, const char *what) {
    if (r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY)
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "%s: out of memory (VkResult %d)", what, (int)r);
    return gfxhost__fail(GFXHOST_E_NO_PRESENT, call, "%s: VkResult %d", what, (int)r);
}

// The swapchain on inst->sc_surface: FIFO; B8G8R8A8_UNORM or R8G8B8A8_UNORM in sRGB-nonlinear when offered, else the
// first format; the surface's extent, or the size the port gave where the surface leaves it open; one image over the
// minimum; no pre-rotation (rotation is a draw, later: D22). The old one is gone already (sc_destroy).
static GfxhostResult sc_make(GfxhostInstance *inst, const char *call) {
    VkPhysicalDevice pd = inst->vk.phys;
    VkSurfaceKHR sf = inst->sc_surface;
    VkSurfaceCapabilitiesKHR caps;
    VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, sf, &caps);
    if (r != VK_SUCCESS) return vk_fail(call, r, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return gfxhost__fail(GFXHOST_E_NO_PRESENT, call, "the surface's images can't be copied into (no TRANSFER_DST usage)");
    VkSurfaceFormatKHR fm[64];
    uint32_t nf = 64;
    r = vkGetPhysicalDeviceSurfaceFormatsKHR(pd, sf, &nf, fm);
    if (r < 0) return vk_fail(call, r, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    if (!nf) return gfxhost__fail(GFXHOST_E_NO_PRESENT, call, "the surface offers no format");
    VkSurfaceFormatKHR pick = fm[0];
    for (int pass = 0; pass < 2; pass++) {
        VkFormat want = pass ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
        int found = 0;
        for (uint32_t i = 0; i < nf && !found; i++)
            if (fm[i].format == want && fm[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) pick = fm[i], found = 1;
        if (found) break;
    }
    VkExtent2D ex = caps.currentExtent;
    if (ex.width == UINT32_MAX) {   // (open: the port's size, else, for create's surface, the presented texture's)
        ex.width = inst->sc_req_w, ex.height = inst->sc_req_h;
        if (!ex.width || !ex.height) ex.width = inst->sc_frame_w, ex.height = inst->sc_frame_h;
        if (!ex.width || !ex.height) {
            inst->sc_stale = 1;
            return GFXHOST_OK;
        }
        if (ex.width < caps.minImageExtent.width) ex.width = caps.minImageExtent.width;
        if (ex.height < caps.minImageExtent.height) ex.height = caps.minImageExtent.height;
        if (caps.maxImageExtent.width && ex.width > caps.maxImageExtent.width) ex.width = caps.maxImageExtent.width;
        if (caps.maxImageExtent.height && ex.height > caps.maxImageExtent.height) ex.height = caps.maxImageExtent.height;
    }
    if (!ex.width || !ex.height) {   // (a minimised window: no swapchain until the next frame finds a size)
        inst->sc_stale = 1;
        return GFXHOST_OK;
    }
    uint32_t n = caps.minImageCount + 1;
    if (caps.maxImageCount && n > caps.maxImageCount) n = caps.maxImageCount;
    if (n > GFXHOST__SC_MAX) n = GFXHOST__SC_MAX;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    static const VkCompositeAlphaFlagBitsKHR alphas[4] = {
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR };
    for (int i = 3; i >= 0; i--)
        if (caps.supportedCompositeAlpha & alphas[i]) alpha = alphas[i];
    // (D25) pre-rotated: preTransform = currentTransform when it is a pure rotation the surface takes (a quarter turn
    // also needs the images as colour attachments, for the rotation draw); else identity, and the compositor turns
    VkSurfaceTransformFlagBitsKHR cur = caps.currentTransform;
    const VkSurfaceTransformFlagsKHR pure = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
                                            VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    uint32_t turns = gfxhost__turns_of_transform(cur);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkSurfaceTransformFlagBitsKHR pre;
    if ((cur & pure) && (caps.supportedTransforms & cur) &&
        (!(turns & 1u) || (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))) {
        pre = cur;
        if (turns & 1u) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    } else {
        pre = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : cur;
        turns = 0;
    }
#ifdef GFXHOST_TESTING
    if (inst->test_force_turns) {   // (white-box: the turn a rotated display would ask for, on a headless surface)
        turns = (inst->test_force_turns - 1u) & 3u;
        if ((turns & 1u) && (caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
#endif
    uint32_t modes[16], nm = 16;   // (D24) the present mode: the GFXHOST_VK_PRESENT knob among the surface's
    if (vkGetPhysicalDeviceSurfacePresentModesKHR(pd, sf, &nm, (VkPresentModeKHR *)modes) < 0) nm = 0;
    int known;
    const char *knob = gfxhost__setting_lookup(inst, "GFXHOST_VK_PRESENT", NULL);
    VkPresentModeKHR mode = (VkPresentModeKHR)gfxhost__present_mode_pick(knob, modes, nm, &known);
    if (!known && !inst->sc_knob_warned++)
        gfxhost__log(inst, GFXHOST_LOG_WARN, "surface: GFXHOST_VK_PRESENT=%s is not mailbox, fifo or immediate: the "
                     "default (mailbox) is used", knob);
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = sf,
                                   .minImageCount = n, .imageFormat = pick.format, .imageColorSpace = pick.colorSpace,
                                   .imageExtent = ex, .imageArrayLayers = 1,
                                   .imageUsage = usage,
                                   .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, .preTransform = pre,
                                   .compositeAlpha = alpha, .presentMode = mode, .clipped = VK_TRUE};
    r = vkCreateSwapchainKHR(inst->vk.dev, &ci, NULL, &inst->sc);
    if (r != VK_SUCCESS) {
        inst->sc = VK_NULL_HANDLE;
        return vk_fail(call, r, "vkCreateSwapchainKHR");
    }
    uint32_t got = GFXHOST__SC_MAX;
    r = vkGetSwapchainImagesKHR(inst->vk.dev, inst->sc, &got, inst->sc_img);
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    inst->sc_count = r >= 0 ? got : 0;
    for (uint32_t i = 0; r >= 0 && i < inst->sc_count; i++) {
        r = vkCreateSemaphore(inst->vk.dev, &si, NULL, &inst->sc_done[i]);
        if (r != VK_SUCCESS) inst->sc_done[i] = VK_NULL_HANDLE;
    }
    if (r < 0 || r == VK_INCOMPLETE) {
        sc_destroy(inst);
        return vk_fail(call, r < 0 ? r : VK_ERROR_INITIALIZATION_FAILED, "the swapchain's images or semaphores");
    }
    inst->sc_w = ex.width, inst->sc_h = ex.height, inst->sc_mode = (uint32_t)mode, inst->sc_turns = turns;
    __atomic_store_n(&inst->sc_format, (uint32_t)pick.format, __ATOMIC_RELAXED);
    // (D24) the display's refresh for the display clock: the swapchain's where the device says (GOOGLE display
    // timing), else the nominal one stays
    uint64_t refresh = 0;
    if (inst->vk.display_timing) {
        PFN_vkGetRefreshCycleDurationGOOGLE rc =
            (PFN_vkGetRefreshCycleDurationGOOGLE)vkGetDeviceProcAddr(inst->vk.dev, "vkGetRefreshCycleDurationGOOGLE");
        VkRefreshCycleDurationGOOGLE d = {0};
        if (rc && rc(inst->vk.dev, inst->sc, &d) == VK_SUCCESS) refresh = d.refreshDuration;
    }
    int measured = refresh && gfxhost__refresh_set(inst, refresh);
    if (!measured) gfxhost__refresh_set(inst, 0);
    static const char *const mname[4] = { "IMMEDIATE", "MAILBOX", "FIFO", "FIFO_RELAXED" };
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "surface: swapchain %ux%u, VkFormat %d, %u images (%s), refresh %.3f ms (%s)",
                 ex.width, ex.height, (int)pick.format, inst->sc_count, (uint32_t)mode < 4 ? mname[mode] : "?",
                 (double)gfxhost__refresh_ns(inst) / 1e6, measured ? "the display's" : "nominal");
    return GFXHOST_OK;
}

static void remake(GfxhostInstance *inst) {   // (the frame's end: out of date / suboptimal; logged, never a call error)
    wait_slots(inst);
    sc_destroy(inst);
    GfxhostResult r = sc_make(inst, CALL);
    if (r) gfxhost__log(inst, GFXHOST_LOG_WARN, "surface: the swapchain couldn't be remade (%s): frames execute "
                        "without presenting until vk_surface_set", gfxhost_result_name(r)), inst->sc_lost = 1;
}

static void surface_lost(GfxhostInstance *inst) {   // §2.6: ATTACHED -> NONE until the port sets one again
    gfxhost__log(inst, GFXHOST_LOG_WARN, "surface: VK_ERROR_SURFACE_LOST_KHR: frames execute without presenting until "
                 "the next gfxhost_vk_surface_set (which releases this surface)");
    inst->sc_lost = 1;
}

void gfxhost__sc_stale(GfxhostInstance *inst) { inst->sc_stale = 1; }

int gfxhost__sc_acquire(GfxhostInstance *inst, VkSemaphore acq, uint32_t *img) {
    if (!inst->sc_surface || inst->sc_lost) return 0;
    if (inst->sc_stale || !inst->sc) remake(inst);
    for (int tries = 0; inst->sc && !inst->sc_lost && tries < 2; tries++) {
        VkResult r = vkAcquireNextImageKHR(inst->vk.dev, inst->sc, GFXHOST__SC_ACQUIRE_NS, acq, VK_NULL_HANDLE, img);
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
            if (r == VK_SUBOPTIMAL_KHR) inst->sc_stale = 1;   // (presented, then remade at the next frame)
            return *img < inst->sc_count;
        }
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { remake(inst); continue; }
        if (r == VK_ERROR_SURFACE_LOST_KHR) surface_lost(inst);
        else if (r == VK_ERROR_DEVICE_LOST) gfxhost__device_lost(inst, "vkAcquireNextImageKHR returned VK_ERROR_DEVICE_LOST");
        else gfxhost__log(inst, GFXHOST_LOG_WARN, "surface: vkAcquireNextImageKHR: VkResult %d: this frame isn't presented", (int)r);
        return 0;
    }
    return 0;
}

void gfxhost__sc_present(GfxhostInstance *inst, uint32_t img) {
    VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
                           .pWaitSemaphores = &inst->sc_done[img], .swapchainCount = 1, .pSwapchains = &inst->sc,
                           .pImageIndices = &img};
    VkResult r = gfxhost__queue_present(inst, &pi);
    if (r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) inst->sc_stale = 1;
    else if (r == VK_ERROR_SURFACE_LOST_KHR) surface_lost(inst);
    else if (r != VK_SUCCESS && r != VK_ERROR_DEVICE_LOST)
        gfxhost__log(inst, GFXHOST_LOG_WARN, "surface: vkQueuePresentKHR: VkResult %d", (int)r);
}

GfxhostResult gfxhost_vk_surface_set(GfxhostInstance *inst, VkSurfaceKHR surface, uint32_t w, uint32_t h) {
    GFXHOST__LANE(CALL, GFXHOST__ON_P);
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "inst is NULL or not a live instance");
    if (surface && (!w || !h)) return gfxhost__fail(GFXHOST_E_INVALID, CALL, "a surface with the size %ux%u", w, h);
    GFXHOST__ALIVE(CALL);
    pthread_mutex_lock(&inst->pt_mu);
    gfxhost__sc_release(inst);   // (the release point, OK or not: the old surface is never used after this)
    if (!surface) {
        pthread_mutex_unlock(&inst->pt_mu);
        return gfxhost__ok(GFXHOST_OK);
    }
    if (!inst->vk.swapchain) {
        pthread_mutex_unlock(&inst->pt_mu);
        return gfxhost__fail(GFXHOST_E_NO_PRESENT, CALL, "the device picked at create has no VK_KHR_swapchain");
    }
    VkBool32 ok = VK_FALSE;
    VkResult vr = vkGetPhysicalDeviceSurfaceSupportKHR(inst->vk.phys, inst->vk.qfam, surface, &ok);
    if (vr != VK_SUCCESS || !ok) {
        pthread_mutex_unlock(&inst->pt_mu);
        return gfxhost__fail(GFXHOST_E_NO_PRESENT, CALL, "the device picked at create can't present to this surface "
                             "(VkResult %d): destroy and create with GfxhostVkConfig.surface", (int)vr);
    }
    GfxhostResult r = gfxhost__sc_attach(inst, surface, w, h, CALL);
    pthread_mutex_unlock(&inst->pt_mu);
    return r ? r : gfxhost__ok(GFXHOST_OK);
}

// ATTACHED to s (under pt_mu, or at create before any frame): the swapchain made now, or at the next present when
// the size isn't known yet. On an error s is not attached (call has set last_error)
GfxhostResult gfxhost__sc_attach(GfxhostInstance *inst, VkSurfaceKHR s, uint32_t w, uint32_t h, const char *call) {
    inst->sc_surface = s, inst->sc_req_w = w, inst->sc_req_h = h;
    GfxhostResult r = sc_make(inst, call);
    if (r) inst->sc_surface = VK_NULL_HANDLE;
    return r;
}
