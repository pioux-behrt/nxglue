// tests/capture/extpresent.c: an outside renderer's frames through the present path (include/gfxhost_vk_external.h,
// CONTRACTS §1.40). A port with no NVN game: its own SDL window (the offscreen driver), the core makes the device, and a
// thread of its own draws generated images (Vulkan 1.0 commands only: a buffer copy) on the library's device and queue
// and presents them. No game data. Checks:
//   - the calls' refusals: before enable / before the device, NULL, small sizes, formats, layouts, flags;
//   - the window image of frame 6 by pixel (the save_png hook, NXGLUE_DEBUG_SHOT=window_shot): the frame's top half colour at the
//     top (no flip), the bottom half's below, the letterbox of a 2:1 frame in a 16:9 window black; place = 320 x 160;
//   - wait and forget: forget of the last frame is refused (E_BUSY), of another one done; GFXHOST_VK_EXTERNAL_IMAGES
//     images live, the next is refused (E_LIMIT), and taken again after a forget.
//   - (HOST_ABI 44) the services: config refusals and order, facts on lavapipe (driver class, the reserve as the port's
//     budget), the library-kept pipeline cache (one handle, saved at quit with its tag), the cache folder (path, E_LIMIT,
//     the prune of old files over GFXHOST_EXT_CACHE_MAX_MB=1), frames submitted with gfxhost_vk_queue_submit2;
//     -lost: GFXHOST_EXT_FAULT_LOST=3 makes the third submission a device loss: the loss line, then the fatal stop.
//   - (HOST_ABI 45) -screens: a 5:3 main screen (the two-colour frames) and a 4:3 grey sub screen a frame
//     (gfxhost_vk_external_present_screens) in the layout NXGLUE_SCREEN_LAYOUT / NXGLUE_SCREEN_ROTATE name (unset: the
//     port's default, stacked, from gfxhost_vk_external_layouts): the rects (screen_rects) against the numbers
//     tests/core/t_core_screens.c checks, the window shot by pixel per layout (the main's halves, turned with the
//     rotation; the sub grey; the overlay blended; bars black), the map (map_point) at the sub's centre, the refusals,
//     forget of the last frame's sub refused; with no layout set the hotkeys through gfxhost_menu_pad: tap R3 hides the
//     sub (MAIN_ONLY) and its old place still maps to it (hidden), tap L3 cycles to MAIN_LARGE, hold R3 peeks; then the same
//     through gfxhost_vk_external_screen_actions (toggle, cycle, held peek; nothing while the menu is open).
//   - (HOST_ABI 46) -scale [-held]: config with GFXHOST_VK_EXTERNAL_F_SCALES (-held: without); the hint's refusals and
//     0 x 0 before a frame; frames whose content part is the 48 x 12 top-left of the 64 x 32 image (all of the top
//     colour; 4:1, so place 320 x 80): the window shot by pixel (the part only, bars above and below), the hint from
//     the Internal resolution row (NXGLUE_RESOLUTION 1080p: 1920 x 480, the floor 960 x 240; 50%: under 320 x 80) with
//     the scale lever moving (F_SCALES) or held (-held: render = min = max), the rates (0: no pacer) and frame index; a frame of the HOST_ABI
//     33 size is the whole image again (place 320 x 160).
//   - (HOST_ABI 47) -hud: the same two screens with the port's default SINGLE_HUD and a widget table (clock: the sub's
//     changing left half, top-left, fading when still; map: its still right half, bottom-right, faded out by the shot;
//     panel: hidden; still: the map's crop with no fade, the control): the window shot by pixel, the map on a widget,
//     hud_visible, the R3 toggle HUD <-> both screens,
//     a new table while running; EXTPRESENT_HUD_TABLE=0: no table, the touch screen in the corner (pixel, map).
//   - (HOST_ABI 48) -temporal: gfxhost_temporal_enable, then frames with a D32 depth, RG16F vectors and a premultiplied
//     UI layer (red at half cover): the refusals (colour space values and formats, depth / vectors
//     alone, formats, layouts, an image twice, floats), the hint at the old and the full size (temporal and the jitter
//     follow the row NXGLUE_UPSCALER_TEMPORAL), the window shot by pixel (the UI over both halves, not over the bars),
//     forget of the last frame's UI / depth refused, the limit counting them (a frame with one new UI image over it is
//     refused whole, then taken after a forget), a frame of the HOST_ABI 46 size (its new fields not read).
//   - (HOST_ABI 48, HDR frames) -hdr / -hdr10: an scRGB / HDR10 frame with HDR output off, tone-mapped to SDR by pixel.
//   - (ext-hdr-post-float) -hdrwide (GFXHOST_HDR_WIDE_TEST=1): an scRGB frame kept above paper white through the post
//     passes / upscalers of the rows in effect: under paper white kept by pixel, above it reaching the window.
//   -board: on a board's own driver (the G3 smoke of -temporal): the lavapipe-only facts checks are skipped.
//   extpresent [-v] [-lost] [-screens] [-scale [-held]] [-hud] [-temporal] [-hdr | -hdr10 | -hdrwide] [-board]   exit 0: as expected; anything else: failed (the reasons on stderr)
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
#include "gfxhost_vk_external.h"
#include "gfxhost_menu.h"

#define W 64u
#define H 32u
#define WIN_W 320
#define WIN_H 180
#define SHOT_FRAME 6       // NXGLUE_DEBUG_SHOT=window_shot (extpresent.sh): the window image as frame index 5 is presented
#define FRAMES 10
#define SEC 1000000000ull
#define HEAP_LEN (16ull << 20)
#define SUB_W 32u         // (-screens, -hud) the sub screen
#define SUB_H 24u

