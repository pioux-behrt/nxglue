// gfx-host: an outside renderer's frames (include/gfxhost_vk_external.h, CONTRACTS §1.40, HOST_ABI 33). The port draws
// with its own Vulkan code on the library's device; each frame's image is wrapped as one of GFXHOST_VK_EXTERNAL_IMAGES
// slot textures (an NvnTexture and its TexBackend over the port's VkImage, fixed storage: no heap allocation per frame)
// and handed to backend_present, so the frame takes the NVN game's present path unchanged (device.c
// backend_present_now calls the three hooks below for a slot texture: the layout barrier, the aspect inside the game's
// place, the release point). The queue lock is the one change to the library's own paths, and only once enabled.
// (HOST_ABI 45, CONTRACTS §1.40 Screens) a frame of screens: every image is a slot; the main screen's slot carries the
// frame's screens and takes the present path; the others are drawn by the screen pass after it
// (gfxhost__ext_screens_draw), placed by screen_layout.h from the rows ../ext_screens.c reads.
// (HOST_ABI 48, CONTRACTS §1.40 Temporal inputs) a frame's depth, motion-vector and UI images are slots too, carried
// by the frame's main slot like its screens: exec_present.c up_prepare / up_run read the depth and vectors
// (gfxhost__ext_temporal), the screen pass draws the UI layer over the main screen.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include "vk.h"
#include "record.h"
#include "../be.h"
#include "../host.h"
#include "ext_present.h"
#include "../ext_screens.h"
#include "../screen_layout.h"
#include "../adaptive.h"
#include "../fps_target.h"
#include "../temporal.h"
#include "../temporal_math.h"
#include "gfxhost_vk_external.h"

pthread_mutex_t gfxhost__vk_queue_mu = PTHREAD_MUTEX_INITIALIZER;
_Atomic int gfxhost__vk_queue_shared;

void gfxhost__vk_device_idle(void) {
    if (!atomic_load_explicit(&gfxhost__vk_queue_shared, memory_order_relaxed)) { vkDeviceWaitIdle(g_vk.dev); return; }
    pthread_mutex_lock(&gfxhost__vk_queue_mu);
    vkDeviceWaitIdle(g_vk.dev);
    pthread_mutex_unlock(&gfxhost__vk_queue_mu);
}

// The library's submissions under the lock: the core's one submission hook (exec.c gfxhost__vk_submit2), chained to an
// owner's wrapper when there is one. Device loss keeps the plain path's outcome (record.c: the dump, then fatal).
static VkResult (*ext_prev_submit)(const VkSubmitInfo2 *si, VkFence fence);
static VkResult ext_submit2(const VkSubmitInfo2 *si, VkFence fence) {
    pthread_mutex_lock(&gfxhost__vk_queue_mu);
    VkResult r = ext_prev_submit ? ext_prev_submit(si, fence) : g_vk.fn.QueueSubmit2(g_vk.queue, 1, si, fence);
    pthread_mutex_unlock(&gfxhost__vk_queue_mu);
    if (r == VK_ERROR_DEVICE_LOST && !ext_prev_submit) {
        extern void vk_devlost_dump(void);
        vk_devlost_dump();
        vk_device_fault_report();
        FATAL("[ext] vkQueueSubmit2: device lost\n");
    }
    return r;
}

// ---- the slots: one per image the port presents (kept until it forgets the image)
typedef struct ExtSlot ExtSlot;
enum { EXT_AUX_DEPTH, EXT_AUX_MV, EXT_AUX_UI, EXT_AUX_N };   // (HOST_ABI 48) a frame's other images
typedef struct { ExtSlot *s; float aspect; uint32_t filter, touch, main; float fx, fy; } ExtScr;   // (HOST_ABI 45) a frame's
// screen; fx, fy (HOST_ABI 46): the content part of its image (0: all of it)
struct ExtSlot {
    NvnTexture tex;          // what backend_present takes; tex.backend = &b
    TexBackend b;            // the port's image as the library's texture (no memory of ours, never destroyed by us)
    VkImage image;           // VK_NULL_HANDLE: free
    uint32_t format, w, h;
    uint32_t layout;         // (written by the port's present, read by the render thread's begin) the layout to leave
    float aspect;
    uint32_t cw, ch;         // (HOST_ABI 46; as layout) the frame's content part, top-left (the whole image: w, h)
    uint32_t cs;             // (HOST_ABI 48; as layout) the frame's colorspace (GFXHOST_VK_EXTERNAL_CS_*; 0: SDR)
    uint64_t queued, done;   // presents queued / drawn by the render thread (ext_mu)
    uint64_t seq;            // the newest submission that read the image (ext_mu)
    bool stale;              // its cached views are of an earlier image (the render thread drops them first)
    uint32_t nscr;           // (HOST_ABI 45; on a frame's main slot) the frame's screens; 0: a plain frame
    ExtScr scr[GFXHOST_VK_EXTERNAL_SCREENS];
    // (HOST_ABI 48; on a plain frame's main slot, as layout) its depth, vectors and UI layer (NULL: none) and the
    // temporal inputs' numbers (tp.depth / tp.mv: filled by the render thread's begin)
    ExtSlot *aux[EXT_AUX_N];
    GfxhostExtTemporal tp;
};
static ExtSlot slots[GFXHOST_VK_EXTERNAL_IMAGES];
static _Atomic uint64_t ext_presents;   // (HOST_ABI 46) frames presented so far (the hint's frame index)
static ExtSlot *ext_last;     // the last slot presented (backend_represent may draw it again)
static pthread_mutex_t ext_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ext_cv;
static pthread_once_t ext_once = PTHREAD_ONCE_INIT;
static _Atomic int ext_on;
static _Atomic uint32_t place_w, place_h;
_Atomic int gfxhost__ext_hdr_seen;   // (device.c) an HDR frame (colorspace 1 / 2) was presented: float HDR chain images

