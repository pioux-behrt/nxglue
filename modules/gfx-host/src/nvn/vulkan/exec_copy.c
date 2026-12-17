// gfx-host Vulkan executor: texture and buffer copies.
// Split out of exec.c (research/optimization-study-20261125.md row S2); shared state in exec_int.h.
#include "exec_int.h"

// ================================================================== texture copies

static void copy_region_dims(NvnTexture *t, const TexRefRec *ref, const FormatInfo **fi, int32_t rg[6], int *level,
                             uint64_t *row, uint64_t *img) {
    *fi = nvn_format_info(t->format);
    memcpy(rg, ref->region, sizeof ref->region);
    if (!rg[3]) rg[3] = (int32_t)t->width;
    if (!rg[4]) rg[4] = (int32_t)t->height;
    if (!rg[5]) rg[5] = 1;
    *level = ref->has_view && (ref->view.setmask & 1) ? ref->view.base_level : 0;
    uint32_t wb = ((uint32_t)rg[3] + (*fi)->bw - 1) / (*fi)->bw, hb = ((uint32_t)rg[4] + (*fi)->bh - 1) / (*fi)->bh;
    *row = st.copy_row_stride ? st.copy_row_stride : (uint64_t)wb * (*fi)->bpb;
    *img = st.copy_image_stride ? st.copy_image_stride : *row * hb;
}

typedef struct { VkImage img; VmaAllocation mem; uint32_t w, h; } ScratchImage;
static bool scratch_image(ScratchImage *si, uint32_t w, uint32_t h, VkFormat fmt);

// A buffer copied into a scalable texture drawn at a scale other than 1 (the game uploads its own pixels into a 16:9
// render target: one port's movie planes, R8 1600x900 + R8G8 800x450 with the render-target flag). The region is copied 1:1
// into a scratch image of the texture's format and blitted onto the scaled region. Before, it went 1:1 into the scaled
// image: at scale 2 the frame filled the top-left quarter and the game sampled zeros elsewhere (green around a
// quarter-size movie); below 1 the copy ran past the image. false: a format that cannot be blitted (copied 1:1 as before).
static bool buf2tex_scaled(VkCommandBuffer cb, TexBackend *b, VkSpan sp, uint32_t level, const int32_t rg[6]) {
    static struct { VkFormat f; bool ok, linear; ScratchImage si; } sc[4];
    static int nsc, next;
    int k = 0;
    while (k < nsc && sc[k].f != b->format) k++;
    if (k == nsc) {
        if (nsc < 4) nsc++;
        else { k = next; next = (next + 1) % 4; if (sc[k].si.img) vk_defer_image(sc[k].si.img, sc[k].si.mem); }
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, b->format, &fp);
        VkFormatFeatureFlags ft = fp.optimalTilingFeatures;
        sc[k].f = b->format;
        sc[k].ok = (ft & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (ft & VK_FORMAT_FEATURE_BLIT_DST_BIT);
        sc[k].linear = (ft & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        sc[k].si = (ScratchImage){0};
        if (!sc[k].ok) LOG("[vk] format %d can't be blitted: buffer copies into scaled textures stay 1:1\n", b->format);
    }
    if (!sc[k].ok) return false;
    uint32_t w = (uint32_t)rg[3], h = (uint32_t)rg[4];
    if (!scratch_image(&sc[k].si, w, h, b->format)) return false;
    VkBufferImageCopy c = {.bufferOffset = sp.off, .bufferRowLength = w, .bufferImageHeight = h,
                           .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    rec_CmdCopyBufferToImage(cb, sp.buf, sc[k].si.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    BAR_FULL(cb, B_D4A);
    int32_t lw = (int32_t)(b->width >> level), lh = (int32_t)(b->height >> level);
    if (lw < 1) lw = 1;
    if (lh < 1) lh = 1;
    int32_t x0 = (int32_t)lroundf((float)rg[0] * b->sx), y0 = (int32_t)lroundf((float)rg[1] * b->sy);
    int32_t x1 = (int32_t)lroundf((float)(rg[0] + rg[3]) * b->sx), y1 = (int32_t)lroundf((float)(rg[1] + rg[4]) * b->sy);
    if (x1 > lw) x1 = lw;
    if (y1 > lh) y1 = lh;
    if (x0 >= x1 || y0 >= y1) return true;
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1}, .dstOffsets = {{x0, y0, 0}, {x1, y1, 1}}};
    rec_CmdBlitImage(cb, sc[k].si.img, VK_IMAGE_LAYOUT_GENERAL, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl,
                     sc[k].linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    return true;
}

void copy_buffer_to_texture(uint64_t src, const TexRefRec *dst) {
    snap_reason = "buf2tex"; snapshots_invalidate(NULL);
    NvnTexture *t = (NvnTexture *)(uintptr_t)dst->tex;
    if (!t || !src) return;
    sten_mark(t);
    alias_before_write(t, 0, "upload");
    vk_end_pass();
    const FormatInfo *fi;
    int32_t rg[6];
    int level;
    uint64_t row, img;
    copy_region_dims(t, dst, &fi, rg, &level, &row, &img);
    if (!fi || !fi->bpb) return;
    TexBackend *b = vk_tex(t, false);  // prior CPU contents uploaded first
    vk_texdec_settle(b);  // (NXGLUE_DEBUG_TUNE=texdec_async: its queued decodes land before this copy writes into it)
    { extern void vk_tex3d_log(const NvnTexture *, const char *, const void *, uint64_t); vk_tex3d_log(t, "copy buffer -> texture", (const void *)(uintptr_t)src, img * (uint64_t)rg[5]); }
    renderer_mark_gpu_owned(t);
    if (b->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) return;
    if (b->dec.kind) {  // a decoded block texture (texdec.h: ASTC, BC): the buffer's blocks decoded into the region
        const TexDec *dc = &b->dec;
        bool arr = b->layers > 1 && b->depth == 1;
        uint32_t w = (uint32_t)rg[3], h = (uint32_t)rg[4], nz = (uint32_t)rg[5];
        uint32_t wb = (w + dc->bw - 1) / dc->bw, hb = (h + dc->bh - 1) / dc->bh;
        uint64_t brow = (uint64_t)wb * dc->bpb, slice = texdec_out_size(dc, w, h);
        if (brow > row) {  // (a row stride shorter than the region: not a block copy)
            vk_dec_counts.buf_short++;
            static int nlog;
            if (nlog++ < 5) LOG("[vk] copy of a buffer to a decoded %s texture %ux%u skipped: row stride %llu below the "
                                "region's block row %llu\n", texdec_name(dc), t->width, t->height, (unsigned long long)row,
                                (unsigned long long)brow);
            return;
        }
        uint8_t *blocks = malloc(brow * hb);
        VkSpan s = vk_transient(slice * nz, 16);
        vk_ring_note_decoded(slice * nz);
        for (uint32_t z = 0; z < nz; z++) {
            for (uint32_t y = 0; y < hb; y++)
                memcpy(blocks + y * brow, (const uint8_t *)(uintptr_t)(src + (uint64_t)z * img + (uint64_t)y * row), brow);
            texdec_decode(dc, blocks, w, h, (uint8_t *)s.ptr + z * slice);
        }
        free(blocks);
        uint32_t lw = b->width >> level, lh = b->height >> level;  // (the copy stays inside the level)
        if (!lw) lw = 1;
        if (!lh) lh = 1;
        uint32_t cw = (uint32_t)rg[0] + w > lw ? lw - (uint32_t)rg[0] : w, ch = (uint32_t)rg[1] + h > lh ? lh - (uint32_t)rg[1] : h;
        if ((uint32_t)rg[0] >= lw || (uint32_t)rg[1] >= lh) return;
        // (ASTC 4x4 blocks: the region starts on a block and ends on one or at the level's edge, as any block copy)
        if (dc->astc4 && (((uint32_t)rg[0] | (uint32_t)rg[1]) & 3 || ((cw & 3) && (uint32_t)rg[0] + cw != lw) || ((ch & 3) && (uint32_t)rg[1] + ch != lh))) {
            vk_dec_counts.copy_skip++;
            return;
        }
        VkCommandBuffer cb = vk_cmd();
        BAR_FULL(cb, B_D4A);
        VkBufferImageCopy c = {.bufferOffset = s.off, .bufferRowLength = texdec_row_len(dc, w), .bufferImageHeight = texdec_img_h(dc, h),
                               .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)level, arr ? (uint32_t)rg[2] : 0, arr ? nz : 1},
                               .imageOffset = {rg[0], rg[1], arr ? 0 : rg[2]}, .imageExtent = {cw, ch, arr ? 1 : nz}};
        rec_CmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        return;
    }
    bool array = b->layers > 1 && b->depth == 1;
    uint32_t hb = ((uint32_t)rg[4] + fi->bh - 1) / fi->bh, wb = ((uint32_t)rg[3] + fi->bw - 1) / fi->bw;
    uint32_t out_bpb = fi->bpb == 3 ? 4 : fi->bpb;
    uint32_t nz = (uint32_t)rg[5];
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D4A);
    uint64_t out_row = (uint64_t)wb * out_bpb;
    VkSpan s = vk_transient(out_row * hb * nz, 16);
    for (uint32_t z = 0; z < nz; z++)
        for (uint32_t y = 0; y < hb; y++) {
            const uint8_t *sr = (const uint8_t *)(uintptr_t)(src + (uint64_t)z * img + (uint64_t)y * row);
            uint8_t *dr = (uint8_t *)s.ptr + ((uint64_t)z * hb + y) * out_row;
            if (out_bpb == fi->bpb) memcpy(dr, sr, out_row);
            else for (uint32_t x = 0; x < wb; x++) { memcpy(dr + x * 4, sr + x * 3, 3); dr[x * 4 + 3] = 255; }
        }
    VkBufferImageCopy c = {.bufferOffset = s.off, .bufferRowLength = wb * fi->bw, .bufferImageHeight = hb * fi->bh,
                           .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect,
                                                (uint32_t)level, array ? (uint32_t)rg[2] : 0, array ? nz : 1},
                           .imageOffset = {rg[0], rg[1], array ? 0 : rg[2]},
                           .imageExtent = {(uint32_t)rg[3], (uint32_t)rg[4], array ? 1 : nz}};
    if (b->scalable && (b->sx != 1 || b->sy != 1) && !array && nz == 1 && b->samples == 1 && b->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
        fi->bw == 1 && fi->bh == 1 && buf2tex_scaled(cb, b, s, (uint32_t)level, rg))
        return;  // (a scalable texture at a scale other than 1: the region blitted to its scaled place)
    rec_CmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
}