static GfxhostInstance *inst;
static int verbose, fails, result = 1, lost_mode, screens_mode, scale_mode, held_mode, hud_mode, temporal_mode, board_mode, hdr_mode;
static _Atomic int lost_seen, use_submit2;
static _Atomic int quit_flag;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); } \
                           else if (verbose) { fprintf(stderr, "ok: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

// ---- the port's window (as tools/replay/null_port.c, plus a save_png that keeps the pixels)
static SDL_Window *win;
static const char *const *w_inst_ext(uint32_t *n) { Uint32 k = 0; const char *const *e = SDL_Vulkan_GetInstanceExtensions(&k); *n = k; return e; }
static bool w_surface(void *vi, uint64_t *surface, const char **why) {
    VkSurfaceKHR s = VK_NULL_HANDLE;
    bool ok = SDL_Vulkan_CreateSurface(win, (VkInstance)vi, NULL, &s);
    *surface = (uint64_t)(uintptr_t)s, *why = ok ? "" : SDL_GetError();
    return ok;
}
static void w_pixel_size(int *w, int *h) { SDL_GetWindowSizeInPixels(win, w, h); }
static double w_refresh(uint32_t *display) { *display = 0; return 60.0; }
static void w_overlay(void *cmd, uint32_t w, uint32_t h, int64_t frame) { (void)cmd, (void)w, (void)h, (void)frame; }
static void w_presented(uint64_t frames) { (void)frames; }
static uint8_t shot_px[WIN_W * WIN_H * 4 * 4];
static uint32_t shot_w, shot_h;
static _Atomic int shot_done;
static bool w_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h, const char **why) {
    (void)path;
    *why = "";
    if ((size_t)w * h * 4 <= sizeof shot_px) memcpy(shot_px, rgba, (size_t)w * h * 4), shot_w = w, shot_h = h;
    atomic_store(&shot_done, 1);
    return true;
}
static const GfxhostWindow window = {
    .size = sizeof window, .instance_extensions = w_inst_ext, .create_surface = w_surface, .pixel_size = w_pixel_size,
    .refresh_hz = w_refresh, .overlay = w_overlay, .presented = w_presented, .save_png = w_save_png,
};

// ---- the outside renderer
static GfxhostVkExternalDevice d;   // (void * handles: the casts below)
#define DEV ((VkDevice)d.device)
#define PHYS ((VkPhysicalDevice)d.phys)
#define QUEUE ((VkQueue)d.queue)
#define H64(img) ((uint64_t)(uintptr_t)(img))
static VkCommandPool pool;
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(PHYS, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits >> i & 1u) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
typedef struct { VkImage img; VkDeviceMemory mem; VkCommandBuffer cb; VkFence fence; uint32_t w, h; bool used; } Img;
// (HOST_ABI 48: img_make_f, a format of its own: the depth, vector and UI images of -temporal)
static bool img_make_f(Img *m, uint32_t w, uint32_t h, VkFormat fmt) {
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (fmt != VK_FORMAT_D32_SFLOAT) u |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = fmt, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = u,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(DEV, &ci, NULL, &m->img) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(DEV, m->img, &mr);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    if (ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = mem_type(mr.memoryTypeBits, 0);
    if (vkAllocateMemory(DEV, &ai, NULL, &m->mem) != VK_SUCCESS || vkBindImageMemory(DEV, m->img, m->mem, 0) != VK_SUCCESS)
        return false;
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    m->w = w, m->h = h;
    return vkAllocateCommandBuffers(DEV, &cai, &m->cb) == VK_SUCCESS && vkCreateFence(DEV, &fi, NULL, &m->fence) == VK_SUCCESS;
}
static bool img_make(Img *m, uint32_t w, uint32_t h) { return img_make_f(m, w, h, VK_FORMAT_R8G8B8A8_UNORM); }
static void img_free(Img *m) {
    vkDestroyFence(DEV, m->fence, NULL);
    vkFreeCommandBuffers(DEV, pool, 1, &m->cb);
    vkDestroyImage(DEV, m->img, NULL);
    vkFreeMemory(DEV, m->mem, NULL);
}
static VkBuffer stage;
static VkDeviceMemory stage_mem;
static uint8_t *stage_px;   // two W x H RGBA8 halves, one per big image; then (-hud) the sub screen's pattern
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = from, .newLayout = to,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
// draw frame k into m: top half (10 + 20k, 40, 60), bottom half (20, 200, 90); half: the staging half (big images),
// -1: a clear to one colour (the small images)
static void top_colour(int k, uint8_t c[4]) { c[0] = (uint8_t)(10 + 20 * k), c[1] = 40, c[2] = 60, c[3] = 255; }
static const uint8_t BOTTOM[4] = {20, 200, 90, 255};
static const uint8_t SUB_RIGHT[4] = {200, 60, 30, 255};
static void sub_left(int k, uint8_t c[4]) { c[0] = 30, c[1] = (uint8_t)(20 + (20 * k) % 200), c[2] = 220, c[3] = 255; }
static bool draw(Img *m, int k, int half) {
    if (vkWaitForFences(DEV, 1, &m->fence, VK_TRUE, 5 * SEC) != VK_SUCCESS) return false;
    vkResetFences(DEV, 1, &m->fence);
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkResetCommandBuffer(m->cb, 0);
    vkBeginCommandBuffer(m->cb, &bi);
    barrier(m->cb, m->img, m->used ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (half >= 0) {
        uint8_t *px = stage_px + (size_t)half * W * H * 4, top[4];
        top_colour(k, top);
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++) memcpy(px + ((size_t)y * W + x) * 4, y < H / 2 ? top : BOTTOM, 4);
        VkBufferImageCopy r = {.bufferOffset = (VkDeviceSize)half * W * H * 4, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               .imageExtent = {W, H, 1}};
        vkCmdCopyBufferToImage(m->cb, stage, m->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    } else if (half == -2) {   // (-hud) the sub screen: its left half changes every frame, its right half never
        uint8_t *px = stage_px + (size_t)2 * W * H * 4, left[4];
        sub_left(k, left);
        for (uint32_t y = 0; y < SUB_H; y++)
            for (uint32_t x = 0; x < SUB_W; x++) memcpy(px + ((size_t)y * SUB_W + x) * 4, x < SUB_W / 2 ? left : SUB_RIGHT, 4);
        VkBufferImageCopy r = {.bufferOffset = (VkDeviceSize)2 * W * H * 4, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               .imageExtent = {SUB_W, SUB_H, 1}};
        vkCmdCopyBufferToImage(m->cb, stage, m->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    } else {
        VkClearColorValue c = {.float32 = {0.5f, 0.5f, 0.5f, 1}};
        VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(m->cb, m->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &rr);
    }
    barrier(m->cb, m->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vkEndCommandBuffer(m->cb);
    m->used = true;   // (the library leaves it GENERAL)
    if (atomic_load(&use_submit2)) {   // (HOST_ABI 44) through the library: lock and device-loss path
        VkCommandBufferSubmitInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = m->cb};
        VkSubmitInfo2 s2 = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &cbi};
        return gfxhost_vk_queue_submit2(inst, 1, &s2, (uint64_t)(uintptr_t)m->fence) == VK_SUCCESS;
    }
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &m->cb};
    gfxhost_vk_queue_lock(inst);
    VkResult r = vkQueueSubmit(QUEUE, 1, &si, m->fence);
    gfxhost_vk_queue_unlock(inst);
    return r == VK_SUCCESS;
}
static uint32_t present(const Img *m) {
    GfxhostVkExternalFrame f = {.size = sizeof f, .image = H64(m->img), .format = VK_FORMAT_R8G8B8A8_UNORM,
                                .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, .width = m->w, .height = m->h};
    return gfxhost_vk_external_present(inst, &f);
}
static bool near(const uint8_t *p, const uint8_t *c, int tol) {
    for (int i = 0; i < 3; i++) if (abs((int)p[i] - (int)c[i]) > tol) return false;
    return true;
}

// ---- (HOST_ABI 45) -screens
typedef struct { const char *name; float m[4], s[4]; int mvis, svis, rot; } ScrCase;
static const ScrCase scr_cases[] = {   // (tests/core/t_core_screens.c t_exact: 5:3 + 4:3 in 320 x 180)
    {"stacked", {85, 0, 150, 90}, {100, 90, 120, 90}, 1, 1, 0},   {"side", {0, 37, 178, 106}, {178, 37, 142, 106}, 1, 1, 0},
    {"main", {10, 0, 300, 180}, {0}, 1, 0, 0},                    {"large", {0, 15, 250, 150}, {250, 113, 70, 52}, 1, 1, 0},
    {"overlay", {10, 0, 300, 180}, {118, 117, 84, 63}, 1, 1, 0},  {"sub", {0}, {40, 0, 240, 180}, 0, 1, 0},
    {"rot90", {160, 0, 108, 180}, {52, 18, 108, 144}, 1, 1, 1},
    {"hud", {10, 0, 300, 180}, {0}, 1, 0, 0},                    {"hud0", {10, 0, 300, 180}, {0}, 1, 0, 0},   // (HOST_ABI 47: -hud)
    {"hudset", {10, 0, 300, 180}, {0}, 1, 0, 0},                                                              // (HOST_ABI 51)
};
static const uint8_t GREY[4] = {128, 128, 128, 255};
static const uint8_t *px_at(float x, float y) { return shot_px + ((size_t)(int)y * shot_w + (size_t)(int)x) * 4; }
static uint32_t present_scr(const Img *m, const Img *sub) {
    GfxhostVkExternalScreen sc[2] = {
        {.image = H64(m->img), .format = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         .width = m->w, .height = m->h, .aspect = 5.0f / 3.0f, .role = GFXHOST_SCREEN_MAIN},
        {.image = H64(sub->img), .format = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         .width = sub->w, .height = sub->h, .aspect = 4.0f / 3.0f, .role = GFXHOST_SCREEN_SUB, .filter = GFXHOST_SCREEN_FILTER_NEAREST,
         .touch = 1}};
    GfxhostVkExternalScreens f = {.size = sizeof f, .n = 2, .s = sc};
    return gfxhost_vk_external_present_screens(inst, &f);
}
static bool pad(uint32_t buttons, uint64_t t) {   // true: the menu is open after it
    GfxhostPadState in = {.size = sizeof in, .buttons = buttons, .t_ns = t};
    GfxhostMenuOut out = {.size = sizeof out};
    gfxhost_menu_pad(inst, &in, &out);
    CHECK(!(out.game.buttons & (GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK)), "hotkeys: L3 / R3 not passed to the game");
    return out.open != 0;
}
static void screens_frames(Img *big, Img *sub, int from, int n) {
    for (int k = from; k < from + n; k++) {
        Img *m = &big[k & 1];
        CHECK(gfxhost_vk_external_wait(inst, H64(m->img), 5 * SEC) == GFXHOST_OK, "screens: wait main %d", k);
        CHECK(gfxhost_vk_external_wait(inst, H64(sub->img), 5 * SEC) == GFXHOST_OK, "screens: wait sub %d", k);
        CHECK(draw(m, k, k & 1), "screens: draw main %d", k);
        CHECK(draw(sub, k, hud_mode ? -2 : -1), "screens: draw sub %d", k);
        uint32_t r = present_scr(m, sub);
        CHECK(r == GFXHOST_OK, "screens: present frame %d: %#x", k, r);
    }
}
static uint32_t cur_layout(int frames_after, Img *big, Img *sub, int *k) {
    screens_frames(big, sub, *k, frames_after);
    *k += frames_after;
    CHECK(gfxhost_vk_external_wait(inst, H64(sub->img), 5 * SEC) == GFXHOST_OK, "screens: drawn");
    uint32_t c = 0;
    gfxhost_vk_external_layout(inst, &c);
    return c;
}
static void screens_test(Img *big) {
    const char *le = getenv("NXGLUE_SCREEN_LAYOUT"), *re = getenv("NXGLUE_SCREEN_ROTATE");
    const char *ht = getenv("EXTPRESENT_HUD_TABLE");
    const char *name = hud_mode ? (ht && !strcmp(ht, "0") ? "hud0" : getenv("EXTPRESENT_HUD_SET") ? "hudset" : "hud") :re && !strcmp(re, "90") ? "rot90" : le ? le : "stacked";
    const ScrCase *c = NULL;
    for (size_t i = 0; i < sizeof scr_cases / sizeof *scr_cases; i++) if (!strcmp(scr_cases[i].name, name)) c = &scr_cases[i];
    CHECK(c != NULL, "screens: a case for %s", name);
    if (!c) return;
    static Img sub;
    CHECK(img_make(&sub, 32, 24), "screens: sub image");
    // refusals
    GfxhostVkExternalScreen sc[2] = {
        {.image = H64(big[0].img), .format = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_GENERAL, .width = W, .height = H,
         .role = GFXHOST_SCREEN_MAIN},
        {.image = H64(sub.img), .format = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_GENERAL, .width = 32, .height = 24,
         .role = GFXHOST_SCREEN_SUB}}, b[2];
    GfxhostVkExternalScreens f = {.size = sizeof f, .n = 2, .s = b}, g;
    CHECK(gfxhost_vk_external_present_screens(inst, NULL) == GFXHOST_E_INVALID, "screens: NULL");
    memcpy(b, sc, sizeof b); g = f, g.size = 8;    CHECK(gfxhost_vk_external_present_screens(inst, &g) == GFXHOST_E_INVALID, "screens: size");
    g = f, g.n = 0;                                CHECK(gfxhost_vk_external_present_screens(inst, &g) == GFXHOST_E_INVALID, "screens: n 0");
    g = f, g.n = GFXHOST_VK_EXTERNAL_SCREENS + 1;  CHECK(gfxhost_vk_external_present_screens(inst, &g) == GFXHOST_E_INVALID, "screens: n");
    g = f, g.flags = 1;                            CHECK(gfxhost_vk_external_present_screens(inst, &g) == GFXHOST_E_INVALID, "screens: flags");
    b[1].role = GFXHOST_SCREEN_MAIN;               CHECK(gfxhost_vk_external_present_screens(inst, &f) == GFXHOST_E_INVALID, "screens: two main");
    memcpy(b, sc, sizeof b); b[0].role = GFXHOST_SCREEN_SUB; CHECK(gfxhost_vk_external_present_screens(inst, &f) == GFXHOST_E_INVALID, "screens: no main");
    memcpy(b, sc, sizeof b); b[0].filter = GFXHOST_SCREEN_FILTER_NEAREST; CHECK(gfxhost_vk_external_present_screens(inst, &f) == GFXHOST_E_INVALID, "screens: main filter");
    memcpy(b, sc, sizeof b); b[0].touch = b[1].touch = 1; CHECK(gfxhost_vk_external_present_screens(inst, &f) == GFXHOST_E_INVALID, "screens: two touch");
    memcpy(b, sc, sizeof b); b[1].image = b[0].image; CHECK(gfxhost_vk_external_present_screens(inst, &f) == GFXHOST_E_INVALID, "screens: one image twice");
    memcpy(b, sc, sizeof b); b[1].format = VK_FORMAT_R8_UNORM; CHECK(gfxhost_vk_external_present_screens(inst, &f) == GFXHOST_E_INVALID, "screens: a sub's format");
    memcpy(b, sc, sizeof b); b[1].reserved = 1;   CHECK(gfxhost_vk_external_present_screens(inst, &f) == GFXHOST_E_INVALID, "screens: reserved");
    GfxhostScreenPoint pt = {.size = sizeof pt};
    uint32_t n = 9;
    CHECK(gfxhost_vk_external_map_point(inst, 1, 1, &pt) == GFXHOST_E_BUSY, "map before a frame: busy");
    CHECK(gfxhost_vk_external_screen_rects(inst, NULL, 0, &n) == GFXHOST_OK && n == 0, "rects before a frame: none (%u)", n);
    CHECK(gfxhost_vk_external_map_point(inst, 1, 1, NULL) == GFXHOST_E_INVALID, "map: NULL");
    GfxhostVkExternalLayouts lay = {.size = sizeof lay};
    CHECK(gfxhost_vk_external_layouts(inst, &lay) == GFXHOST_E_BUSY, "layouts after the window: busy");
    // frames
    int k = 0;
    screens_frames(big, &sub, 0, FRAMES);
    k = FRAMES;
    for (int i = 0; i < 300 && !atomic_load(&shot_done); i++) usleep(10000);
    CHECK(atomic_load(&shot_done) && shot_w == WIN_W && shot_h == WIN_H, "screens: the window shot");
    GfxhostScreenRect r[2];
    CHECK(gfxhost_vk_external_screen_rects(inst, r, 1, &n) == GFXHOST_E_LIMIT && n == 2, "rects: cap 1 of 2");
    CHECK(gfxhost_vk_external_screen_rects(inst, r, 2, &n) == GFXHOST_OK && n == 2, "rects");
    if (c->mvis) CHECK(r[0].visible && r[0].x == c->m[0] && r[0].y == c->m[1] && r[0].w == c->m[2] && r[0].h == c->m[3],
                       "%s: main at %.0f,%.0f %.0fx%.0f", name, r[0].x, r[0].y, r[0].w, r[0].h);
    else CHECK(!r[0].visible, "%s: main not shown", name);
    if (c->svis) CHECK(r[1].visible && r[1].x == c->s[0] && r[1].y == c->s[1] && r[1].w == c->s[2] && r[1].h == c->s[3],
                       "%s: sub at %.0f,%.0f %.0fx%.0f", name, r[1].x, r[1].y, r[1].w, r[1].h);
    else CHECK(!r[1].visible, "%s: sub not shown", name);
    CHECK(r[0].rot == (uint32_t)c->rot && r[1].rot == (uint32_t)c->rot, "%s: quarter turns %u", name, r[0].rot);
    if (atomic_load(&shot_done)) {   // (the shot is of frame index SHOT_FRAME - 1)
        uint8_t top[4], black[4] = {0, 0, 0, 255};
        top_colour(SHOT_FRAME - 1, top);
        const float *m = c->m, *sr = c->s;
        if (c->mvis && !c->rot) {
            const uint8_t *pt_ = px_at(m[0] + m[2] / 2, m[1] + m[3] / 4), *pb = px_at(m[0] + m[2] / 2, m[1] + m[3] * 3 / 4);
            bool covered_b = !strcmp(name, "overlay");   // (the bottom centre is under the overlay)
            CHECK(near(pt_, top, 8), "%s: main top half (got %u,%u,%u)", name, pt_[0], pt_[1], pt_[2]);
            if (!covered_b) CHECK(near(pb, BOTTOM, 8), "%s: main bottom half (got %u,%u,%u)", name, pb[0], pb[1], pb[2]);
        }
        if (c->mvis && c->rot) {   // (a quarter turn clockwise: the image's top half at the rect's right)
            const uint8_t *pr = px_at(m[0] + m[2] * 3 / 4, m[1] + m[3] / 2), *pl = px_at(m[0] + m[2] / 4, m[1] + m[3] / 2);
            CHECK(near(pr, top, 8), "%s: main top half at the right (got %u,%u,%u)", name, pr[0], pr[1], pr[2]);
            CHECK(near(pl, BOTTOM, 8), "%s: main bottom half at the left (got %u,%u,%u)", name, pl[0], pl[1], pl[2]);
        }
        if (c->svis) {
            const uint8_t *ps = px_at(sr[0] + sr[2] / 2, sr[1] + sr[3] / 2);
            uint8_t want[4] = {128, 128, 128, 255};
            if (!strcmp(name, "overlay"))   // (0.6 grey over the main's bottom half)
                for (int i = 0; i < 3; i++) want[i] = (uint8_t)(0.6f * 128 + 0.4f * BOTTOM[i] + 0.5f);
            CHECK(near(ps, want, 8), "%s: sub centre %u,%u,%u (got %u,%u,%u)", name, want[0], want[1], want[2], ps[0], ps[1], ps[2]);
        }
        if (!strcmp(name, "sub") || !strcmp(name, "main"))
            CHECK(near(px_at(5, 90), black, 2), "%s: the bar at the left is black", name);
        (void)GREY;
    }
    // the map: the sub's centre (on top), and the main's middle
    if (c->svis) {
        float cx = c->s[0] + c->s[2] / 2, cy = c->s[1] + c->s[3] / 2;
        CHECK(gfxhost_vk_external_map_point(inst, cx, cy, &pt) == GFXHOST_OK && pt.screen == 1 && pt.inside && !pt.hidden &&
              fabsf(pt.x - 16) < 2 && fabsf(pt.y - 12) < 2, "%s: map the sub's centre -> screen %u inside %u (%.1f, %.1f)", name,
              pt.screen, pt.inside, pt.x, pt.y);
    }
    if (c->mvis && strcmp(name, "overlay")) {
        float cx = c->m[0] + c->m[2] / 2, cy = c->m[1] + c->m[3] / 2;
        CHECK(gfxhost_vk_external_map_point(inst, cx, cy, &pt) == GFXHOST_OK && pt.screen == 0 && pt.inside &&
              fabsf(pt.x - W / 2.0f) < 2 && fabsf(pt.y - H / 2.0f) < 2, "%s: map the main's centre -> screen %u (%.1f, %.1f)", name,
              pt.screen, pt.x, pt.y);
    }
    uint32_t cl = 0;
    CHECK(gfxhost_vk_external_layout(inst, NULL) == GFXHOST_E_INVALID, "layout: NULL");
    CHECK(gfxhost_vk_external_layout(inst, &cl) == GFXHOST_OK, "layout");
    if (verbose) fprintf(stderr, "extpresent: layout now %#x\n", cl);
    CHECK(gfxhost_vk_external_forget(inst, H64(sub.img), SEC) == GFXHOST_E_BUSY, "forget the last frame's sub: busy");
    // (HOST_ABI 47) -hud: the port's default is SINGLE_HUD with the table main() set (EXTPRESENT_HUD_TABLE=0: none)
    if (hud_mode && !strcmp(name, "hudset")) {   // (HOST_ABI 51) set b from the first frame: panel + deco shown, clock not
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_SINGLE_HUD, "hudset: the port's default layout: one screen (%#x)", cl);
        const char *xe = getenv("NXGLUE_SCREEN_HUD_EXPAND");
        bool expand = !(xe && !strcmp(xe, "0"));
        uint8_t top[4];
        top_colour(SHOT_FRAME - 1, top);
        if (atomic_load(&shot_done)) {
            // panel (250,0 60x90): the sub's right half; clock (10,0 60x90): not drawn, the main's top half; deco: INTEGER
            // 4x of its 16 x 24 crop (64 x 96, 90 asked) at the main's bottom-left (10,84), nearest
            const uint8_t *pp = px_at(280, 45), *pc = px_at(40, 45), *pd = px_at(42, 132), *pe = px_at(72, 132), *pf = px_at(76, 132);
            CHECK(near(pp, SUB_RIGHT, 8), "hudset b: the panel shown by the set (got %u,%u,%u)", pp[0], pp[1], pp[2]);
            CHECK(near(pc, top, 8), "hudset b: the clock not in the set: the main's top (got %u,%u,%u)", pc[0], pc[1], pc[2]);
            CHECK(near(pd, SUB_RIGHT, 8) && near(pe, SUB_RIGHT, 8), "hudset b: deco 4x drawn to x 73 (got %u,%u,%u / %u,%u,%u)", pd[0], pd[1],
                  pd[2], pe[0], pe[1], pe[2]);
            CHECK(near(pf, BOTTOM, 8), "hudset b: deco ends at x 74, the main's bottom beyond (got %u,%u,%u)", pf[0], pf[1], pf[2]);
        }
        // hud_rects: clock (not drawn) and panel; deco is NO_TOUCH; each shown rect's centre maps to its crop's centre
        GfxhostHudRect hq[4];
        uint32_t nq = 0;
        CHECK(gfxhost_vk_external_hud_rects(inst, hq, 4, &nq) == GFXHOST_OK && nq == 2, "hudset rects: clock and panel (%u)", nq);
        CHECK(nq == 2 && hq[0].index == 0 && !hq[0].shown && hq[1].index == 1 && hq[1].shown && hq[1].x == 250 && hq[1].y == 0 &&
              hq[1].w == 60 && hq[1].h == 90 && hq[1].screen == 1 && hq[1].sx == 16 && hq[1].sw == 16 && hq[1].sh == 24,
              "hudset rects: panel at %.0f,%.0f %.0fx%.0f crop %.0f,%.0f", hq[1].x, hq[1].y, hq[1].w, hq[1].h, hq[1].sx, hq[1].sy);
        for (uint32_t i = 0; i < nq && i < 4; i++) {
            if (!hq[i].shown) continue;
            CHECK(gfxhost_vk_external_map_point(inst, hq[i].x + hq[i].w / 2, hq[i].y + hq[i].h / 2, &pt) == GFXHOST_OK && pt.screen == hq[i].screen &&
                  pt.inside && fabsf(pt.x - (hq[i].sx + hq[i].sw / 2)) < 1.5f && fabsf(pt.y - (hq[i].sy + hq[i].sh / 2)) < 1.5f,
                  "hudset: rect %u's centre maps to its crop's centre (%u %.1f,%.1f)", i, pt.screen, pt.x, pt.y);
        }
        CHECK(gfxhost_vk_external_map_point(inst, 42, 132, &pt) == GFXHOST_OK && !(pt.screen == 1 && !pt.hidden), "hudset: deco is NO_TOUCH: no widget there");
        CHECK(gfxhost_vk_external_hud_rects(inst, hq, 1, &nq) == GFXHOST_E_LIMIT && nq == 2, "hudset rects: cap 1");
        // set a: the clock maps, the panel does not
        CHECK(gfxhost_vk_external_hud_set(inst, "a") == GFXHOST_OK, "hudset: set a");
        cl = cur_layout(2, big, &sub, &k);
        CHECK(gfxhost_vk_external_map_point(inst, 40, 45, &pt) == GFXHOST_OK && pt.screen == 1 && pt.inside && !pt.hidden, "hudset a: the clock maps");
        CHECK(gfxhost_vk_external_map_point(inst, 280, 45, &pt) == GFXHOST_OK && !(pt.screen == 1 && !pt.hidden), "hudset a: the panel is gone");
        CHECK(gfxhost_vk_external_hud_rects(inst, hq, 4, &nq) == GFXHOST_OK && nq == 2 && hq[0].shown && !hq[1].shown, "hudset a: rects");
        // set touch: side by side while the row is hud and Both screens when needed is on; else one screen
        CHECK(gfxhost_vk_external_hud_set(inst, "touch") == GFXHOST_OK, "hudset: set touch");
        cl = cur_layout(2, big, &sub, &k);
        CHECK((cl & 0xFFu) == (expand ? GFXHOST_SCREEN_LAYOUT_SIDE : GFXHOST_SCREEN_LAYOUT_SINGLE_HUD), "hudset touch, expand %d: layout %#x", expand, cl);
        CHECK(gfxhost_vk_external_screen_rects(inst, r, 2, &n) == GFXHOST_OK && (r[1].visible != 0) == expand, "hudset touch: the sub drawn whole: %u", r[1].visible);
        CHECK(gfxhost_vk_external_hud_rects(inst, hq, 4, &nq) == GFXHOST_OK && nq == 2 && !hq[0].shown && !hq[1].shown, "hudset touch: no widget drawn");
        CHECK(gfxhost_vk_external_hud_set(inst, "b") == GFXHOST_OK, "hudset: set b again");
        cl = cur_layout(2, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_SINGLE_HUD, "hudset b again: one screen (%#x)", cl);
    }
    if (hud_mode && strcmp(name, "hudset")) {
        bool table = strcmp(name, "hud0") != 0;
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_SINGLE_HUD, "%s: the port's default layout: main + HUD (%#x)", name, cl);
        uint8_t left[4], top[4], want[4];
        sub_left(SHOT_FRAME - 1, left);
        top_colour(SHOT_FRAME - 1, top);
        if (atomic_load(&shot_done) && table) {
            // clock (10,0 60x90): the sub's changing left half, never faded; map (250,90 60x90): the still right half, faded
            // out (fade_after 2, fade_frames 1, fade_opacity 0); panel (250,0 60x90): hidden; still (10,90 60x90): the control
            const uint8_t *pc = px_at(40, 45), *pm = px_at(280, 135), *pp = px_at(280, 45), *ps = px_at(40, 135);
            CHECK(near(ps, SUB_RIGHT, 8), "hud: the control widget (the map's crop, no fade) shows the sub's right half (got %u,%u,%u)", ps[0],
                  ps[1], ps[2]);
            CHECK(near(pc, left, 8), "hud: the clock widget shows the sub's left half %u,%u,%u (got %u,%u,%u)", left[0], left[1], left[2], pc[0],
                  pc[1], pc[2]);
            CHECK(near(pm, BOTTOM, 8), "hud: the still map widget faded out: the main's bottom half (got %u,%u,%u)", pm[0], pm[1], pm[2]);
            CHECK(near(pp, top, 8), "hud: the hidden panel widget not drawn: the main's top half (got %u,%u,%u)", pp[0], pp[1], pp[2]);
        }
        if (atomic_load(&shot_done) && !table) {   // (no table: the touch screen whole, bottom-right, 0.35 high, 0.6 opaque)
            const uint8_t *pf = px_at(290, 148);
            for (int i = 0; i < 3; i++) want[i] = (uint8_t)(0.6f * SUB_RIGHT[i] + 0.4f * BOTTOM[i] + 0.5f);
            CHECK(near(pf, want, 8), "hud0: the fallback corner %u,%u,%u (got %u,%u,%u)", want[0], want[1], want[2], pf[0], pf[1], pf[2]);
            CHECK(gfxhost_vk_external_map_point(inst, 290, 148, &pt) == GFXHOST_OK && pt.screen == 1 && pt.inside && !pt.hidden &&
                  fabsf(pt.x - 24.4f) < 1.5f && fabsf(pt.y - 11.8f) < 1.5f, "hud0: map the corner -> screen %u (%.1f, %.1f)", pt.screen, pt.x, pt.y);
        }
        if (table) {
            CHECK(gfxhost_vk_external_map_point(inst, 40, 45, &pt) == GFXHOST_OK && pt.screen == 1 && pt.inside && !pt.hidden &&
                  fabsf(pt.x - 8) < 1.5f && fabsf(pt.y - 12) < 1.5f, "hud: map the clock's centre -> screen %u inside %u (%.1f, %.1f)",
                  pt.screen, pt.inside, pt.x, pt.y);
            CHECK(gfxhost_vk_external_map_point(inst, 280, 45, &pt) == GFXHOST_OK && !(pt.screen == 1 && !pt.hidden), "hud: the hidden panel's place: no widget");
            CHECK(gfxhost_vk_external_hud_visible(inst, NULL, 1) == GFXHOST_E_INVALID, "hud visible: NULL");
            CHECK(gfxhost_vk_external_hud_visible(inst, "panel", 2) == GFXHOST_E_INVALID, "hud visible: on 2");
            CHECK(gfxhost_vk_external_hud_visible(inst, "nope", 1) == GFXHOST_E_INVALID, "hud visible: no such widget");
            CHECK(gfxhost_vk_external_hud_visible(inst, "panel", 1) == GFXHOST_OK, "hud visible: panel");
            cl = cur_layout(2, big, &sub, &k);
            CHECK(gfxhost_vk_external_map_point(inst, 280, 45, &pt) == GFXHOST_OK && pt.screen == 1 && pt.inside &&
                  fabsf(pt.x - 24) < 1.5f && fabsf(pt.y - 12) < 1.5f, "hud: the panel shown maps to the sub (screen %u %.1f, %.1f)",
                  pt.screen, pt.x, pt.y);
            // the hotkeys: tap R3 -> the two-screen layout (auto: main large), tap R3 -> main + HUD again (a table is set)
            uint64_t t = 1000 * SEC;
            pad(0, t);
            pad(GFXHOST_PAD_RSTICK, t + 10000000), pad(0, t + 60000000);
            cl = cur_layout(3, big, &sub, &k);
            CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_LARGE, "hud: tap R3 -> both screens, main large (%#x)", cl);
            CHECK(gfxhost_vk_external_screen_rects(inst, r, 2, &n) == GFXHOST_OK && r[1].visible, "hud: tap R3: the sub drawn whole");
            pad(GFXHOST_PAD_RSTICK, t + 100000000), pad(0, t + 150000000);
            cl = cur_layout(3, big, &sub, &k);
            CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_SINGLE_HUD, "hud: tap R3 again -> main + HUD (%#x)", cl);
            CHECK(gfxhost_vk_external_map_point(inst, 40, 45, &pt) == GFXHOST_OK && pt.screen == 1 && !pt.hidden, "hud: back: the clock maps");
            // a new table (live): one widget in the window's left bar; then none (the fallback)
            GfxhostHudWidget one = {.name = "bar", .screen = 1, .x = 16, .y = 0, .w = 16, .h = 24, .anchor = GFXHOST_HUD_ANCHOR_LEFT,
                                    .flags = GFXHOST_HUD_IN_WINDOW, .scale = 0.5f};
            GfxhostHudWidgets tb = {.size = sizeof tb, .n = 1, .w = &one};
            CHECK(gfxhost_vk_external_hud_widgets(inst, &tb) == GFXHOST_OK, "hud: a new table while running");
            cur_layout(2, big, &sub, &k);
            CHECK(gfxhost_vk_external_map_point(inst, 30, 20, &pt) == GFXHOST_OK && !(pt.screen == 1 && !pt.hidden), "hud: the old clock is gone");
            CHECK(gfxhost_vk_external_map_point(inst, 30, 90, &pt) == GFXHOST_OK && pt.screen == 1 && fabsf(pt.x - 24) < 1.5f &&
                  fabsf(pt.y - 12) < 1.5f, "hud: the bar widget (0,45 60x90) maps (screen %u %.1f, %.1f)", pt.screen, pt.x, pt.y);
        }
    }
    // the hotkeys (only with the row not locked by the environment)
    if (!le && !re && !hud_mode) {
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_STACKED, "the port's default layout: stacked (%#x)", cl);
        uint64_t t = 1000 * SEC;
        pad(0, t);                                                   // (armed: both up)
        pad(GFXHOST_PAD_RSTICK, t + 10000000), pad(0, t + 60000000);  // (a tap of R3: the sub hidden)
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_ONLY, "tap R3: main only (%#x)", cl);
        CHECK(gfxhost_vk_external_map_point(inst, 160, 135, &pt) == GFXHOST_OK && pt.screen == 1 && pt.hidden && pt.inside &&
              fabsf(pt.x - 16) < 2 && fabsf(pt.y - 12) < 2, "hidden sub: its old place maps to it (screen %u hidden %u %.1f,%.1f)",
              pt.screen, pt.hidden, pt.x, pt.y);
        CHECK(gfxhost_vk_external_screen_rects(inst, r, 2, &n) == GFXHOST_OK && !r[1].visible, "main only: the sub not drawn");
        pad(GFXHOST_PAD_LSTICK, t + 100000000), pad(0, t + 150000000);   // (a tap of L3: the next layout, main large)
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_LARGE, "tap L3: main large (%#x)", cl);
        pad(GFXHOST_PAD_RSTICK, t + 200000000), pad(0, t + 250000000);   // (R3: main only again)
        pad(GFXHOST_PAD_RSTICK, t + 300000000), pad(GFXHOST_PAD_RSTICK, t + 800000000);   // (R3 held 500 ms: a peek)
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_LARGE, "hold R3: the peek shows main large (%#x)", cl);
        pad(0, t + 850000000);
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_ONLY, "R3 up: main only again (%#x)", cl);
        pad(GFXHOST_PAD_LSTICK | GFXHOST_PAD_RSTICK, t + 900000000);   // (L3 + R3: the menu, not ours)
        pad(0, t + 950000000);
        cl = cur_layout(2, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_ONLY, "L3 + R3: no layout change (%#x)", cl);
        // the port's screen actions: the same work from its own bound controls
        const uint32_t TG = GFXHOST_SCREEN_ACT_TOGGLE, CY = GFXHOST_SCREEN_ACT_CYCLE, PK = GFXHOST_SCREEN_ACT_PEEK;
        CHECK(gfxhost_vk_external_screen_actions(inst, 0x10u, 0) == GFXHOST_E_INVALID, "actions: a bit beyond ALL");
        CHECK(gfxhost_vk_external_screen_actions(inst, 0, 0x20u) == GFXHOST_E_INVALID, "actions: a held bit beyond ALL");
        if (pad(0, t + 960000000)) {   // (L3 + R3 opened the menu: the actions wait; Guide closes it)
            CHECK(gfxhost_vk_external_screen_actions(inst, TG, PK) == GFXHOST_OK, "actions: toggle + peek, menu open");
            cl = cur_layout(2, big, &sub, &k);
            CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_ONLY, "actions: nothing while the menu is open (%#x)", cl);
            pad(GFXHOST_PAD_GUIDE, t + 970000000), pad(0, t + 980000000);
            CHECK(!pad(0, t + 990000000), "Guide closed the menu");
        }
        CHECK(gfxhost_vk_external_screen_actions(inst, TG, 0) == GFXHOST_OK, "actions: toggle");
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_LARGE, "action toggle: main large again (%#x)", cl);
        CHECK(gfxhost_vk_external_screen_actions(inst, CY, 0) == GFXHOST_OK, "actions: cycle");
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_SUB_OVERLAY, "action cycle: sub over main (%#x)", cl);
        CHECK(gfxhost_vk_external_screen_actions(inst, TG, 0) == GFXHOST_OK, "actions: toggle off");
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_ONLY, "action toggle: main only (%#x)", cl);
        CHECK(gfxhost_vk_external_screen_actions(inst, 0, PK) == GFXHOST_OK, "actions: peek held");
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_SUB_OVERLAY, "action peek: sub over main shown (%#x)", cl);
        CHECK(gfxhost_vk_external_screen_actions(inst, 0, 0) == GFXHOST_OK, "actions: peek released");
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_ONLY, "action peek released: main only (%#x)", cl);
        CHECK(!(cl & GFXHOST_SCREEN_LAYOUT_SWAP), "swap action: off before (%#x)", cl);
        CHECK(gfxhost_vk_external_screen_actions(inst, GFXHOST_SCREEN_ACT_SWAP, 0) == GFXHOST_OK, "actions: swap");
        cl = cur_layout(3, big, &sub, &k);
        CHECK((cl & GFXHOST_SCREEN_LAYOUT_SWAP) && (cl & 0xFFu) == GFXHOST_SCREEN_LAYOUT_MAIN_ONLY, "action swap: swapped (%#x)", cl);
        CHECK(gfxhost_vk_external_screen_actions(inst, GFXHOST_SCREEN_ACT_SWAP, 0) == GFXHOST_OK, "actions: swap back");
        cl = cur_layout(3, big, &sub, &k);
        CHECK(!(cl & GFXHOST_SCREEN_LAYOUT_SWAP), "action swap: back (%#x)", cl);
    }
    // the end: a plain frame (no screens) so the sub can go, then everything forgotten
    CHECK(gfxhost_vk_external_wait(inst, H64(big[k & 1].img), 5 * SEC) == GFXHOST_OK && draw(&big[k & 1], k, k & 1) &&
          present(&big[k & 1]) == GFXHOST_OK, "a plain frame after screens");
    CHECK(gfxhost_vk_external_forget(inst, H64(sub.img), 5 * SEC) == GFXHOST_OK, "forget the sub");
    CHECK(gfxhost_vk_external_forget(inst, H64(big[(k + 1) & 1].img), 5 * SEC) == GFXHOST_OK, "forget the other main");
    CHECK(gfxhost_vk_external_wait(inst, H64(big[k & 1].img), 5 * SEC) == GFXHOST_OK, "wait on the last frame");
    gfxhost_quit(inst);
    img_free(&sub);
    img_free(&big[0]), img_free(&big[1]);
    if (!fails) fprintf(stderr, "ok: extpresent -screens %s: layout, pixels, map%s\n", name, !le && !re && strcmp(name, "hud0") ? ", hotkeys, actions" : "");
}

