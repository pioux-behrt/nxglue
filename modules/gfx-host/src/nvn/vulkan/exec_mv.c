// gfx-host Vulkan executor: generated motion vectors (the velocity pass), S2 of research/mv-hook-design-20261121.md.
// Library-internal: no public header, no HOST_ABI or CONTRACTS change; a developer setting, off by default.
//
// NXGLUE_DEBUG_FEATURE=temporal_mv=1 turns it on (it also turns the draw history on, drawhist.h). Then:
// - the scene depth target is the depth target with the largest area that had >= 16 colour-writing draws last frame
//   (most such draws when none had 16; design 3.1 step 6). A pass whose depth attachment is it is a velocity pass,
//   depth-only passes included (their jitter must match the colour pass's for an EQUAL depth test);
// - a velocity pass gets one more colour attachment in the device's last colour slot (7 on an 8-slot device; the slots
//   between stay empty), the motion-vector target (mv_target: RGBA16F at the depth target's
//   size, cleared to 0 at the frame's first velocity pass): R, G the canonical vector (temporal_math.h: UV delta from
//   this pixel to where it was last frame, y down, no jitter), B the reactive value (blended draws: colour 0's alpha,
//   max blend), A the mask (VEL_MASK_*: 1 matched last frame's draw, 0.5 camera-only, 0.25 zero motion, 0 nothing);
// - its draws use the velocity variant (ShaderKey.velocity): the vertex stage runs once more first with last frame's
//   constant buffers (pcb<k>, mv_prev_info) from the draw history. A draw with no match uses this frame's blocks except
//   the shared ones (a block other draws of this frame bind too: the camera), which come from last frame's most shared
//   block of that slot (gfxhost__dh_prev_camera): camera-only motion. A program with side effects gets zero motion;
// - opaque draws with depth writes write R, G, A; blended draws write B (max); the others write nothing there.
// NXGLUE_DEBUG_TEST=temporal_jitter=<n>: Halton(2,3) jitter of n phases in the velocity pass (0, the default: none; 1: the
//   phase count for a native ratio, 8). Vectors stay jitter-free (taken before the offset).
// NXGLUE_DEBUG_TRACE=temporal_dump=<dir> (+ _FROM=<frame>, _N=<frames in a row, default 2>, _EVERY=<frames, default 120>,
//   _COUNT=<bursts, default 8>): the debug view. Each dumped frame writes, at the end of its last velocity pass,
//   <dir>/col_<frame>.png (colour target 0), <dir>/mv_<frame>.png (the vectors as colour: R, G = 0.5 + 8 * mv, B the
//   mask) and <dir>/mv_<frame>.rg16 (raw RGBA16F rows, a 16-byte header: magic "NHMV", width, height, frame low 32
//   bits). Waits for the GPU: debugging only.
// Off: nothing here runs (mv_on() false; one cached branch in draw_ and begin_pass).
// SPDX-License-Identifier: MIT
#include "exec_int.h"
#include "../drawhist.h"
#include "../temporal_math.h"
#include "../temporal.h"

int g_mv_on = -1;             // (exec_int.h mv_on) NXGLUE_DEBUG_FEATURE=temporal_mv, read once
int pass_mv = -1;             // the open pass's motion-vector attachment index (-1: not a velocity pass)
static uint32_t g_phases;     // NXGLUE_DEBUG_TEST=temporal_jitter
static int g_same;            // NXGLUE_DEBUG_FEATURE=temporal_mv=2: last frame's blocks = this frame's (a check: every vector 0)
static const char *g_dump;
static uint64_t g_dump_from, g_dump_n = 2, g_dump_every = 120, g_dump_count = 8;
static uint64_t g_frame;      // the executed frame (mv_frame_end counts)

// the motion-vector target
static VkImage mv_img;
static VmaAllocation mv_mem;
static VkImageView mv_view;
static uint32_t mv_w, mv_h;
static uint64_t mv_cleared = ~0ull;   // the frame whose first velocity pass cleared it