void copy_texture_to_buffer(const TexRefRec *src, uint64_t dst) {
    NvnTexture *t = (NvnTexture *)(uintptr_t)src->tex;
    if (!t || !dst || dst < HEAP_BASE) return;
    t = alias_read(t);
    ctd_why = 2;
    ctd_flush_tex(t);
    if (t->backend) sten_restore(t->backend);
    tc_read_tex(t, "a copy to a buffer reads it");
    vk_end_pass();
    const FormatInfo *fi;
    int32_t rg[6];
    int level;
    uint64_t row, img;
    copy_region_dims(t, src, &fi, rg, &level, &row, &img);
    if (!fi || !fi->bpb || fi->bpb == 3 || row % fi->bpb) return;
    TexBackend *b = vk_tex(t, false);
    if (b->dec.kind) {
        // Held decoded (texdec.h): the guest expects its blocks. While the texture's contents are still the guest
        // memory it was uploaded from, the blocks come from there (vk_tex_guest_blocks: bit-exact, no re-encode),
        // after the same flush as a GPU readback, so the destination keeps its order against GPU work before it.
        // A texture a GPU copy wrote since (GPU-owned) or one without guest storage has no blocks anywhere: skipped,
        // the buffer left as it was (nothing re-encodes)
        if (!b->gpu_owned && t->addr && gfxhost__in_guest(t->addr)) {
            wait_why = "texture -> buffer readback (decoded: guest blocks)";
            renderer_flush();
            if (vk_tex_guest_blocks(t, level, rg, row, img, (uint8_t *)(uintptr_t)dst)) {
                vk_dec_counts.readback_guest++;
                static int nlog;
                if (nlog++ < 3) LOG("[vk] copy of a decoded %s texture %ux%u to a buffer: the guest's blocks (level %d)\n",
                                    texdec_name(&b->dec), t->width, t->height, level);
                return;
            }
        }
        vk_dec_counts.readback_skip++;
        static int nlog;
        if (nlog++ < 5) LOG("[vk] copy of a decoded %s texture %ux%u to a buffer skipped (%s; no re-encode)\n", texdec_name(&b->dec),
                            t->width, t->height, b->gpu_owned ? "a GPU copy wrote it" : !t->addr || !gfxhost__in_guest(t->addr)
                            ? "no guest storage" : "a region off its blocks");
        return;
    }
    float tsx, tsy;
    renderer_texture_scale(t, &tsx, &tsy);
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D4A);
    sub_host_writes = true;   // (NXGLUE_DEBUG_FEATURE=compute_barrier: the copy writes the guest heap)
    VkImage srcimg = b->image;
    VmaAllocation small_mem = NULL;
    if ((tsx != 1 || tsy != 1) && level == 0 && !renderer_format_is_depth(t->format)) {
        // the CPU expects guest-sized texels: filter the scaled allocation down first
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = b->format,
                                .extent = {t->width, t->height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &srcimg, &small_mem, NULL));
        if (small_mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, small_mem, &mi_); gfxhost__memtrace_note("image exec.c:7361", mi_.size, -2); }
        vk_image_init_layout(cb, srcimg, VK_IMAGE_ASPECT_COLOR_BIT);
        VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)lroundf(t->width * tsx), (int32_t)lroundf(t->height * tsy), 1}},  // (the contents)
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)t->width, (int32_t)t->height, 1}}};
        rec_CmdBlitImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, srcimg, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
        BAR_FULL(cb, B_D4A);
    }
    bool array = b->layers > 1 && b->depth == 1;
    uint32_t nz = (uint32_t)rg[5];
    uint64_t total = img * nz;
    VkSpan out = vk_readback(total);
    VkBufferImageCopy c = {.bufferOffset = out.off, .bufferRowLength = (uint32_t)(row / fi->bpb) * fi->bw,
                           .bufferImageHeight = (uint32_t)(img / row) * fi->bh,
                           .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect,
                                                (uint32_t)level, array ? (uint32_t)rg[2] : 0, array ? nz : 1},
                           .imageOffset = {rg[0], rg[1], array ? 0 : rg[2]},
                           .imageExtent = {(uint32_t)rg[3], (uint32_t)rg[4], array ? 1 : nz}};
    rec_CmdCopyImageToBuffer(cb, srcimg, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    wait_why = "texture -> buffer readback";
    renderer_flush();  // the CPU may read the result right after the fence
    vk_readback_sync(total);
    memcpy((void *)(uintptr_t)dst, out.ptr, total);
    vk_chg_mark(dst, total);
    if (small_mem) vmaDestroyImage(g_vk.vma, srcimg, small_mem);
}

