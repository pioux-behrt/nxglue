// White-box tests of the rotation on the present path (src/api/rotate.c): the rotation draw turns a
// small image with a distinct value per pixel by one and three quarter turns clockwise, read back exactly (NEAREST);
// the transform mapping; and a swapchain made with a forced quarter turn presents through the draw.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"
#include "nvnscript.h"

static uint32_t mem_type(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits >> i & 1u) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static VkImage image(VkDevice d, VkPhysicalDevice pd, uint32_t w, uint32_t h, VkImageUsageFlags u, VkDeviceMemory *m) {
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                             .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = u };
    VkImage img;
    CHECK(vkCreateImage(d, &ci, NULL, &img) == VK_SUCCESS);
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(d, img, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = mem_type(pd, mr.memoryTypeBits, 0) };
    CHECK(vkAllocateMemory(d, &ai, NULL, m) == VK_SUCCESS);
    CHECK(vkBindImageMemory(d, img, *m, 0) == VK_SUCCESS);
    return img;
}
static void bar(VkCommandBuffer cb, VkImage i, VkImageLayout a, VkImageLayout b) {
    VkImageMemoryBarrier m = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = a,
                               .newLayout = b, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = i,
                               .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &m);
}

// src 4 x 2, a value per pixel; dst 2 x 4. Clockwise q = 1: dst(x, y) = src(y, 1 - x); q = 3: dst(x, y) = src(3 - y, x)
static void t_lib_rotate_draw_exact(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    VkDevice d = inst->vk.dev;
    VkPhysicalDevice pd = inst->vk.phys;
    VkDeviceMemory sm, dm, bm;
    VkImage src = image(d, pd, 4, 2, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &sm);
    VkImage dst = image(d, pd, 2, 4, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &dm);
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64,
                              .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkBuffer buf;
    CHECK(vkCreateBuffer(d, &bi, NULL, &buf) == VK_SUCCESS);
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(d, buf, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = mem_type(pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    CHECK(ai.memoryTypeIndex != UINT32_MAX);
    CHECK(vkAllocateMemory(d, &ai, NULL, &bm) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(d, buf, bm, 0) == VK_SUCCESS);
    uint32_t *px = NULL;
    CHECK(vkMapMemory(d, bm, 0, VK_WHOLE_SIZE, 0, (void **)&px) == VK_SUCCESS);
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = dst,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                 .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView dv;
    CHECK(vkCreateImageView(d, &vi, NULL, &dv) == VK_SUCCESS);
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = inst->vk.qfam };
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(d, &pi, NULL, &pool) == VK_SUCCESS);
    for (uint32_t q = 1; q <= 3; q += 2) {
        for (uint32_t i = 0; i < 8; i++) px[i] = 0xFF000000u | ((i + 1u) * 16u);   // R = 16 .. 128
        VkCommandBufferAllocateInfo ca = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        VkCommandBuffer cb;
        CHECK(vkAllocateCommandBuffers(d, &ca, &cb) == VK_SUCCESS);
        VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        vkBeginCommandBuffer(cb, &cbi);
        bar(cb, src, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy up = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { 4, 2, 1 } };
        vkCmdCopyBufferToImage(cb, buf, src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &up);
        bar(cb, src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        bar(cb, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        GfxhostPtSlot slot;
        memset(&slot, 0, sizeof slot);
        VkImageView sv = gfxhost__rot_view(inst, &slot, src, VK_FORMAT_R8G8B8A8_UNORM);
        CHECK(sv != VK_NULL_HANDLE);
        const int32_t sr[4] = { 0, 0, 4, 2 }, dr[4] = { 0, 0, 2, 4 };
        CHECK_EQ(gfxhost__rot_draw(inst, &slot, cb, sv, VK_IMAGE_LAYOUT_GENERAL, 4, 2, sr, dv, VK_FORMAT_R8G8B8A8_UNORM,
                                   dr, q, VK_FILTER_NEAREST), 0);
        bar(cb, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy down = { .bufferOffset = 32, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                   .imageExtent = { 2, 4, 1 } };
        vkCmdCopyImageToBuffer(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &down);
        vkEndCommandBuffer(cb);
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
        CHECK(gfxhost__queue_submit(inst, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS);
        vkDeviceWaitIdle(d);
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 2; x++) {
                uint32_t sx = q == 1 ? y : 3 - y, sy = q == 1 ? 1 - x : x;
                EXPECT_EQ(px[8 + y * 2 + x], px[sy * 4 + sx]);
            }
        gfxhost__rot_slot_free(inst, &slot);
        vkFreeCommandBuffers(d, pool, 1, &cb);
    }
    vkDestroyCommandPool(d, pool, NULL);
    vkDestroyImageView(d, dv, NULL);
    vkUnmapMemory(d, bm);
    vkDestroyBuffer(d, buf, NULL);
    vkFreeMemory(d, bm, NULL);
    vkDestroyImage(d, src, NULL);
    vkDestroyImage(d, dst, NULL);
    vkFreeMemory(d, sm, NULL);
    vkFreeMemory(d, dm, NULL);
    b2_destroy(&e);
}

static void t_lib_rotate_transform_turns(void) {   // D25: the pure rotations, mirrored ones by their rotation part
    EXPECT_EQ(gfxhost__turns_of_transform(VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR), 0);
    EXPECT_EQ(gfxhost__turns_of_transform(VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR), 1);
    EXPECT_EQ(gfxhost__turns_of_transform(VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR), 2);
    EXPECT_EQ(gfxhost__turns_of_transform(VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR), 3);
    EXPECT_EQ(gfxhost__turns_of_transform(VK_SURFACE_TRANSFORM_INHERIT_BIT_KHR), 0);
}

// D25: a swapchain whose display is turned a quarter (forced: a headless surface has no turn) gets the target as the
// user sees it, the swapchain's size swapped, and presents through the rotation draw
static const char *const g_sexts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME };
static GfxhostVkConfig g_svk = { .size = sizeof g_svk, .instance_extension_count = 2, .instance_extensions = g_sexts };
static uint32_t g_tw, g_th;
static int g_calls;
static void seen(void *ctx, const GfxhostPresentTarget *t) { (void)ctx; g_calls++, g_tw = t->width, g_th = t->height; }
static void t_lib_rotate_swapchain_quarter_turn(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.cfg.vk = &g_svk;
    e.host.present_record = seen;
    NvsScript *s = nvs_frames_start(&e);
    GfxhostInstance *inst = e.inst;
    VkInstance vki = gfxhost_vk_instance(inst);
    PFN_vkCreateHeadlessSurfaceEXT mk = (PFN_vkCreateHeadlessSurfaceEXT)vkGetInstanceProcAddr(vki, "vkCreateHeadlessSurfaceEXT");
    CHECK(mk != NULL);
    VkHeadlessSurfaceCreateInfoEXT ci = { .sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    VkSurfaceKHR sf;
    CHECK(mk(vki, &ci, NULL, &sf) == VK_SUCCESS);
    inst->test_force_turns = 1 + 1;   // (one quarter turn)
    CHECK_RES(gfxhost_vk_surface_set(inst, sf, 96, 48), GFXHOST_OK);
    EXPECT_EQ(inst->sc_turns, 1);
    nvs_present(s, 2);
    CHECK_EQ(gfxhost_test_run_frames(inst, 2), 2);
    EXPECT_EQ(g_calls, 2);
    EXPECT_EQ(g_tw, 48);                       // the swapchain is 96 x 48; the user sees it turned: 48 x 96
    EXPECT_EQ(g_th, 96);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    inst->test_force_turns = 2 + 1;            // a half turn: the flipped blit
    CHECK_RES(gfxhost_vk_surface_set(inst, sf, 96, 48), GFXHOST_OK);
    EXPECT_EQ(inst->sc_turns, 2);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(inst, 1), 1);
    EXPECT_EQ(g_tw, 96);
    EXPECT_EQ(g_th, 48);
    CHECK_RES(gfxhost_vk_surface_set(inst, VK_NULL_HANDLE, 0, 0), GFXHOST_OK);
    vkDestroySurfaceKHR(vki, sf, NULL);
    nvs_close(s);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_rotate_draw_exact, "CONTRACTS §1.6 present_set rotation (clockwise); "),
    TH_CASE(t_lib_rotate_transform_turns, " (currentTransform)"),
    TH_CASE(t_lib_rotate_swapchain_quarter_turn, "CONTRACTS §1.6 rotation with currentTransform; "),
};
TH_MAIN(cases)