// ---- (HOST_ABI 46) -scale
static void scale_test(Img *big) {
    const char *re = getenv("NXGLUE_RESOLUTION");
    bool half = re && !strcmp(re, "50%");   // (else 1080p: 1080 scene lines over the 180-line box, the floor 540 lines)
    GfxhostVkExternalHint h = {.size = sizeof h}, hs = {.size = 8};
    CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, NULL) == GFXHOST_E_INVALID, "hint: NULL");
    CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, &hs) == GFXHOST_E_INVALID, "hint: size");
    CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_SUB, &h) == GFXHOST_E_INVALID, "hint: a sub screen");
    CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, &h) == GFXHOST_OK && h.size == sizeof h && !h.render_w && !h.render_h &&
          h.frame == 1, "hint before a frame: 0 x 0 (%ux%u), frame 1 (%llu)", h.render_w, h.render_h, (unsigned long long)h.frame);
    GfxhostVkExternalFrame f = {.size = sizeof f, .format = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                .width = W, .height = H, .content_w = 48, .content_h = 12}, g;
    f.image = H64(big[0].img);
    g = f, g.content_h = 0;     CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "content: one side 0");
    g = f, g.content_w = W + 1; CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "content: wider than the image");
    g = f, g.content_h = H + 1; CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "content: taller than the image");
    for (int k = 0; k < FRAMES; k++) {
        Img *m = &big[k & 1];
        CHECK(gfxhost_vk_external_wait(inst, H64(m->img), 5 * SEC) == GFXHOST_OK, "scale: wait %d", k);
        CHECK(draw(m, k, k & 1), "scale: draw %d", k);
        g = f, g.image = H64(m->img);
        uint32_t r = gfxhost_vk_external_present(inst, &g);
        CHECK(r == GFXHOST_OK, "scale: present %d: %#x", k, r);
    }
    Img *last = &big[(FRAMES - 1) & 1];
    CHECK(gfxhost_vk_external_wait(inst, H64(last->img), 5 * SEC) == GFXHOST_OK, "scale: the last frame drawn");
    for (int i = 0; i < 300 && !atomic_load(&shot_done); i++) usleep(10000);
    CHECK(atomic_load(&shot_done) && shot_w == WIN_W && shot_h == WIN_H, "scale: the window shot");
    if (atomic_load(&shot_done)) {   // (the content part only: the top colour over the whole place, 320 x 80 at y 50)
        uint8_t top[4], black[4] = {0, 0, 0, 255};
        top_colour(SHOT_FRAME - 1, top);
        const uint8_t *a = px_at(160, 55), *b = px_at(160, 125), *c = px_at(160, 45), *d = px_at(160, 135);
        CHECK(near(a, top, 8) && near(b, top, 8), "scale: the content part fills the place (got %u,%u,%u and %u,%u,%u)", a[0], a[1],
              a[2], b[0], b[1], b[2]);
        CHECK(near(c, black, 2) && near(d, black, 2), "scale: bars above and below the 4:1 part (got %u,%u,%u and %u,%u,%u)", c[0],
              c[1], c[2], d[0], d[1], d[2]);
    }
    uint32_t pw = 0, ph = 0;
    CHECK(gfxhost_vk_external_place(inst, &pw, &ph) == GFXHOST_OK && pw == 320 && ph == 80, "scale: place %ux%u (320x80)", pw, ph);
    CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, &h) == GFXHOST_OK, "hint");
    uint32_t ew = 1920, eh = 480;   // (1080 x 80 / 180, 4:1)
    if (verbose) fprintf(stderr, "extpresent: hint %ux%u (%ux%u..%ux%u) scaling %u present %.1f refresh %.1f frame %llu\n", h.render_w,
                         h.render_h, h.min_w, h.min_h, h.max_w, h.max_h, h.scaling, h.present_hz, h.refresh_hz, (unsigned long long)h.frame);
    if (half)   // (50% of display: fewer lines than the place's 80, the shape kept; at most 540 lines: no room to scale)
        CHECK(h.max_h < 80 && h.max_h >= 40 && h.max_w == 4 * h.max_h && h.min_h == h.max_h && h.render_h == h.max_h,
              "hint 50%%: %ux%u (%ux%u..), under the place's 320x80, 4:1", h.render_w, h.render_h, h.min_w, h.min_h);
    else CHECK(h.max_w == ew && h.max_h == eh, "hint: most %ux%u (%ux%u: the row %s over the place)", h.max_w, h.max_h, ew, eh, re ? re : "-");
    if (half) {
    } else if (held_mode)
        CHECK(!h.scaling && h.render_w == h.max_w && h.render_h == h.max_h && h.min_w == h.max_w && h.min_h == h.max_h,
              "hint without F_SCALES: the scale lever held (scaling %u, render %ux%u, least %ux%u)", h.scaling, h.render_w, h.render_h,
              h.min_w, h.min_h);
    else
        CHECK(h.scaling == 1 && h.min_w == 960 && h.min_h == 240 && h.render_h >= h.min_h && h.render_h <= h.max_h,
              "hint with F_SCALES: the scale lever moves (scaling %u, %ux%u in %ux%u..%ux%u)", h.scaling, h.render_w, h.render_h,
              h.min_w, h.min_h, h.max_w, h.max_h);
    // (no frame rate declared: the pacer does not run, so the rates are 0, "not known")
    CHECK(h.present_hz == 0 && h.refresh_hz == 0 && h.frame == FRAMES + 1 && !h.reserved && h.screen == GFXHOST_SCREEN_MAIN,
          "hint: present %.1f refresh %.1f (0: no pacer), frame %llu (%d)", h.present_hz, h.refresh_hz, (unsigned long long)h.frame,
          FRAMES + 1);
    // a frame of the HOST_ABI 33 size: the whole image (2:1, place 320 x 160)
    Img *o = &big[FRAMES & 1];
    CHECK(gfxhost_vk_external_wait(inst, H64(o->img), 5 * SEC) == GFXHOST_OK && draw(o, 1, FRAMES & 1), "scale: draw an old-size frame");
    g = f, g.image = H64(o->img), g.size = (uint32_t)offsetof(GfxhostVkExternalFrame, content_w), g.content_w = 7, g.content_h = 0;
    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_OK, "scale: an old-size frame (its content fields not read)");
    CHECK(gfxhost_vk_external_wait(inst, H64(o->img), 5 * SEC) == GFXHOST_OK, "scale: the old-size frame drawn");
    CHECK(gfxhost_vk_external_place(inst, &pw, &ph) == GFXHOST_OK && pw == 320 && ph == 160, "scale: old-size frame place %ux%u (320x160)",
          pw, ph);
    CHECK(gfxhost_vk_external_forget(inst, H64(last->img), 5 * SEC) == GFXHOST_OK, "scale: forget the other image");
    gfxhost_quit(inst);
    img_free(&big[0]), img_free(&big[1]);
    if (!fails) fprintf(stderr, "ok: extpresent -scale %s%s: content part, hint, place\n", re ? re : "-", held_mode ? " held" : "");
}