// Scaled depth copies (the game's depth pyramid) are blits, but a depth format needn't support being a blit destination:
// Intel's drivers don't for D32_SFLOAT_S8_UINT (validation on a UHD 770; a suspect in the UHD 630's crash after a
// depth pass, issues #8, #46). There the depth goes the long way round with transfers only: to a buffer, into an
// unsigned-integer colour image with the same bits per texel, blitted (nearest: bits kept) into a second one at the
// new size, back to the buffer, and into the depth image. The regions are copy_texture's, already cut to the
// contents' extent (Dynamic resolution's sub-rect, issue #191's content_extent) and kept inside their levels.
// The scratch buffer and images are sized by the source and destination *levels* (not the regions, which follow the
// render scale), so a changing scale doesn't regrow them; outgrown ones are destroyed once the submissions that may
// use them are done. All of it (and depth_blit_ok's table) belongs to the translating thread: the render thread, or
// the game's GPU thread with NXGLUE_DEBUG_FEATURE=render_thread=0 - copy_texture runs nowhere else.
static bool depth_blit_ok(VkFormat f) {
    static VkFormat known[8];
    static bool ok[8];
    static int n;
    for (int i = 0; i < n; i++) if (known[i] == f) return ok[i];
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &fp);
    bool r = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
    if (n < 8) { known[n] = f; ok[n++] = r; }
    if (!r) LOG("[vk] depth format %d can't be blitted here: scaled depth copies go through a colour image\n", f);
    return r;
}


static bool scratch_image(ScratchImage *si, uint32_t w, uint32_t h, VkFormat fmt) {
    if (si->img && si->w >= w && si->h >= h) return true;
    if (si->w > w) w = si->w;
    if (si->h > h) h = si->h;
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkImage img;
    VmaAllocation mem;
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &img, &mem, NULL) != VK_SUCCESS) return false;
    if (mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, mem, &mi_); gfxhost__memtrace_note("image exec.c:7421", mi_.size, -2); }
    if (si->img) vk_defer_image(si->img, si->mem);  // (no views: never sampled or rendered to)
    vk_image_init_layout(vk_upload_cmd(), img, VK_IMAGE_ASPECT_COLOR_BIT);
    *si = (ScratchImage){img, mem, w, h};
    return true;
}

