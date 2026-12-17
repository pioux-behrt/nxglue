// SPDX-License-Identifier: MIT
// gfx-host PICA200 (pica-vk G4, CONTRACTS §1.48 r95): the library's renderer for a gfxhost_pica and its screens.
// - gfxhost_pica_setup (before the window): the outside-renderer path (gfxhost_vk_external_enable), what the renderer
//   asks of the device (logicOp), the cache id and the renderer's pipeline key (gfxhost_vk_external_config).
// - gfxhost_pica_renderer (after the window): a pica_vk on the library's device: its queue (gfxhost_vk_queue_submit2:
//   the queue lock and the device-loss path; gfxhost_vk_external_lost for fence waits), its pipeline cache
//   (gfxhost_vk_external_pipeline_cache), the core's GLSL compiler at the guest-GPU rule (vk_glsl_to_spirv_precise:
//   no spirv-opt, NoContraction on every stage, cached in cache/spirv), the render scale from the render size hint
//   (gfxhost_vk_external_hint), the Widescreen row (the top screen 426 x 240).
// - gfxhost_pica_frame: both screens into this renderer's present images (three per screen, each written again only
//   after gfxhost_vk_external_wait), then gfxhost_vk_external_present_screens: the top screen the main one, the bottom
//   screen a sub screen with the touch flag. Layouts, the hotkeys and the touch map are the screens path's.
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "gfxhost_vk_external.h"
#include "../vk_int.h"
#include "../../../nvn/vulkan/glsl_precise.h"
#include "../../../nvn/ext_screens.h"   // (the Widescreen row)
#include "../../../nvn/host.h"   // (last: LOG)

#define PICA_PIPELINE_KEY "gfxhost-pica 1"   // (GfxhostVkExternalConfig.pipeline_key: a new key starts a new cache)
enum { RING = 3 };
enum { WIDE_ROWS = 426 };   // (the Widescreen row) the top screen's columns at 16:9: 240 x 16 / 9 = 426.7, even (same margins)

typedef struct pica_lib {
    struct GfxhostInstance *inst;
    gfxhost_pica *p;
    pica_vk *v;
    pvk_image img[2][RING];        // the screens' present images: R8G8B8A8_UNORM, storage + sampled + transfer source
    int given[2][RING];            // presented at least once (the library knows it: forget before freeing)
    uint32_t at[2];                // the next image of each screen
    pvk_image last[2];             // after a scale change: the last frame's images, forgotten after the next present
    int last_given[2];
    uint32_t want, want_n;         // the scale the hint asks for, and for how many frames in a row
} pica_lib;

static atomic_int setup_done;      // gfxhost_pica_setup was called (the outside-renderer state is the core's, one)

static uint64_t h64(VkImage img)
{
    uint64_t h = 0;
    memcpy(&h, &img, sizeof img);
    return h;
}

// ---- the renderer's hooks into the library ------------------------------------------------------------------------
static int lib_compile(void *user, uint32_t stage, const char *glsl, uint32_t **words, size_t *nwords)
{
    (void)user;
    static const char *const names[3] = {"pica vertex", "pica fragment", "pica compute"};
    if (stage > 2)
        return -1;
    *words = vk_glsl_to_spirv_precise(glsl, (int)stage, names[stage], nwords);
    return *words ? 0 : -1;
}

static void lib_lock(void *user) { gfxhost_vk_queue_lock(((pica_lib *)user)->inst); }
static void lib_unlock(void *user) { gfxhost_vk_queue_unlock(((pica_lib *)user)->inst); }

static int32_t lib_submit(void *user, VkCommandBuffer cmd, VkFence fence)
{
    pica_lib *l = user;
    VkCommandBufferSubmitInfo cb = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd};
    VkSubmitInfo2 si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1,
                        .pCommandBufferInfos = &cb};
    uint64_t f = 0;
    memcpy(&f, &fence, sizeof fence);
    return gfxhost_vk_queue_submit2(l->inst, 1, &si, f);
}

static void lib_lost(void *user, int32_t vk_result, const char *where)
{
    gfxhost_vk_external_lost(((pica_lib *)user)->inst, vk_result, where);
}

// an image the library may hold: forgotten first (waits until its presents are done); 0 freed, -1 kept (the last
// frame presented: the library may draw it again, so it lives on until the process ends)
static int image_drop(pica_lib *l, pvk_image *im, int given)
{
    if (!im->img)
        return 0;
    if (given && gfxhost_vk_external_forget(l->inst, h64(im->img), UINT64_MAX) != GFXHOST_OK) {
        memset(im, 0, sizeof *im);
        return -1;
    }
    pvk_image_free(l->v, im);
    return 0;
}