// ---- (HOST_ABI 48) -temporal: the frame's temporal inputs, UI layer, colour space; the image limit with them
// one clear of m (its whole image) to v (colour) or depth v[0], left in GENERAL (the layout the frames name)
static bool aux_clear(Img *m, VkFormat fmt, const float v[4]) {
    if (vkWaitForFences(DEV, 1, &m->fence, VK_TRUE, 5 * SEC) != VK_SUCCESS) return false;
    vkResetFences(DEV, 1, &m->fence);
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkResetCommandBuffer(m->cb, 0);
    vkBeginCommandBuffer(m->cb, &bi);
    bool dep = fmt == VK_FORMAT_D32_SFLOAT;
    VkImageAspectFlags a = dep ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              .oldLayout = m->used ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
                              .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = m->img, .subresourceRange = {a, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(m->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkImageSubresourceRange rr = {a, 0, 1, 0, 1};
    if (dep) {
        VkClearDepthStencilValue c = {.depth = v[0]};
        vkCmdClearDepthStencilImage(m->cb, m->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &rr);
    } else {
        VkClearColorValue c = {.float32 = {v[0], v[1], v[2], v[3]}};
        vkCmdClearColorImage(m->cb, m->img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &rr);
    }
    vkEndCommandBuffer(m->cb);
    m->used = true;
    VkCommandBufferSubmitInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = m->cb};
    VkSubmitInfo2 s2 = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &cbi};
    return gfxhost_vk_queue_submit2(inst, 1, &s2, (uint64_t)(uintptr_t)m->fence) == VK_SUCCESS;
}
static void temporal_test(Img *big, Img *tiny) {
    static Img dep, mv, ui, ui2;
    const float D[4] = {0.5f}, Z[4] = {0}, U[4] = {0.25f, 0, 0, 0.5f};   // (U: premultiplied red at half cover)
    CHECK(img_make_f(&dep, W, H, VK_FORMAT_D32_SFLOAT) && img_make_f(&mv, W, H, VK_FORMAT_R16G16_SFLOAT) &&
          img_make_f(&ui, 16, 8, VK_FORMAT_R8G8B8A8_UNORM) && img_make_f(&ui2, 16, 8, VK_FORMAT_R8G8B8A8_UNORM), "temporal: images");
    if (fails) return;
    CHECK(aux_clear(&dep, VK_FORMAT_D32_SFLOAT, D) && aux_clear(&mv, VK_FORMAT_R16G16_SFLOAT, Z) &&
          aux_clear(&ui, VK_FORMAT_R8G8B8A8_UNORM, U) && aux_clear(&ui2, VK_FORMAT_R8G8B8A8_UNORM, U), "temporal: clears");
    // the hint: an old (HOST_ABI 46) size takes the old part only; the full size names the upscaler and the jitter
    GfxhostVkExternalHint h = {.size = sizeof h}, h46 = {.size = (uint32_t)offsetof(GfxhostVkExternalHint, jitter_x)};
    h46.temporal = 77;
    CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, &h46) == GFXHOST_OK && h46.size == offsetof(GfxhostVkExternalHint, jitter_x) &&
          h46.temporal == 77, "hint: the HOST_ABI 46 size (size %u, the fields past it untouched)", h46.size);
    CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, &h) == GFXHOST_OK && h.size == sizeof h && !h.reserved1, "hint: the full size");
    bool on = h.temporal != 0;
    const char *row = getenv("NXGLUE_UPSCALER_TEMPORAL");
    bool want = row && strcmp(row, "off") != 0;
    CHECK(on == want, "hint: temporal %u (the row %s)", h.temporal, row ? row : "-");
    CHECK(on ? fabsf(h.jitter_x) <= 0.5f && fabsf(h.jitter_y) <= 0.5f && (h.jitter_x != 0 || h.jitter_y != 0) : !h.jitter_x && !h.jitter_y,
          "hint: jitter %.3f, %.3f", h.jitter_x, h.jitter_y);
    // refusals
    GfxhostVkExternalFrame f = {.size = sizeof f, .format = VK_FORMAT_R8G8B8A8_UNORM, .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                .width = W, .height = H, .depth = H64(dep.img), .depth_format = VK_FORMAT_D32_SFLOAT,
                                .depth_layout = VK_IMAGE_LAYOUT_GENERAL, .mv = H64(mv.img), .mv_format = VK_FORMAT_R16G16_SFLOAT,
                                .mv_layout = VK_IMAGE_LAYOUT_GENERAL, .mv_scale_x = 1.0f / W, .mv_scale_y = 1.0f / H,
                                .ui = H64(ui.img), .ui_format = VK_FORMAT_R8G8B8A8_UNORM, .ui_layout = VK_IMAGE_LAYOUT_GENERAL,
                                .ui_width = 16, .ui_height = 8, .gpu_ms = 2.0f}, g;
    f.image = H64(big[0].img);
    g = f, g.colorspace = 3;                    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: colorspace 3");
    g = f, g.colorspace = GFXHOST_VK_EXTERNAL_CS_EXTENDED_SRGB_LINEAR;
    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: scRGB of an RGBA8 image");
    g = f, g.colorspace = GFXHOST_VK_EXTERNAL_CS_HDR10_ST2084;
    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: HDR10 of an RGBA8 image");
    g = f, g.reset = 2;                         CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: reset 2");
    g = f, g.mv = 0;                            CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: depth without vectors");
    g = f, g.depth = 0;                         CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: vectors without depth");
    g = f, g.depth_format = VK_FORMAT_R8_UNORM; CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: depth format");
    g = f, g.depth_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: a colour layout for a depth format");
    g = f, g.mv_format = VK_FORMAT_R8G8_UNORM;  CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: vector format");
    g = f, g.mv = g.depth;                      CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: one image twice");
    g = f, g.ui = g.image;                      CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: UI = colour");
    g = f, g.ui_width = 0;                      CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: UI width 0");
    g = f, g.ui_format = VK_FORMAT_R8_UNORM;    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: UI format");
    g = f, g.camera_near = -1;                  CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: near < 0");
    g = f, g.jitter_x = NAN;                    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: jitter NaN");
    g = f, g.gpu_ms = INFINITY;                 CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "temporal: gpu_ms inf");
    // frames: the two colour images in turn, the same depth / vectors / UI each frame, the library's jitter
    for (int k = 0; k < FRAMES; k++) {
        Img *m = &big[k & 1];
        CHECK(gfxhost_vk_external_wait(inst, H64(m->img), 5 * SEC) == GFXHOST_OK && gfxhost_vk_external_wait(inst, H64(dep.img), 5 * SEC) == GFXHOST_OK,
              "temporal: wait %d", k);
        CHECK(draw(m, k, k & 1), "temporal: draw %d", k);
        CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, &h) == GFXHOST_OK, "temporal: hint %d", k);
        g = f, g.image = H64(m->img), g.jitter_x = h.jitter_x, g.jitter_y = h.jitter_y, g.reset = k == 0;
        uint32_t r = gfxhost_vk_external_present(inst, &g);
        CHECK(r == GFXHOST_OK, "temporal: present %d: %#x", k, r);
    }
    Img *last = &big[(FRAMES - 1) & 1], *other = &big[FRAMES & 1];
    CHECK(gfxhost_vk_external_wait(inst, H64(last->img), 5 * SEC) == GFXHOST_OK, "temporal: the last frame drawn");
    for (int i = 0; i < 300 && !atomic_load(&shot_done); i++) usleep(10000);
    CHECK(atomic_load(&shot_done) && shot_w == WIN_W && shot_h == WIN_H, "temporal: the window shot");
    if (atomic_load(&shot_done)) {   // (the UI layer over both halves: ui + scene x (1 - 0.5); the 2:1 place 320 x 160 at y 10)
        uint8_t top[4], et[4], eb[4], black[4] = {0, 0, 0, 255};
        top_colour(SHOT_FRAME - 1, top);
        for (int i = 0; i < 3; i++) et[i] = (uint8_t)(U[i] * 255 + top[i] * 0.5f + 0.5f), eb[i] = (uint8_t)(U[i] * 255 + BOTTOM[i] * 0.5f + 0.5f);
        const uint8_t *a = px_at(160, 45), *b = px_at(160, 135), *c = px_at(160, 3), *d = px_at(160, 176);
        CHECK(near(a, et, 10) && near(b, eb, 10), "temporal: the UI layer over the frame (top %u,%u,%u want %u,%u,%u; bottom %u,%u,%u want "
              "%u,%u,%u)", a[0], a[1], a[2], et[0], et[1], et[2], b[0], b[1], b[2], eb[0], eb[1], eb[2]);
        CHECK(near(c, black, 2) && near(d, black, 2), "temporal: no UI over the bars (%u,%u,%u / %u,%u,%u)", c[0], c[1], c[2], d[0], d[1], d[2]);
    }
    // forget: the last frame's depth (temporal on) and UI are the library's still
    CHECK(gfxhost_vk_external_forget(inst, H64(ui.img), 5 * SEC) == GFXHOST_E_BUSY, "temporal: forget the last frame's UI: busy");
    if (on) CHECK(gfxhost_vk_external_forget(inst, H64(dep.img), 5 * SEC) == GFXHOST_E_BUSY, "temporal: forget the last frame's depth: busy");
    // the limit counts them: 2 colour + UI (+ depth + vectors with temporal on) live; fill the rest with small frames
    uint32_t live = on ? 5 : 3, nt = GFXHOST_VK_EXTERNAL_IMAGES - live;
    for (uint32_t i = 0; i < nt; i++) {
        CHECK(img_make(&tiny[i], 8, 8) && draw(&tiny[i], 0, -1), "temporal: small %u", i);
        CHECK(present(&tiny[i]) == GFXHOST_OK, "temporal: present small %u", i);
    }
    g = f, g.image = H64(other->img), g.ui = H64(ui2.img);   // (a new UI image: one slot more than there are)
    uint32_t r = gfxhost_vk_external_present(inst, &g);
    CHECK(r == GFXHOST_E_LIMIT, "temporal: a frame whose new UI image is over the limit is refused (%#x)", r);
    CHECK(gfxhost_vk_external_forget(inst, H64(tiny[0].img), 5 * SEC) == GFXHOST_OK, "temporal: forget a small one");
    r = gfxhost_vk_external_present(inst, &g);
    CHECK(r == GFXHOST_OK, "temporal: then it is taken (%#x)", r);
    // a frame of the HOST_ABI 46 size: its fields past content_h are not read (no UI, no temporal inputs)
    g = f, g.image = H64(last->img), g.size = (uint32_t)offsetof(GfxhostVkExternalFrame, colorspace), g.colorspace = 9, g.ui = 1;
    CHECK(gfxhost_vk_external_wait(inst, H64(last->img), 5 * SEC) == GFXHOST_OK, "temporal: wait for the HOST_ABI 46 frame");
    r = gfxhost_vk_external_present(inst, &g);
    CHECK(r == GFXHOST_OK, "temporal: a frame of the HOST_ABI 46 size (%#x)", r);
    CHECK(gfxhost_vk_external_wait(inst, H64(last->img), 5 * SEC) == GFXHOST_OK, "temporal: the HOST_ABI 46 frame drawn");
    // the end: everything but the last frame forgotten
    for (uint32_t i = 1; i < nt; i++) CHECK(gfxhost_vk_external_forget(inst, H64(tiny[i].img), 5 * SEC) == GFXHOST_OK, "temporal: forget small %u", i);
    Img *aux[5] = {&dep, &mv, &ui, &ui2, other};
    for (int i = 0; i < 5; i++) CHECK(gfxhost_vk_external_forget(inst, H64(aux[i]->img), 5 * SEC) == GFXHOST_OK, "temporal: forget %d", i);
    gfxhost_quit(inst);
    for (uint32_t i = 0; i < nt; i++) img_free(&tiny[i]);
    for (int i = 0; i < 4; i++) img_free(aux[i]);
    img_free(&big[0]), img_free(&big[1]);
    if (!fails) fprintf(stderr, "ok: extpresent -temporal %s: refusals, hint, UI layer, limit\n", on ? "on" : "off");
}