static void depth_blit_via_color(VkCommandBuffer cb, TexBackend *s, TexBackend *d, uint32_t slv, uint32_t sly, int sx, int sy,
                                 int sw, int sh, uint32_t dlv, uint32_t dly, int dx, int dy, int dw, int dh) {
    if (s->samples != 1 || d->samples != 1) return;  // (buffer copies and blits are single-sample only, as before)
    // bits per texel of the depth aspect in a buffer: 4 (D32 / X8_D24 variants) or 2 (D16)
    uint32_t bpp = s->format == VK_FORMAT_D16_UNORM || s->format == VK_FORMAT_D16_UNORM_S8_UINT ? 2 : 4;
    VkFormat cf = bpp == 2 ? VK_FORMAT_R16_UINT : VK_FORMAT_R32_UINT;
    static VkBuffer buf;
    static VmaAllocation buf_mem;
    static VkDeviceSize buf_size;
    static struct { VkBuffer buf; VmaAllocation mem; uint64_t seq; } old[8];  // outgrown buffers, until their work is done
    static ScratchImage a[2], b[2];  // per colour format (R16 / R32)
    VkDone vd = vk_done_begin();
    for (int i = 0; i < 8; i++)
        if (old[i].buf && vk_done(&vd, old[i].seq)) { vmaDestroyBuffer(g_vk.vma, old[i].buf, old[i].mem); old[i].buf = VK_NULL_HANDLE; }
    uint32_t slw = level_extent(s->width, slv), slh = level_extent(s->height, slv);
    uint32_t dlw = level_extent(d->width, dlv), dlh = level_extent(d->height, dlv);
    VkDeviceSize need = (VkDeviceSize)(slw * slh > dlw * dlh ? slw * slh : dlw * dlh) * bpp;
    if (need > buf_size) {
        if (need < buf_size * 2) need = buf_size * 2;
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = need,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkBuffer nb;
        VmaAllocation nm;
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &nb, &nm, NULL) != VK_SUCCESS) return;
        if (buf) {
            int i = 0;
            while (i < 8 && old[i].buf) i++;
            if (i < 8) old[i].buf = buf, old[i].mem = buf_mem, old[i].seq = vk_pending_seq();
            // (else kept, never freed: 8 outgrown in flight at once, with each at least twice the last - not seen)
        }
        buf = nb; buf_mem = nm; buf_size = need;
    }
    int k = bpp == 2 ? 0 : 1;
    if (!scratch_image(&a[k], slw, slh, cf) || !scratch_image(&b[k], dlw, dlh, cf)) return;
    VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, slv, sly, 1}, .imageOffset = {sx, sy, 0},
                           .imageExtent = {(uint32_t)sw, (uint32_t)sh, 1}};
    rec_CmdCopyImageToBuffer(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &c);
    BAR_FULL(cb, B_D4A);
    c.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.imageOffset = (VkOffset3D){0, 0, 0};
    rec_CmdCopyBufferToImage(cb, buf, a[k].img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    BAR_FULL(cb, B_D4A);
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {sw, sh, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {dw, dh, 1}}};
    rec_CmdBlitImage(cb, a[k].img, VK_IMAGE_LAYOUT_GENERAL, b[k].img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_NEAREST);
    BAR_FULL(cb, B_D4A);
    c.imageExtent = (VkExtent3D){(uint32_t)dw, (uint32_t)dh, 1};
    rec_CmdCopyImageToBuffer(cb, b[k].img, VK_IMAGE_LAYOUT_GENERAL, buf, 1, &c);
    BAR_FULL(cb, B_D4A);
    c.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_DEPTH_BIT, dlv, dly, 1};
    c.imageOffset = (VkOffset3D){dx, dy, 0};
    rec_CmdCopyBufferToImage(cb, buf, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
}

bool depth_upsample_draw(VkCommandBuffer cb, TexBackend *s, TexBackend *d, uint32_t slv, uint32_t sly, int sx, int sy,
                                int sw, int sh, uint32_t dlv, uint32_t dly, int dx, int dy, int dw, int dh);