static void lib_release(void *user)
{
    pica_lib *l = user;
    for (int i = 0; i < 2; i++) {
        image_drop(l, &l->last[i], l->last_given[i]);
        for (int k = 0; k < RING; k++)
            image_drop(l, &l->img[i][k], l->given[i][k]);
    }
    pica_vk_destroy(l->v);
    free(l);
}

// ---- setup and the renderer ---------------------------------------------------------------------------------------
GFXHOST_PICA_API uint32_t gfxhost_pica_setup(struct GfxhostInstance *inst, const gfxhost_pica_setup_info *s)
{
    if (!inst || !s || s->size < sizeof *s || (s->flags & ~GFXHOST_PICA_SETUP_WIDESCREEN))
        return GFXHOST_E_INVALID;
    uint32_t r = gfxhost_vk_external_enable(inst);
    if (r != GFXHOST_OK)
        return r;
    // logic ops where the device has them (vk_dev.c reads the physical device's: the want makes them enabled)
    static const VkPhysicalDeviceFeatures f10 = {.logicOp = VK_TRUE};
    GfxhostVkExternalWants w = {.size = sizeof w, .features10 = &f10};
    if ((r = gfxhost_vk_external_want(inst, &w)) != GFXHOST_OK)
        return r;
    GfxhostVkExternalConfig c = {.size = sizeof c, .cache_id = s->cache_id, .pipeline_key = PICA_PIPELINE_KEY,
                                 .mem_reserve_bytes = s->mem_reserve_bytes ? s->mem_reserve_bytes : 256ull << 20};
    if ((r = gfxhost_vk_external_config(inst, &c)) != GFXHOST_OK)
        return r;
    gfxhost__sv_widescreen_offer((s->flags & GFXHOST_PICA_SETUP_WIDESCREEN) != 0);
    atomic_store(&setup_done, 1);
    return GFXHOST_OK;
}