// ---- (HOST_ABI 48, the HDR frames step) -hdr / -hdr10: a frame already HDR (scRGB R16G16B16A16_SFLOAT / HDR10 PQ
// A2B10G10R10), HDR output off (lavapipe's surface has no HDR colour space): the library tone-maps it to SDR (owner
// 12-09). scRGB (0.25, 12.5, 0) = 20 / 1000 / 0 nits: 20 nits is under the roll-off's knee (kept: (20 / 203)^(1 / 2.2)
// at paper white 203), 1000 nits (the tone-map's source top) is white, 0 black. HDR10: grey PQ(20 nits) -> the same
// 20-nit grey. The refusals: the other colour space's format.
static double pq_sig(double nits) {   // (ST 2084, as src/device/hdr_out.c)
    const double m1 = 2610.0 / 16384, m2 = 2523.0 / 4096 * 128, c1 = 3424.0 / 4096, c2 = 2413.0 / 4096 * 32, c3 = 2392.0 / 4096 * 32;
    double p = pow(nits / 10000.0, m1);
    return pow((c1 + c2 * p) / (1 + c3 * p), m2);
}
static void hdr_test(bool hdr10) {
    static Img m;
    VkFormat fmt = hdr10 ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R16G16B16A16_SFLOAT;
    float g20 = (float)pq_sig(20.0);
    const float SC[4] = {0.25f, 12.5f, 0, 1}, PQ[4] = {g20, g20, g20, 1};
    CHECK(img_make_f(&m, W, H, fmt) && aux_clear(&m, fmt, hdr10 ? PQ : SC), "hdr: the frame image");
    if (fails) return;
    uint32_t cs = hdr10 ? GFXHOST_VK_EXTERNAL_CS_HDR10_ST2084 : GFXHOST_VK_EXTERNAL_CS_EXTENDED_SRGB_LINEAR;
    GfxhostVkExternalFrame f = {.size = sizeof f, .image = H64(m.img), .format = fmt, .layout = VK_IMAGE_LAYOUT_GENERAL,
                                .width = W, .height = H, .colorspace = cs}, g;
    g = f, g.colorspace = hdr10 ? GFXHOST_VK_EXTERNAL_CS_EXTENDED_SRGB_LINEAR : GFXHOST_VK_EXTERNAL_CS_HDR10_ST2084;
    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "hdr: the other colour space's format is refused");
    for (int k = 0; k < FRAMES; k++) {
        uint32_t r = gfxhost_vk_external_present(inst, &f);
        CHECK(r == GFXHOST_OK, "hdr: present %d: %#x", k, r);
    }
    CHECK(gfxhost_vk_external_wait(inst, H64(m.img), 5 * SEC) == GFXHOST_OK, "hdr: the last frame drawn");
    for (int i = 0; i < 300 && !atomic_load(&shot_done); i++) usleep(10000);
    CHECK(atomic_load(&shot_done) && shot_w == WIN_W && shot_h == WIN_H, "hdr: the window shot");
    if (atomic_load(&shot_done)) {   // (the 2:1 place 320 x 160 at y 10)
        uint8_t k20 = (uint8_t)lround(pow(20.0 / 203.0, 1 / 2.2) * 255);
        uint8_t want[4] = {k20, hdr10 ? k20 : 255, hdr10 ? k20 : 0, 255};
        const uint8_t *a = px_at(160, 90), *b = px_at(40, 30);
        CHECK(near(a, want, 3) && near(b, want, 3), "hdr: %s tone-mapped to SDR (%u,%u,%u / %u,%u,%u want %u,%u,%u)", hdr10 ? "HDR10" : "scRGB",
              a[0], a[1], a[2], b[0], b[1], b[2], want[0], want[1], want[2]);
    }
    gfxhost_quit(inst);
    img_free(&m);
    if (!fails) fprintf(stderr, "ok: extpresent -%s: tone-mapped to SDR, refusals\n", hdr10 ? "hdr10" : "hdr");
}