// ---- copy_mirror (tests/core/test_vulkan_copy_sync.py)
// NVN copy flag 8 mirrors a colour copy vertically (LASRecomp #643: the game grabs the world upside down for a blurred
// background and its shaders read it so). Colour, single-sample only; depth / stencil copies ignore it.
static bool copy_mirror_y(uint64_t flags, bool depth_stencil, uint32_t ssamples, uint32_t dsamples) {
    return (flags & 8) && !depth_stencil && ssamples <= 1 && dsamples <= 1;
}
// the source rows of the blit: a mirrored copy reads them bottom to top (a negative extent)
static void copy_blit_rows(bool mirror, int sy0, int sh, int32_t *y0, int32_t *y1) {
    *y0 = mirror ? sy0 + sh : sy0;
    *y1 = mirror ? sy0 : sy0 + sh;
}
// ---- end copy_mirror
void copy_texture(const TexRefRec *src, const TexRefRec *dst, uint64_t flags) {
    snap_reason = "tex2tex"; snapshots_invalidate(NULL);
    NvnTexture *st_ = (NvnTexture *)(uintptr_t)src->tex, *dt = (NvnTexture *)(uintptr_t)dst->tex;
    if (!st_ || !dt) return;
    ctd_why = 2;
    ctd_flush_tex(st_);
    ctd_flush_tex(dt);
    vk_end_pass();
    if (dl_on == 2) renderer_flush();  // (NXGLUE_DEBUG_TRACE=devlost_trace=2: each copy its own submission, waited on)
    gp_mark(vk_cmd(), "copy texture %ux%u -> %ux%u", st_->width, st_->height, dt->width, dt->height);
    dl_note("copy texture %ux%u f%#x -> %ux%u f%#x (%p -> %p)", st_->width, st_->height, st_->format, dt->width, dt->height,
            dt->format, (void *)st_, (void *)dt);
    bool dst_was_owned = dt->backend && ((TexBackend *)dt->backend)->gpu_owned;
    TexBackend *s = vk_tex(st_, false), *d = vk_tex(dt, true);
    // ("decoded" is part of the format: decoded BC7 and a plain RGBA8 texture have the same VkFormat, but one side's
    // texels stand for blocks - no copy between them, as a native BC7 <-> RGBA8 copy has none; nor between decoded
    // textures whose decoded texels differ in size.) Skipped before anything marks the destination written: it keeps
    // its contents (a never-written one is still uploaded from guest memory at its next use)
    if ((s->dec.kind || d->dec.kind) &&
        (!s->dec.kind != !d->dec.kind || (s->format != d->format && !texdec_copy_compatible(&s->dec, &d->dec)))) {
        d->gpu_owned = dst_was_owned;
        vk_dec_counts.copy_skip++;
        static int nlog;
        if (nlog++ < 5) LOG("[vk] copy %s nvn %#x -> %s nvn %#x skipped: a decoded block texture's texels don't match\n",
                            texdec_name(&s->dec), st_->format, texdec_name(&d->dec), dt->format);
        return;
    }
    tc_read_tex(st_, "a copy reads it");
    renderer_mark_gpu_owned(dt);
    if (__builtin_expect(split_on(), 0)) split_copy(st_, dt);   // (NXGLUE_DEBUG_LOG=split_log, exec_split.c)
    if (renderer_texture_presented(dt) && st_->width == dt->width && st_->height == dt->height) renderer_texture_mark_presented(st_);
    renderer_texture_first_write(dt);
    renderer_texture_level_fresh(dt);
    const int32_t *sr = src->region, *dr = dst->region;
    float ssx, ssy, dsx, dsy;
    renderer_texture_scale(st_, &ssx, &ssy);
    renderer_texture_scale(dt, &dsx, &dsy);
    int sx0 = (int)lroundf(sr[0] * ssx), sy0 = (int)lroundf(sr[1] * ssy);
    int dx0 = (int)lroundf(dr[0] * dsx), dy0 = (int)lroundf(dr[1] * dsy);
    int sw = sr[3] ? (int)lroundf(sr[3] * ssx) : (int)lroundf(st_->width * ssx), sh = sr[4] ? (int)lroundf(sr[4] * ssy) : (int)lroundf(st_->height * ssy);
    int dw = dr[3] ? (int)lroundf(dr[3] * dsx) : (int)lroundf(dt->width * dsx), dh = dr[4] ? (int)lroundf(dr[4] * dsy) : (int)lroundf(dt->height * dsy);
    uint32_t slv = src->has_view && (src->view.setmask & 1) ? src->view.base_level : 0;
    uint32_t dlv = dst->has_view && (dst->view.setmask & 1) ? dst->view.base_level : 0;
    uint32_t sly = src->has_view && (src->view.setmask & 2) ? src->view.min_layer : 0;
    uint32_t dly = dst->has_view && (dst->view.setmask & 2) ? dst->view.min_layer : 0;
    if (slv >= s->levels || dlv >= d->levels || sly >= s->layers || dly >= d->layers) return;
    {   // whole-image regions are the contents' extent in the level, and every region stays inside its level: scaled
        // allocations (internal resolution below 1x) round guest regions past the edge, and out-of-bounds copies /
        // blits are undefined in Vulkan (garbage that changed every frame on NVIDIA: flicker in the depth pyramid's
        // users). Dynamic resolution draws into the top-left part of the allocation: the rest holds older frames, and
        // a whole-image copy of it into a texture of another scale (the save slot's screenshot, 192x108) took those
        // along (the frame small in a corner, stale frames around it)
        int slw = (int)level_extent(s->width, slv), slh = (int)level_extent(s->height, slv);
        int dlw = (int)level_extent(d->width, dlv), dlh = (int)level_extent(d->height, dlv);
        int scw = content_extent(slw, s->scalable, s->sx, s->ax), sch = content_extent(slh, s->scalable, s->sy, s->ay);
        int dcw = content_extent(dlw, d->scalable, d->sx, d->ax), dch = content_extent(dlh, d->scalable, d->sy, d->ay);
        bool same_part = slw == dlw && slh == dlh && scw == dcw && sch == dch;  // (contents in the same part of equal images)
        if (!sr[3]) sw = scw - sx0;
        if (!sr[4]) sh = sch - sy0;
        if (!dr[3]) dw = dcw - dx0;
        if (!dr[4]) dh = dch - dy0;
        if (same_part && sx0 == 0 && sy0 == 0 && dx0 == 0 && dy0 == 0 && sw == scw && sh == sch && dw == dcw && dh == dch)
            sw = dw = slw, sh = dh = slh;  // (the same part of images of one size: the whole image, which may alias)
        if (sx0 + sw > slw) sw = slw - sx0;
        if (sy0 + sh > slh) sh = slh - sy0;
        if (dx0 + dw > dlw) dw = dlw - dx0;
        if (dy0 + dh > dlh) dh = dlh - dy0;
        if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
        // (aspect crop / zoom, research/aspect-narrow-design-20261202.md §4.2) a copy of a target that is not the scene
        // (a UI layer of another size: same-size copies are the final chain's, their source draws are squeezed) into
        // the presented image goes into the UI box, as the UI draws do (exec_draw.c)
        const TexBackend *asq = __builtin_expect(g_asp_live.on, 0) && (renderer_texture_presented(dt) || split_chain_member(dt)) &&
                                (st_->width != dt->width || st_->height != dt->height) && !split_scene_class(st_) &&
                                !(d->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) ? aspect_latch(dt) : NULL;
        if (asq) {
            float k = asq->asp_k, bx = asq->asp_cx * dcw - dcw * k * 0.5f, by = asq->asp_cy * dch - dch * k * 0.5f;
            dx0 = (int)lroundf(bx + dx0 * k), dy0 = (int)lroundf(by + dy0 * k);
            dw = (int)lroundf(dw * k), dh = (int)lroundf(dh * k);
            if (dx0 < 0 || dy0 < 0 || dx0 + dw > dlw || dy0 + dh > dlh || dw <= 0 || dh <= 0) return;
        }
    }
    if (g_debug_frame || exec_ct_on())
        LOG("[copytex] %p %ux%u f%#x lv%u (%d,%d %dx%d) [%ux%u] -> %p %ux%u f%#x lv%u (%d,%d %dx%d) [%ux%u] phys (%d,%d %dx%d) -> (%d,%d %dx%d) flags %llx\n",
            (void *)st_, st_->width, st_->height, st_->format, slv, sr[0], sr[1], sr[3], sr[4], s->width, s->height, (void *)dt, dt->width,
            dt->height, dt->format, dlv, dr[0], dr[1], dr[3], dr[4], d->width, d->height, sx0, sy0, sw, sh, dx0, dy0, dw, dh,
            (unsigned long long)flags);
    // flag 8 (copy_mirror_y): never an alias or a plain copy, always a blit with the source rows flipped
    bool mirror_y = copy_mirror_y(flags, (s->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0, s->samples, d->samples);
    if (mirror_y) {
        static int nlog;
        if (nlog++ < 5) LOG("[vk] copy flag 8: vertical mirror %ux%u -> %ux%u\n", sw, sh, dw, dh);
    }
    if (!mirror_y && exec_copy_opt() && sx0 == 0 && sy0 == 0 && dx0 == 0 && dy0 == 0 && sw == (int)s->width && sh == (int)s->height && dw == (int)d->width &&
        dh == (int)d->height && slv == 0 && dlv == 0 && sly == 0 && dly == 0 && alias_make(st_, dt, s, d)) {
        if (exec_ct_on()) LOG("[ct] alias made %p -> %p\n", (void *)st_, (void *)dt);
        return;
    }
    sten_restore(s);
    sten_mark(dt);
    alias_before_write(dt, 0, "copy dst");
    if (naliases) s = alias_read(st_)->backend;
    vk_texdec_settle(s);  // (NXGLUE_DEBUG_TUNE=texdec_async: queued decodes land before the copy reads or writes either image)
    vk_texdec_settle(d);
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D4A);
    VkImageAspectFlags sa = s->aspect, da = d->aspect;
    if (s->samples > 1 && d->samples == 1 && sw == dw && sh == dh && s->format == d->format && !(sa & VK_IMAGE_ASPECT_DEPTH_BIT)) {
        VkImageResolve rv = {.srcSubresource = {sa, slv, sly, 1}, .srcOffset = {sx0, sy0, 0}, .dstSubresource = {da, dlv, dly, 1},
                             .dstOffset = {dx0, dy0, 0}, .extent = {(uint32_t)sw, (uint32_t)sh, 1}};
        rec_CmdResolveImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rv);
        return;
    }
    if (s->samples != d->samples) return;
    if ((s->dec.kind || d->dec.kind) && s->format != d->format) {  // (both decoded, equal texel size: above, the rest)
        // decoded block textures (texdec.h): a texel copy between two of them whose decoded texels have the same size
        // (BC1 -> BC1 sRGB, BC7 -> BC3); blocks reinterpreted as other texels (BC <-> RG32UI) have no texel form here
        if (s->dec.kind && d->dec.kind && texdec_copy_compatible(&s->dec, &d->dec) && sw == dw && sh == dh) {
            VkImageCopy c = {.srcSubresource = {sa, slv, sly, 1}, .srcOffset = {sx0, sy0, 0}, .dstSubresource = {da, dlv, dly, 1},
                             .dstOffset = {dx0, dy0, 0}, .extent = {(uint32_t)sw, (uint32_t)sh, 1}};
            rec_CmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
            return;
        }
        vk_dec_counts.copy_skip++;
        static int nlog;
        if (nlog++ < 5) LOG("[vk] copy %s nvn %#x -> %s nvn %#x skipped: a decoded block texture's texels don't match\n",
                            texdec_name(&s->dec), st_->format, texdec_name(&d->dec), dt->format);
        return;
    }
    if (!mirror_y && sw == dw && sh == dh && s->format == d->format) {
        VkImageCopy c = {.srcSubresource = {sa, slv, sly, 1}, .srcOffset = {sx0, sy0, 0}, .dstSubresource = {da, dlv, dly, 1},
                         .dstOffset = {dx0, dy0, 0}, .extent = {(uint32_t)sw, (uint32_t)sh, 1}};
        rec_CmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        return;
    }
    // scaled / converting copy: the game builds its depth pyramid this way (nearest), colour copies filter if asked
    bool depth = (sa | da) & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    if (depth && s->format != d->format) return;
    static int via_color = -1;  // NXGLUE_DEBUG_TEST=depth_blit_via_color=1: always (tests on GPUs that can blit depth)
    if (via_color < 0) via_color = gfxhost__getenv("NXGLUE_DEBUG_TEST:depth_blit_via_color") ? atoi(gfxhost__getenv("NXGLUE_DEBUG_TEST:depth_blit_via_color")) : 0;
    // a depth copy that upsamples, or rescales by an uneven ratio between images of different scales (the AO depth at the
    // Deck's 0.667x: 640x400 -> 480x270, issue #413), interpolates (as metal.m / renderer.m do: issue #356); nearest
    // skipped rows unevenly there. NXGLUE_DEBUG_FEATURE=depth_up_nearest=1: as before
    static int up_nearest = -1;
    if (up_nearest < 0) up_nearest = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:depth_up_nearest") != NULL;
    bool uneven = dw > sw || dh > sh || ((ssx != dsx || ssy != dsy) && (sw % dw || sh % dh));
    if (depth && !up_nearest && (sa & da & VK_IMAGE_ASPECT_DEPTH_BIT) && uneven &&
        depth_upsample_draw(cb, s, d, slv, sly, sx0, sy0, sw, sh, dlv, dly, dx0, dy0, dw, dh))
        return;
    if (depth && (sa & da & VK_IMAGE_ASPECT_DEPTH_BIT) && (via_color || !depth_blit_ok(d->format) || !depth_blit_ok(s->format))) {
        dl_note("  depth blit via colour %p lv%u (%d,%d %dx%d) -> %p lv%u (%d,%d %dx%d)", (void *)s->image, slv, sx0, sy0, sw, sh,
                (void *)d->image, dlv, dx0, dy0, dw, dh);
        depth_blit_via_color(cb, s, d, slv, sly, sx0, sy0, sw, sh, dlv, dly, dx0, dy0, dw, dh);
        return;
    }
    int32_t bsy0, bsy1;
    copy_blit_rows(mirror_y, sy0, sh, &bsy0, &bsy1);
    VkImageBlit bl = {.srcSubresource = {depth ? (sa & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : sa) : sa, slv, sly, 1},
                      .srcOffsets = {{sx0, bsy0, 0}, {sx0 + sw, bsy1, 1}},
                      .dstSubresource = {depth ? (da & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : da) : da, dlv, dly, 1},
                      .dstOffsets = {{dx0, dy0, 0}, {dx0 + dw, dy0 + dh, 1}}};
    bool linear = (flags & 1) && !depth && !rt_kind(st_->format);
    dl_note("  blit %p lv%u/%u %ux%u (%d,%d %dx%d) -> %p lv%u/%u %ux%u (%d,%d %dx%d) %s", (void *)s->image, slv, s->levels, s->width,
            s->height, sx0, sy0, sw, sh, (void *)d->image, dlv, d->levels, d->width, d->height, dx0, dy0, dw, dh, linear ? "linear" : "nearest");
    rec_CmdBlitImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}