static void ext_init(void) {
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&ext_cv, &a);
    pthread_condattr_destroy(&a);
}
static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
// (ext_mu held) until the render thread drew every present of s, or the deadline (false)
static bool wait_drawn(ExtSlot *s, uint64_t deadline) {
    while (s->done < s->queued) {
        if (deadline == UINT64_MAX) { pthread_cond_wait(&ext_cv, &ext_mu); continue; }
        uint64_t now = mono_ns();
        if (now >= deadline) return false;
        struct timespec ts = {(time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull)};
        pthread_cond_timedwait(&ext_cv, &ext_mu, &ts);
    }
    return true;
}
// (ext_mu held, released and taken again) drawn, then the GPU done with it
static bool wait_idle(ExtSlot *s, uint64_t deadline) {
    if (!wait_drawn(s, deadline)) return false;
    uint64_t seq = s->seq;
    if (!seq) return true;
    pthread_mutex_unlock(&ext_mu);
    uint64_t now = mono_ns();
    int ok = deadline == UINT64_MAX ? gfxhost__vk_seq_wait_for(seq, UINT64_MAX)
                                    : now < deadline && gfxhost__vk_seq_wait_for(seq, deadline - now);
    pthread_mutex_lock(&ext_mu);
    return ok != 0;
}
static uint64_t deadline_of(uint64_t timeout_ns) {
    uint64_t now = mono_ns();
    return timeout_ns == UINT64_MAX || timeout_ns > UINT64_MAX - now ? UINT64_MAX : now + timeout_ns;
}
_Static_assert(sizeof(VkImage) == sizeof(uint64_t), "VkImage is 64 bits on every target");
static VkImage img_of(uint64_t h) { VkImage i; memcpy(&i, &h, sizeof i); return i; }   // (the header's uint64_t form)
static ExtSlot *find(VkImage image) {
    for (uint32_t i = 0; i < GFXHOST_VK_EXTERNAL_IMAGES; i++) if (slots[i].image == image) return &slots[i];
    return NULL;
}
// (HOST_ABI 48) the aspects a layout change of an image of format f covers
static VkImageAspectFlags whole_aspect(uint32_t f) {
    switch (f) {
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}
static void slot_set(ExtSlot *s, const GfxhostVkExternalFrame *f) {   // (ext_mu held; s idle and not ext_last)
    memset(&s->tex, 0, sizeof s->tex);
    memset(&s->b, 0, sizeof s->b);
    s->image = img_of(f->image), s->format = f->format, s->w = f->width, s->h = f->height;
    TexBackend *b = &s->b;
    b->image = s->image, b->format = (VkFormat)f->format, b->base_type = VK_IMAGE_VIEW_TYPE_2D;
    b->width = f->width, b->height = f->height, b->depth = b->layers = b->levels = b->samples = 1;
    bool depth = whole_aspect(f->format) != VK_IMAGE_ASPECT_COLOR_BIT;   // (HOST_ABI 48: a frame's depth image)
    b->aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    b->gpu_owned = b->uploaded = b->defined = true;   // (the port's contents: never uploaded or cleared by the library)
    b->usage = VK_IMAGE_USAGE_SAMPLED_BIT | (depth ? 0 : VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    b->view_over = true;   // (views_forget scans the view table for it)
    s->tex.width = f->width, s->tex.height = f->height, s->tex.depth = s->tex.levels = s->tex.samples = 1;
    s->tex.backend = b;
    s->stale = true;
}

static bool format_ok(uint32_t f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_R16G16B16A16_SFLOAT: return true;
    default: return false;
    }
}
static bool layout_ok(uint32_t l) {
    switch (l) {
    case VK_IMAGE_LAYOUT_GENERAL: case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return true;
    default: return false;
    }
}
// (HOST_ABI 48) the frame's depth and vectors
static bool depth_ok(uint32_t f, uint32_t l) {
    bool col = f == VK_FORMAT_R32_SFLOAT;
    if (!col && whole_aspect(f) == VK_IMAGE_ASPECT_COLOR_BIT) return false;
    switch (l) {
    case VK_IMAGE_LAYOUT_GENERAL: case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return true;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL: return !col;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return col;
    default: return false;
    }
}
static bool mv_ok(uint32_t f, uint32_t l) {
    return (f == VK_FORMAT_R16G16_SFLOAT || f == VK_FORMAT_R16G16B16A16_SFLOAT || f == VK_FORMAT_R32G32_SFLOAT) &&
           (l == VK_IMAGE_LAYOUT_GENERAL || l == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || l == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}
static bool fin(float v) { return isfinite(v); }
static bool fin_pos(float v) { return isfinite(v) && v >= 0; }

// ---- the calls (gfxhost_vk_external.h)
uint32_t gfxhost_vk_external_enable(struct GfxhostInstance *inst) {
    (void)inst;
    pthread_once(&ext_once, ext_init);
    pthread_mutex_lock(&ext_mu);
    uint32_t r = GFXHOST_OK;
    if (atomic_load(&ext_on)) r = GFXHOST_OK;
    else if (g_vk.dev) r = GFXHOST_E_BUSY;   // (the library's queue calls since the device was made were not locked)
    else {
        ext_prev_submit = gfxhost__core_queue_submit2;
        gfxhost__core_queue_submit2 = ext_submit2;
        atomic_store(&gfxhost__vk_queue_shared, 1);
        atomic_store(&ext_on, 1);
        adaptive_ext_hold(true);   // (HOST_ABI 46) until gfxhost_vk_external_config sets GFXHOST_VK_EXTERNAL_F_SCALES
        LOG("[ext] an outside renderer shares the device: queue calls under gfxhost_vk_queue_lock\n");
    }
    pthread_mutex_unlock(&ext_mu);
    return r;
}

// (HOST_ABI 38) the outside renderer's wants: copied here, read once by device.c's device create (gfxhost__ext_wants)
static GfxhostVkWants ext_wants;
static bool ext_wants_set;
static _Atomic uint32_t ext_granted;
const GfxhostVkWants *gfxhost__ext_wants(void) { return ext_wants_set ? &ext_wants : NULL; }
void gfxhost__ext_wants_granted(uint32_t bits) { atomic_store(&ext_granted, bits); }

uint32_t gfxhost_vk_external_want(struct GfxhostInstance *inst, const GfxhostVkExternalWants *w) {
    (void)inst;
    if (!w || w->size < sizeof *w || w->reserved || w->n_extensions > GFXHOST_VK_EXTERNAL_WANT_EXTENSIONS ||
        w->n_features > GFXHOST_VK_EXTERNAL_WANT_FEATURES || (w->n_extensions && !w->extensions) || (w->n_features && !w->features))
        return GFXHOST_E_INVALID;
    static GfxhostVkWants c;   // (main thread, before the window: no other writer)
    memset(&c, 0, sizeof c);
    for (uint32_t i = 0; i < w->n_extensions; i++) {
        const char *n = w->extensions[i];
        if (!n || !*n || strlen(n) >= VK_MAX_EXTENSION_NAME_SIZE) return GFXHOST_E_INVALID;
        memcpy(c.ext[i], n, strlen(n) + 1);
    }
    c.n_ext = w->n_extensions;
    if (w->features10) c.has10 = true, memcpy(&c.f10, w->features10, sizeof c.f10);
    for (uint32_t i = 0; i < w->n_features; i++) {
        const GfxhostVkExternalFeature *e = &w->features[i];
        if (!e->features || e->reserved || e->size < sizeof(VkBaseInStructure) + sizeof(VkBool32) || e->size % 4 ||
            e->size > GFXHOST_VK_EXTERNAL_FEATURE_MAX || (e->extension && (!*e->extension || strlen(e->extension) >= VK_MAX_EXTENSION_NAME_SIZE)))
            return GFXHOST_E_INVALID;
        VkStructureType st = ((const VkBaseInStructure *)e->features)->sType;
        for (uint32_t k = 0; k < i; k++)
            if (((const VkBaseInStructure *)(const void *)c.feat[k].bits)->sType == st) return GFXHOST_E_INVALID;
        if (e->extension) memcpy(c.feat[i].ext, e->extension, strlen(e->extension) + 1);
        c.feat[i].size = e->size;
        memcpy(c.feat[i].bits, e->features, e->size);
        ((VkBaseOutStructure *)(void *)c.feat[i].bits)->pNext = NULL;
    }
    c.n_feat = w->n_features;
    pthread_once(&ext_once, ext_init);
    pthread_mutex_lock(&ext_mu);
    uint32_t r = GFXHOST_OK;
    if (!atomic_load(&ext_on)) r = GFXHOST_E_UNSUPPORTED;
    else if (g_vk.dev) r = GFXHOST_E_BUSY;
    else {
        ext_wants = c, ext_wants_set = true;
        LOG("[ext] the outside renderer wants %u extensions, %u feature structs%s\n", c.n_ext, c.n_feat,
            c.has10 ? " and core features" : "");
    }
    pthread_mutex_unlock(&ext_mu);
    return r;
}

uint32_t gfxhost_vk_external_device(struct GfxhostInstance *inst, GfxhostVkExternalDevice *out) {
    (void)inst;
    if (!out || out->size < offsetof(GfxhostVkExternalDevice, present_format) + sizeof out->present_format) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    if (!g_vk.dev) return GFXHOST_E_DEVICE;
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(g_vk.phys, &pp);
    uint32_t eff = g_vk.api_eff;
    GfxhostVkExternalDevice d = {
        .size = (uint32_t)sizeof d, .api_version = pp.apiVersion, .effective_api_version = eff,
        .vk_flags = (VK_API_VERSION_MINOR(eff) < 3 ? GFXHOST_VK_EXTERNAL_KHR13_NAMES : 0u) |
                    (VK_API_VERSION_MINOR(eff) < 2 ? GFXHOST_VK_EXTERNAL_KHR12_NAMES : 0u),
        .instance = (void *)g_vk.inst, .phys = (void *)g_vk.phys, .device = (void *)g_vk.dev, .queue = (void *)g_vk.queue,
        .queue_family = g_vk.qfam, .present_format = (uint32_t)g_vk.sc_format,
        .get_instance_proc_addr = (GfxhostVkVoidFunction (*)(void *, const char *))vkGetInstanceProcAddr,
        .wants_granted = atomic_load(&ext_granted)};
    uint32_t n = out->size < sizeof d ? out->size : (uint32_t)sizeof d;
    memcpy(out, &d, n);
    out->size = n;
    return GFXHOST_OK;
}

bool gfxhost__ext_enabled(void) { return atomic_load_explicit(&ext_on, memory_order_relaxed) != 0; }

void gfxhost_vk_queue_lock(struct GfxhostInstance *inst) { (void)inst; pthread_mutex_lock(&gfxhost__vk_queue_mu); }
void gfxhost_vk_queue_unlock(struct GfxhostInstance *inst) { (void)inst; pthread_mutex_unlock(&gfxhost__vk_queue_mu); }

// (HOST_ABI 46) the content part: a frame of the HOST_ABI 33 size has none (the whole image)
#define FRAME46 offsetof(GfxhostVkExternalFrame, colorspace)   // (the HOST_ABI 46 size: no HOST_ABI 48 fields)
static void content_of(const GfxhostVkExternalFrame *f, uint32_t *cw, uint32_t *ch) {
    bool has = f->size >= FRAME46 && f->content_w;
    *cw = has ? f->content_w : f->width, *ch = has ? f->content_h : f->height;
}
static bool frame_ok(const GfxhostVkExternalFrame *f) {
    if (f && f->size >= FRAME46 && (!f->content_w != !f->content_h || f->content_w > f->width || f->content_h > f->height))
        return false;
    return f && f->size >= offsetof(GfxhostVkExternalFrame, content_w) && !f->flags && !f->reserved0 && f->image && format_ok(f->format) && layout_ok(f->layout) &&
           f->width && f->height && f->width <= GFXHOST_VK_EXTERNAL_MAX_SIDE && f->height <= GFXHOST_VK_EXTERNAL_MAX_SIDE &&
           f->aspect >= 0 && f->aspect < 1e6f;
}
// (HOST_ABI 48) the fields past content_h: GFXHOST_OK or GFXHOST_E_INVALID
static uint32_t frame47_check(const GfxhostVkExternalFrame *f) {
    if (f->size < sizeof *f) return GFXHOST_OK;
    if (f->colorspace > GFXHOST_VK_EXTERNAL_CS_HDR10_ST2084 || f->reset > 1) return GFXHOST_E_INVALID;
    if ((f->colorspace == GFXHOST_VK_EXTERNAL_CS_EXTENDED_SRGB_LINEAR && f->format != VK_FORMAT_R16G16B16A16_SFLOAT) ||
        (f->colorspace == GFXHOST_VK_EXTERNAL_CS_HDR10_ST2084 && f->format != VK_FORMAT_A2B10G10R10_UNORM_PACK32))
        return GFXHOST_E_INVALID;
    if (!f->depth != !f->mv) return GFXHOST_E_INVALID;
    if (f->depth && (!depth_ok(f->depth_format, f->depth_layout) || !mv_ok(f->mv_format, f->mv_layout))) return GFXHOST_E_INVALID;
    if (!fin(f->mv_scale_x) || !fin(f->mv_scale_y) || !fin(f->jitter_x) || !fin(f->jitter_y) || !fin_pos(f->camera_near) ||
        !fin_pos(f->camera_far) || !fin_pos(f->fov_y) || !fin_pos(f->gpu_ms))
        return GFXHOST_E_INVALID;
    if (f->ui && (!format_ok(f->ui_format) || !layout_ok(f->ui_layout) || !f->ui_width || !f->ui_height ||
                  f->ui_width > GFXHOST_VK_EXTERNAL_MAX_SIDE || f->ui_height > GFXHOST_VK_EXTERNAL_MAX_SIDE))
        return GFXHOST_E_INVALID;
    uint64_t im[4] = {f->image, f->depth, f->mv, f->ui};
    for (int i = 0; i < 4; i++)
        for (int k = i + 1; k < 4; k++) if (im[i] && im[i] == im[k]) return GFXHOST_E_INVALID;
    return GFXHOST_OK;
}
// (HOST_ABI 48) f's other images as frames of their own (whole images; NULL slots: none). Depth and vectors only while
// a temporal upscaler runs (else not read and not held: the hint's temporal 0)
static uint32_t aux_frames(const GfxhostVkExternalFrame *f, GfxhostVkExternalFrame ax[EXT_AUX_N]) {
    uint32_t n = 0;
    memset(ax, 0, sizeof(GfxhostVkExternalFrame) * EXT_AUX_N);
    if (f->size < sizeof *f) return 0;
    const uint32_t base = (uint32_t)offsetof(GfxhostVkExternalFrame, content_w);
    if (f->depth && gfxhost__temporal_on) {
        ax[EXT_AUX_DEPTH] = (GfxhostVkExternalFrame){.size = base, .image = f->depth, .format = f->depth_format,
                                                     .layout = f->depth_layout, .width = f->width, .height = f->height};
        ax[EXT_AUX_MV] = (GfxhostVkExternalFrame){.size = base, .image = f->mv, .format = f->mv_format, .layout = f->mv_layout,
                                                  .width = f->width, .height = f->height};
        n += 2;
    }
    if (f->ui) {
        ax[EXT_AUX_UI] = (GfxhostVkExternalFrame){.size = base, .image = f->ui, .format = f->ui_format, .layout = f->ui_layout,
                                                  .width = f->ui_width, .height = f->ui_height};
        n++;
    }
    return n;
}
// (ext_mu held) f's slot: its image's (a new image under the same handle: waited idle, set again) or a free one; NULL: none free
static ExtSlot *slot_take(const GfxhostVkExternalFrame *f) {
    ExtSlot *s = find(img_of(f->image));
    if (s && (s->format != f->format || s->w != f->width || s->h != f->height)) {   // (the same handle, a new image)
        wait_idle(s, UINT64_MAX);
        slot_set(s, f);
    } else if (!s) {
        s = find(VK_NULL_HANDLE);
        if (!s) return NULL;
        slot_set(s, f);
        static int nlog;
        if (nlog++ < 16) LOG("[ext] image %#llx: %ux%u format %u (slot %d)\n", (unsigned long long)f->image, f->width, f->height, f->format, (int)(s - slots));
    }
    return s;
}
// (ext_mu held) one more present of s: its previous one drawn first (the fields below are the render thread's next read)
static void slot_queue(ExtSlot *s, const GfxhostVkExternalFrame *f) {
    wait_drawn(s, UINT64_MAX);
    s->layout = f->layout;
    content_of(f, &s->cw, &s->ch);
    s->cs = f->size >= sizeof *f ? f->colorspace : 0;
    s->aspect = f->aspect > 0 ? f->aspect : (float)s->cw / (float)s->ch;
    s->queued++;
}
// (ext_mu held) s is a screen of the last frame presented (the library may draw it again)
static bool in_last(const ExtSlot *s) {
    if (!ext_last) return false;
    if (s == ext_last) return true;
    for (uint32_t k = 0; k < ext_last->nscr; k++) if (ext_last->scr[k].s == s) return true;
    for (uint32_t k = 0; k < EXT_AUX_N; k++) if (ext_last->aux[k] == s) return true;   // (HOST_ABI 48)
    return false;
}
static _Atomic uint32_t ext_gpu_bits;   // (HOST_ABI 48) the last frame's gpu_ms (float bits; 0: not measured)

uint32_t gfxhost_vk_external_present(struct GfxhostInstance *inst, const GfxhostVkExternalFrame *f) {
    (void)inst;
    if (!frame_ok(f)) return GFXHOST_E_INVALID;
    if (frame47_check(f) != GFXHOST_OK) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    if (!g_vk.dev) return GFXHOST_E_DEVICE;
    if (f->size >= sizeof *f && f->colorspace && !atomic_load_explicit(&gfxhost__ext_hdr_seen, memory_order_relaxed)) {
        atomic_store(&gfxhost__ext_hdr_seen, 1);   // (device.c: float HDR chain images from the next swapchain, HDR output on)
        LOG("[ext] an HDR frame (colorspace %u): converted on the render thread (HDR output on: kept above paper white, "
            "else tone-mapped to SDR)\n", f->colorspace);
    }
    GfxhostVkExternalFrame ax[EXT_AUX_N];
    uint32_t nax = aux_frames(f, ax);
    pthread_mutex_lock(&ext_mu);
    if (nax) {   // (all or none: enough slots for the images not held yet)
        uint32_t need = !find(img_of(f->image)), have = 0;
        for (uint32_t k = 0; k < EXT_AUX_N; k++) need += ax[k].image && !find(img_of(ax[k].image));
        for (uint32_t i = 0; i < GFXHOST_VK_EXTERNAL_IMAGES; i++) have += slots[i].image == VK_NULL_HANDLE;
        if (need > have) { pthread_mutex_unlock(&ext_mu); return GFXHOST_E_LIMIT; }
    }
    ExtSlot *s = slot_take(f), *a[EXT_AUX_N] = {0};
    if (!s) { pthread_mutex_unlock(&ext_mu); return GFXHOST_E_LIMIT; }
    for (uint32_t k = 0; k < EXT_AUX_N; k++) if (ax[k].image) a[k] = slot_take(&ax[k]);
    slot_queue(s, f);
    for (uint32_t k = 0; k < EXT_AUX_N; k++) if (a[k]) slot_queue(a[k], &ax[k]);
    s->nscr = 0;
    memcpy(s->aux, a, sizeof s->aux);
    if (a[EXT_AUX_DEPTH]) {
        float sx = f->mv_scale_x, sy = f->mv_scale_y;
        s->tp = (GfxhostExtTemporal){.mv_sx = sx != 0 ? sx : 1.0f, .mv_sy = sy != 0 ? sy : 1.0f, .jx = f->jitter_x, .jy = f->jitter_y,
                                     .cam_near = f->camera_near, .cam_far = f->camera_far, .fov_y = f->fov_y, .reset = f->reset != 0};
    }
    float g = f->size >= sizeof *f ? f->gpu_ms : 0.0f;
    uint32_t gb;
    memcpy(&gb, &g, sizeof gb);
    atomic_store_explicit(&ext_gpu_bits, gb, memory_order_relaxed);
    ext_last = s;
    atomic_fetch_add_explicit(&ext_presents, 1, memory_order_relaxed);
    pthread_mutex_unlock(&ext_mu);
    backend_present(&s->tex);
    return GFXHOST_OK;
}
// (HOST_ABI 48, device.c) the port's GPU time of its latest measured frame, ms; < 0: not measured
double gfxhost__ext_gpu_ms(void) {
    uint32_t gb = atomic_load_explicit(&ext_gpu_bits, memory_order_relaxed);
    float g;
    memcpy(&g, &gb, sizeof g);
    return g > 0 ? g : -1.0;
}

// (HOST_ABI 45) a frame of screens: every image a slot (all or none), the main one presented with the others on it
uint32_t gfxhost_vk_external_present_screens(struct GfxhostInstance *inst, const GfxhostVkExternalScreens *f) {
    (void)inst;
    if (!f || f->size < sizeof *f || f->flags || f->reserved || f->n < 1 || f->n > GFXHOST_VK_EXTERNAL_SCREENS || !f->s)
        return GFXHOST_E_INVALID;
    GfxhostVkExternalFrame fr[GFXHOST_VK_EXTERNAL_SCREENS];
    uint32_t nmain = 0, ntouch = 0, mi = 0;
    for (uint32_t i = 0; i < f->n; i++) {
        const GfxhostVkExternalScreen *c = &f->s[i];
        if (c->reserved || c->role > GFXHOST_SCREEN_SUB || c->filter > GFXHOST_SCREEN_FILTER_INTEGER || c->touch > 1 ||
            (c->role == GFXHOST_SCREEN_MAIN && c->filter != GFXHOST_SCREEN_FILTER_DEFAULT))
            return GFXHOST_E_INVALID;
        fr[i] = (GfxhostVkExternalFrame){.size = sizeof fr[i], .image = c->image, .format = c->format, .layout = c->layout,
                                         .width = c->width, .height = c->height, .aspect = c->aspect};
        if (!frame_ok(&fr[i])) return GFXHOST_E_INVALID;
        for (uint32_t k = 0; k < i; k++) if (f->s[k].image == c->image) return GFXHOST_E_INVALID;
        if (c->role == GFXHOST_SCREEN_MAIN) nmain++, mi = i;
        ntouch += c->touch;
    }
    if (nmain != 1 || ntouch > 1) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    if (!g_vk.dev) return GFXHOST_E_DEVICE;
    if (!gfxhost__ext_screens_on()) gfxhost__ext_screens_offer(0, -1, 0, 0, 0);   // (no layouts call: every layout, AUTO)
    pthread_mutex_lock(&ext_mu);
    uint32_t need = 0, have = 0;
    for (uint32_t i = 0; i < f->n; i++) need += !find(img_of(f->s[i].image));
    for (uint32_t i = 0; i < GFXHOST_VK_EXTERNAL_IMAGES; i++) have += slots[i].image == VK_NULL_HANDLE;
    if (need > have) { pthread_mutex_unlock(&ext_mu); return GFXHOST_E_LIMIT; }
    ExtSlot *ss[GFXHOST_VK_EXTERNAL_SCREENS];
    for (uint32_t i = 0; i < f->n; i++) ss[i] = slot_take(&fr[i]);
    for (uint32_t i = 0; i < f->n; i++) slot_queue(ss[i], &fr[i]);
    ExtSlot *m = ss[mi];
    m->nscr = f->n;
    memset(m->aux, 0, sizeof m->aux);   // (HOST_ABI 48: a screens frame has no other images)
    for (uint32_t i = 0; i < f->n; i++)
        m->scr[i] = (ExtScr){.s = ss[i], .aspect = ss[i]->aspect, .filter = f->s[i].filter, .touch = f->s[i].touch, .main = i == mi};
    ext_last = m;
    pthread_mutex_unlock(&ext_mu);
    backend_present(&m->tex);
    return GFXHOST_OK;
}

// (HOST_ABI 45) the layouts the port offers, its default, the hotkeys
uint32_t gfxhost_vk_external_layouts(struct GfxhostInstance *inst, const GfxhostVkExternalLayouts *l) {
    (void)inst;
    if (!l || l->size < sizeof *l || l->mask >> SCREEN_LAYOUT_N || l->dflt >= SCREEN_LAYOUT_N || (l->flags & ~GFXHOST_SCREEN_HOTKEYS_OFF) ||
        !(l->sub_scale >= 0 && l->sub_scale <= 1) || !(l->overlay_opacity >= 0 && l->overlay_opacity <= 1))
        return GFXHOST_E_INVALID;
    uint32_t mask = (l->mask ? l->mask : (1u << SCREEN_LAYOUT_N) - 1u) | 1u << SCREEN_AUTO | 1u << SCREEN_MAIN_ONLY;
    if (!(mask >> l->dflt & 1u)) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    if (g_vk.dev) return GFXHOST_E_BUSY;
    gfxhost__ext_screens_offer(l->mask, (int32_t)l->dflt, l->flags, l->sub_scale, l->overlay_opacity);
    return GFXHOST_OK;
}
uint32_t gfxhost_vk_external_layout(struct GfxhostInstance *inst, uint32_t *cur) {
    (void)inst;
    if (!cur) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    *cur = gfxhost__ext_screens_cur();
    return GFXHOST_OK;
}
// the port's bindable screen actions: the hotkeys' work (ext_screens.c)
uint32_t gfxhost_vk_external_screen_actions(struct GfxhostInstance *inst, uint32_t pressed, uint32_t held) {
    (void)inst;
    if ((pressed | held) & ~GFXHOST_SCREEN_ACT_ALL) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    gfxhost__ext_screens_actions(pressed, held);
    return GFXHOST_OK;
}
uint32_t gfxhost_vk_external_map_point(struct GfxhostInstance *inst, float wx, float wy, GfxhostScreenPoint *out) {
    (void)inst;
    if (!out || out->size < sizeof *out) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    uint32_t sc = 0, in = 0, hid = 0;
    float x = 0, y = 0;
    uint32_t r = gfxhost__ext_screens_map(wx, wy, &sc, &in, &hid, &x, &y);
    if (r != GFXHOST_OK) return r;
    *out = (GfxhostScreenPoint){.size = sizeof *out, .screen = sc, .inside = in, .hidden = hid, .x = x, .y = y};
    return GFXHOST_OK;
}
uint32_t gfxhost_vk_external_screen_rects(struct GfxhostInstance *inst, GfxhostScreenRect *out, uint32_t cap, uint32_t *n) {
    (void)inst;
    if (!n || (cap && !out)) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    float xywh[4 * SCREEN_LAYOUT_MAX];
    uint32_t rot[SCREEN_LAYOUT_MAX], vis[SCREEN_LAYOUT_MAX], k = 0;
    gfxhost__ext_screens_rects(xywh, rot, vis, SCREEN_LAYOUT_MAX, &k);
    *n = k;
    for (uint32_t i = 0; i < k && i < cap; i++)
        out[i] = (GfxhostScreenRect){xywh[4 * i], xywh[4 * i + 1], xywh[4 * i + 2], xywh[4 * i + 3], rot[i], vis[i]};
    return cap < k ? GFXHOST_E_LIMIT : GFXHOST_OK;
}

// (HOST_ABI 47) HUD widgets: the table (copied) and a widget's shown state
static bool hud_name_ok(const char *s) {   // 1..23 bytes and a NUL inside the field
    size_t k = 0;
    while (k < GFXHOST_HUD_NAME && s[k]) k++;
    return k > 0 && k < GFXHOST_HUD_NAME;
}
uint32_t gfxhost_vk_external_hud_widgets(struct GfxhostInstance *inst, const GfxhostHudWidgets *t) {
    (void)inst;
    if (!t || t->size < sizeof *t || t->flags || t->reserved || t->n > GFXHOST_HUD_WIDGETS || (t->n && !t->w)) return GFXHOST_E_INVALID;
    ExtHud h[GFXHOST_HUD_WIDGETS];
    const uint32_t fl = GFXHOST_HUD_FADE_STATIC | GFXHOST_HUD_HIDDEN | GFXHOST_HUD_IN_WINDOW | GFXHOST_HUD_INTEGER |
                        GFXHOST_HUD_PREFER_BARS | GFXHOST_HUD_NO_TOUCH;   // (HOST_ABI 51: the last three)
    for (uint32_t i = 0; i < t->n; i++) {
        const GfxhostHudWidget *w = &t->w[i];
        if (!hud_name_ok(w->name) || w->screen >= GFXHOST_VK_EXTERNAL_SCREENS || !w->w || !w->h ||
            (uint64_t)w->x + w->w > GFXHOST_VK_EXTERNAL_MAX_SIDE || (uint64_t)w->y + w->h > GFXHOST_VK_EXTERNAL_MAX_SIDE ||
            w->anchor > GFXHOST_HUD_ANCHOR_BOTTOM_RIGHT || (w->flags & ~fl) || !(w->dx >= -1 && w->dx <= 1) ||
            !(w->dy >= -1 && w->dy <= 1) || !(w->scale >= 0 && w->scale <= 8) || !(w->opacity >= 0 && w->opacity <= 1) ||
            !(w->fade_opacity >= 0 && w->fade_opacity <= 1))
            return GFXHOST_E_INVALID;
        for (uint32_t k = 0; k < i; k++) if (!strncmp(t->w[k].name, w->name, GFXHOST_HUD_NAME)) return GFXHOST_E_INVALID;
        h[i] = (ExtHud){.in = {.screen = w->screen, .sx = (float)w->x, .sy = (float)w->y, .sw = (float)w->w, .sh = (float)w->h,
                               .anchor = w->anchor,
                               .flags = (w->flags & GFXHOST_HUD_IN_WINDOW ? SCREEN_HUD_IN_WINDOW : 0u) |
                                        (w->flags & GFXHOST_HUD_INTEGER ? SCREEN_HUD_INTEGER : 0u) |
                                        (w->flags & GFXHOST_HUD_PREFER_BARS ? SCREEN_HUD_PREFER_BARS : 0u),
                               .dx = w->dx, .dy = w->dy, .scale = w->scale},
                        .flags = (w->flags & GFXHOST_HUD_FADE_STATIC ? EXT_HUD_FADE : 0u) | (w->flags & GFXHOST_HUD_HIDDEN ? EXT_HUD_HIDDEN : 0u) |
                                 (w->flags & GFXHOST_HUD_NO_TOUCH ? EXT_HUD_NO_TOUCH : 0u),
                        .opacity = w->opacity > 0 ? w->opacity : 1.0f, .fade_opacity = w->fade_opacity,
                        .fade_after = w->fade_after ? w->fade_after : 120u, .fade_frames = w->fade_frames ? w->fade_frames : 30u,
                        .pub = w->flags};
        memcpy(h[i].name, w->name, GFXHOST_HUD_NAME);
    }
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    gfxhost__ext_hud_set(h, t->n);
    return GFXHOST_OK;
}
uint32_t gfxhost_vk_external_hud_visible(struct GfxhostInstance *inst, const char *name, uint32_t on) {
    (void)inst;
    if (!name || on > 1) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    return gfxhost__ext_hud_visible(name, on != 0);
}
// (HOST_ABI 51) HUD widget sets, a set in effect, the widgets' rects for touch
uint32_t gfxhost_vk_external_hud_sets(struct GfxhostInstance *inst, const GfxhostHudSets *s) {
    (void)inst;
    if (!s || s->size < sizeof *s || (s->flags & ~GFXHOST_HUD_SETS_TALL_HUD) || s->reserved || s->n > GFXHOST_HUD_SETS ||
        (s->n && !s->s) || !(s->safe >= 0 && s->safe <= 0.25f))
        return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    uint32_t nt = gfxhost__ext_hud_count();
    uint32_t tm = nt >= 32 ? 0xFFFFFFFFu : (1u << nt) - 1u;   // (the table's widgets)
    ExtHudSet h[GFXHOST_HUD_SETS];
    for (uint32_t i = 0; i < s->n; i++) {
        const GfxhostHudSet *e = &s->s[i];
        uint32_t l = e->layout;
        if (!hud_name_ok(e->name) || e->flags || (e->widgets & ~tm) ||
            (l != GFXHOST_HUD_SET_KEEP && ((l & ~(0xFFu | GFXHOST_SCREEN_LAYOUT_SWAP)) || (l & 0xFFu) > GFXHOST_SCREEN_LAYOUT_SINGLE_HUD)))
            return GFXHOST_E_INVALID;
        for (uint32_t k = 0; k < i; k++) if (!strncmp(s->s[k].name, e->name, GFXHOST_HUD_NAME)) return GFXHOST_E_INVALID;
        h[i] = (ExtHudSet){.layout = l == GFXHOST_HUD_SET_KEEP ? EXT_HUD_KEEP : (l & 0xFFu) | (l & GFXHOST_SCREEN_LAYOUT_SWAP ? 0x100u : 0u),
                           .mask = e->widgets, .hold = e->hold};
        memcpy(h[i].name, e->name, GFXHOST_HUD_NAME);
    }
    gfxhost__ext_hud_sets(h, s->n, s->safe, s->flags & GFXHOST_HUD_SETS_TALL_HUD ? EXT_HUD_TALL : 0u);
    return GFXHOST_OK;
}
uint32_t gfxhost_vk_external_hud_set(struct GfxhostInstance *inst, const char *name) {
    (void)inst;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    return gfxhost__ext_hud_pick(name);
}
uint32_t gfxhost_vk_external_hud_rects(struct GfxhostInstance *inst, GfxhostHudRect *out, uint32_t cap, uint32_t *n) {
    (void)inst;
    if (!n || (cap && !out)) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    return gfxhost__ext_hud_rects(out, cap, n);
}

uint32_t gfxhost_vk_external_wait(struct GfxhostInstance *inst, uint64_t handle, uint64_t timeout_ns) {
    (void)inst;
    VkImage image = img_of(handle);
    if (!handle) return GFXHOST_OK;
    pthread_once(&ext_once, ext_init);
    uint64_t dl = deadline_of(timeout_ns);
    pthread_mutex_lock(&ext_mu);
    ExtSlot *s = find(image);
    bool ok = !s || wait_idle(s, dl);
    pthread_mutex_unlock(&ext_mu);
    return ok ? GFXHOST_OK : GFXHOST_E_TIMEOUT;
}

uint32_t gfxhost_vk_external_forget(struct GfxhostInstance *inst, uint64_t handle, uint64_t timeout_ns) {
    (void)inst;
    VkImage image = img_of(handle);
    if (!handle) return GFXHOST_OK;
    pthread_once(&ext_once, ext_init);
    uint64_t dl = deadline_of(timeout_ns);
    pthread_mutex_lock(&ext_mu);
    ExtSlot *s = find(image);
    uint32_t r = GFXHOST_OK;
    if (s && in_last(s)) r = GFXHOST_E_BUSY;
    else if (s && !wait_idle(s, dl)) r = GFXHOST_E_TIMEOUT;
    else if (s && s->image == image) s->image = VK_NULL_HANDLE, s->stale = true;   // (its views go at the slot's next use)
    pthread_mutex_unlock(&ext_mu);
    return r;
}

uint32_t gfxhost_vk_external_place(struct GfxhostInstance *inst, uint32_t *w, uint32_t *h) {
    (void)inst;
    if (!w || !h) return GFXHOST_E_INVALID;
    *w = atomic_load_explicit(&place_w, memory_order_relaxed);
    *h = atomic_load_explicit(&place_h, memory_order_relaxed);
    return GFXHOST_OK;
}

// ---- (HOST_ABI 46) the render size hint: the main screen's place x the Internal resolution row x adaptive's scale
static pthread_mutex_t hint_mu = PTHREAD_MUTEX_INITIALIZER;
static GfxhostVkExternalHint hint_now;   // (hint_mu) from the last frame drawn; 0 x 0 before the first

uint32_t gfxhost_vk_external_hint(struct GfxhostInstance *inst, uint32_t screen, GfxhostVkExternalHint *out) {
    (void)inst;
    const uint32_t h46 = (uint32_t)offsetof(GfxhostVkExternalHint, jitter_x);   // (the HOST_ABI 46 size)
    if (!out || out->size < h46 || screen != GFXHOST_SCREEN_MAIN) return GFXHOST_E_INVALID;
    if (!atomic_load(&ext_on)) return GFXHOST_E_UNSUPPORTED;
    uint32_t n = out->size < sizeof *out ? h46 : (uint32_t)sizeof *out;
    pthread_mutex_lock(&hint_mu);
    GfxhostVkExternalHint h = hint_now;
    pthread_mutex_unlock(&hint_mu);
    h.size = n, h.screen = screen, h.reserved = 0, h.reserved1 = 0;
    h.frame = atomic_load_explicit(&ext_presents, memory_order_relaxed) + 1;
    h.jitter_x = h.jitter_y = 0, h.temporal = 0;
    if (gfxhost__temporal_on) {   // (HOST_ABI 48: the upscaler a frame with depth and vectors takes, the library's jitter)
        GfxhostTemporal p;
        gfxhost__temporal_params(&p);
        h.temporal = (uint32_t)gfxhost__temporal_on;
        gfxhost__jitter_px(h.frame, p.jitter_phases, &h.jitter_x, &h.jitter_y);
    }
    memcpy(out, &h, n);
    return GFXHOST_OK;
}

static uint32_t hint_side(double v) {
    return v < 1 ? 1u : v > GFXHOST_VK_EXTERNAL_MAX_SIDE ? GFXHOST_VK_EXTERNAL_MAX_SIDE : (uint32_t)lround(v);
}
// (render thread, after gfxhost__ext_place) box_h: the game's place's height (the 16:9 box, window pixels); lines: the
// scene lines output_scale chose (Internal resolution x adaptive's factor); full: the same at factor 1; floor: the
// factor's floor. The main screen's place gets lines x its share of the box, in the place's shape.
void gfxhost__ext_note_scale(double box_h, double lines, double full, double floor) {
    double pw = atomic_load_explicit(&place_w, memory_order_relaxed), ph = atomic_load_explicit(&place_h, memory_order_relaxed);
    if (pw < 1 || ph < 1 || box_h < 1 || lines <= 0) return;
    double k = ph / box_h, a = pw / ph;
    bool lever = adaptive_scale_lever();
    double h = lines * k, hmax = lever ? full * k : h, hmin = lever ? full * k * floor : h;
    GfxhostVkExternalHint n = {.render_w = hint_side(h * a), .render_h = hint_side(h), .min_w = hint_side(hmin * a),
                               .min_h = hint_side(hmin), .max_w = hint_side(hmax * a), .max_h = hint_side(hmax),
                               .present_hz = (float)gfxhost__fr_rate_now(), .refresh_hz = (float)gfxhost__fr_refresh_now(),
                               .scaling = lever};
    pthread_mutex_lock(&hint_mu);
    bool changed = n.render_w != hint_now.render_w || n.render_h != hint_now.render_h || n.scaling != hint_now.scaling;
    hint_now = n;
    pthread_mutex_unlock(&hint_mu);
    static int nlog;
    if (changed && nlog++ < 64)
        LOG("[ext] hint: render %ux%u (%ux%u..%ux%u), scale lever %s\n", n.render_w, n.render_h, n.min_w, n.min_h, n.max_w,
            n.max_h, lever ? "moves" : "held");
}
// ---- the render thread's side (device.c backend_present_now)
bool gfxhost__ext_is(const NvnTexture *t) {
    return (const void *)t >= (const void *)slots && (const void *)t < (const void *)(slots + GFXHOST_VK_EXTERNAL_IMAGES);
}
static ExtSlot *slot_of(const NvnTexture *t) { return (ExtSlot *)((const char *)t - offsetof(ExtSlot, tex)); }

// The render thread's copy of the frame being drawn (taken at its first draw, kept for its repeats): its screens, and
// where the layout put them (HOST_ABI 45; a plain frame: one main screen, its own slot); (HOST_ABI 48) its other images
static struct {
    uint32_t n, mi;
    ExtScr scr[GFXHOST_VK_EXTERNAL_SCREENS];
    ScreenRect r[GFXHOST_VK_EXTERNAL_SCREENS];
    bool laid, redraw_main;   // laid: the screen layout placed this frame (else the plain place); redraw_main: turned
    // (HOST_ABI 47) the HUD widgets placed this draw (SINGLE_HUD): the table's shown ones (or the fallback), their slot
    // in the table (the activity buffer's row), rects and clipped crops
    uint32_t nw;
    ExtHud hw[SCREEN_HUD_MAX];
    uint32_t hslot[SCREEN_HUD_MAX];
    ScreenRect wr[SCREEN_HUD_MAX];
    float crop[4 * SCREEN_HUD_MAX];
    ExtSlot *aux[EXT_AUX_N];  // (HOST_ABI 48) the frame's depth, vectors, UI layer (NULL: none)
    GfxhostExtTemporal tp;    // its temporal numbers (tp.depth / tp.mv: the aux slots' textures)
    float place[4];           // (gfxhost__ext_place) the main screen's place: x, y, w, h (the UI layer's rect)
    uint32_t cs;              // (HOST_ABI 48) the main screen's colorspace (a plain frame's; 0: SDR)
    bool hx, hx_wide;         // hx: the main screen is drawn from the HDR copy (hx_b); hx_wide: kept above paper white
} R;

// the frame's screens as screen_layout.h takes them; *touch: the touch screen (UINT32_MAX none)
static void screen_ins(ScreenIn *in, uint32_t *touch) {
    *touch = UINT32_MAX;
    for (uint32_t k = 0; k < R.n; k++) {
        const ExtSlot *q = R.scr[k].s;
        in[k] = (ScreenIn){.aspect = R.scr[k].aspect > 0 ? R.scr[k].aspect : 1.0f, .main = R.scr[k].main, .w = q->w, .h = q->h,
                           .integer = R.scr[k].filter == GFXHOST_SCREEN_FILTER_INTEGER};
        if (R.scr[k].touch) *touch = k;
    }
}

// ---- (HOST_ABI 47) HUD widgets' activity (FADE_STATIC): a compute pass before the frame's rendering hashes each fading
// widget's crop in 8 x 8 cells into a device buffer (a row a table slot: 64 hashes, then the frames it has not changed);
// the widget pass reads that count for its opacity. No read-back: the GPU keeps the state, one frame of latency at most.
#define HUD_ACT_ROW 68u   // uints a row: 64 cell hashes, the unchanged-frame count, 3 spare
static VkBuffer hud_act;
static VmaAllocation hud_act_mem;
static uint64_t hud_act_gen = UINT64_MAX;   // the table generation the buffer's rows belong to
static VkDescriptorSetLayout hud_dsl;       // binding 0: the source screen (sampler), 1: the activity buffer
static VkPipelineLayout hud_layout;         // push: 64 bytes (vertex, fragment, compute)
static VkPipeline hud_act_pipe, hud_pipe;
static VkFormat hud_pipe_fmt;
static bool hud_act_failed, hud_pipe_failed;

static bool hud_layout_make(void) {
    if (hud_layout) return true;
    VkDescriptorSetLayoutBinding b[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 2, .pBindings = b);
    if (vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &hud_dsl) != VK_SUCCESS) return hud_dsl = VK_NULL_HANDLE, false;
    VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, 64};
    VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1, .pSetLayouts = &hud_dsl,
                                        .pushConstantRangeCount = 1, .pPushConstantRanges = &r);
    if (vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &hud_layout) != VK_SUCCESS) return hud_layout = VK_NULL_HANDLE, false;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = SCREEN_HUD_MAX * HUD_ACT_ROW * 4,
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &hud_act, &hud_act_mem, NULL) != VK_SUCCESS) {
        vkDestroyPipelineLayout(g_vk.dev, hud_layout, NULL), hud_layout = VK_NULL_HANDLE;
        return hud_act = VK_NULL_HANDLE, false;
    }
    return true;
}
static VkDescriptorSet hud_set(VkImageView v, bool nearest) {
    VkDescriptorSet ds = vk_alloc_set(hud_dsl);
    VkDescriptorImageInfo ii = {vk_default_sampler(!nearest), v, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bb = {hud_act, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[2] = {VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                                     .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii),
                                 VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1,
                                     .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bb)};
    rec_UpdateDescriptorSets(2, w);
    return ds;
}
static VkFormat unorm_of(uint32_t f);
static void mem_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = ss, .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
    rec_CmdPipelineBarrier2(cb, &di);
}
// (render thread, a new frame, outside any rendering) the widgets this frame shows; the fading ones' activity pass
static void hud_prepare(VkCommandBuffer cb) {
    R.nw = 0;
    if (!gfxhost__ext_screens_on() || R.n < 2) return;
    ScreenArea a;
    gfxhost__ext_screens_area((float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, R.n, &a);
    if (screen_layout_resolve(&a, R.n) != SCREEN_SINGLE_HUD) return;
    ScreenIn in[GFXHOST_VK_EXTERNAL_SCREENS];
    uint32_t touch;
    screen_ins(in, &touch);
    uint64_t gen;
    ExtHud hw[SCREEN_HUD_MAX];
    uint32_t slot[SCREEN_HUD_MAX], nw = gfxhost__ext_hud_get(hw, slot, in, R.n, touch, &gen), nf = 0;
    for (uint32_t i = 0; i < nw; i++) nf += (hw[i].flags & EXT_HUD_FADE) && hw[i].in.screen < R.n && !in[hw[i].in.screen].main;
    if (!nf || hud_act_failed) return;
    if (!hud_layout_make()) { hud_act_failed = true; LOG("[ext] HUD widgets: no activity buffer: widgets do not fade\n"); return; }
    if (!hud_act_pipe) {
        VkShaderModule m = vk_builtin_shader("hud_act.comp");
        VkComputePipelineCreateInfo ci = VKI(ComputePipelineCreateInfo,
                                             .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                       .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                             .layout = hud_layout);
        if (!m || vk_create_compute_pipeline(&ci, &hud_act_pipe) != VK_SUCCESS) {
            hud_act_failed = true, hud_act_pipe = VK_NULL_HANDLE;
            LOG("[ext] HUD widgets: the activity pipeline failed: widgets do not fade\n");
            return;
        }
    }
    GPM(cb, "lib: ext HUD activity");
    // (earlier frames' widget reads and activity writes) -> this pass
    mem_barrier(cb, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT,
                VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (gen != hud_act_gen) {   // (a new table: every row starts unchanged-count 0)
        rec_CmdFillBuffer(cb, hud_act, 0, VK_WHOLE_SIZE, 0);
        mem_barrier(cb, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                    VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        hud_act_gen = gen;
    }
    for (uint32_t i = 0; i < nw; i++) {
        const ExtHud *h = &hw[i];
        if (!(h->flags & EXT_HUD_FADE) || h->in.screen >= R.n || in[h->in.screen].main) continue;
        ExtSlot *q = R.scr[h->in.screen].s;
        int32_t x0 = (int32_t)h->in.sx, y0 = (int32_t)h->in.sy;
        int32_t x1 = (int32_t)fminf(h->in.sx + h->in.sw, (float)q->w), y1 = (int32_t)fminf(h->in.sy + h->in.sh, (float)q->h);
        if (x1 <= x0 || y1 <= y0) continue;
        VkComponentMapping ident = {0};
        VkImageView v = vk_image_view(&q->b, VK_IMAGE_VIEW_TYPE_2D, unorm_of(q->format), 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
        if (!v) continue;
        VkDescriptorSet ds = hud_set(v, true);
        rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, hud_act_pipe);
        rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, hud_layout, 0, 1, &ds, 0, NULL);
        int32_t pc[16] = {x0, y0, x1 - x0, y1 - y0, (int32_t)(slot[i] * HUD_ACT_ROW)};
        rec_CmdPushConstants(cb, hud_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
                             0, 64, pc);
        rec_CmdDispatch(cb, 1, 1, 1);
    }
    mem_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
}

// the port's writes, submitted before its present call, are earlier in queue order: a barrier from all of them
static void take_image(const ExtSlot *q) {
    VkImageMemoryBarrier2 ib = VKI(ImageMemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                   .oldLayout = (VkImageLayout)q->layout, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .image = q->b.image, .subresourceRange = {whole_aspect(q->format), 0, 1, 0, 1});
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib);
    rec_CmdPipelineBarrier2(vk_cmd(), &di);
}

// ---- (HOST_ABI 48, CONTRACTS §1.40 Colour space) an HDR frame (colorspace 1 scRGB, 2 HDR10 PQ): converted on the render
// thread into the library's copy hx_b (R16G16B16A16_SFLOAT, the frame image's size) in the window image's encoding:
// nits / paper white, SDR-encoded (the inverse of the encode pass's SDR decode), so the post passes, the scale, the
// UI layer and the HUD draw over it as over an SDR frame. While HDR output is on with float chain images (device.c,
// after the first HDR frame) values above 1.0 are kept and the encode pass takes the window image back to nits over
// a 10000-nit source range (the EETF's roll-off to the display's peak); else the frame is tone-mapped to SDR here (the
// BT.2390 EETF from 1000 nits to paper white). The maths' C reference: hdr_out.c gfxhost__hdr_ext_px (t_core_hdr).
void fullscreen_vertex_bind(VkCommandBuffer cb);   // (exec_pass.c)
static TexBackend hx_b;            // the copy (image VK_NULL_HANDLE: none yet; mem: its allocation)
static VkDescriptorSetLayout hx_dsl;
static VkPipelineLayout hx_layout;
static VkPipeline hx_pipe;
static bool hx_failed;             // the pipeline or the image could not be made: the frame is drawn as it is (logged)
typedef struct { float paper; uint32_t cs, wide, eotf; } HxPC;
static const char *hx_vs =
    "#version 450\n"
    "void main() {\n"
    "  vec2 p = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));\n"
    "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
static const char *hx_fs =
    "#version 450\n"
    "layout(set = 0, binding = 0) uniform sampler2D src;\n"
    "layout(push_constant) uniform PC { float paper; uint cs; uint wide; uint eotf; } pc;\n"
    "layout(location = 0) out vec4 o;\n"
    "const float M1 = 2610.0 / 16384.0, M2 = 2523.0 / 4096.0 * 128.0, C1 = 3424.0 / 4096.0, C2 = 2413.0 / 4096.0 * 32.0, C3 = 2392.0 / 4096.0 * 32.0;\n"
    "float pq(float nits) { float p = pow(clamp(nits / 10000.0, 0.0, 1.0), M1); return pow((C1 + C2 * p) / (1.0 + C3 * p), M2); }\n"
    "float pqinv(float e) { float p = pow(clamp(e, 0.0, 1.0), 1.0 / M2); return 10000.0 * pow(max(p - C1, 0.0) / (C2 - C3 * p), 1.0 / M1); }\n"
    "float eetf(float nits) {\n"   // (BT.2390 from 1000 nits to paper white, no black lift: hdr_out.c gfxhost__hdr_eetf)
    "  float s = pq(1000.0), e1 = min(pq(nits) / s, 1.0), maxl = pq(pc.paper) / s, e2 = e1;\n"
    "  if (maxl < 1.0) {\n"
    "    float ks = max(1.5 * maxl - 0.5, 0.0);\n"
    "    if (e1 > ks) { float t = (e1 - ks) / (1.0 - ks), t2 = t * t, t3 = t2 * t;\n"
    "      e2 = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) + (-2.0 * t3 + 3.0 * t2) * maxl; }\n"
    "  }\n"
    "  return pqinv(e2 * s);\n"
    "}\n"
    "float enc(float l) { if (l <= 0.0) return 0.0; return pc.eotf == 1u ? (l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055) : pow(l, 1.0 / 2.2); }\n"
    "void main() {\n"
    "  vec4 c = texelFetch(src, ivec2(gl_FragCoord.xy), 0);\n"
    "  vec3 n;\n"
    "  if (pc.cs == 2u) {\n"   // (PQ, BT.2020 -> nits, BT.709)
    "    vec3 e = vec3(pqinv(c.r), pqinv(c.g), pqinv(c.b));\n"
    "    n = vec3(dot(vec3(1.660491, -0.587641, -0.072850), e), dot(vec3(-0.124550, 1.132900, -0.008349), e),\n"
    "             dot(vec3(-0.018151, -0.100579, 1.118730), e));\n"
    "  } else n = c.rgb * 80.0;\n"   // (scRGB: 1.0 = 80 nits)
    "  n = max(n, vec3(0.0));\n"
    "  if (pc.wide == 0u) n = vec3(eetf(n.r), eetf(n.g), eetf(n.b));\n"
    "  vec3 r = n / pc.paper;\n"
    "  if (pc.wide == 0u) r = min(r, vec3(1.0));\n"
    "  o = vec4(enc(r.r), enc(r.g), enc(r.b), 1.0);\n"
    "}\n";

static bool hx_pipeline(void) {
    if (hx_pipe) return true;
    if (hx_failed) return false;
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 1, .pBindings = &b);
    VkPushConstantRange r = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HxPC)};
    VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1, .pSetLayouts = &hx_dsl,
                                        .pushConstantRangeCount = 1, .pPushConstantRanges = &r);
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    if ((hx_dsl || vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &hx_dsl) == VK_SUCCESS) &&
        (hx_layout || vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &hx_layout) == VK_SUCCESS) &&
        (vs = vk_compile_glsl(hx_vs, STAGE_VERTEX, "ext_hdr.vert")) && (fs = vk_compile_glsl(hx_fs, STAGE_FRAGMENT, "ext_hdr.frag"))) {
        VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
        VkFsPipe p = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vs, .fs = fs, .layout = hx_layout,
                      .fmt = VK_FORMAT_R16G16B16A16_SFLOAT, .ncolor = 1, .cba = &cba};
        if (vk_fs_pipeline(&p, &hx_pipe) != VK_SUCCESS) hx_pipe = VK_NULL_HANDLE;
    }
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    if (!hx_pipe) { hx_failed = true; LOG("[ext] HDR frames: the convert pipeline failed: HDR frames are drawn unconverted\n"); }
    return hx_pipe != VK_NULL_HANDLE;
}
// the copy at w x h (a new size: the old one dropped after the submissions that read it)
static bool hx_image(uint32_t w, uint32_t h) {
    if (hx_b.image && hx_b.width == w && hx_b.height == h) return true;
    if (hx_b.image) vk_image_drop(&hx_b);
    memset(&hx_b, 0, sizeof hx_b);
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                               .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &hx_b.image, &hx_b.mem, NULL) != VK_SUCCESS) {
        hx_b.image = VK_NULL_HANDLE, hx_failed = true;
        LOG("[ext] HDR frames: no memory for the %ux%u copy: HDR frames are drawn unconverted\n", w, h);
        return false;
    }
    hx_b.format = VK_FORMAT_R16G16B16A16_SFLOAT, hx_b.base_type = VK_IMAGE_VIEW_TYPE_2D, hx_b.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    hx_b.width = w, hx_b.height = h, hx_b.depth = hx_b.layers = hx_b.levels = hx_b.samples = 1;
    hx_b.gpu_owned = hx_b.uploaded = hx_b.defined = true;
    hx_b.usage = ci.usage;
    hx_b.view_over = true;
    return true;
}
// (render thread, outside any rendering, after take_image) q's image converted into hx_b, left in GENERAL
static bool hx_convert(const ExtSlot *q, bool wide) {
    if (!hx_pipeline() || !hx_image(q->w, q->h)) return false;
    VkCommandBuffer cb = vk_cmd();
    VkComponentMapping ident = {0};
    VkImageView sv = vk_image_view((TexBackend *)&q->b, VK_IMAGE_VIEW_TYPE_2D, (VkFormat)q->format, 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageView dv = vk_image_view(&hx_b, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!sv || !dv) return false;
    GPM(cb, "lib: ext HDR frame convert");
    VkImageMemoryBarrier2 ib = VKI(ImageMemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,   // (the last frame's reads)
                                   .srcAccessMask = 0, .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                   .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = hx_b.image,
                                   .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib);
    rec_CmdPipelineBarrier2(cb, &di);
    VkExtent2D ext = {q->w, q->h};
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = dv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, ext}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca);
    rec_CmdBeginRendering(cb, &ri);
    VkViewport vp = {0, 0, (float)q->w, (float)q->h, 0, 1};
    VkRect2D sc = {{0, 0}, ext};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    VkDescriptorSet ds = vk_alloc_set(hx_dsl);
    VkDescriptorImageInfo ii = {vk_default_sampler(false), sv, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii);
    rec_UpdateDescriptorSets(1, &wr);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hx_pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hx_layout, 0, 1, &ds, 0, NULL);
    float paper;
    int eotf;
    bool w;
    vk_hdr_ext_params(&paper, &eotf, &w);
    HxPC pc = {.paper = paper > 0 ? paper : 203.0f, .cs = q->cs, .wide = wide, .eotf = (uint32_t)eotf};
    rec_CmdPushConstants(cb, hx_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    mem_barrier(cb, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
    static uint32_t logged = UINT32_MAX;
    uint32_t key = q->cs | (uint32_t)wide << 4 | (uint32_t)eotf << 8;
    if (key != logged) {
        logged = key;
        LOG("[ext] HDR frame: colorspace %u, %ux%u, paper %.0f nits, %s\n", q->cs, q->w, q->h, (double)pc.paper,
            wide ? "kept above paper white (HDR output)" : "tone-mapped to SDR (BT.2390 from 1000 nits)");
    }
    return true;
}

TexBackend *gfxhost__ext_begin(NvnTexture *t, bool repeat, float *src_nits) {
    ExtSlot *s = slot_of(t);
    if (!repeat) {   // (the port wrote these before backend_present, and rewrites them only after this present is drawn)
        pthread_mutex_lock(&ext_mu);
        if (s->nscr) {
            R.n = s->nscr;
            memcpy(R.scr, s->scr, sizeof R.scr);
            for (uint32_t k = 0; k < R.n; k++) if (R.scr[k].main) R.mi = k;
        } else {
            R.n = 1, R.mi = 0;
            R.scr[0] = (ExtScr){.s = s, .aspect = s->aspect, .main = 1, .fx = (float)s->cw / (float)s->w, .fy = (float)s->ch / (float)s->h};
        }
        memcpy(R.aux, s->aux, sizeof R.aux);
        R.cs = s->nscr ? 0 : s->cs;
        R.tp = s->tp;
        R.tp.depth = R.aux[EXT_AUX_DEPTH] ? &R.aux[EXT_AUX_DEPTH]->b : NULL;
        R.tp.mv = R.aux[EXT_AUX_MV] ? &R.aux[EXT_AUX_MV]->b : NULL;
        pthread_mutex_unlock(&ext_mu);
    }
    for (uint32_t k = 0; k < R.n + EXT_AUX_N; k++) {
        ExtSlot *q = k < R.n ? R.scr[k].s : R.aux[k - R.n];
        if (!q) continue;
        if (q->stale) { vk_views_forget(&q->b); q->stale = false; }   // (views of an earlier image in this slot)
        if (!repeat) take_image(q);   // (drawn again: still GENERAL, nothing written since)
    }
    if (!repeat) hud_prepare(vk_cmd());   // (HOST_ABI 47: fading widgets' activity, before the frame's rendering)
    *src_nits = 0;
    if (__builtin_expect(R.cs != 0, 0)) {   // (an HDR frame: converted again for a new frame or a change of HDR output)
        float paper;
        int eotf;
        bool wide;
        vk_hdr_ext_params(&paper, &eotf, &wide);
        if (!repeat || !R.hx || wide != R.hx_wide) {
            R.hx = hx_convert(R.scr[R.mi].s, wide);
            R.hx_wide = wide;
        }
        if (R.hx) {
            if (R.hx_wide) *src_nits = 10000.0f;   // (GFXHOST_HDR_EXT_WIDE_SRC)
            return &hx_b;
        }
    } else R.hx = false;
    return &s->b;
}

// (HOST_ABI 48, exec_present.c up_prepare / up_run) the temporal inputs of the frame being drawn, when colour is its
// main screen's image and it handed depth and vectors (only while a temporal upscaler runs: aux_frames)
bool gfxhost__ext_temporal(const TexBackend *colour, GfxhostExtTemporal *out) {
    if (R.n != 1 || !R.tp.depth || !R.tp.mv || colour != (R.hx ? &hx_b : &R.scr[R.mi].s->b)) return false;
    *out = R.tp;
    return true;
}

// (render thread, device.c) the content part of the frame drawn: uv size (1: all of it)
void gfxhost__ext_part(float *fx, float *fy) {
    const ExtScr *m = &R.scr[R.mi];
    if (m->fx > 0) *fx *= m->fx;
    if (m->fy > 0) *fy *= m->fy;
}

// (HOST_ABI 45) the screen layout over the whole window: the main screen's rect for the present path (not shown: the
// rect of the screen drawn over it); false: not a screens frame (the plain place below)
static bool screens_place(double *vx, double *vy, double *vw, double *vh) {
    R.laid = R.redraw_main = false;
    if (!gfxhost__ext_screens_on() && R.n <= 1) return false;
    ScreenArea a;
    gfxhost__ext_screens_area((float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, R.n, &a);
    ScreenIn in[GFXHOST_VK_EXTERNAL_SCREENS];
    uint32_t touch;
    screen_ins(in, &touch);
    R.nw = 0;
    bool hud = screen_layout_resolve(&a, R.n) == SCREEN_SINGLE_HUD;
    HudIn hi[SCREEN_HUD_MAX];
    if (hud) {   // (HOST_ABI 47) the widgets, by this draw's table (HOST_ABI 51: a bottom bar widget puts the main screen at the top)
        uint64_t gen;
        R.nw = gfxhost__ext_hud_get(R.hw, R.hslot, in, R.n, touch, &gen);
        for (uint32_t i = 0; i < R.nw; i++) hi[i] = R.hw[i].in;
        a.hud_top = screen_hud_top(hi, R.nw);
    }
    if (!screen_layout(&a, in, R.n, R.r)) { R.nw = 0; return false; }
    if (hud) {
        screen_hud(&a, in, R.n, R.r, hi, R.nw, R.wr, R.crop);
        for (uint32_t i = 0; i < R.nw; i++) R.wr[i].opacity = R.hw[i].opacity;
        gfxhost__ext_hud_publish(R.wr, R.crop, R.hw, R.hslot, R.nw);
    }
    const ScreenRect *m = &R.r[R.mi];
    if (!m->visible)   // (sub only: the main image under the first screen shown, which covers it)
        for (uint32_t k = 0; k < R.n; k++) if (R.r[k].visible) { m = &R.r[k]; break; }
    *vx = m->x, *vy = m->y, *vw = m->w, *vh = m->h;
    R.laid = true;
    R.redraw_main = R.r[R.mi].visible && R.r[R.mi].rot;   // (turned: the screen pass draws it again, turned, over the plain one)
    gfxhost__ext_screens_publish(R.r, in, R.n, touch, screen_layout_resolve(&a, R.n), a.swap, a.rot);
    static uint32_t last_key = UINT32_MAX;
    uint32_t key = screen_layout_resolve(&a, R.n) | a.swap << 8 | a.rot << 12 | R.n << 16 | R.nw << 24;
    if (key != last_key) {
        last_key = key;
        LOG("[ext] screens: %u, layout %u%s, %u quarter turns; main %.0f,%.0f %.0fx%.0f; %u HUD widgets\n", R.n, screen_layout_resolve(&a, R.n),
            a.swap ? " swapped" : "", a.rot, R.r[R.mi].x, R.r[R.mi].y, R.r[R.mi].w, R.r[R.mi].h, R.nw);
    }
    return true;
}

void gfxhost__ext_place(const NvnTexture *t, double *vx, double *vy, double *vw, double *vh) {
    const ExtSlot *s = slot_of(t);
    if (!screens_place(vx, vy, vw, vh)) {
        double a = s->aspect > 0 ? s->aspect : 1.0;
        if (*vh > 0 && *vw / *vh > a) { double w = *vh * a; *vx += (*vw - w) / 2; *vw = w; }
        else if (*vw > 0) { double h = *vw / a; *vy += (*vh - h) / 2; *vh = h; }
    }
    R.place[0] = (float)*vx, R.place[1] = (float)*vy, R.place[2] = (float)*vw, R.place[3] = (float)*vh;
    atomic_store_explicit(&place_w, (uint32_t)lround(*vw), memory_order_relaxed);
    atomic_store_explicit(&place_h, (uint32_t)lround(*vh), memory_order_relaxed);
}

// ---- (HOST_ABI 45) the screen pass: the frame's other screens (and a turned main screen) into their rects, after the
// main screen's present draw, inside the window image's rendering. A fullscreen triangle per screen in its viewport,
// the image's quarter turns in the vertex shader, the overlay's opacity by blending. (HOST_ABI 48) The UI layer: the
// same draw over the main screen's rect (turned with it), premultiplied (ONE, ONE_MINUS_SRC_ALPHA), right after the
// main screen is drawn, so the other screens stay over it.
void fullscreen_vertex_bind(VkCommandBuffer cb);   // (exec_pass.c)
static VkDescriptorSetLayout scr_dsl;
static VkPipelineLayout scr_layout;
static VkPipeline scr_pipe[2];   // [0] the screens (straight alpha x opacity), [1] the UI layer (premultiplied)
static VkFormat scr_pipe_fmt;
// a slot's image as the screen pass samples it (the main screen of an HDR frame: its converted copy)
static VkImageView slot_view(ExtSlot *q) {
    VkComponentMapping ident = {0};
    if (R.hx && q == R.scr[R.mi].s)
        return vk_image_view(&hx_b, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
    return vk_image_view(&q->b, VK_IMAGE_VIEW_TYPE_2D, unorm_of(q->format), 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
}
static bool screen_pipeline(void) {
    if (!scr_layout) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 1, .pBindings = &b);
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &scr_dsl));
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1, .pSetLayouts = &scr_dsl,
                                            .pushConstantRangeCount = 1, .pPushConstantRanges = &r);
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &scr_layout));
    }
    if (scr_pipe[0] && scr_pipe_fmt == g_vk.sc_format) return true;
    for (int i = 0; i < 2; i++)
        if (scr_pipe[i]) vkDestroyPipeline(g_vk.dev, scr_pipe[i], NULL), scr_pipe[i] = VK_NULL_HANDLE;
    VkFormat fmt = g_vk.sc_format;
    VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt);
    VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
    for (int i = 0; i < 2; i++) {
        VkPipelineColorBlendAttachmentState cba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = i ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA,
                                                   .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
                                                   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xF};
        VkFsPipe p = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vk_builtin_shader("screen.vert"),
                      .fs = vk_builtin_shader(i ? "screen_pm.frag" : "screen.frag"), .layout = scr_layout, .ri = &ri, .ds = &ds,
                      .ncolor = 1, .cba = &cba};
        if (vk_fs_pipeline(&p, &scr_pipe[i]) != VK_SUCCESS) {
            LOG("[ext] the screen pass pipeline failed: the other screens and the UI layer are not drawn\n");
            for (int k = 0; k < 2; k++)
                if (scr_pipe[k]) vkDestroyPipeline(g_vk.dev, scr_pipe[k], NULL), scr_pipe[k] = VK_NULL_HANDLE;
            return false;
        }
    }
    scr_pipe_fmt = fmt;
    return true;
}
static VkFormat unorm_of(uint32_t f) {   // (sRGB images are read as UNORM: colour values as encoded)
    return f == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : f == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : (VkFormat)f;
}
// (HOST_ABI 47) the HUD widget pipeline: the screen pass's blend, a crop of the image, the fade from the activity buffer
static bool hud_pipeline(void) {
    if (hud_pipe_failed) return false;
    if (!hud_layout_make()) { hud_pipe_failed = true; LOG("[ext] HUD widgets: no pipeline layout: widgets not drawn\n"); return false; }
    if (hud_pipe && hud_pipe_fmt == g_vk.sc_format) return true;
    if (hud_pipe) vkDestroyPipeline(g_vk.dev, hud_pipe, NULL), hud_pipe = VK_NULL_HANDLE;
    VkFormat fmt = g_vk.sc_format;
    VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt);
    VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
    VkPipelineColorBlendAttachmentState cba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
                                               .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
                                               .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                               .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xF};
    VkFsPipe p = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vk_builtin_shader("hud_widget.vert"),
                  .fs = vk_builtin_shader("hud_widget.frag"), .layout = hud_layout, .ri = &ri, .ds = &ds, .ncolor = 1, .cba = &cba};
    if (vk_fs_pipeline(&p, &hud_pipe) != VK_SUCCESS) {
        LOG("[ext] HUD widgets: the pipeline failed: widgets not drawn\n");
        hud_pipe = VK_NULL_HANDLE, hud_pipe_failed = true;
        return false;
    }
    hud_pipe_fmt = fmt;
    return true;
}
static void hud_draw(VkCommandBuffer cb) {
    if (!R.nw || !hud_pipeline()) return;
    GPM(cb, "lib: ext HUD widgets");
    for (uint32_t i = 0; i < R.nw; i++) {   // (table order: a later one over an earlier one)
        const ScreenRect *r = &R.wr[i];
        const ExtHud *h = &R.hw[i];
        if (!r->visible) continue;
        ExtSlot *q = R.scr[h->in.screen].s;
        VkImageView v = slot_view(q);
        if (!v) continue;
        uint32_t f = R.scr[h->in.screen].filter;
        VkDescriptorSet ds = hud_set(v, f == GFXHOST_SCREEN_FILTER_NEAREST || f == GFXHOST_SCREEN_FILTER_INTEGER ||
                                            (h->in.flags & SCREEN_HUD_INTEGER));   // (HOST_ABI 51: INTEGER widgets nearest)
        rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_pipe);
        rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hud_layout, 0, 1, &ds, 0, NULL);
        VkViewport vp = {r->x, r->y, r->w, r->h, 0, 1};
        rec_CmdSetViewport(cb, 0, 1, &vp);
        const float *c = &R.crop[4 * i];
        float iw = (float)q->w, ih = (float)q->h;
        bool fade = (h->flags & EXT_HUD_FADE) && !hud_act_failed && hud_act_gen != UINT64_MAX;
        float pc[16] = {(float)r->rot, r->opacity, h->fade_opacity, fade ? 1.0f : 0.0f,
                        c[0] / iw, c[1] / ih, (c[0] + c[2]) / iw, (c[1] + c[3]) / ih,   // the crop (uv)
                        (c[0] + 0.5f) / iw, (c[1] + 0.5f) / ih, (c[0] + c[2] - 0.5f) / iw, (c[1] + c[3] - 0.5f) / ih,   // its texel centres
                        (float)(R.hslot[i] * HUD_ACT_ROW), (float)h->fade_after, (float)h->fade_frames, 0};
        rec_CmdPushConstants(cb, hud_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, pc);
        fullscreen_vertex_bind(cb);
        rec_CmdDraw(cb, 3, 1, 0, 0);
    }
}
// one image into rect x, y, w, h: rot quarter turns, opacity; ui: premultiplied
static void screen_quad(VkCommandBuffer cb, ExtSlot *q, float x, float y, float w, float h, uint32_t rot, float opacity, bool nearest, bool ui) {
    VkImageView v = slot_view(q);
    if (!v) return;
    VkDescriptorSet ds = vk_alloc_set(scr_dsl);
    VkDescriptorImageInfo ii = {vk_default_sampler(!nearest), v, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii);
    rec_UpdateDescriptorSets(1, &wr);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, scr_pipe[ui]);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, scr_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {x, y, w, h, 0, 1};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    float pc[4] = {(float)rot, opacity, 0, 0};
    rec_CmdPushConstants(cb, scr_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
}
// (HOST_ABI 48) the UI layer over the main screen: its layout rect (turned with it) or the plain place
static void ui_draw(VkCommandBuffer cb) {
    ExtSlot *u = R.aux[EXT_AUX_UI];
    if (!u) return;
    if (R.laid && !R.r[R.mi].visible) return;   // (the main screen is not shown)
    const ScreenRect *m = R.laid ? &R.r[R.mi] : NULL;
    GPM(cb, "lib: ext ui layer");
    if (m) screen_quad(cb, u, m->x, m->y, m->w, m->h, m->rot, 1.0f, false, true);
    else screen_quad(cb, u, R.place[0], R.place[1], R.place[2], R.place[3], 0, 1.0f, false, true);
}
void gfxhost__ext_screens_draw(VkCommandBuffer cb) {
    bool ui = R.aux[EXT_AUX_UI] != NULL, any = false;
    if (R.laid && R.n >= 1) {
        any = R.redraw_main;
        for (uint32_t k = 0; k < R.n; k++) any |= k != R.mi && R.r[k].visible;
    }
    if (!any && !ui && !R.nw) return;
    if ((any || ui) && screen_pipeline()) {
        if (ui && !(R.laid && R.redraw_main)) ui_draw(cb);   // (over the main screen the present path drew)
        if (any) {
            GPM(cb, "lib: ext screens");
            for (uint32_t o = 0; o < R.n; o++)
                for (uint32_t k = 0; k < R.n; k++) {
                    const ScreenRect *r = &R.r[k];
                    if (r->order != o || !r->visible || (k == R.mi && !R.redraw_main)) continue;
                    bool nearest = R.scr[k].filter == GFXHOST_SCREEN_FILTER_NEAREST || R.scr[k].filter == GFXHOST_SCREEN_FILTER_INTEGER;
                    screen_quad(cb, R.scr[k].s, r->x, r->y, r->w, r->h, r->rot, r->opacity, nearest, false);
                    if (k == R.mi && ui) ui_draw(cb);   // (a turned main screen drawn again: its UI over it)
                }
        }
    }
    hud_draw(cb);   // (HOST_ABI 47: SINGLE_HUD's widgets, over every screen and the UI layer)
    VkViewport full = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    rec_CmdSetViewport(cb, 0, 1, &full);
}

void renderer_submit(void);
void gfxhost__ext_end(NvnTexture *t, bool repeat) {
    (void)t;
    renderer_submit();   // (anything recorded after the window image's submission that reads it: the shots)
    uint64_t seq = vk_pending_seq() - 1;
    pthread_mutex_lock(&ext_mu);
    for (uint32_t k = 0; k < R.n + EXT_AUX_N; k++) {   // (every image of the frame: its last read is in this submission)
        ExtSlot *s = k < R.n ? R.scr[k].s : R.aux[k - R.n];
        if (!s) continue;
        if (seq > s->seq) s->seq = seq;
        if (!repeat && s->done < s->queued) s->done++;
    }
    pthread_cond_broadcast(&ext_cv);
    pthread_mutex_unlock(&ext_mu);
}