// ---- (ext-hdr-post-float) -hdrwide, with GFXHOST_HDR_WIDE_TEST=1 (extpresent.sh): an scRGB frame kept above paper white
// as with HDR output on (lavapipe has none), with depth and vectors so a temporal row takes it too. Uniform scRGB
// (0.25, 1.5, 5.0) = 20 / 120 / 400 nits: in the copy 20 / 203 and 120 / 203 of paper white (the 2.2 curve) and 400
// nits above it. Every post path (FSR 1 + RCAS, SMAA, GSR 1, bilinear + RCAS, ASR, SGSR2) keeps the two under paper white
// through its float images and its tonemap / inverse round trip (by pixel, the 8-bit window); the one above it
// reaches the window image (255 there: its 8 bits clip it, as the SDR swapchain must).
static void hdrwide_test(void) {
    static Img m, dep, mv;
    const float SC[4] = {0.25f, 1.5f, 5.0f, 1}, D[4] = {0.5f}, Z[4] = {0};
    CHECK(img_make_f(&m, W, H, VK_FORMAT_R16G16B16A16_SFLOAT) && img_make_f(&dep, W, H, VK_FORMAT_D32_SFLOAT) &&
          img_make_f(&mv, W, H, VK_FORMAT_R16G16_SFLOAT), "hdrwide: images");
    if (fails) return;
    CHECK(aux_clear(&m, VK_FORMAT_R16G16B16A16_SFLOAT, SC) && aux_clear(&dep, VK_FORMAT_D32_SFLOAT, D) &&
          aux_clear(&mv, VK_FORMAT_R16G16_SFLOAT, Z), "hdrwide: clears");
    GfxhostVkExternalFrame f = {.size = sizeof f, .image = H64(m.img), .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                .layout = VK_IMAGE_LAYOUT_GENERAL, .width = W, .height = H,
                                .colorspace = GFXHOST_VK_EXTERNAL_CS_EXTENDED_SRGB_LINEAR, .depth = H64(dep.img),
                                .depth_format = VK_FORMAT_D32_SFLOAT, .depth_layout = VK_IMAGE_LAYOUT_GENERAL, .mv = H64(mv.img),
                                .mv_format = VK_FORMAT_R16G16_SFLOAT, .mv_layout = VK_IMAGE_LAYOUT_GENERAL,
                                .mv_scale_x = 1.0f / W, .mv_scale_y = 1.0f / H}, g;
    GfxhostVkExternalHint h = {.size = sizeof h};
    for (int k = 0; k < FRAMES; k++) {
        CHECK(gfxhost_vk_external_wait(inst, H64(m.img), 30 * SEC) == GFXHOST_OK, "hdrwide: wait %d", k);   // (one image: the first frame's pipelines on lavapipe)
        CHECK(gfxhost_vk_external_hint(inst, GFXHOST_SCREEN_MAIN, &h) == GFXHOST_OK, "hdrwide: hint %d", k);
        g = f, g.jitter_x = h.jitter_x, g.jitter_y = h.jitter_y, g.reset = k == 0;
        uint32_t r = gfxhost_vk_external_present(inst, &g);
        CHECK(r == GFXHOST_OK, "hdrwide: present %d: %#x", k, r);
    }
    CHECK(gfxhost_vk_external_wait(inst, H64(m.img), 30 * SEC) == GFXHOST_OK, "hdrwide: the last frame drawn");
    for (int i = 0; i < 300 && !atomic_load(&shot_done); i++) usleep(10000);
    CHECK(atomic_load(&shot_done) && shot_w == WIN_W && shot_h == WIN_H, "hdrwide: the window shot");
    if (atomic_load(&shot_done)) {   // (the 2:1 place 320 x 160 at y 10)
        uint8_t want[4] = {(uint8_t)lround(pow(20.0 / 203.0, 1 / 2.2) * 255), (uint8_t)lround(pow(120.0 / 203.0, 1 / 2.2) * 255), 255, 255};
        const uint8_t *a = px_at(160, 90), *b = px_at(40, 30), *c = px_at(300, 160);
        CHECK(near(a, want, 4) && near(b, want, 4) && near(c, want, 4),
              "hdrwide: under paper white kept, above it to the window (%u,%u,%u / %u,%u,%u / %u,%u,%u want %u,%u,%u)",
              a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2], want[0], want[1], want[2]);
    }
    gfxhost_quit(inst);
    img_free(&m), img_free(&dep), img_free(&mv);
    if (!fails) fprintf(stderr, "ok: extpresent -hdrwide: kept above paper white through the post passes\n");
}

static void *renderer(void *arg) {
    (void)arg;
    // the handles (the window is open: main opened it before this thread)
    d.size = sizeof d;
    uint32_t r = gfxhost_vk_external_device(inst, &d);
    CHECK(r == GFXHOST_OK && d.device && d.queue && d.size == sizeof d, "gfxhost_vk_external_device: %#x", r);
    if (r != GFXHOST_OK) goto end;
    if (verbose) fprintf(stderr, "extpresent: api %#x effective %#x flags %#x family %u present format %u\n", d.api_version,
                         d.effective_api_version, d.vk_flags, d.queue_family, d.present_format);
    GfxhostVkExternalDevice small = {.size = 8};
    CHECK(gfxhost_vk_external_device(inst, &small) == GFXHOST_E_INVALID, "device: a size too small is refused");
    CHECK(gfxhost_vk_external_device(inst, NULL) == GFXHOST_E_INVALID, "device: NULL is refused");
    {   // (HOST_ABI 38) what the wants got: an extension the device lists is enabled, a made-up one is not
        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties((VkPhysicalDevice)d.phys, NULL, &ne, NULL);
        VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep);
        vkEnumerateDeviceExtensionProperties((VkPhysicalDevice)d.phys, NULL, &ne, ep);
        bool push = false;
        for (uint32_t i = 0; i < ne; i++) push |= !strcmp(ep[i].extensionName, "VK_KHR_push_descriptor");
        free(ep);
        CHECK(!!(d.wants_granted & 1u) == push, "want: push_descriptor granted %u, listed %d", d.wants_granted & 1u, push);
        CHECK(!(d.wants_granted & 2u), "want: a made-up extension is not granted");
        if (push) CHECK(vkGetDeviceProcAddr(DEV, "vkCmdPushDescriptorSetKHR") != NULL, "want: vkCmdPushDescriptorSetKHR on the device");
        if (verbose) fprintf(stderr, "extpresent: wants granted %#x\n", d.wants_granted);
    }

    {   // (HOST_ABI 44) facts, the pipeline cache, the cache folder
        GfxhostVkExternalFacts fa = {.size = sizeof fa}, fs = {.size = 8};
        uint32_t fr = gfxhost_vk_external_facts(inst, &fa);
        CHECK(fr == GFXHOST_OK && fa.size == sizeof fa, "facts: %#x", fr);
        CHECK(gfxhost_vk_external_facts(inst, &fs) == GFXHOST_E_INVALID, "facts: a size too small is refused");
        if (!board_mode) CHECK(fa.driver_class == GFXHOST_VK_DRIVER_SOFTWARE, "facts: lavapipe is driver class SOFTWARE (%u)", fa.driver_class);
        if (!board_mode) CHECK(fa.driver_id == 13u && fa.vendor_id != 0, "facts: driver id %u (13 = llvmpipe), vendor %#x", fa.driver_id, fa.vendor_id);
        if (!board_mode) CHECK(fa.budget_bytes > 0 && fa.usage_bytes > 0 && fa.usage_bytes >= fa.library_bytes, "facts: budget %llu, use %llu, "
              "library %llu", (unsigned long long)fa.budget_bytes, (unsigned long long)fa.usage_bytes, (unsigned long long)fa.library_bytes);
        CHECK(fa.port_budget_bytes == 8ull << 20, "facts: the port's budget is its reserve (%llu)", (unsigned long long)fa.port_budget_bytes);
        if (verbose) fprintf(stderr, "extpresent: facts class %u driver %u version %#x quirks %#x heap %llu MB budget %llu MB\n",
                             fa.driver_class, fa.driver_id, fa.driver_version, fa.quirks,
                             (unsigned long long)(fa.heap_device_local >> 20), (unsigned long long)(fa.budget_bytes >> 20));
        uint64_t pc0 = 0, pc1 = 0;
        CHECK(gfxhost_vk_external_pipeline_cache(inst, NULL) == GFXHOST_E_INVALID, "pipeline cache: NULL");
        CHECK(gfxhost_vk_external_pipeline_cache(inst, &pc0) == GFXHOST_OK && pc0, "pipeline cache");
        CHECK(gfxhost_vk_external_pipeline_cache(inst, &pc1) == GFXHOST_OK && pc1 == pc0, "pipeline cache: the same one again");
        size_t dsz = 0;
        CHECK(vkGetPipelineCacheData(DEV, (VkPipelineCache)(uintptr_t)pc0, &dsz, NULL) == VK_SUCCESS && dsz >= 32,
              "pipeline cache: its data (%zu bytes)", dsz);
        gfxhost_vk_external_lost(inst, VK_SUCCESS, "test");   // (not a loss: nothing happens)
        atomic_store(&use_submit2, 1);   // (the frames from here on: gfxhost_vk_queue_submit2)
    }
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                   .queueFamilyIndex = d.queue_family};
    CHECK(vkCreateCommandPool(DEV, &pci, NULL, &pool) == VK_SUCCESS, "command pool");
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 2 * W * H * 4 + SUB_W * SUB_H * 4, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    CHECK(vkCreateBuffer(DEV, &bci, NULL, &stage) == VK_SUCCESS, "staging buffer");
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(DEV, stage, &mr);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    CHECK(vkAllocateMemory(DEV, &ai, NULL, &stage_mem) == VK_SUCCESS && vkBindBufferMemory(DEV, stage, stage_mem, 0) == VK_SUCCESS &&
          vkMapMemory(DEV, stage_mem, 0, VK_WHOLE_SIZE, 0, (void **)&stage_px) == VK_SUCCESS, "staging memory");
    static Img big[2], tiny[GFXHOST_VK_EXTERNAL_IMAGES];
    for (int i = 0; i < 2; i++) CHECK(img_make(&big[i], W, H), "image %d", i);
    if (fails) goto end;
    if (temporal_mode) {   // (HOST_ABI 48)
        temporal_test(big, tiny);
        result = fails ? 1 : 0;
        goto end;
    }
    if (hdr_mode) {   // (HOST_ABI 48, HDR frames)
        if (hdr_mode == 3) hdrwide_test();   // (ext-hdr-post-float)
        else hdr_test(hdr_mode == 2);
        result = fails ? 1 : 0;
        goto end;
    }
    if (scale_mode) {   // (HOST_ABI 46)
        scale_test(big);
        result = fails ? 1 : 0;
        goto end;
    }
    if (screens_mode) {   // (HOST_ABI 45)
        screens_test(big);
        result = fails ? 1 : 0;
        goto end;
    }

    // refusals (nothing is presented)
    GfxhostVkExternalFrame f = {.size = sizeof f, .image = H64(big[0].img), .format = VK_FORMAT_R8G8B8A8_UNORM,
                                .layout = VK_IMAGE_LAYOUT_GENERAL, .width = W, .height = H};
    GfxhostVkExternalFrame g;
    CHECK(gfxhost_vk_external_present(inst, NULL) == GFXHOST_E_INVALID, "present: NULL");
    g = f, g.size = 8;                                  CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: size");
    g = f, g.format = VK_FORMAT_R8_UNORM;               CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: format");
    g = f, g.layout = VK_IMAGE_LAYOUT_UNDEFINED;        CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: layout UNDEFINED");
    g = f, g.flags = 1;                                 CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: flags");
    g = f, g.width = 0;                                 CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: width 0");
    g = f, g.height = GFXHOST_VK_EXTERNAL_MAX_SIDE + 1; CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: height");
    g = f, g.aspect = -1;                               CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: aspect");
    g = f, g.image = 0;                    CHECK(gfxhost_vk_external_present(inst, &g) == GFXHOST_E_INVALID, "present: no image");
    uint32_t pw = 1, ph = 1;
    CHECK(gfxhost_vk_external_place(inst, &pw, &ph) == GFXHOST_OK && pw == 0 && ph == 0, "place before a frame: %ux%u", pw, ph);
    CHECK(gfxhost_vk_external_place(inst, NULL, &ph) == GFXHOST_E_INVALID, "place: NULL");
    CHECK(gfxhost_vk_external_wait(inst, 0x1234, SEC) == GFXHOST_OK, "wait: an image never presented");

    // frames: two images in turn, each waited for before it is drawn again
    for (int k = 0; k < FRAMES; k++) {
        Img *m = &big[k & 1];
        CHECK(gfxhost_vk_external_wait(inst, H64(m->img), 5 * SEC) == GFXHOST_OK, "wait before frame %d", k);
        CHECK(draw(m, k, k & 1), "draw frame %d", k);
        r = present(m);
        CHECK(r == GFXHOST_OK, "present frame %d: %#x", k, r);
    }
    for (int i = 0; i < 300 && !atomic_load(&shot_done); i++) usleep(10000);   // (a shot is read back after its frame)
    CHECK(atomic_load(&shot_done), "the window shot of frame %d was taken", SHOT_FRAME);
    if (atomic_load(&shot_done)) {
        CHECK(shot_w == WIN_W && shot_h == WIN_H, "shot size %ux%u", shot_w, shot_h);
        uint8_t top[4], black[4] = {0, 0, 0, 255};
        top_colour(SHOT_FRAME - 1, top);
        const uint8_t *p_top = shot_px + ((size_t)45 * shot_w + 160) * 4, *p_bot = shot_px + ((size_t)135 * shot_w + 160) * 4;
        const uint8_t *p_lb0 = shot_px + ((size_t)3 * shot_w + 160) * 4, *p_lb1 = shot_px + ((size_t)176 * shot_w + 160) * 4;
        CHECK(near(p_top, top, 6), "top half has frame %d's colour %u,%u,%u (got %u,%u,%u)", SHOT_FRAME - 1, top[0], top[1], top[2], p_top[0], p_top[1], p_top[2]);
        CHECK(near(p_bot, BOTTOM, 6), "bottom half is the bottom colour (got %u,%u,%u)", p_bot[0], p_bot[1], p_bot[2]);
        CHECK(near(p_lb0, black, 2) && near(p_lb1, black, 2), "the 2:1 frame is letterboxed in the 16:9 window (%u,%u,%u / %u,%u,%u)",
              p_lb0[0], p_lb0[1], p_lb0[2], p_lb1[0], p_lb1[1], p_lb1[2]);
    }
    CHECK(gfxhost_vk_external_place(inst, &pw, &ph) == GFXHOST_OK && pw == WIN_W && ph == WIN_W / 2, "place %ux%u (320x160)", pw, ph);

    // forget: the last frame's image is refused, the other one is done
    Img *last = &big[(FRAMES - 1) & 1], *other = &big[FRAMES & 1];
    CHECK(gfxhost_vk_external_forget(inst, H64(last->img), 5 * SEC) == GFXHOST_E_BUSY, "forget the last frame: busy");
    CHECK(gfxhost_vk_external_forget(inst, H64(other->img), 5 * SEC) == GFXHOST_OK, "forget another image");
    // the limit: the last image + GFXHOST_VK_EXTERNAL_IMAGES - 1 small ones live; one more is refused
    for (uint32_t i = 0; i < GFXHOST_VK_EXTERNAL_IMAGES; i++) CHECK(img_make(&tiny[i], 8, 8), "small image %u", i);
    for (uint32_t i = 0; i + 1 < GFXHOST_VK_EXTERNAL_IMAGES; i++) {
        CHECK(draw(&tiny[i], 0, -1), "draw small %u", i);
        CHECK(present(&tiny[i]) == GFXHOST_OK, "present small %u", i);
    }
    CHECK(draw(&tiny[GFXHOST_VK_EXTERNAL_IMAGES - 1], 0, -1), "draw the last small one");
    r = present(&tiny[GFXHOST_VK_EXTERNAL_IMAGES - 1]);
    CHECK(r == GFXHOST_E_LIMIT, "one image over the limit is refused (%#x)", r);
    CHECK(gfxhost_vk_external_forget(inst, H64(tiny[0].img), 5 * SEC) == GFXHOST_OK, "forget a small one");
    r = present(&tiny[GFXHOST_VK_EXTERNAL_IMAGES - 1]);
    CHECK(r == GFXHOST_OK, "after a forget it is taken (%#x)", r);
    // then the big one again (a free slot was taken by the last small one: forget another first)
    CHECK(gfxhost_vk_external_forget(inst, H64(tiny[1].img), 5 * SEC) == GFXHOST_OK, "forget a second small one");
    CHECK(gfxhost_vk_external_wait(inst, H64(other->img), SEC) == GFXHOST_OK, "wait on a forgotten image");
    CHECK(draw(other, 3, FRAMES & 1), "draw the forgotten image again");
    CHECK(present(other) == GFXHOST_OK, "present the forgotten image again (a new slot)");

    // the end: every image forgotten but the last, the GPU idle, our objects freed
    for (uint32_t i = 0; i < GFXHOST_VK_EXTERNAL_IMAGES; i++) {
        uint32_t fr = gfxhost_vk_external_forget(inst, H64(tiny[i].img), 5 * SEC);
        CHECK(fr == GFXHOST_OK, "forget small %u (%#x)", i, fr);
    }
    CHECK(gfxhost_vk_external_forget(inst, H64(last->img), 5 * SEC) == GFXHOST_OK, "forget the earlier last image");
    CHECK(gfxhost_vk_external_wait(inst, H64(other->img), 5 * SEC) == GFXHOST_OK, "wait on the last frame");
    gfxhost_quit(inst);
    {   // (HOST_ABI 44) saved at quit, with its tag
        struct stat st;
        CHECK(!stat("cache/ext_pipelines.bin", &st) && st.st_size >= 32, "pipeline cache saved at quit");
        FILE *tf = fopen("cache/ext_pipelines.bin.tag", "rb");
        char tag[1024] = "";
        if (tf) { size_t k = fread(tag, 1, sizeof tag - 1, tf); tag[k] = 0; fclose(tf); }
        CHECK(strstr(tag, "| ext test-ext.1 | key extpresent v1") != NULL, "pipeline cache tag: %s", tag);
    }
    for (uint32_t i = 0; i < GFXHOST_VK_EXTERNAL_IMAGES; i++) img_free(&tiny[i]);
    img_free(&big[0]), img_free(&big[1]);
    if (!fails) fprintf(stderr, "ok: extpresent: frames through the present path, wait / forget / limit\n");
    result = fails ? 1 : 0;