// the scene depth target: last frame's choice, this frame's tally
static const TexBackend *g_scene;
typedef struct { const TexBackend *b; uint32_t draws; uint64_t area; } Tally;
static Tally g_tally[8];
static int g_ntally;

// this draw's previous blocks and jitter block (mv_draw_blocks -> stage_set via mv_prev_info / mv_nht_info)
static VkDescriptorBufferInfo g_pcb[18];
static uint32_t g_pcb_mask;
static VkDescriptorBufferInfo g_nht;
static bool g_nht_set;

// counters for the log line
static struct { uint64_t draws, matched, camera, zero, fs_off, passes, prev_bytes; } g_c, g_cw;

int mv_read_settings(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:temporal_mv");
    int on = (e && *e && atoi(e) != 0) || gfxhost__temporal_on;   // (CONTRACTS §1.38: the temporal upscaler needs them)
    g_same = on && e && atoi(e) == 2;
    if (on) {
        const VkPhysicalDeviceLimits *l = &g_vk.props.limits;
        uint32_t need = 4u * (VEL_LOC + 2);
        if (l->maxVertexOutputComponents < need || l->maxFragmentInputComponents < need || l->maxColorAttachments < 2) {
            LOG("[mv] generated motion vectors off: the device has %u vertex output / %u fragment input components and %u "
                "colour attachments (need %u, %u, 2)\n", l->maxVertexOutputComponents, l->maxFragmentInputComponents,
                l->maxColorAttachments, need, need);
            on = 0;
        }
    }
    e = gfxhost__getenv("NXGLUE_DEBUG_TEST:temporal_jitter");
    g_phases = e && *e ? (uint32_t)atoi(e) : 0;
    if (g_phases == 1) g_phases = gfxhost__jitter_phases(1, 1);
    if (on && gfxhost__temporal_on && !g_phases) {   // (§1.38) the upscaler's jitter: the port's count, else 8 x ratio^2 at the
        GfxhostTemporal t;                             // render ratio (Quality 18 .. Ultra 72), else 16 (ratio ~1.4)
        gfxhost__temporal_params(&t);
        double r = gfxhost__temporal_ratio();
        g_phases = t.jitter_phases ? t.jitter_phases : r > 1 ? (uint32_t)(8.0 * r * r) : 16;
    }
    g_dump = gfxhost__getenv("NXGLUE_DEBUG_TRACE:temporal_dump");
    if (g_dump && !*g_dump) g_dump = NULL;
    if ((e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:temporal_dump_from")) && *e) g_dump_from = strtoull(e, NULL, 0);
    if ((e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:temporal_dump_n")) && *e) g_dump_n = strtoull(e, NULL, 0);
    if ((e = gfxhost__getenv("NXGLUE_DEBUG_TRACE:temporal_dump_every")) && *e) g_dump_every = strtoull(e, NULL, 0);
    if ((e = gfxhost__getenv("NXGLUE_DEBUG_LOG:temporal_dump_count")) && *e) g_dump_count = strtoull(e, NULL, 0);
    if (!g_dump_every) g_dump_every = 1;
    if (on)
        LOG("[mv] generated motion vectors on (NXGLUE_DEBUG_FEATURE=temporal_mv): velocity variant in the scene pass, jitter %u phases%s%s\n",
            g_phases, g_dump ? ", dumps to " : "", g_dump ? g_dump : "");
    if (on) gfxhost__dh_need();   // (the matched path reads last frame's blocks; NXGLUE_DEBUG_FEATURE=temporal_mv alone turned it on before)
    g_mv_on = on;
    return on;
}

static bool dump_frame(uint64_t f) {
    if (!g_dump || f < g_dump_from) return false;
    uint64_t d = f - g_dump_from;
    return d / g_dump_every < g_dump_count && d % g_dump_every < g_dump_n;
}

// ---- the scene depth target
void mv_tally(void) {
    if (!st.rt.depth || !st.rt.depth->backend || !st.rt.ncolor || !st.channel_mask) return;
    const TexBackend *b = st.rt.depth->backend;
    for (int i = 0; i < g_ntally; i++) if (g_tally[i].b == b) { g_tally[i].draws++; return; }
    if (g_ntally < 8) g_tally[g_ntally++] = (Tally){b, 1, (uint64_t)b->width * b->height};
}
static void pick_scene(void) {
    int best = -1;
    for (int i = 0; i < g_ntally; i++) {
        const Tally *t = &g_tally[i];
        if (best < 0) { best = i; continue; }
        const Tally *q = &g_tally[best];
        bool tb = t->draws >= 16, qb = q->draws >= 16;
        if (tb != qb ? tb : tb ? (t->area > q->area || (t->area == q->area && t->draws > q->draws)) : t->draws > q->draws) best = i;
    }
    const TexBackend *s = best >= 0 ? g_tally[best].b : NULL;
    if (s != g_scene) {
        static int n;
        if (n++ < 16 && s) LOG("[mv] scene depth target %ux%u (%u colour draws last frame)\n", s->width, s->height, g_tally[best].draws);
        g_scene = s;
    }
    g_ntally = 0;
}
// the motion-vector attachment index of the pass st.rt describes (-1: not a velocity pass): after the game's slots
int mv_pass_index(void) {
    if (!g_scene || !st.rt.depth || st.rt.depth->backend != g_scene) return -1;
    const TexBackend *b = g_scene;
    if (b->samples > 1 || !b->image) return -1;
    // the last slot the device has (up to 8): past the game's bound slots and past any fragment output a program
    // writes to a slot the pass leaves empty (the translator refuses a clash: ShaderInfo.vel 2)
    uint32_t n = g_vk.props.limits.maxColorAttachments < 8 ? g_vk.props.limits.maxColorAttachments : 8;
    int idx = (int)n - 1;
    if (st.rt.ncolor > idx) return -1;
    return idx;
}

static bool mv_target(uint32_t w, uint32_t h) {
    if (mv_img && mv_w == w && mv_h == h) return true;
    if (mv_img) {   // (a new size: the old one may still be in flight; kept until the device idles)
        vkDeviceWaitIdle(g_vk.dev);
        vkDestroyImageView(g_vk.dev, mv_view, NULL);
        vmaDestroyImage(g_vk.vma, mv_img, mv_mem);
        mv_img = VK_NULL_HANDLE, mv_view = VK_NULL_HANDLE;
    }
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &mv_img, &mv_mem, NULL) != VK_SUCCESS) {
        mv_img = VK_NULL_HANDLE;
        LOG("[mv] motion-vector target %ux%u: no memory; velocity passes off\n", w, h);
        return false;
    }
    VkImageViewCreateInfo vci = VKI(ImageViewCreateInfo, .image = mv_img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R16G16B16A16_SFLOAT, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    VK_CHECK(vkCreateImageView(g_vk.dev, &vci, NULL, &mv_view));
    vk_image_init_layout(vk_cmd(), mv_img, VK_IMAGE_ASPECT_COLOR_BIT);
    mv_w = w, mv_h = h;
    mv_cleared = ~0ull;
    LOG("[mv] motion-vector target %ux%u RGBA16F\n", w, h);
    return true;
}

// begin_pass: the attachment, at index idx (mv_pass_index); slots between the game's last and idx stay empty
int mv_attach(int idx, VkRenderingAttachmentInfo *ca, VkFormat *fmt, uint32_t *ncolor) {
    const TexBackend *b = g_scene;
    if (idx < 0 || !b || !mv_target(b->width, b->height)) return -1;
    for (uint32_t j = *ncolor; j < (uint32_t)idx; j++) ca[j] = VKI(RenderingAttachmentInfo), fmt[j] = VK_FORMAT_UNDEFINED;
    ca[idx] = VKI(RenderingAttachmentInfo, .imageView = mv_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                  .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    if (mv_cleared != g_frame) { ca[idx].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; mv_cleared = g_frame; }
    fmt[idx] = VK_FORMAT_R16G16B16A16_SFLOAT;
    *ncolor = (uint32_t)idx + 1;
    g_c.passes++;
    return idx;
}

// ---- per draw: last frame's blocks and the jitter block (before the vertex stage's descriptor set)
#define PCACHE 128
static struct { const void *src; uint64_t addr; uint32_t range; uint64_t seq; VkSpan sp; } g_pc[PCACHE];
static VkDescriptorBufferInfo prev_span(const void *prev, uint32_t plen, Range u, uint32_t range) {
    uint64_t seq = vk_pending_seq();
    uint32_t h = (uint32_t)(((uintptr_t)prev >> 4) ^ (u.addr >> 4) ^ range) & (PCACHE - 1);
    if (g_pc[h].src == prev && g_pc[h].addr == u.addr && g_pc[h].range == range && g_pc[h].seq == seq)
        return (VkDescriptorBufferInfo){g_pc[h].sp.buf, g_pc[h].sp.off, range};
    VkSpan s = vk_transient(range, 256);
    uint8_t *d = s.ptr;
    uint32_t n = plen < range ? plen : range;
    memcpy(d, prev, n);
    if (n < range) {   // (past last frame's bytes: this frame's, as the current block reads them; else zero)
        uint64_t have = u.size ? u.size : 0x10000;
        uint32_t m = have > range ? range : (uint32_t)have;
        if (m > n) memcpy(d + n, (const uint8_t *)(uintptr_t)u.addr + n, m - n);
        if (m < range) memset(d + (m > n ? m : n), 0, range - (m > n ? m : n));
    }
    g_pc[h].src = prev, g_pc[h].addr = u.addr, g_pc[h].range = range, g_pc[h].seq = seq, g_pc[h].sp = s;
    g_c.prev_bytes += range;
    return (VkDescriptorBufferInfo){s.buf, s.off, range};
}

// dh: the draw history's answer for this draw (GFXHOST_DH_*); cur(k): this frame's descriptor of slot k
void mv_draw_blocks(const ShaderInfo *vi, int dh, const float *viewport, VkDescriptorBufferInfo (*cur)(const ShaderInfo *, int)) {
    g_c.draws++;
    float mask = vi->vel != 1 ? VEL_MASK_ZERO : dh == GFXHOST_DH_NEW ? VEL_MASK_CAMERA : VEL_MASK_MATCHED;
    if (vi->vel != 1) g_c.zero++; else if (dh == GFXHOST_DH_NEW) g_c.camera++; else g_c.matched++;
    g_pcb_mask = 0;
    if (vi->vel == 1) {
        for (int k = 3; k < 18; k++) {
            if (!(vi->cbuf_mask >> k & 1)) continue;
            VkDescriptorBufferInfo c = cur(vi, k);
            g_pcb[k] = c;
            g_pcb_mask |= 1u << k;
            Range u = st.ubuf[0][k - 3];
            if (dh == GFXHOST_DH_SAME || g_same || !u.addr || !c.range) continue;   // (unchanged: this frame's block is last frame's)
            uint32_t plen = 0;
            const void *p = NULL;
            if (dh == GFXHOST_DH_MOVED) p = gfxhost__dh_prev((uint32_t)k, &plen);
            else p = gfxhost__dh_prev_camera((uint32_t)k, &plen);
            if (p && plen) g_pcb[k] = prev_span(p, plen, u, (uint32_t)c.range);
        }
    }
    // w: clip y -> target rows. set_viewport flips the guest's height (negative Vulkan height for a positive one: clip y
    // up), so a row-down vector or jitter is -clip y there; a guest viewport with a negative height keeps clip y down
    const float ysign = viewport[3] > 0 ? -1.0f : 1.0f;
    float jit[4] = {0, 0, mask, ysign};
    if (g_phases) {
        float jx, jy;
        gfxhost__jitter_px(g_frame, g_phases, &jx, &jy);
        gfxhost__jitter_clip(jx, jy, fabsf(viewport[2]) * pass_sx, fabsf(viewport[3]) * pass_sy, ysign, jit);
    }
    VkSpan s = vk_transient_copy(jit, sizeof jit, 256);
    g_nht = (VkDescriptorBufferInfo){s.buf, s.off, sizeof jit};
    g_nht_set = true;
}
// stage_set (vertex): pcb<k> and NhT; false: not this draw's (this frame's block / a zero jitter then)
bool mv_prev_info(int k, VkDescriptorBufferInfo *out) {
    if (k < 3 || k >= 18 || !(g_pcb_mask >> k & 1)) return false;
    *out = g_pcb[k];
    return true;
}
bool mv_nht_info(VkDescriptorBufferInfo *out) {
    if (!g_nht_set) {
        static const float z[4] = {0, 0, VEL_MASK_ZERO, 0};
        VkSpan s = vk_transient_copy(z, sizeof z, 256);
        *out = (VkDescriptorBufferInfo){s.buf, s.off, sizeof z};
        return true;
    }
    *out = g_nht;
    return true;
}
void mv_draw_done(void) { g_pcb_mask = 0; g_nht_set = false; }
void mv_fs_off(void) { g_c.fs_off++; }

// ---- the debug view (NXGLUE_DEBUG_TRACE=temporal_dump): after a velocity pass of a dumped frame
static float h2f(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 0x1F, m = h & 0x3FF, b;
    if (!e) { if (!m) b = s; else { e = 1; while (!(m & 0x400)) m <<= 1, e--; m &= 0x3FF; b = s | (e + 112) << 23 | m << 13; } }
    else if (e == 31) b = s | 0x7F800000u | m << 13;
    else b = s | (e + 112) << 23 | m << 13;
    float f;
    memcpy(&f, &b, 4);
    return f;
}
void renderer_save_texture_tex(TexBackend *b, const char *path);
void mv_pass_end(TexBackend *color0) {
    if (pass_mv < 0) return;
    pass_mv = -1;
    if (!g_dump || !dump_frame(g_frame) || !mv_img) return;
    char path[512];
    if (color0) {
        snprintf(path, sizeof path, "%s/col_%llu.png", g_dump, (unsigned long long)g_frame);
        renderer_save_texture_tex(color0, path);
    }
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D16);
    uint64_t sz = (uint64_t)mv_w * mv_h * 8;
    VkSpan out = vk_readback(sz);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {mv_w, mv_h, 1}};
    rec_CmdCopyImageToBuffer(cb, mv_img, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    BAR_FULL(cb, B_D16);
    renderer_flush();
    vk_readback_sync(sz);
    snprintf(path, sizeof path, "%s/mv_%llu.rg16", g_dump, (unsigned long long)g_frame);
    FILE *f = fopen(path, "wb");
    if (f) {
        uint32_t hd[4] = {0x564D484Eu, mv_w, mv_h, (uint32_t)g_frame};   // "NHMV"
        fwrite(hd, sizeof hd, 1, f);
        fwrite(out.ptr, 1, sz, f);
        fclose(f);
    }
    uint8_t *rgba = malloc((size_t)mv_w * mv_h * 4);   // (debugging only: one image a dumped pass)
    if (!rgba) return;
    const uint16_t *px = out.ptr;
    for (size_t i = 0; i < (size_t)mv_w * mv_h; i++) {
        float x = h2f(px[i * 4]), y = h2f(px[i * 4 + 1]), a = h2f(px[i * 4 + 3]);
        float r = 0.5f + 8.0f * x, g = 0.5f + 8.0f * y;
        rgba[i * 4] = (uint8_t)(fminf(fmaxf(r, 0), 1) * 255.0f + 0.5f);
        rgba[i * 4 + 1] = (uint8_t)(fminf(fmaxf(g, 0), 1) * 255.0f + 0.5f);
        rgba[i * 4 + 2] = (uint8_t)(fminf(fmaxf(a, 0), 1) * 255.0f + 0.5f);
        rgba[i * 4 + 3] = 255;
    }
    snprintf(path, sizeof path, "%s/mv_%llu.png", g_dump, (unsigned long long)g_frame);
    vk_save_png(path, rgba, mv_w, mv_h);
    free(rgba);
}

// ---- the frame's end (device.c, at the present): the scene depth choice for the next frame, the log line
// (exec_present.c, the temporal upscaler; CONTRACTS §1.38) this frame's inputs, read at its present: the scene depth
// target, the motion-vector target (its image, view, size) and the jitter its velocity passes used (render pixels, y
// down). False when the frame has none (no scene picked, no velocity pass this frame, or the sizes differ).
// mv_inputs_lag 0 (exec_copy.c pass_skip_up, inside the frame): the frame being executed, its velocity passes done.
int mv_inputs_lag = 1;
bool mv_frame_inputs(const TexBackend **depth, VkImage *mv, VkImageView *mvv, uint32_t *w, uint32_t *h, float *jx, float *jy) {
    // (the present follows mv_frame_end, which counted the frame: its velocity passes cleared the target at g_frame - 1)
    if (g_mv_on <= 0 || !g_scene || !mv_img || mv_cleared + (uint64_t)mv_inputs_lag != g_frame || mv_w != g_scene->width || mv_h != g_scene->height) return false;
    *depth = g_scene, *mv = mv_img, *mvv = mv_view, *w = mv_w, *h = mv_h;
    *jx = *jy = 0;
    if (g_phases) gfxhost__jitter_px(mv_cleared, g_phases, jx, jy);   // (the phase that frame's draws used)
    return true;
}

void mv_frame_end(uint64_t frame) {
    (void)frame;
    pick_scene();
    g_frame++;
    g_cw.draws += g_c.draws, g_cw.matched += g_c.matched, g_cw.camera += g_c.camera, g_cw.zero += g_c.zero;
    g_cw.fs_off += g_c.fs_off, g_cw.passes += g_c.passes, g_cw.prev_bytes += g_c.prev_bytes;
    memset(&g_c, 0, sizeof g_c);
    if (g_frame % 300 == 0 && g_cw.draws) {
        double d = (double)g_cw.draws;
        LOG("[mv] last 300 frames: %.0f velocity draws a frame (matched %.1f %%, camera-only %.1f %%, zero %.1f %%, "
            "fragment off %llu), %.1f velocity passes a frame, %.1f KB of previous blocks a frame\n",
            d / 300, 100.0 * g_cw.matched / d, 100.0 * g_cw.camera / d, 100.0 * g_cw.zero / d,
            (unsigned long long)g_cw.fs_off, g_cw.passes / 300.0, g_cw.prev_bytes / 300.0 / 1024.0);
        memset(&g_cw, 0, sizeof g_cw);
    }
}

// (diagnostic, CONTRACTS §1.38) the scene depth target's clear value, logged when it changes (16 lines at most): a
// game that clears its scene depth to 0 draws with reversed depth (the port's GFXHOST_TEMPORAL_DEPTH_INVERTED), 1: forward
void mv_note_depth_clear(const TexBackend *b, float d) {
    static float last = -1;
    static int n;
    if (g_mv_on <= 0 || !b || b != g_scene || d == last || n >= 16) return;
    last = d, n++;
    LOG("[mv] scene depth %ux%u cleared to %g\n", b->width, b->height, d);
}