// (draw_, NXGLUE_DEBUG_TEST=pass_skip_file copy) the draw's input into its colour target 0, over its viewport: its first colour
// (not depth) fragment texture of the target's size, else its first colour one
void pass_skip_copy(Prog *pr) {
    NvnTexture *dst = st.rt.ncolor ? st.rt.color[0] : NULL, *src = NULL;
    NvnTexEntry *e = NULL;
    for (int pass = 0; dst && pass < 2 && !src; pass++)   // (a colour texture of the target's size first, else the first colour one)
        for (int i = 0; i < pr->fi->ntex && i < 64 && !src; i++) {
            NvnTexEntry *c = shader_texture_entry(1, &pr->fi->tex[i]);
            NvnTexture *t = c ? c->tex : NULL;
            if (!t || t == dst || renderer_format_is_depth(t->format)) continue;
            if (pass == 0 && (t->width != dst->width || t->height != dst->height)) continue;
            src = t, e = c;
        }
    if (!src || !dst) { ps_count(&ps_copy_dropped); return; }
    TexRefRec s = {.tex = (uint64_t)(uintptr_t)src, .has_view = e->has_view}, d = {.tex = (uint64_t)(uintptr_t)dst};
    if (e->has_view) s.view = e->view;
    if (st.rt.has_cview[0]) d.view = st.rt.cview[0], d.has_view = 1;
    float vx = st.viewport[0][0], vy = st.viewport[0][1], vw = st.viewport[0][2], vh = st.viewport[0][3];
    if (vx > 0 || vy > 0 || (vw > 0 && vw < dst->width) || (vh > 0 && vh < dst->height)) {   // (a part: that part)
        d.region[0] = (int32_t)fmaxf(vx, 0), d.region[1] = (int32_t)fmaxf(vy, 0);
        d.region[3] = (int32_t)fminf(vw, (float)dst->width - d.region[0]), d.region[4] = (int32_t)fminf(vh, (float)dst->height - d.region[1]);
        if (d.region[3] <= 0 || d.region[4] <= 0) { ps_count(&ps_copy_dropped); return; }
    }
    copy_texture(&s, &d, 1);   // (flag 1: a linear blit where it scales)
    st.rt_dirty = true;
    ps_count(&ps_copies);
}