end:
    atomic_store(&quit_flag, 1);
    return NULL;
}

static uint8_t heap[HEAP_LEN] __attribute__((aligned(4096)));
static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (strstr(m, "[ext] the outside renderer's vkQueueSubmit2: VK_ERROR_DEVICE_LOST (GFXHOST_EXT_FAULT_LOST)")) atomic_store(&lost_seen, 1);
    if (level <= 2 || verbose) fputs(m, stderr);
}
// -lost: the fault's device loss ends here (a lost device is fatal for a port without an owner), after its log line
static void fatal_cb(void *hc, const char *m) {
    (void)hc;
    fputs(m, stderr);
    bool ok = lost_mode && atomic_load(&lost_seen) && strstr(m, "device lost");
    fprintf(stderr, ok ? "ok: extpresent -lost: the third submission's loss, then the fatal stop\n"
                       : "FAIL: a fatal stop (lost mode %d, loss line %d)\n", lost_mode, atomic_load(&lost_seen));
    fflush(stderr);
    _Exit(ok ? 0 : 1);
}
// the prune: three 512 KB files in cache/ext/old, 300 / 200 / 100 s old, over a 1 MB budget: the two oldest go
static void prune_files(void) {
    mkdir("cache", 0755), mkdir("cache/ext", 0755), mkdir("cache/ext/old", 0755);
    static char blk[512 << 10];
    struct timeval now;
    gettimeofday(&now, NULL);
    for (int i = 0; i < 3; i++) {
        char p[64];
        snprintf(p, sizeof p, "cache/ext/old/f%d", i);
        FILE *f = fopen(p, "wb");
        if (f) fwrite(blk, 1, sizeof blk, f), fclose(f);
        struct timeval tv[2] = {{now.tv_sec - 300 + 100 * i, 0}, {now.tv_sec - 300 + 100 * i, 0}};
        utimes(p, tv);
    }
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        if (!strcmp(argv[i], "-lost")) lost_mode = 1;
        if (!strcmp(argv[i], "-screens")) screens_mode = 1;
        if (!strcmp(argv[i], "-scale")) scale_mode = 1;
        if (!strcmp(argv[i], "-held")) held_mode = 1;
        if (!strcmp(argv[i], "-hud")) screens_mode = hud_mode = 1;   // (HOST_ABI 47)
        if (!strcmp(argv[i], "-temporal")) temporal_mode = 1;
        if (!strcmp(argv[i], "-hdr")) hdr_mode = 1;
        if (!strcmp(argv[i], "-hdr10")) hdr_mode = 2;
        if (!strcmp(argv[i], "-hdrwide")) hdr_mode = 3;   // (ext-hdr-post-float; with GFXHOST_HDR_WIDE_TEST=1)
        if (!strcmp(argv[i], "-board")) board_mode = 1;   // (a board's own driver: the lavapipe facts not checked)
    }
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size, .terminate = terminate,
                     .fatal = fatal_cb};
    GfxhostGuestRegion rg = {.size = sizeof rg, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = (uint64_t)(uintptr_t)heap,
                             .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = heap};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &rg});
    CHECK(inst != NULL, "gfxhost_create");
    GfxhostVkExternalDevice d0 = {.size = sizeof d0};
    CHECK(gfxhost_vk_external_device(inst, &d0) == GFXHOST_E_UNSUPPORTED, "device before enable: unsupported");
    GfxhostVkExternalFrame f0 = {.size = sizeof f0, .image = 1, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                 .layout = VK_IMAGE_LAYOUT_GENERAL, .width = 1, .height = 1};
    CHECK(gfxhost_vk_external_present(inst, &f0) == GFXHOST_E_UNSUPPORTED, "present before enable: unsupported");
    CHECK(gfxhost_vk_external_screen_actions(inst, GFXHOST_SCREEN_ACT_TOGGLE, 0) == GFXHOST_E_UNSUPPORTED, "screen actions before enable: unsupported");
    {
        GfxhostVkExternalConfig c0 = {.size = sizeof c0};
        char d0b[64];
        uint64_t bb;
        CHECK(gfxhost_vk_external_config(inst, &c0) == GFXHOST_E_UNSUPPORTED, "config before enable: unsupported");
        CHECK(gfxhost_vk_external_cache_dir(inst, d0b, sizeof d0b, &bb) == GFXHOST_E_UNSUPPORTED, "cache dir before enable: unsupported");
        GfxhostHudWidgets h0 = {.size = sizeof h0};
        CHECK(gfxhost_vk_external_hud_widgets(inst, &h0) == GFXHOST_E_UNSUPPORTED && gfxhost_vk_external_hud_visible(inst, "x", 1) == GFXHOST_E_UNSUPPORTED,
              "hud widgets before enable: unsupported");
    }
    {   // (HOST_ABI 38) the device wants: refused before enable, checked after; the grant is read in renderer()
        const char *exts[] = {"VK_KHR_push_descriptor", "VK_EXT_no_such_extension_x", "VK_EXT_extended_dynamic_state3"};
        static VkPhysicalDeviceFeatures f10 = {.depthClamp = VK_TRUE, .logicOp = VK_TRUE};
        static VkPhysicalDeviceVulkan13Features v13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                       .pipelineCreationCacheControl = VK_TRUE};
        static VkPhysicalDeviceExtendedDynamicState3FeaturesEXT e3 = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT,
            .extendedDynamicState3ColorBlendEnable = VK_TRUE, .extendedDynamicState3ColorWriteMask = VK_TRUE};
        GfxhostVkExternalFeature fs[2] = {{.features = &v13, .size = sizeof v13},
                                          {.extension = "VK_EXT_extended_dynamic_state3", .features = &e3, .size = sizeof e3}};
        GfxhostVkExternalWants w = {.size = sizeof w, .n_extensions = 3, .extensions = exts, .features10 = &f10,
                                    .features = fs, .n_features = 2};
        CHECK(gfxhost_vk_external_want(inst, &w) == GFXHOST_E_UNSUPPORTED, "want before enable: unsupported");
        CHECK(gfxhost_vk_external_enable(inst) == GFXHOST_OK, "enable (for want)");
        GfxhostVkExternalWants b = w;
        CHECK(gfxhost_vk_external_want(inst, NULL) == GFXHOST_E_INVALID, "want: NULL");
        b = w, b.size = 8;                                 CHECK(gfxhost_vk_external_want(inst, &b) == GFXHOST_E_INVALID, "want: size");
        b = w, b.reserved = 1;                             CHECK(gfxhost_vk_external_want(inst, &b) == GFXHOST_E_INVALID, "want: reserved");
        b = w, b.n_extensions = GFXHOST_VK_EXTERNAL_WANT_EXTENSIONS + 1;
        CHECK(gfxhost_vk_external_want(inst, &b) == GFXHOST_E_INVALID, "want: too many extensions");
        GfxhostVkExternalFeature bad[2] = {fs[0], fs[0]};
        b = w, b.features = bad;                           CHECK(gfxhost_vk_external_want(inst, &b) == GFXHOST_E_INVALID, "want: one sType twice");
        bad[1] = fs[1], bad[1].size = 18;                  CHECK(gfxhost_vk_external_want(inst, &b) == GFXHOST_E_INVALID, "want: a struct size");
        CHECK(gfxhost_vk_external_want(inst, &w) == GFXHOST_OK, "want");
    }
    CHECK(gfxhost_vk_external_enable(inst) == GFXHOST_OK, "enable");
    CHECK(gfxhost_vk_external_enable(inst) == GFXHOST_OK, "enable again");
    {   // (HOST_ABI 44) config and the cache folder (before the window), the calls that need the device refused
        GfxhostVkExternalConfig c = {.size = sizeof c, .cache_id = "test-ext.1", .pipeline_key = "extpresent v1",
                                     .mem_reserve_bytes = 8ull << 20}, b;
        CHECK(gfxhost_vk_external_config(inst, NULL) == GFXHOST_E_INVALID, "config: NULL");
        b = c, b.size = 8;              CHECK(gfxhost_vk_external_config(inst, &b) == GFXHOST_E_INVALID, "config: size");
        b = c, b.flags = 2;             CHECK(gfxhost_vk_external_config(inst, &b) == GFXHOST_E_INVALID, "config: flags");
        if (scale_mode && !held_mode) c.flags = GFXHOST_VK_EXTERNAL_F_SCALES;   // (HOST_ABI 46)
        b = c, b.cache_id = "a/b";      CHECK(gfxhost_vk_external_config(inst, &b) == GFXHOST_E_INVALID, "config: a / in the cache id");
        b = c, b.cache_id = "..";       CHECK(gfxhost_vk_external_config(inst, &b) == GFXHOST_E_INVALID, "config: cache id ..");
        b = c, b.pipeline_key = "a\nb"; CHECK(gfxhost_vk_external_config(inst, &b) == GFXHOST_E_INVALID, "config: a newline in the key");
        CHECK(gfxhost_vk_external_config(inst, &c) == GFXHOST_OK, "config");
        GfxhostVkExternalFacts fa = {.size = sizeof fa};
        uint64_t pc = 0;
        CHECK(gfxhost_vk_external_facts(inst, &fa) == GFXHOST_E_DEVICE, "facts before the window: no device");
        CHECK(gfxhost_vk_external_pipeline_cache(inst, &pc) == GFXHOST_E_DEVICE, "pipeline cache before the window: no device");
        CHECK(gfxhost_vk_queue_submit2(inst, 0, NULL, 0) == VK_ERROR_INITIALIZATION_FAILED, "submit2 before the window");
        char dir[4096], small[4];
        uint64_t budget = 0;
        setenv("GFXHOST_EXT_CACHE_MAX_MB", "1", 1);
        prune_files();
        CHECK(gfxhost_vk_external_cache_dir(inst, NULL, 4, &budget) == GFXHOST_E_INVALID, "cache dir: NULL");
        CHECK(gfxhost_vk_external_cache_dir(inst, small, sizeof small, &budget) == GFXHOST_E_LIMIT && !small[0], "cache dir: too small");
        uint32_t cr = gfxhost_vk_external_cache_dir(inst, dir, sizeof dir, &budget);
        size_t dl = strlen(dir), sl = strlen("/cache/ext/test-ext.1");
        struct stat st;
        CHECK(cr == GFXHOST_OK && dir[0] == '/' && dl > sl && !strcmp(dir + dl - sl, "/cache/ext/test-ext.1") && !stat(dir, &st) &&
              S_ISDIR(st.st_mode), "cache dir %s (%#x)", dir, cr);
        CHECK(budget == 1ull << 20, "cache dir budget %llu", (unsigned long long)budget);
        CHECK(stat("cache/ext/old/f0", &st) && stat("cache/ext/old/f1", &st) && !stat("cache/ext/old/f2", &st),
              "cache dir: the prune removed the two oldest files and kept the newest");
        if (lost_mode) setenv("GFXHOST_EXT_FAULT_LOST", "3", 1);
    }
    {   // (HOST_ABI 45) the layouts: refusals, then the port's default (stacked) with every layout
        GfxhostVkExternalLayouts l = {.size = sizeof l, .dflt = GFXHOST_SCREEN_LAYOUT_STACKED}, b;
        if (hud_mode) l.dflt = GFXHOST_SCREEN_LAYOUT_SINGLE_HUD;   // (HOST_ABI 47: a 3DS-style port's default with a table)
        CHECK(gfxhost_vk_external_layouts(inst, NULL) == GFXHOST_E_INVALID, "layouts: NULL");
        b = l, b.size = 8;                       CHECK(gfxhost_vk_external_layouts(inst, &b) == GFXHOST_E_INVALID, "layouts: size");
        b = l, b.dflt = 8;                       CHECK(gfxhost_vk_external_layouts(inst, &b) == GFXHOST_E_INVALID, "layouts: dflt");
        b = l, b.mask = 1u << 8;                 CHECK(gfxhost_vk_external_layouts(inst, &b) == GFXHOST_E_INVALID, "layouts: mask");
        b = l, b.mask = 1u << GFXHOST_SCREEN_LAYOUT_SIDE; CHECK(gfxhost_vk_external_layouts(inst, &b) == GFXHOST_E_INVALID, "layouts: dflt not offered");
        b = l, b.flags = 2;                      CHECK(gfxhost_vk_external_layouts(inst, &b) == GFXHOST_E_INVALID, "layouts: flags");
        b = l, b.overlay_opacity = 1.5f;         CHECK(gfxhost_vk_external_layouts(inst, &b) == GFXHOST_E_INVALID, "layouts: opacity");
        if (screens_mode) CHECK(gfxhost_vk_external_layouts(inst, &l) == GFXHOST_OK, "layouts");
    }
    {   // (HOST_ABI 47) the HUD widget table: refusals, then (-hud) clock / map / panel on the sub screen
        GfxhostHudWidget w3[4] = {
            {.name = "clock", .screen = 1, .x = 0, .y = 0, .w = SUB_W / 2, .h = SUB_H, .anchor = GFXHOST_HUD_ANCHOR_TOP_LEFT,
             .flags = GFXHOST_HUD_FADE_STATIC, .scale = 0.5f, .fade_after = 2, .fade_frames = 1},
            {.name = "map", .screen = 1, .x = SUB_W / 2, .y = 0, .w = SUB_W / 2, .h = SUB_H, .anchor = GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT,
             .flags = GFXHOST_HUD_FADE_STATIC, .scale = 0.5f, .fade_after = 2, .fade_frames = 1},
            {.name = "panel", .screen = 1, .x = SUB_W / 2, .y = 0, .w = SUB_W / 2, .h = SUB_H, .anchor = GFXHOST_HUD_ANCHOR_TOP_RIGHT,
             .flags = GFXHOST_HUD_HIDDEN, .scale = 0.5f},
            {.name = "still", .screen = 1, .x = SUB_W / 2, .y = 0, .w = SUB_W / 2, .h = SUB_H, .anchor = GFXHOST_HUD_ANCHOR_BOTTOM_LEFT,
             .scale = 0.5f}}, wb[4];   // (the map's crop with no fade: the control)
        GfxhostHudWidgets t = {.size = sizeof t, .n = 4, .w = wb}, tb;
        memcpy(wb, w3, sizeof wb);
        CHECK(gfxhost_vk_external_hud_widgets(inst, NULL) == GFXHOST_E_INVALID, "hud widgets: NULL");
        tb = t, tb.size = 8;   CHECK(gfxhost_vk_external_hud_widgets(inst, &tb) == GFXHOST_E_INVALID, "hud widgets: size");
        tb = t, tb.flags = 1;  CHECK(gfxhost_vk_external_hud_widgets(inst, &tb) == GFXHOST_E_INVALID, "hud widgets: flags");
        tb = t, tb.n = GFXHOST_HUD_WIDGETS + 1; CHECK(gfxhost_vk_external_hud_widgets(inst, &tb) == GFXHOST_E_INVALID, "hud widgets: n");
        tb = t, tb.w = NULL;   CHECK(gfxhost_vk_external_hud_widgets(inst, &tb) == GFXHOST_E_INVALID, "hud widgets: w NULL");
        wb[1].name[0] = 0;     CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: an empty name");
        memcpy(wb, w3, sizeof wb); memset(wb[1].name, 'x', sizeof wb[1].name);
        CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: an unterminated name");
        memcpy(wb, w3, sizeof wb); memcpy(wb[1].name, "clock", 6); CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: a name twice");
        memcpy(wb, w3, sizeof wb); wb[0].screen = GFXHOST_VK_EXTERNAL_SCREENS; CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: screen");
        memcpy(wb, w3, sizeof wb); wb[0].w = 0;           CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: w 0");
        memcpy(wb, w3, sizeof wb); wb[0].x = GFXHOST_VK_EXTERNAL_MAX_SIDE; CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: x + w");
        memcpy(wb, w3, sizeof wb); wb[0].anchor = 9;      CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: anchor");
        memcpy(wb, w3, sizeof wb); wb[0].flags = 0x40;    CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: a widget's flags");
        memcpy(wb, w3, sizeof wb); wb[0].dx = 1.5f;       CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: dx");
        memcpy(wb, w3, sizeof wb); wb[0].scale = 9;       CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: scale");
        memcpy(wb, w3, sizeof wb); wb[0].opacity = -0.1f; CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: opacity");
        memcpy(wb, w3, sizeof wb); wb[0].fade_opacity = 2; CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_E_INVALID, "hud widgets: fade opacity");
        memcpy(wb, w3, sizeof wb);
        const char *ht = getenv("EXTPRESENT_HUD_TABLE");
        if (hud_mode && !(ht && !strcmp(ht, "0"))) CHECK(gfxhost_vk_external_hud_widgets(inst, &t) == GFXHOST_OK, "hud widgets");
        GfxhostHudWidgets none = {.size = sizeof none};
        if (!hud_mode) CHECK(gfxhost_vk_external_hud_widgets(inst, &none) == GFXHOST_OK, "hud widgets: none");
        // (HOST_ABI 51) sets: the refusals against the table of four; then (-hud, EXTPRESENT_HUD_SET=1) a table of clock /
        // panel / deco (INTEGER, NO_TOUCH) with the sets a (clock), b (panel + deco: in effect from the first frame) and
        // touch (side by side)
        GfxhostHudSet s3[3] = {{.name = "a", .layout = GFXHOST_HUD_SET_KEEP, .widgets = 0x1},
                               {.name = "b", .layout = GFXHOST_HUD_SET_KEEP, .widgets = 0x6},
                               {.name = "touch", .layout = GFXHOST_SCREEN_LAYOUT_SIDE, .widgets = 0}}, sb[3];
        GfxhostHudSets hs = {.size = sizeof hs, .n = 3, .s = sb, .safe = 0}, hb;
        memcpy(sb, s3, sizeof sb);
        if (hud_mode && !(ht && !strcmp(ht, "0"))) {
            CHECK(gfxhost_vk_external_hud_sets(inst, NULL) == GFXHOST_E_INVALID, "hud sets: NULL");
            hb = hs, hb.size = 8;    CHECK(gfxhost_vk_external_hud_sets(inst, &hb) == GFXHOST_E_INVALID, "hud sets: size");
            hb = hs, hb.flags = 2;   CHECK(gfxhost_vk_external_hud_sets(inst, &hb) == GFXHOST_E_INVALID, "hud sets: flags");
            hb = hs, hb.reserved = 1; CHECK(gfxhost_vk_external_hud_sets(inst, &hb) == GFXHOST_E_INVALID, "hud sets: reserved");
            hb = hs, hb.n = GFXHOST_HUD_SETS + 1; CHECK(gfxhost_vk_external_hud_sets(inst, &hb) == GFXHOST_E_INVALID, "hud sets: n");
            hb = hs, hb.s = NULL;    CHECK(gfxhost_vk_external_hud_sets(inst, &hb) == GFXHOST_E_INVALID, "hud sets: s NULL");
            hb = hs, hb.safe = 0.3f; CHECK(gfxhost_vk_external_hud_sets(inst, &hb) == GFXHOST_E_INVALID, "hud sets: safe");
            sb[1].name[0] = 0;       CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_E_INVALID, "hud sets: an empty name");
            memcpy(sb, s3, sizeof sb); memcpy(sb[1].name, "a", 2); CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_E_INVALID, "hud sets: a name twice");
            memcpy(sb, s3, sizeof sb); sb[2].layout = 8;  CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_E_INVALID, "hud sets: a layout");
            memcpy(sb, s3, sizeof sb); sb[2].layout = GFXHOST_SCREEN_LAYOUT_SIDE | 0x200u; CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_E_INVALID, "hud sets: layout bits");
            memcpy(sb, s3, sizeof sb); sb[0].flags = 1;   CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_E_INVALID, "hud sets: a set's flags");
            memcpy(sb, s3, sizeof sb); sb[0].widgets = 1u << 4; CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_E_INVALID, "hud sets: a widget bit with no widget");
            memcpy(sb, s3, sizeof sb);
            CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_OK, "hud sets: three");
            CHECK(gfxhost_vk_external_hud_set(inst, "nope") == GFXHOST_E_INVALID, "hud set: no such set");
            hb = hs, hb.n = 0, hb.s = NULL;
            CHECK(gfxhost_vk_external_hud_sets(inst, &hb) == GFXHOST_OK, "hud sets: none again (the table's own shown states)");
        }
        uint32_t nr = 7;
        GfxhostHudRect hr1;
        CHECK(gfxhost_vk_external_hud_rects(inst, NULL, 0, NULL) == GFXHOST_E_INVALID, "hud rects: n NULL");
        CHECK(gfxhost_vk_external_hud_rects(inst, NULL, 1, &nr) == GFXHOST_E_INVALID, "hud rects: out NULL with cap");
        CHECK(gfxhost_vk_external_hud_rects(inst, &hr1, 1, &nr) == GFXHOST_OK && nr == 0, "hud rects: none before a frame (%u)", nr);
        if (hud_mode && getenv("EXTPRESENT_HUD_SET")) {
            GfxhostHudWidget w4[3] = {
                {.name = "clock", .screen = 1, .x = 0, .y = 0, .w = SUB_W / 2, .h = SUB_H, .anchor = GFXHOST_HUD_ANCHOR_TOP_LEFT, .scale = 0.5f},
                {.name = "panel", .screen = 1, .x = SUB_W / 2, .y = 0, .w = SUB_W / 2, .h = SUB_H, .anchor = GFXHOST_HUD_ANCHOR_TOP_RIGHT,
                 .flags = GFXHOST_HUD_HIDDEN, .scale = 0.5f},
                {.name = "deco", .screen = 1, .x = SUB_W / 2, .y = 0, .w = SUB_W / 2, .h = SUB_H, .anchor = GFXHOST_HUD_ANCHOR_BOTTOM_LEFT,
                 .flags = GFXHOST_HUD_INTEGER | GFXHOST_HUD_NO_TOUCH, .scale = 0.5f}};
            GfxhostHudWidgets t4 = {.size = sizeof t4, .n = 3, .w = w4};
            CHECK(gfxhost_vk_external_hud_widgets(inst, &t4) == GFXHOST_OK, "hudset: the table");
            CHECK(gfxhost_vk_external_hud_sets(inst, &hs) == GFXHOST_OK, "hudset: the sets");
            CHECK(gfxhost_vk_external_hud_set(inst, "b") == GFXHOST_OK, "hudset: set b");
        }
    }
    if (temporal_mode || hdr_mode == 3) {   // (HOST_ABI 48) the temporal upscaler's opt-in (before the window: the device's features follow it)
        GfxhostTemporal tq = {.size = sizeof tq, .flags = GFXHOST_TEMPORAL_OPT_IN};
        CHECK(gfxhost_temporal_enable(inst, &tq) == 1, "temporal: gfxhost_temporal_enable");
    }
    CHECK(gfxhost_vk_external_device(inst, &d0) == GFXHOST_E_DEVICE, "device before the window: no device");
    CHECK(gfxhost_vk_external_present(inst, &f0) == GFXHOST_E_DEVICE, "present before the window: no device");
    if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "FAIL: SDL_Init: %s\n", SDL_GetError()); return 1; }
    win = SDL_CreateWindow("extpresent", WIN_W, WIN_H, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN);
    if (!win) { fprintf(stderr, "FAIL: SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    gfxhost_window_open(inst, &window);
    gfxhost_window_ready(inst);
    pthread_t t;
    pthread_create(&t, NULL, renderer, NULL);
    while (!atomic_load(&quit_flag)) {
        SDL_Event e;
        while (SDL_WaitEventTimeout(&e, 16)) {}
    }
    pthread_join(t, NULL);
    fflush(stderr);
    _exit(result);
}
