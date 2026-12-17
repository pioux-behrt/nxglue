// White-box tests of the HUD layers' GPU side (src/nvn/vulkan/hud_layers_vk.c, gfxhost_hud.h, CONTRACTS §1.32): a
// solid "game" frame, then the layers drawn over it exactly as the present path records them (uploads outside the
// rendering, the quads inside), read back and compared with golden values: no layer -> the frame unchanged; an 8x8
// red sprite at the bottom-right at alpha 1 and 0.5; a fade to 0 (half-way, then gone); an atlas cell at scale 2 with
// no bleed from its neighbour; a freed image draws nothing. The device is the test's own (lavapipe).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "../../src/nvn/vulkan/hud_layers_vk.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define W 64u
#define H 32u
#define MS 1000000ull
static const uint8_t GAME[4] = {51, 102, 153, 255};   // the clear colour (0.2, 0.4, 0.6, 1)

static VkInstance vi;
static VkPhysicalDevice pd;
static VkDevice dev;
static VkQueue q;
static uint32_t qfam;
static VkImage target;
static VkImageView target_view;
static VkBuffer rb;
static VkDeviceMemory target_mem, rb_mem;
static uint8_t *rb_px;
static VkCommandPool pool;
static uint64_t seq_done;
static uint64_t t_pending(void) { return seq_done + 1; }
static uint64_t t_completed(void) { return seq_done; }
static void t_wait(uint64_t s) { (void)s; vkDeviceWaitIdle(dev); }
static HudGpuCtx ctx;

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits >> i & 1u) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static void setup(void) {
    CHECK(chdir(th_tmpdir()) == 0);   // (the core's SPIR-V disk cache goes to cache/ under the cwd: the case's own dir)
    VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    CHECK(vkCreateInstance(&ici, NULL, &vi) == VK_SUCCESS);
    uint32_t n = 1;
    VkResult r = vkEnumeratePhysicalDevices(vi, &n, &pd);
    CHECK((r == VK_SUCCESS || r == VK_INCOMPLETE) && n >= 1);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    VkQueueFamilyProperties qp[16];
    if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp);
    qfam = UINT32_MAX;
    for (uint32_t i = 0; i < nq && qfam == UINT32_MAX; i++)
        if (qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) qfam = i;
    CHECK(qfam != UINT32_MAX);
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1,
                                   .pQueuePriorities = &prio};
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .dynamicRendering = VK_TRUE, .synchronization2 = VK_TRUE};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f13, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci};
    CHECK(vkCreateDevice(pd, &dci, NULL, &dev) == VK_SUCCESS);
    vkGetDeviceQueue(dev, qfam, 0, &q);
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    CHECK(vkCreateImage(dev, &ci, NULL, &target) == VK_SUCCESS);
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, target, &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                .memoryTypeIndex = mem_type(mr.memoryTypeBits, 0)};
    CHECK(vkAllocateMemory(dev, &mai, NULL, &target_mem) == VK_SUCCESS);
    CHECK(vkBindImageMemory(dev, target, target_mem, 0) == VK_SUCCESS);
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = target, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    CHECK(vkCreateImageView(dev, &vci, NULL, &target_view) == VK_SUCCESS);
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = W * H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateBuffer(dev, &bi, NULL, &rb) == VK_SUCCESS);
    vkGetBufferMemoryRequirements(dev, rb, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(mai.memoryTypeIndex != UINT32_MAX);
    CHECK(vkAllocateMemory(dev, &mai, NULL, &rb_mem) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(dev, rb, rb_mem, 0) == VK_SUCCESS);
    CHECK(vkMapMemory(dev, rb_mem, 0, VK_WHOLE_SIZE, 0, (void **)&rb_px) == VK_SUCCESS);
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qfam,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool) == VK_SUCCESS);
    ctx = (HudGpuCtx){.dev = dev, .phys = pd, .fmt = VK_FORMAT_R8G8B8A8_UNORM, .ext = {W, H},
                      .pending_seq = t_pending, .completed_seq = t_completed, .wait_seq = t_wait,
                      .barrier2 = vkCmdPipelineBarrier2};
    gfxhost__hud_layers_reset();
}
static void teardown(void) {
    vkDeviceWaitIdle(dev);
    gfxhost__hud_layers_gpu_release(&ctx);
    vkDestroyCommandPool(dev, pool, NULL);
    vkUnmapMemory(dev, rb_mem);
    vkDestroyBuffer(dev, rb, NULL);
    vkFreeMemory(dev, rb_mem, NULL);
    vkDestroyImageView(dev, target_view, NULL);
    vkDestroyImage(dev, target, NULL);
    vkFreeMemory(dev, target_mem, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(vi, NULL);
}
static void bar(VkCommandBuffer cb, VkImageLayout a, VkImageLayout b) {
    VkImageMemoryBarrier2 m = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, .oldLayout = a,
                               .newLayout = b, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = target, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &m};
    vkCmdPipelineBarrier2(cb, &di);
}
// One frame: the game frame (a clear), then, when `layers`, what device.c's present does while the layers are live
static HudLayerSnap snap;
static void frame(bool layers, uint64_t now) {
    VkCommandBufferAllocateInfo ca = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(dev, &ca, &cb) == VK_SUCCESS);
    VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &cbi);
    bar(cb, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    if (layers) {
        gfxhost__hud_layers_frame(now, 0, 0, (float)W, (float)H, &snap);
        if (snap.nup) gfxhost__hud_layers_upload(&ctx, cb, &snap);   // (device.c: with the rendering suspended)
    }
    VkRenderingAttachmentInfo att = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = target_view,
                                     .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                     .clearValue = {.color = {.float32 = {0.2f, 0.4f, 0.6f, 1.0f}}}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {W, H}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &att};
    vkCmdBeginRendering(cb, &ri);
    if (layers) gfxhost__hud_layers_record(&ctx, cb, &snap);
    vkCmdEndRendering(cb);
    bar(cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy cp = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {W, H, 1}};
    vkCmdCopyImageToBuffer(cb, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &cp);
    CHECK(vkEndCommandBuffer(cb) == VK_SUCCESS);
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    CHECK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS);
    CHECK(vkQueueWaitIdle(q) == VK_SUCCESS);
    seq_done++;
    vkFreeCommandBuffers(dev, pool, 1, &cb);
}
static const uint8_t *at(uint32_t x, uint32_t y) { return rb_px + (y * W + x) * 4; }
static bool near_px(const uint8_t *p, const uint8_t *want) {
    for (int i = 0; i < 4; i++)
        if (abs((int)p[i] - (int)want[i]) > 2) return false;
    return true;
}
// Every pixel: inside [x0, x1) x [y0, y1) `in`, outside the game colour; returns the first mismatch's index or -1
static long check_rect(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, const uint8_t *in) {
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {
            bool inside = x >= x0 && x < x1 && y >= y0 && y < y1;
            if (!near_px(at(x, y), inside ? in : GAME)) {
                const uint8_t *p = at(x, y);
                th__report(__FILE__, __LINE__, "pixel (%u, %u) = %u %u %u %u, want %u %u %u %u", x, y, p[0], p[1], p[2], p[3],
                           (inside ? in : GAME)[0], (inside ? in : GAME)[1], (inside ? in : GAME)[2], (inside ? in : GAME)[3]);
                return (long)(y * W + x);
            }
        }
    return -1;
}
static uint32_t red_image(void) {
    static uint8_t px[8 * 8 * 4];
    for (int i = 0; i < 64; i++) px[i * 4] = 255, px[i * 4 + 1] = 0, px[i * 4 + 2] = 0, px[i * 4 + 3] = 255;
    uint32_t id = 0;
    CHECK(gfxhost_hud_image(NULL, px, 8, 8, &id) == 0 && id);
    return id;
}
static GfxhostHudSprite sprite(uint32_t id, uint32_t anchor) {
    return (GfxhostHudSprite){.size = sizeof(GfxhostHudSprite), .image = id, .anchor = anchor, .scale = 1, .alpha = 1};
}