// (draw_, GFXHOST_PASS_RULES action "up"; scene / UI split S3, research/scene-ui-split-20261129.md) the in-frame upscale
// at a matched pass: the draw is not made; its input (its first colour fragment texture: the scene's image after the
// game's tonemap) reaches its colour target 0 (a UI image at the window's size, GFXHOST_UI_TARGETS) in one step through
// vk_inframe_up: the temporal upscaler when it is on (no AA of ours: it anti-aliases), else AA at the input's size then
// FSR 1 or GSR 1 (Upscaler row fsr1 / gsr1), else AA then a linear blit. The game's own pass (an AA pass that also resampled to its frame
// size) is replaced, so the scene is resampled once, scene size -> window size. Falls back to the copy action.
// aa false (action "up:noaa"): no AA of ours (the game's pass was a plain resample of an image it anti-aliased itself, or
// of one it never anti-aliases): FSR 1 alone, else the blit.
void pass_skip_up(Prog *pr, bool aa) {
    NvnTexture *dst = st.rt.ncolor ? st.rt.color[0] : NULL, *src = NULL;
    for (int i = 0; dst && i < pr->fi->ntex && i < 64 && !src; i++) {   // (the first colour one: the game's image, before its luma)
        NvnTexEntry *c = shader_texture_entry(1, &pr->fi->tex[i]);
        NvnTexture *t = c ? c->tex : NULL;
        if (t && t != dst && !renderer_format_is_depth(t->format)) src = t;
    }
    if (!src || !dst) { ps_count(&ps_copy_dropped); return; }
    ctd_flush_tex(src);
    ctd_flush_tex(dst);
    vk_end_pass();
    TexBackend *s = vk_tex(src, false), *d = vk_tex(dst, true);
    if (!s || !d || !s->image || !d->image || s->dec.kind || d->dec.kind || (s->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) { pass_skip_copy(pr); return; }
    tc_read_tex(src, "an in-frame upscale reads it");
    renderer_mark_gpu_owned(dst);
    if (__builtin_expect(split_on(), 0)) split_copy(src, dst);
    renderer_texture_first_write(dst);
    renderer_texture_level_fresh(dst);
    // (and its once-per-frame clear, taken now: dst is a scaled target (the UI group), and the HUD pass that follows
    // would otherwise be its first pass this frame and clear what the upscale wrote; below 1x that left a black frame)
    renderer_texture_frame_fresh(dst);
    // The part of src the game drew, which its pass samples: the draw's own view of it (renderer_texture_fraction, as
    // the bindings: Dynamic resolution's top-left part, and a smaller view's part of a larger image), not the whole
    // image (split-t1-fix2 12-01: Grezzo frames sample a game-size view of a larger image; the whole was upscaled).
    float fx, fy;
    renderer_texture_fraction(src, &fx, &fy);
    uint32_t sw = (uint32_t)lroundf(s->width * fx), sh = (uint32_t)lroundf(s->height * fy);
    if (sw > s->width) sw = s->width;
    if (sh > s->height) sh = s->height;
    uint32_t dw = (uint32_t)content_extent((int)d->width, d->scalable, d->sx, d->ax), dh = (uint32_t)content_extent((int)d->height, d->scalable, d->sy, d->ay);
    if (!sw || !sh || !dw || !dh || !vk_inframe_up(vk_cmd(), s, sw, sh, d, dw, dh, aa)) { pass_skip_copy(pr); return; }
    st.rt_dirty = true;
    ps_count(&ps_ups);
}

// (draw_, GFXHOST_PASS_RULES action "upin"; scene / UI split L3) the input upscale at a matched composite draw: the draw
// is made, but first its scene input (of its colour fragment textures, the largest one whose contents are smaller than
// the target's on either axis: the scene image a composite mixes with bloom, a grade or a LUT) is upscaled to the
// target's contents size through vk_inframe_upin, in the input's own format (an HDR image stays HDR: no clamp, no
// RGBA8 step), and texture_info binds that image in its place for this draw. The game's shader then samples a scene at
// the target's size: its bilinear resample becomes our one upscale, and its grade stays its own. No input smaller than
// the target, a block-compressed or sRGB input, or no target: the draw is made as is (g_upin.tex stays NULL).
UpinBind g_upin;
// the input upscale's size rules (owner 12-03 m312, EQRES A/B): an input within UPIN_NEAR_PCT % of the target on both
// axes is at its size (no pass of ours: the draw samples it as without the rule); one under UPIN_MIN_PCT % on either axis
// is bloom, a glow or a LUT image the game's composite blurs up with its own tap; a draw with an input at the target's
// size upscales nothing (the scene is native, its smaller inputs are bloom / LUT). Our AA before the upscale follows the
// Anti-aliasing row (owner 12-07: off = none; the pass rule's noaa also stays none).
#define UPIN_NEAR_PCT 2u
#define UPIN_NEAR_STR "2"
#define UPIN_MIN_PCT 30u
#define UPIN_MIN_STR "30"
void pass_upin(Prog *pr, bool noaa) {
    NvnTexture *dst = st.rt.ncolor ? st.rt.color[0] : NULL, *src = NULL;
    TexBackend *d = dst ? vk_tex(dst, true) : NULL;
    if (!d || !d->image) {
        if (g_debug_frame) LOG("[split-upin] no colour target 0 image\n");
        return;
    }
    uint32_t dw = (uint32_t)content_extent((int)d->width, d->scalable, d->sx, d->ax), dh = (uint32_t)content_extent((int)d->height, d->scalable, d->sy, d->ay);
    uint32_t sw = 0, sh = 0;
    TexBackend *s = NULL;
    bool full = false;   // (an input at the target's size: the scene is native, no input upscale this draw)
    static int nlog;   // (the first 4 matched draws' input slots, and every one in a debug frame: why a draw is made as is)
    for (int i = 0; i < pr->fi->ntex && i < 64; i++) {
        const ShaderTexture *stx = &pr->fi->tex[i];
        const char *why = NULL;
        NvnTexture *t = NULL;
        TexBackend *b = NULL;
        uint32_t w = 0, h = 0;
        if (stx->pool || stx->is_image || stx->shadow || stx->stencil || stx->type != TEXTYPE_2D) why = "slot kind (pool, image, shadow, stencil or not 2D)";
        else {
            NvnTexEntry *c = shader_texture_entry(1, &pr->fi->tex[i]);
            t = c ? c->tex : NULL;
            if (!t || t == dst || renderer_format_is_depth(t->format)) why = !t ? "no texture" : t == dst ? "the target itself" : "depth";
            else if (!(b = vk_tex(t, false)) || !b->image || b->dec.kind || b->samples > 1 || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT))
                why = "no image, decoded, multisampled or not colour";
            else {
                // (the texture's own contents: a smaller view of a larger image - a game's 384x216 bloom on its 1536x864 scene's
                // image - covers only its part; the image's contents would tie it with the scene and upscale the wrong input)
                float fx, fy;
                renderer_texture_fraction(t, &fx, &fy);
                w = (uint32_t)lroundf((float)b->width * fx), h = (uint32_t)lroundf((float)b->height * fy);
                if (w > b->width) w = b->width;
                if (h > b->height) h = b->height;
                if (!w || !h || ((uint64_t)w * (100 + UPIN_NEAR_PCT) >= (uint64_t)dw * 100 && (uint64_t)h * (100 + UPIN_NEAR_PCT) >= (uint64_t)dh * 100))
                    why = "at the target's size (within " UPIN_NEAR_STR " %: no upscale)", full = true;
                else if ((uint64_t)w * 100 < (uint64_t)dw * UPIN_MIN_PCT || (uint64_t)h * 100 < (uint64_t)dh * UPIN_MIN_PCT)
                    why = "under " UPIN_MIN_STR " % of the target (bloom or a LUT: the game's own tap)";
            }
        }
        if (g_debug_frame || nlog < 4)
            LOG("[split-upin] slot %d type %d pool %d: %s %ux%u (contents %ux%u, image %ux%u) target %ux%u (contents %ux%u)%s%s\n", i, stx->type, stx->pool,
                t ? "texture" : "-", t ? t->width : 0, t ? t->height : 0, w, h, b ? b->width : 0, b ? b->height : 0, dst->width, dst->height, dw, dh,
                why ? ": skipped, " : ": candidate", why ? why : "");
        if (why) continue;
        if ((uint64_t)w * h > (uint64_t)sw * sh || ((uint64_t)w * h == (uint64_t)sw * sh && (uint64_t)t->width * t->height > (uint64_t)src->width * src->height))
            src = t, s = b, sw = w, sh = h;   // (the largest contents; a tie: the larger texture)
    }
    if (nlog < 4) nlog++;
    if (full && src) {   // (the smaller inputs of a draw whose scene is native are its bloom / LUT: the game's own tap)
        static int nfull;
        if (nfull < 4) nfull++, LOG("[split-upin] an input at the target's size %ux%u: the scene is native, the smaller %ux%u input is not upscaled\n", dw, dh, sw, sh);
        src = NULL;
    }
    if (!src) return;
    if (!noaa && gfxhost__option(GFXHOST_OPT_ANTIALIAS) != GFXHOST_AA_SMAA) noaa = true;   // (the Anti-aliasing row off: none of ours)
    ctd_flush_tex(src);
    vk_end_pass();
    tc_read_tex(src, "an input upscale reads it");
    GPM(vk_cmd(), "lib: upin (input upscale) %ux%u -> %ux%u", sw, sh, dw, dh);
    VkImageView v = vk_inframe_upin(vk_cmd(), s, sw, sh, dw, dh, noaa);
    if (!v) {
        static int nref;
        if (nref < 4) nref++, LOG("[split-upin] vk_inframe_upin refused %ux%u fmt %d -> %ux%u\n", sw, sh, s->format, dw, dh);
        return;
    }
    g_upin.tex = src, g_upin.view = v;
    g_upin.sc[0] = (float)dw / (float)src->width, g_upin.sc[1] = (float)dh / (float)src->height;
    st.rt_dirty = true;
    ps_count(&ps_upins);
}