GFXHOST_PICA_API uint32_t gfxhost_pica_renderer(gfxhost_pica *p, struct GfxhostInstance *inst)
{
    if (!p || !inst)
        return GFXHOST_E_INVALID;
    if (p->sink.draw)
        return GFXHOST_E_BUSY;
    if (!atomic_load(&setup_done))
        return GFXHOST_E_UNSUPPORTED;
    GfxhostVkExternalDevice d = {.size = sizeof d};
    uint32_t r = gfxhost_vk_external_device(inst, &d);
    if (r != GFXHOST_OK)
        return r;
    if (d.effective_api_version < VK_API_VERSION_1_3) {   // (dynamic rendering and submit2 by their core names)
        LOG("[pica] renderer: the device runs at Vulkan %u.%u, the PICA200 renderer needs 1.3\n",
            VK_API_VERSION_MAJOR(d.effective_api_version), VK_API_VERSION_MINOR(d.effective_api_version));
        return GFXHOST_E_UNSUPPORTED;
    }
    uint64_t pc = 0;
    if (gfxhost_vk_external_pipeline_cache(inst, &pc) != GFXHOST_OK)
        pc = 0;
    pica_lib *l = calloc(1, sizeof *l);
    if (!l)
        return GFXHOST_E_DEVICE;
    l->inst = inst, l->p = p;
    pica_vk_cfg cfg = {.phys = (VkPhysicalDevice)d.phys, .dev = (VkDevice)d.device, .queue = (VkQueue)d.queue,
                       .qfam = d.queue_family, .scale = 1, .user = l, .compile = lib_compile, .lock = lib_lock,
                       .unlock = lib_unlock, .submit = lib_submit, .lost = lib_lost, .release = lib_release};
    memcpy(&cfg.pcache, &pc, sizeof cfg.pcache);
    // (spec_constants stays 0, the generic fragment form, until a quirks row says a driver handles them well)
    l->v = pica_vk_create(&cfg);
    if (!l->v) {
        free(l);
        LOG("[pica] renderer: could not be made on the library's device\n");
        return GFXHOST_E_DEVICE;
    }
    pica_vk_attach(p, l->v);
    p->stats.scale = 1;
    LOG("[pica] renderer on the library's device (Vulkan %u.%u, depth %s, pipeline cache %s)\n",
        VK_API_VERSION_MAJOR(d.effective_api_version), VK_API_VERSION_MINOR(d.effective_api_version),
        pica_vk_depth_format(l->v) == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32F_S8", pc ? "kept" : "none");
    return GFXHOST_OK;
}

// ---- the render scale and the Widescreen row ------------------------------------------------------------------------
// the scale for a render size (the hint: the main screen's place x the Internal resolution row) over the top screen's
// cols x 240, rounded, 1..4
static uint32_t scale_for_size(uint32_t rw, uint32_t rh, uint32_t cols)
{
    uint32_t a = rw > rh ? rw : rh, b = rw > rh ? rh : rw;   // (a quarter turn swaps them)
    double k = (double)a / cols < (double)b / 240.0 ? (double)a / cols : (double)b / 240.0;
    return k < 1.5 ? 1u : k >= 3.5 ? 4u : (uint32_t)(k + 0.5);
}

// the images of the old size go: the last frame's pair after the next present, the others now
static void images_resized(pica_lib *l)
{
    for (int i = 0; i < 2; i++) {
        uint32_t lk = (l->at[i] + RING - 1) % RING;
        for (int k = 0; k < RING; k++) {
            if ((uint32_t)k == lk && l->given[i][k]) {
                image_drop(l, &l->last[i], l->last_given[i]);
                l->last[i] = l->img[i][k], l->last_given[i] = 1;
                memset(&l->img[i][k], 0, sizeof l->img[i][k]);
            } else {
                image_drop(l, &l->img[i][k], l->given[i][k]);
            }
            l->given[i][k] = 0;
        }
        l->at[i] = 0;
    }
}

static void lib_size(pica_lib *l)
{
    uint32_t rows = gfxhost__sv_widescreen() ? WIDE_ROWS : 0;
    if (rows != pica_vk_wide(l->v) && !pica_vk_set_wide(l->v, rows)) {   // (the player's row: at once, between frames)
        images_resized(l);
        l->want_n = 0;
        LOG("[pica] widescreen %s (the top screen %u x 240)\n", rows ? "on" : "off", rows ? rows : 400u);
    }
    GfxhostVkExternalHint h = {.size = sizeof h};
    if (gfxhost_vk_external_hint(l->inst, GFXHOST_SCREEN_MAIN, &h) != GFXHOST_OK || !h.render_w || !h.render_h)
        return;   // (before the first frame is drawn)
    uint32_t s = scale_for_size(h.render_w, h.render_h, rows ? rows : 400u);
    if (s == pica_vk_scale(l->v)) {
        l->want_n = 0;
        return;
    }
    if (s != l->want)
        l->want = s, l->want_n = 0;
    if (++l->want_n < 3)   // (a window being resized: once the size holds for three frames)
        return;
    pica_vk_set_scale(l->v, s);
    images_resized(l);
    l->want_n = 0;
    LOG("[pica] render scale %ux (the render size hint %ux%u)\n", s, h.render_w, h.render_h);
}

// ---- a frame ----------------------------------------------------------------------------------------------------------
GFXHOST_PICA_API uint32_t gfxhost_pica_frame(gfxhost_pica *p)
{
    if (!p)
        return GFXHOST_E_INVALID;
    pica_vk *v = p->sink.user;
    if (p->sink.draw != pvk_draw || !v || v->cfg.release != lib_release)
        return GFXHOST_E_UNSUPPORTED;
    pica_lib *l = v->cfg.user;
    pica_flush_immediate(p);
    lib_size(l);
    GfxhostVkExternalScreen s[2];
    uint32_t k[2];
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t w, h;
        pica_vk_screen_size(v, i, &w, &h);
        k[i] = l->at[i];
        pvk_image *im = &l->img[i][k[i]];
        if (!im->img) {
            if (pvk_image_make(v, im, VK_FORMAT_R8G8B8A8_UNORM, w, h,
                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT))
                return GFXHOST_E_DEVICE;
        } else if (l->given[i][k[i]]) {   // (the library's presents of it done before it is written again)
            gfxhost_vk_external_wait(l->inst, h64(im->img), UINT64_MAX);
        }
        if (pica_vk_screen(v, i, im->view))
            return GFXHOST_E_DEVICE;
        s[i] = (GfxhostVkExternalScreen){.image = h64(im->img), .format = VK_FORMAT_R8G8B8A8_UNORM,
                                         .layout = VK_IMAGE_LAYOUT_GENERAL, .width = w, .height = h,
                                         .role = i ? GFXHOST_SCREEN_SUB : GFXHOST_SCREEN_MAIN,
                                         .filter = GFXHOST_SCREEN_FILTER_DEFAULT, .touch = i == 1};
    }
    if (pica_vk_flush(v))
        return GFXHOST_E_DEVICE;
    GfxhostVkExternalScreens f = {.size = sizeof f, .n = 2, .s = s};
    uint32_t r = gfxhost_vk_external_present_screens(l->inst, &f);
    if (r == GFXHOST_OK) {
        for (int i = 0; i < 2; i++) {
            l->given[i][k[i]] = 1;
            l->at[i] = (k[i] + 1) % RING;
            image_drop(l, &l->last[i], l->last_given[i]);   // (a scale change's old pair: no longer the last frame)
            l->last_given[i] = 0;
        }
        p->stats.frames++;
    }
    p->stats.scale = pica_vk_scale(v);
    p->stats.wide = pica_vk_wide(v);
    return r;
}