// No layer set: nothing is live (device.c makes no call) and the frame is the game frame, byte for byte
static void t_lib_hudlayers_none(void) {
    setup();
    EXPECT_EQ(gfxhost__hud_layers_live, 0);
    frame(false, 0);
    uint8_t *before = malloc(W * H * 4);
    CHECK(before);
    memcpy(before, rb_px, W * H * 4);
    EXPECT(check_rect(0, 0, 0, 0, GAME) < 0);
    frame(true, 0);   // (and the layer calls with nothing set record nothing)
    EXPECT(snap.n == 0 && snap.nup == 0);
    EXPECT(memcmp(before, rb_px, W * H * 4) == 0);
    free(before);
    teardown();
}

// The 8x8 red sprite at the bottom-right corner: alpha 1, then 0.5, then a 100 ms fade of the layer to 0
static void t_lib_hudlayers_sprite_alpha_fade(void) {
    setup();
    uint32_t id = red_image();
    GfxhostHudSprite s = sprite(id, GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT);
    CHECK(gfxhost_hud_layer_set(NULL, 0, &s, 1) == 0);
    EXPECT_EQ(gfxhost__hud_layers_live, 1);
    static const uint8_t RED[4] = {255, 0, 0, 255};
    static const uint8_t HALF[4] = {153, 51, 77, 255};   // 0.5 red + 0.5 game (76.5 rounds either way: tolerance 2)
    frame(true, 0);
    EXPECT(check_rect(W - 8, H - 8, W, H, RED) < 0);
    s.alpha = 0.5f;
    CHECK(gfxhost_hud_layer_set(NULL, 0, &s, 1) == 0);
    frame(true, 0);
    EXPECT(check_rect(W - 8, H - 8, W, H, HALF) < 0);
    s.alpha = 1;
    CHECK(gfxhost_hud_layer_set(NULL, 0, &s, 1) == 0);
    CHECK(gfxhost__hud_layer_fade_at(0, 0, 100, 1000 * MS) == 0);
    frame(true, 1050 * MS);   // half-way: the layer's alpha 0.5
    EXPECT(check_rect(W - 8, H - 8, W, H, HALF) < 0);
    frame(true, 1100 * MS);   // done: not drawn
    EXPECT(snap.n == 0);
    EXPECT(check_rect(0, 0, 0, 0, GAME) < 0);
    teardown();
}

// An atlas cell (the right half of a green | blue 4x2 image) at scale 2, top-left + (4, 4): blue only (the filter
// stays in the cell); a layer above draws over a lower one; then the image freed: nothing drawn
static void t_lib_hudlayers_atlas_order_free(void) {
    setup();
    uint8_t px[4 * 2 * 4];
    for (int y = 0; y < 2; y++)
        for (int x = 0; x < 4; x++) {
            uint8_t *p = px + (y * 4 + x) * 4;
            p[0] = 0, p[1] = x < 2 ? 255 : 0, p[2] = x < 2 ? 0 : 255, p[3] = 255;
        }
    uint32_t atlas = 0;
    CHECK(gfxhost_hud_image(NULL, px, 4, 2, &atlas) == 0);
    GfxhostHudSprite s = sprite(atlas, GFXHOST_HUD_ANCHOR_TOP_LEFT);
    s.x = 4, s.y = 4, s.scale = 2, s.src_x = 2, s.src_w = 2, s.src_h = 2;
    CHECK(gfxhost_hud_layer_set(NULL, 3, &s, 1) == 0);
    static const uint8_t BLUE[4] = {0, 0, 255, 255}, RED[4] = {255, 0, 0, 255};
    frame(true, 0);
    EXPECT(check_rect(4, 4, 8, 8, BLUE) < 0);
    // the red 8x8 at the top-left corner on layer 4 covers the blue cell (and more); on layer 2 it goes under it
    uint32_t red = red_image();
    GfxhostHudSprite r = sprite(red, GFXHOST_HUD_ANCHOR_TOP_LEFT);
    CHECK(gfxhost_hud_layer_set(NULL, 4, &r, 1) == 0);
    frame(true, 0);
    EXPECT(check_rect(0, 0, 8, 8, RED) < 0);
    CHECK(gfxhost_hud_layer_set(NULL, 4, NULL, 0) == 0);
    CHECK(gfxhost_hud_layer_set(NULL, 2, &r, 1) == 0);
    frame(true, 0);
    EXPECT(near_px(at(5, 5), BLUE) && near_px(at(1, 1), RED) && near_px(at(7, 3), RED) && near_px(at(9, 9), GAME));
    CHECK(gfxhost_hud_image_free(NULL, atlas) == 0);
    CHECK(gfxhost_hud_image_free(NULL, red) == 0);
    frame(true, 0);   // (the GPU copies retire here)
    EXPECT(snap.n == 0);
    EXPECT(check_rect(0, 0, 0, 0, GAME) < 0);
    frame(true, 0);   // (and go once that frame is done)
    teardown();
}

static const th_case cases[] = {
    TH_CASE(t_lib_hudlayers_none, "CONTRACTS §1.32: no layer, no cost"),
    TH_CASE(t_lib_hudlayers_sprite_alpha_fade, "CONTRACTS §1.32: anchor, alpha, fade"),
    TH_CASE(t_lib_hudlayers_atlas_order_free, "CONTRACTS §1.32: source rect, layer order, free"),
};
TH_MAIN(cases)
