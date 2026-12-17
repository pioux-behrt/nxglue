// gfx-host Vulkan executor: present helpers (decoded video, post passes, the present draw, texture read-back).
// Split out of exec.c (research/optimization-study-20261125.md row S2); shared state in exec_int.h.
#include "exec_int.h"
#include <float.h>
#include "upscaler.h"
#include "../hud_sys.h"
#include "../temporal.h"
#include "ext_present.h"   // (HOST_ABI 48: an outside renderer's temporal inputs, gfxhost__ext_temporal)
#include "../stereo_pack.h"
#include "../menu.h"  // (the scale_filter row: gfxhost__sv_scale_filter)

// ================================================================== present helpers (device.c)
static VkPipelineLayout present_layout;
static VkDescriptorSetLayout present_set_layout;

// ---- decoded video into its texture (textures.c renderer_upload_nv12 / upload_pending, render thread): the NV12
// planes go into two images (R8, R8G8: reused while the size stays), and a fullscreen draw converts them into the
// texture through a UNORM view (the bytes as the RGBA upload wrote them: no sRGB encoding). Recorded into the upload
// command buffer, ahead of the frame that samples the texture.
static bool nv12_plane_ex(TexBackend *p, VkFormat f, uint32_t w, uint32_t h, VkCommandBuffer cb, VkImageUsageFlags usage) {
    if (p->image) vk_views_forget(p);  // (a new size: the old image is left to the driver's teardown - one per movie size)
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    *p = (TexBackend){0};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &p->image, &p->mem, NULL) != VK_SUCCESS) { p->image = VK_NULL_HANDLE; return false; }
    if (p->mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, p->mem, &mi_); gfxhost__memtrace_note("image exec.c:7608", mi_.size, -2); }
    vk_image_init_layout(cb, p->image, VK_IMAGE_ASPECT_COLOR_BIT);
    p->format = f; p->width = w; p->height = h; p->depth = 1; p->levels = p->layers = p->samples = 1;
    p->aspect = VK_IMAGE_ASPECT_COLOR_BIT; p->base_type = VK_IMAGE_VIEW_TYPE_2D; p->gpu_owned = true;
    return true;
}
static bool nv12_plane(TexBackend *p, VkFormat f, uint32_t w, uint32_t h, VkCommandBuffer cb) {
    return nv12_plane_ex(p, f, w, h, cb, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
}
// The part of a movie texture a w x h frame covers. A scalable texture (a 16:9 render target: a 1600x900 movie target
// at host scale 2 is a 3200x1800 image) holds its contents at its scale, so the frame is drawn scaled; drawn 1:1 it
// filled the top-left part and the game sampled the rest (render scale > 1: green around a quarter-size movie).
static void movie_extent(const TexBackend *b, uint32_t w, uint32_t h, uint32_t *rw, uint32_t *rh) {
    float fx = b->scalable ? b->sx : 1, fy = b->scalable ? b->sy : 1;
    long x = lroundf((float)w * fx), y = lroundf((float)h * fy);
    if (x < 1) x = 1;
    if (y < 1) y = 1;
    *rw = (uint32_t)x < b->width ? (uint32_t)x : b->width;
    *rh = (uint32_t)y < b->height ? (uint32_t)y : b->height;
}
// Decoded RGBA video into a scalable texture drawn at a scale other than 1 (textures.c upload_pending): the frame goes
// into a staging image of its own size and is blitted (linear) onto the texture's scaled extent. false: not handled
// (not scaled, or a format this does not blit), the caller copies 1:1 as before.
bool vk_upload_rgba_scaled(TexBackend *b, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    static TexBackend st;
    if (!b->scalable || (b->sx == 1 && b->sy == 1)) return false;
    VkFormat f = b->format;
    if (f != VK_FORMAT_R8G8B8A8_UNORM && f != VK_FORMAT_R8G8B8A8_SRGB && f != VK_FORMAT_B8G8R8A8_UNORM && f != VK_FORMAT_B8G8R8A8_SRGB) return false;
    uint32_t rw, rh;
    movie_extent(b, w, h, &rw, &rh);
    VkCommandBuffer cb = vk_upload_cmd();
    if (st.width != w || st.height != h || st.format != f || !st.image)
        if (!nv12_plane_ex(&st, f, w, h, cb, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    VkSpan s = vk_transient_copy(rgba, (uint64_t)stride * h, 16);
    VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = stride / 4,
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    BAR_FULLM(cb, B_D13, "lib: movie frame upload %ux%u", w, h);
    rec_CmdCopyBufferToImage(cb, s.buf, st.image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    BAR_FULL(cb, B_D13);
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)w, (int32_t)h, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)rw, (int32_t)rh, 1}}};
    vk_dl_note_upload((void *)b->image, rw, rh, 0);
    rec_CmdBlitImage(cb, st.image, VK_IMAGE_LAYOUT_GENERAL, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
    BAR_FULL(cb, B_D13);
    return true;
}

// A fullscreen-triangle pipeline (the nv12, present and post passes: vk_fs_pipeline) of built-in shaders vs / fs, one
// sample, one colour attachment (write mask cmask); ri: the attachment formats, ds: the depth / stencil state. The
// callers keep their own handling of a failure.
static VkResult fs_pipeline(const char *vsn, const char *fsn, VkPipelineLayout layout, const VkPipelineRenderingCreateInfo *ri,
                            const VkPipelineDepthStencilStateCreateInfo *ds, VkColorComponentFlags cmask, VkPipeline *out) {
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = cmask};
    VkFsPipe p = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vk_builtin_shader(vsn), .fs = vk_builtin_shader(fsn),
                  .layout = layout, .ri = ri, .ds = ds, .ncolor = 1, .cba = &cba};
    return vk_fs_pipeline(&p, out);
}

// The NV12 pass (RGBA8 / BGRA8 targets): its pipeline and layout, built at the first frame. NULL: it failed (logged).
static VkDescriptorSetLayout nv12_dsl;
static VkPipelineLayout nv12_layout;
static VkPipeline nv12_pipes[2];
static VkPipeline nv12_pipe(bool bgra, VkFormat raw) {
    if (!nv12_layout) {
        VkDescriptorSetLayoutBinding bd[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                              {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
        VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 2, .pBindings = bd);
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &nv12_dsl));
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48};  // (nv12.frag: the three rows)
        VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1, .pSetLayouts = &nv12_dsl,
                                            .pushConstantRangeCount = 1, .pPushConstantRanges = &pr);
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &nv12_layout));
        LOG("[movie] video frames converted to RGBA on the GPU\n");
    }
    if (!nv12_pipes[bgra]) {
        VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1,
                                            .pColorAttachmentFormats = &raw);
        VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
        if (fs_pipeline("nv12.vert", "nv12.frag", nv12_layout, &ri, &ds, 0xF, &nv12_pipes[bgra]) != VK_SUCCESS) {
            LOG("[movie] NV12 pipeline failed\n");
            nv12_pipes[bgra] = VK_NULL_HANDLE;
        }
    }
    return nv12_pipes[bgra];
}
// A movie frame's colour word (renderer_upload_nv12_cs): bits 0-7 the YUV matrix as an ITU-T H.273
// MatrixCoefficients value (1 BT.709, 4 FCC, 6 BT.601, 7 SMPTE 240M, 9 / 10 BT.2020; 0 or anything else BT.601), bit 8
// full range. Its conversion as three rows on (Y, Cb, Cr, 1) sampled as UNORM: limited range Y 16..235 and Cb / Cr
// 16..240, full range Y 0..255; Cb / Cr centred on 128. Word 0 = the limited range BT.601 the pass always did.
static void nv12_rows(uint32_t colour, float m[12]) {
    double kr = 0.299, kb = 0.114;
    switch (colour & 0xff) {
    case 1: kr = 0.2126, kb = 0.0722; break;
    case 4: kr = 0.30, kb = 0.11; break;
    case 7: kr = 0.212, kb = 0.087; break;
    case 9: case 10: kr = 0.2627, kb = 0.0593; break;
    default: break;
    }
    double kg = 1.0 - kr - kb;
    bool full = (colour & 0x100) != 0;
    double ys = full ? 1.0 : 255.0 / 219.0, yo = full ? 0.0 : -16.0 / 255.0 * ys;
    double cs = full ? 1.0 : 255.0 / 224.0, co = -128.0 / 255.0 * cs;
    double rv = 2.0 * (1.0 - kr), bu = 2.0 * (1.0 - kb), gu = -bu * kb / kg, gv = -rv * kr / kg;
    const double r[12] = {ys, 0, rv * cs, yo + rv * co, ys, gu * cs, gv * cs, yo + (gu + gv) * co, ys, bu * cs, 0, yo + bu * co};
    for (int i = 0; i < 12; i++) m[i] = (float)r[i];
}

static bool nv12_bgra(const TexBackend *b) { return b->format == VK_FORMAT_B8G8R8A8_UNORM || b->format == VK_FORMAT_B8G8R8A8_SRGB; }
// The draw: the planes' views (Y R8 w x h, UV R8G8 w/2 x h/2, both in GENERAL layout) into the texture's UNORM view vt.
// The same for both sources (the staging images of vk_convert_nv12, the imported DMA-BUFs of vk_convert_dmabuf).
static void nv12_draw(TexBackend *b, VkCommandBuffer cb, VkImageView vy, VkImageView vuv, VkImageView vt, uint32_t w, uint32_t h,
                      uint32_t colour) {
    bool bgra = nv12_bgra(b);
    VkDescriptorSet set = vk_alloc_set(nv12_dsl);
    VkDescriptorImageInfo ii[2] = {{vk_default_sampler(true), vy, VK_IMAGE_LAYOUT_GENERAL},
                                   {vk_default_sampler(true), vuv, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1]}};
    rec_UpdateDescriptorSets(2, wr);
    uint32_t rw, rh;
    movie_extent(b, w, h, &rw, &rh);  // (a scalable texture: the frame drawn at its scale)
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = vt,
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, {rw, rh}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca);
    rec_CmdBeginRendering(cb, &ri);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, nv12_pipes[bgra]);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, nv12_layout, 0, 1, &set, 0, NULL);
    static uint32_t logged = ~0u;
    if (colour != logged) LOG("[movie] video colour word 0x%03x\n", colour), logged = colour;
    float rows[12];
    nv12_rows(colour, rows);
    rec_CmdPushConstants(cb, nv12_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof rows, rows);
    VkViewport vp = {0, 0, (float)rw, (float)rh, 0, 1};
    VkRect2D sc = {{0, 0}, {rw, rh}};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    BAR_FULL(cb, B_D13);
}

void vk_convert_nv12(TexBackend *b, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                     uint32_t colour) {
    static TexBackend py, puv;
    VkCommandBuffer cb = vk_upload_cmd();
    bool bgra = nv12_bgra(b);
    VkFormat raw = bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    if (!nv12_pipe(bgra, raw)) return;
    if (py.width != w || py.height != h || !py.image)
        if (!nv12_plane(&py, VK_FORMAT_R8_UNORM, w, h, cb) || !nv12_plane(&puv, VK_FORMAT_R8G8_UNORM, w / 2, h / 2, cb)) return;
    VkComponentMapping ident = {0};  // (VK_COMPONENT_SWIZZLE_IDENTITY)
    VkImageView vy = vk_image_view(&py, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8_UNORM, 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageView vuv = vk_image_view(&puv, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8_UNORM, 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageView vt = vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, raw, 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!vy || !vuv || !vt) return;
    VkSpan s = vk_transient_copy(nv12, (uint64_t)uv_off + (uint64_t)stride * (h / 2), 16);
    VkBufferImageCopy c[2] = {
        {.bufferOffset = s.off, .bufferRowLength = stride, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
         .imageExtent = {w, h, 1}},
        {.bufferOffset = s.off + uv_off, .bufferRowLength = stride / 2, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
         .imageExtent = {w / 2, h / 2, 1}}};
    BAR_FULL(cb, B_D13);
    rec_CmdCopyBufferToImage(cb, s.buf, py.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c[0]);
    rec_CmdCopyBufferToImage(cb, s.buf, puv.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c[1]);
    BAR_FULL(cb, B_D13);
    nv12_draw(b, cb, vy, vuv, vt, w, h, colour);
}

// Decoded video as imported DMA-BUFs (textures.c vid_upload, movie zero-copy): img / view the Y (R8, w x h) and UV
// (R8G8, w/2 x h/2) planes, owned by queue family src_qf (VK_QUEUE_FAMILY_FOREIGN_EXT, or _EXTERNAL) in GENERAL
// layout. Acquired for the pass, drawn by the NV12 pass as vk_convert_nv12's staging images, released back to src_qf
// (the decoder may write the surface again once the submission is done). false: nothing recorded (no pipeline, no view).
bool vk_convert_dmabuf(TexBackend *b, const VkImage img[2], const VkImageView view[2], uint32_t w, uint32_t h, uint32_t src_qf) {
    bool bgra = nv12_bgra(b);
    VkFormat raw = bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    if (!nv12_pipe(bgra, raw)) return false;
    VkComponentMapping ident = {0};
    VkImageView vt = vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, raw, 0, 1, 0, 1, ident, VK_IMAGE_ASPECT_COLOR_BIT);
    if (!vt) return false;
    VkCommandBuffer cb = vk_upload_cmd();
    BAR_FULL(cb, B_D13);  // (as vk_convert_nv12: the texture's earlier uses before the draw writes it)
    VkImageMemoryBarrier2 ib[2];
    for (int i = 0; i < 2; i++)
        ib[i] = VKI(ImageMemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                                        .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                        .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .srcQueueFamilyIndex = src_qf, .dstQueueFamilyIndex = g_vk.qfam, .image = img[i],
                                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 2, .pImageMemoryBarriers = ib);
    stat_bar[B_D13]++; rec_CmdPipelineBarrier2(cb, &di);
    nv12_draw(b, cb, view[0], view[1], vt, w, h, 0);  // (the DMA-BUF path: limited range BT.601 until its frames carry a word)
    for (int i = 0; i < 2; i++) {
        ib[i].srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, ib[i].srcAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        ib[i].dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, ib[i].dstAccessMask = 0;
        ib[i].srcQueueFamilyIndex = g_vk.qfam, ib[i].dstQueueFamilyIndex = src_qf;
    }
    stat_bar[B_D13]++; rec_CmdPipelineBarrier2(cb, &di);
    return true;
}

// rcas: present_rcas.frag (FSR 1's sharpen folded into the present: post_process). filt (SCALE_FILTER_*, not with rcas):
// present_f<filt>.frag, the scale_filter row's kernel (the Dithering row does not act there: dither / db / grain are
// ignored with filt > 0). dither (NXGLUE_DITHER): 0 none, 8 or 10: the blue-noise dither at one step of an 8-bit /
// 10-bit window image (present_d8.frag ...; binding 1 the noise). db: the deband folded in (present_db...,
// NXGLUE_DITHER=deband); grain: the grain in place of the dither (_g8 / _g10, NXGLUE_DITHER=grain; only with dither 8 / 10)
static VkPipeline present_pipeline_ex(VkFormat fmt, bool rcas, int filt, int dither, bool db, bool grain) {
    if (filt > 0) dither = 0, db = grain = false;
    static struct { VkFormat f; bool r; int k, d; bool db, g; VkPipeline p; } cache[32];
    for (int i = 0; i < 32; i++)
        if (cache[i].p && cache[i].f == fmt && cache[i].r == rcas && cache[i].k == filt && cache[i].d == dither && cache[i].db == db &&
            cache[i].g == grain)
            return cache[i].p;
    if (!present_layout) {
        // (binding 1: the blue noise, written and read only by the dithered variants)
        VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
                                             {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
        VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 2, .pBindings = b);
        VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &present_set_layout));
        // (vertex: flip + crop, 32 bytes; fragment: the screen filter, 16 more)
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48};
        VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1,
                                         .pSetLayouts = &present_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &r);
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &present_layout));
    }
    VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt);
    VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
    VkPipeline p;
    // (shaders.c: present[_rcas][_db][_d8|_d10|_g8|_g10].frag; without db / grain the names and texts of before;
    // present_f<filt>.frag: the scale_filter kernels)
    char fs[40];
    if (filt > 0) snprintf(fs, sizeof fs, "present_f%d.frag", filt);
    else
        snprintf(fs, sizeof fs, "present%s%s%s.frag", rcas ? "_rcas" : "", db ? "_db" : "",
                 dither == 8 ? (grain ? "_g8" : "_d8") : dither == 10 ? (grain ? "_g10" : "_d10") : "");
    VK_CHECK(fs_pipeline("present.vert", fs, present_layout, &ri, &ds, 0xF, &p));
    for (int i = 0; i < 32; i++)
        if (!cache[i].p) {
            cache[i].f = fmt; cache[i].r = rcas; cache[i].k = filt; cache[i].d = dither; cache[i].db = db; cache[i].g = grain;
            cache[i].p = p;
            break;
        }
    return p;
}
static VkPipeline present_pipeline(VkFormat fmt) { return present_pipeline_ex(fmt, false, 0, 0, false, false); }

// ---- NXGLUE_DITHER (the Dithering row): the 64 x 64 blue noise (Christoph Peters, CC0 1.0; third_party/bluenoise)
#include "bluenoise64.inc"
const unsigned char *vk_bluenoise64(void) { return gfxhost_bluenoise64; }   // (device.c: the HDR encode's copy)
int gfxhost__sv_dither(void);   // (settings_video.c: 0 off, 1 on, 2 deband, 3 grain)
// the step the dither spans in the window image's format: 8 or 10 bits (UNORM); 0: none (sRGB, float or other formats:
// the HDR encode dithers its own output)
static int dither_bits(VkFormat f) {
    switch (f) {
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_A8B8G8R8_UNORM_PACK32: return 8;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return 10;
    default: return 0;
    }
}

// Scanout shows the bytes the game wrote: sRGB images are read through a UNORM view (no decode), like metal.m.
static VkImageView raw_view(TexBackend *b) {
    VkFormat f = b->format == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM
               : b->format == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_B8G8R8A8_UNORM : b->format;
    static const VkComponentMapping id = {0};
    return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, f, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

// ---- post passes (Video tab "Anti-aliasing" / "Upscaler"): SMAA 1x at the game image's size, then AMD FSR 1 (EASU
// upscale to the image's size in the window, RCAS sharpen) when it is smaller than its place in the window, as
// metal.m does with MetalFX. Each pass: a fullscreen triangle into an RGBA8 image (gamma-encoded, like the input);
// up to three inputs (bindings 0-2), sampled linear / clamp.
static VkPipelineLayout post_layout;
static VkDescriptorSetLayout post_set_layout;

static void post_layout_init(void) {  // (post passes and depth_upsample_draw: up to three inputs, 32 bytes of constants)
    if (post_layout) return;
    VkDescriptorSetLayoutBinding b[3];
    for (uint32_t i = 0; i < 3; i++)
        b[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 3, .pBindings = b);
    VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &li, NULL, &post_set_layout));
    VkPushConstantRange r = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
    VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1,
                                     .pSetLayouts = &post_set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &r);
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &post_layout));
}

// (exec_int.h: upscaler_sgsr2.c) the post passes' layout: three combined image samplers (bindings 0..2), 32 bytes of
// fragment push constants
void vk_post_layout(VkPipelineLayout *pl, VkDescriptorSetLayout *sl) {
    post_layout_init();
    *pl = post_layout, *sl = post_set_layout;
}

// kind: 0 a plain post pass; 1 SMAA edges also writing stencil 1 where they draw, 2 SMAA weights only where the
// stencil is 1 (g_vk.smaa_stencil; dsfmt: the stencil format). cf: the colour target's format (RGBA8 but for the
// input upscale's float images, vk_inframe_upin)
static VkPipeline post_pipeline_kind(const char *fs, int kind, VkFormat dsfmt, VkFormat cf) {
    static struct { const char *fs; int kind; VkFormat f, cf; VkPipeline p; } cache[64];   // (64: the float targets too)
    for (int i = 0; i < 64; i++)
        if (cache[i].p && cache[i].fs == fs && cache[i].kind == kind && cache[i].f == dsfmt && cache[i].cf == cf) return cache[i].p;
    post_layout_init();
    VkFormat fmt = cf;
    VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt);
    VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
    if (kind == 1 || kind == 2) {
        ri.stencilAttachmentFormat = dsfmt;
        VkStencilOpState so = {.failOp = VK_STENCIL_OP_KEEP, .passOp = kind == 1 ? VK_STENCIL_OP_REPLACE : VK_STENCIL_OP_KEEP,
                               .depthFailOp = VK_STENCIL_OP_KEEP, .compareOp = kind == 1 ? VK_COMPARE_OP_ALWAYS : VK_COMPARE_OP_EQUAL,
                               .compareMask = 0xFF, .writeMask = kind == 1 ? 0xFF : 0, .reference = 1};
        ds.stencilTestEnable = VK_TRUE;
        ds.front = ds.back = so;
    }
    VkPipeline p;
    VK_CHECK(fs_pipeline("post.vert", fs, post_layout, &ri, &ds, 0xF, &p));
    for (int i = 0; i < 64; i++) if (!cache[i].p) { cache[i].fs = fs; cache[i].kind = kind; cache[i].f = dsfmt; cache[i].cf = cf; cache[i].p = p; break; }
    return p;
}

// Post image `i` at w x h in format f (P8, or PF for an HDR frame kept above paper white: post_process; kept until the
// size or format changes). 0, 1: SMAA edges / weights, 2: SMAA output, 3, 4: FSR EASU (or the bilinear upscale pass) /
// RCAS; 5-8 the in-frame upscale (vk_inframe_up): input, AA, EASU (or bilinear), RCAS; 9: the RCAS of an image at the
// native size (the Sharpness row); 10: a temporal upscaler's output with the tonemap undone (an HDR frame, up_wide_out).
#define P8 VK_FORMAT_R8G8B8A8_UNORM
#define PF VK_FORMAT_R16G16B16A16_SFLOAT
static TexBackend *post_image(int i, uint32_t w, uint32_t h, VkFormat f) {
    static TexBackend img[11];
    TexBackend *d = &img[i];
    if (d->image && (d->width != w || d->height != h || d->format != f)) vk_image_drop(d);
    if (!d->image) {
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D,
                                .format = f, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        if (d->mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, d->mem, &mi_); gfxhost__memtrace_note("image exec.c:7854", mi_.size, -2); }
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

static VkImageView post_view(TexBackend *d) {
    static const VkComponentMapping id = {0};
    return vk_image_view(d, VK_IMAGE_VIEW_TYPE_2D, d->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

// SMAA's lookup textures (runtime/nvn/smaa_data.c): 0 = area (160 x 560 R8G8), 1 = search (64 x 16 R8), uploaded once.
static VkImageView smaa_lut(int i) {
    static TexBackend t[2];
    TexBackend *d = &t[i];
    if (!d->image) {
        extern const unsigned char *smaa_area_tex(void);
        extern const unsigned char *smaa_search_tex(void);
        uint32_t w = i ? 64 : 160, h = i ? 16 : 560, bpp = i ? 1 : 2;
        VkFormat f = i ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8_UNORM;
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                                .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL));
        if (d->mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, d->mem, &mi_); gfxhost__memtrace_note("image exec.c:7880", mi_.size, -2); }
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        VkCommandBuffer cb = vk_cmd();
        vk_image_init_layout(cb, d->image, d->aspect);
        VkSpan s = vk_transient_copy(i ? smaa_search_tex() : smaa_area_tex(), (uint64_t)w * h * bpp, 16);
        VkBufferImageCopy c = {.bufferOffset = s.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        rec_CmdCopyBufferToImage(cb, s.buf, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    return post_view(d);
}

// The blue noise (bluenoise64.inc) as a 64 x 64 R8 image, uploaded once (the dithered present's binding 1)
static VkImageView bluenoise_view(void) {
    static TexBackend d;
    if (!d.image) {
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8_UNORM,
                                .extent = {64, 64, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &d.image, &d.mem, NULL));
        if (d.mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, d.mem, &mi_); gfxhost__memtrace_note("image bluenoise", mi_.size, -2); }
        d.format = VK_FORMAT_R8_UNORM; d.width = 64; d.height = 64; d.depth = 1; d.layers = 1; d.levels = 1;
        d.samples = 1; d.aspect = VK_IMAGE_ASPECT_COLOR_BIT; d.base_type = VK_IMAGE_VIEW_TYPE_2D;
        VkCommandBuffer cb = vk_cmd();
        vk_image_init_layout(cb, d.image, d.aspect);
        VkSpan s = vk_transient_copy(gfxhost_bluenoise64, 4096, 16);
        VkBufferImageCopy c = {.bufferOffset = s.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {64, 64, 1}};
        rec_CmdCopyBufferToImage(cb, s.buf, d.image, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
        vk_full_barrier(cb);   // (the copy before the present's read)
    }
    return post_view(&d);
}

// One post pass (outside the window image's rendering): srcs (bindings 0..n-1) -> dst, fragment shader `fs`.
// clear: start from zero (SMAA's edge pass only writes edge pixels; its weights / output read them).
// post_area_w / _h (> 0): only that top-left part of dst (Dynamic resolution: the contents' part)
static uint32_t post_area_w, post_area_h;
// (g_vk.smaa_stencil) a stencil image at w x h for SMAA's edge mask (kept until the size changes; NULL: none usable)
static TexBackend *smaa_stencil_image(VkCommandBuffer cb, uint32_t w, uint32_t h) {
    static TexBackend img;
    static bool unusable;
    TexBackend *d = &img;
    if (unusable) return NULL;
    if (d->image && (d->width != w || d->height != h)) vk_image_drop(d);
    if (!d->image) {
        static const VkFormat cand[3] = {VK_FORMAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT};
        VkFormat f = VK_FORMAT_UNDEFINED;
        for (int i = 0; i < 3 && !f; i++) {
            VkFormatProperties fp;
            vkGetPhysicalDeviceFormatProperties(g_vk.phys, cand[i], &fp);
            if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) f = cand[i];
        }
        if (!f) { unusable = true; LOG("[vk] SMAA stencil: no stencil format, off\n"); return NULL; }
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                                .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL) != VK_SUCCESS) { d->image = VK_NULL_HANDLE; return NULL; }
        if (d->mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, d->mem, &mi_); gfxhost__memtrace_note("image exec.c:7921", mi_.size, -2); }
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1; d->samples = 1;
        d->aspect = f == VK_FORMAT_S8_UINT ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(cb, d->image, d->aspect);
        LOG("[vk] SMAA stencil image %ux%u format %d\n", w, h, f);
    }
    return d;
}

// A post pass's result -> the fragment shader that samples it next, for that image only: a pass in a chain whose other
// inputs an earlier full barrier already covers (vk_inframe_upin). Colour output -> fragment reads is the form a tiler
// keeps moving on: the full barrier (ALL_COMMANDS both ways, or its split form's second half) makes the next pass's
// vertex and tiling work wait for every stage before it.
static void post_image_barrier(VkCommandBuffer cb, TexBackend *t) {
    VkImageMemoryBarrier2 ib = VKI(ImageMemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT, .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = t->image,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib);
    rec_CmdPipelineBarrier2(cb, &di);
}
static TexBackend *post_after;   // (set before a post_pass: that pass waits only for this image's colour writes, post_image_barrier)
static void post_pass_ex(VkCommandBuffer cb, const char *fs, const VkImageView *srcs, int n, TexBackend *dst, const float pc[8],
                         bool clear, TexBackend *sten, int kind);
static void post_pass(VkCommandBuffer cb, const char *fs, const VkImageView *srcs, int n, TexBackend *dst, const float pc[8],
                      bool clear) {
    post_pass_ex(cb, fs, srcs, n, dst, pc, clear, NULL, 0);
}
// sten / kind (g_vk.smaa_stencil): kind 1 clears sten and writes 1 where the pass draws, kind 2 draws only there
static void post_pass_ex(VkCommandBuffer cb, const char *fs, const VkImageView *srcs, int n, TexBackend *dst, const float pc[8],
                         bool clear, TexBackend *sten, int kind) {
    if (!sten) kind = 0;
    uint32_t aw = post_area_w && post_area_w < dst->width ? post_area_w : dst->width;
    uint32_t ah = post_area_h && post_area_h < dst->height ? post_area_h : dst->height;
    // (before the rendering begins: created inside it, the NVIDIA driver crashed)
    VkPipeline pipe = post_pipeline_kind(fs, kind, sten ? sten->format : VK_FORMAT_UNDEFINED, dst->format);
    GPM(cb, "lib: post pass %s -> %ux%u", fs, aw, ah);
    if (post_after) post_image_barrier(cb, post_after), post_after = NULL;
    else BAR_FULL(cb, B_D9);
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = post_view(dst),
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, {aw, ah}},
                          .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca);
    VkRenderingAttachmentInfo sa = VKI(RenderingAttachmentInfo);
    if (kind) {
        static const VkComponentMapping id = {0};
        sa.imageView = vk_image_view(sten, VK_IMAGE_VIEW_TYPE_2D, sten->format, 0, 1, 0, 1, id, sten->aspect);
        sa.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        sa.loadOp = kind == 1 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        sa.storeOp = kind == 1 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        ri.pStencilAttachment = &sa;
    }
    rec_CmdBeginRendering(cb, &ri);
    VkDescriptorSet ds = vk_alloc_set(post_set_layout);
    VkDescriptorImageInfo ii[3];
    VkWriteDescriptorSet w[3];
    for (int i = 0; i < n; i++) {
        ii[i] = (VkDescriptorImageInfo){vk_default_sampler(true), srcs[i], VK_IMAGE_LAYOUT_GENERAL};
        w[i] = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = (uint32_t)i,
                                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .pImageInfo = &ii[i]);
    }
    rec_UpdateDescriptorSets((uint32_t)n, w);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0, 0, (float)dst->width, (float)dst->height, 0, 1};
    VkRect2D sc = {{0, 0}, {aw, ah}};  // (the viewport stays the whole image: gl_FragCoord is the pixel)
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    rec_CmdPushConstants(cb, post_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
}

// Depth copy that upsamples (copy_texture): a fullscreen draw writing bilinear depth (depthup.frag) into the destination
// rectangle; stencil is kept. Nearest copies (blit / via colour) made stairs of sloped ground when the guest-sized AO
// depth (textures.c tex_ao) comes from a scaled pyramid of lower resolution: dark horizontal lines in the
// game's ambient occlusion (issue #356, 25% in a window). A placeholder colour attachment, as game passes get on Intel
// (a depth-only pass crashed the UHD 630's driver). False: the copy falls back to the nearest paths.
bool depth_upsample_draw(VkCommandBuffer cb, TexBackend *s, TexBackend *d, uint32_t slv, uint32_t sly, int sx, int sy,
                                int sw, int sh, uint32_t dlv, uint32_t dly, int dx, int dy, int dw, int dh) {
    if (s->samples != 1 || d->samples != 1 || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return false;
    static VkPipeline pipes[4];
    static VkFormat fmts[4];
    VkFormat df = d->format;
    bool sten = (d->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    VkPipeline pipe = VK_NULL_HANDLE;
    int slot = -1;
    for (int i = 0; i < 4; i++) {
        if (pipes[i] && fmts[i] == df) { pipe = pipes[i]; break; }
        if (!pipes[i] && slot < 0) slot = i;
    }
    if (!pipe) {  // (before the rendering begins, as post_pass_ex)
        if (slot < 0) return false;
        post_layout_init();
        VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo,
                                                    .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE,
                                                    .depthCompareOp = VK_COMPARE_OP_ALWAYS);
        VkFormat cf = VK_FORMAT_R8_UNORM;
        VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1,
                                            .pColorAttachmentFormats = &cf, .depthAttachmentFormat = df,
                                            .stencilAttachmentFormat = sten ? df : VK_FORMAT_UNDEFINED);
        if (fs_pipeline("post.vert", "depthup.frag", post_layout, &ri, &ds, 0, &pipe) != VK_SUCCESS) return false;
        pipes[slot] = pipe; fmts[slot] = df;
        LOG("[vk] upsampling depth copies interpolate (format %d)\n", df);
    }
    static const VkComponentMapping id = {0};
    VkImageView src = vk_image_view(s, VK_IMAGE_VIEW_TYPE_2D, s->format, slv, 1, sly, 1, id, VK_IMAGE_ASPECT_DEPTH_BIT);
    VkImageView dst = vk_image_view(d, VK_IMAGE_VIEW_TYPE_2D, d->format, dlv, 1, dly, 1, id, d->aspect);
    uint32_t lw = level_extent(d->width, dlv), lh = level_extent(d->height, dlv);
    VkImageView col = vk_dummy_color_view(lw, lh, 1);
    if (!src || !dst || !col) return false;
    BAR_FULLM(cb, B_D4F, "lib: depth copy draw");
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = col,
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE);
    VkRenderingAttachmentInfo da = VKI(RenderingAttachmentInfo, .imageView = dst,
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{dx, dy}, {(uint32_t)dw, (uint32_t)dh}},
                          .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &da,
                          .pStencilAttachment = sten ? &da : NULL);
    rec_CmdBeginRendering(cb, &ri);
    VkDescriptorSet set = vk_alloc_set(post_set_layout);
    VkDescriptorImageInfo ii = {vk_default_sampler(false), src, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w = VKI(WriteDescriptorSet, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii);
    rec_UpdateDescriptorSets(1, &w);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout, 0, 1, &set, 0, NULL);
    VkViewport vp = {(float)dx, (float)dy, (float)dw, (float)dh, 0, 1};
    VkRect2D sc = {{dx, dy}, {(uint32_t)dw, (uint32_t)dh}};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    float pc[8] = {(float)dx, (float)dy, (float)sw / (float)dw, (float)sh / (float)dh,
                   (float)sx, (float)sy, (float)(sx + sw - 1), (float)(sy + sh - 1)};
    rec_CmdPushConstants(cb, post_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    ss_forget();  // (the next game draw binds its own pipeline and state)
    BAR_FULL(cb, B_D4F);
    return true;
}

// The view the present samples: the game image, or its anti-aliased / upscaled version. ow x oh: the whole image's
// size in the window (its crop is drawn into the viewport).
// rcas_present: the present draws the upscaled image 1:1 (no crop), so FSR's sharpen can run in it (*rcas_done false):
// one pass and one full-window image less (NXGLUE_DEBUG_FEATURE=rcas_pass=1: the separate pass anyway).

// ---- Sharpness (the Display page's Sharpness row, NXGLUE_SHARPNESS; proposals/gfx-host/20261201-upscale-sharpness.md).
// The one table: RCAS stops per level (0 = the strongest; exp2(-stops) scales RCAS's lobe). Auto (the default) keeps
// what each path did before: FSR 1 RCAS 0.2 stops (AMD's default; the present's folded sharpen), Arm ASR / FSR 3.1 their
// own RCAS at sharpness 0.2, nothing for SGSR2 and bilinear, nothing at the native size. Off: no sharpen on any path.
// Low / Medium / High: RCAS at 1.0 / 0.5 / 0 stops on every path: FSR 1's own RCAS; one RCAS pass after SGSR2 and after
// the bilinear upscale (done as a pass, upbil.frag); Arm ASR and FSR 3.1 through their own sharpness (FidelityFX maps
// s to 2 - 2s stops: s = 1 - stops / 2), never a second pass; at the native size one RCAS pass on the image.
// Two rows, one scale (owner 12-01): Sharpness (the game image's upscale: the whole frame with the scene / UI split off,
// the scene's in-frame upscale with it on) and UI sharpness (with the split on, the upscale of the frame that holds the
// UI: the UI image from its size to the window's, where it is smaller; nothing when it is at the window's size).
int gfxhost__sv_sharpness(void);      // (settings_video.c: 0 auto, 1 off, 2 low, 3 medium, 4 high)
int gfxhost__sv_ui_sharpness(void);   // (the same values)
void gfxhost__sv_win_lines(unsigned lines); // (settings_video.c: shows the UI sharpness row on windows of 1440 lines or more)
enum { SHARP_AUTO, SHARP_OFF, SHARP_LOW, SHARP_MEDIUM, SHARP_HIGH, SHARP_N };
static const float sharp_stops_tab[SHARP_N] = {0.2f, -1.0f, 1.0f, 0.5f, 0.0f};   // (auto: FSR 1's; off: none)
static int sharp_level_of(int s, const char *row, int *last) {
    s = s >= 0 && s < SHARP_N ? s : SHARP_AUTO;
    if (s != *last) {
        static const char *const nm[SHARP_N] = {"auto", "off", "low", "medium", "high"};
        if (*last >= 0 || s != SHARP_AUTO)
            LOG("[post] %s %s: FSR 1 RCAS %s, ASR / FSR 3.1 sharpness %.2f, SGSR2 / bilinear / native %s\n", row, nm[s],
                s == SHARP_OFF ? "off" : s == SHARP_AUTO ? "0.2 stops" : s == SHARP_LOW ? "1.0 stops" : s == SHARP_MEDIUM ? "0.5 stops" : "0 stops",
                s == SHARP_AUTO ? 0.2 : s == SHARP_OFF ? 0.0 : 1.0 - 0.5 * sharp_stops_tab[s],
                s >= SHARP_LOW ? "one RCAS pass" : "none");
        *last = s;
    }
    return s;
}
static int sharp_level(void) { static int last = -1; return sharp_level_of(gfxhost__sv_sharpness(), "sharpness", &last); }
static int sharp_level_ui(void) { static int last = -1; return sharp_level_of(gfxhost__sv_ui_sharpness(), "ui_sharpness", &last); }
// (vk_inframe_up -> post_process, one render thread) the scene was upscaled in this frame: the present's image holds the UI
static bool sharp_split_frame;
// FSR 1's RCAS stops (< 0: no RCAS)
static float sharp_fsr1_stops(int lv) { return sharp_stops_tab[lv]; }
// the RCAS pass a path without a sharpen of its own gets (SGSR2, bilinear, the native size): its stops, < 0: none
static float sharp_extra_stops(int lv) { return lv >= SHARP_LOW ? sharp_stops_tab[lv] : -1.0f; }
// Arm ASR / FSR 3.1's own sharpness (0: no sharpen pass)
static float sharp_asr(int lv) { return lv == SHARP_AUTO ? 0.2f : lv == SHARP_OFF ? 0.0f : 1.0f - 0.5f * sharp_stops_tab[lv]; }
// one RCAS pass of src (w x h, the whole image) into post image slot at stops st; its output. wide (an HDR frame above
// paper white): a float image and rcas_w.frag (RCAS assumes 0..1: the reversible tonemap in, its inverse out)
static TexBackend *sharp_rcas(VkCommandBuffer cb, VkImageView src, int slot, uint32_t w, uint32_t h, float st, bool wide) {
    TexBackend *r = post_image(slot, w, h, wide ? PF : P8);
    float pr[8] = {exp2f(-st), 0, 0, 0, (float)w, (float)h, wide ? 1.0f : 0.0f};   // (b.z = 1: rcas_w's tonemapped reads)
    VkImageView ri_[3] = {src};
    post_pass(cb, wide ? "rcas_w.frag" : "rcas.frag", ri_, 1, r, pr, false);
    return r;
}

// ---- the temporal upscaler (Video tab "Temporal upscaler", CONTRACTS §1.38; mv-hook S3): Arm ASR (upscaler.h,
// upscaler_asr.cpp) in place of SMAA + FSR 1 when the game image is smaller than its place in the window. Inputs: the
// game image (colour, render size), the scene depth (exec_mv.c, copied to R32F), the generated motion vectors (S2,
// RGBA16F: R, G the vector), their B channel (blended draws' alpha) as the reactive mask (R8, x reactive_max), the
// frame's jitter. The context and the images are made at the first frame and on a change of shape (a resize, a
// depth-mode change), never per frame. Off (gfxhost__temporal_on 0): none of this runs.
// (HOST_ABI 48, CONTRACTS §1.40 Temporal inputs) An outside renderer's frame hands its own depth, vectors and jitter
// (gfxhost__ext_temporal): its input pass copies the depth to R32F, the vectors x their scale to the RGBA16F UV deltas
// (mvx) and writes no reactive mask (0); its render size is the frame's content part of an image the context's size.
static struct {
    GfxhostUpCtx *ctx;                 // Arm ASR's context (backend 1)
    GfxhostSgsr2 *sg;                  // SGSR2's (backend 2; upscaler_sgsr2.c); at most one of the two exists
    GfxhostFsr3 *f3;                   // FSR 3.1's (backend 3; upscaler_fsr3.cpp); at most one of the three exists
    GfxhostTemporalShape shape;
    TexBackend depth, reactive, out;   // R32F, R8 at the render size; RGBA8 at the output (an HDR frame: RGBA16F)
    TexBackend tin;                    // (ext-hdr-post-float) an HDR frame's colour, tonemapped into [0, 1): RGBA16F
    TexBackend mvx;                    // (HOST_ABI 48) an outside frame's vectors as UV deltas, RGBA16F at the render size
    GfxhostTemporal par;               // the port's declaration with the defaults (temporal.c)
    const TexBackend *scene;           // last frame's scene depth (another one: the history resets)
    uint64_t frames, t_ns;
    uint32_t rw, rh;                   // (up_prepare -> up_run) this frame's render size
    bool failed;
    const char *skip;                  // the last reason the plain path drew a frame (logged on a change)
} g_up;

// the frame's temporal inputs: an outside renderer's own (HOST_ABI 48), else the mv hook's (exec_mv.c)
typedef struct {
    const TexBackend *scene;
    VkImage mvi;
    VkImageView mvv;
    uint32_t mw, mh;
    float jx, jy;
    bool ext;
    GfxhostExtTemporal e;
} UpIn;
static bool up_inputs(TexBackend *b, UpIn *in) {
    if (__builtin_expect(gfxhost__ext_enabled(), 0) && gfxhost__ext_temporal(b, &in->e)) {
        in->ext = true;
        in->scene = in->e.depth, in->mw = b->width, in->mh = b->height, in->jx = in->e.jx, in->jy = in->e.jy;
        in->mvi = g_up.mvx.image, in->mvv = VK_NULL_HANDLE;   // (up_run: mvx's view, once made)
        return true;
    }
    in->ext = false;
    return mv_frame_inputs(&in->scene, &in->mvi, &in->mvv, &in->mw, &in->mh, &in->jx, &in->jy);
}

static void up_log(const char *line) { LOG("%s", line); }

// the log tag of the backend in effect ("[asr]" as before for Arm ASR)
static const char *up_tag(void) {
    int b = gfxhost__temporal_backend(gfxhost__temporal_on);
    return b == GFXHOST__TEMPORAL_BACKEND_SGSR2 ? "sgsr2" : b == GFXHOST__TEMPORAL_BACKEND_FSR3 ? "fsr3" : "asr";
}

static void up_skip(const char *why) {
    if (why != g_up.skip) LOG("[%s] %s%s\n", up_tag(), why ? "plain upscale this frame: " : "temporal upscale again", why ? why : "");
    g_up.skip = why;
}

// (exec_int.h: upscaler_sgsr2.c too) an image of the temporal path, made or remade at w x h, f (GENERAL layout)
TexBackend *vk_up_image(TexBackend *d, VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage) {
    if (d->image && (d->width != w || d->height != h || d->format != f)) vk_image_drop(d);
    if (!d->image) {
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1,
                                .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL) != VK_SUCCESS) { d->image = VK_NULL_HANDLE; return NULL; }
        if (d->mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, d->mem, &mi_); gfxhost__memtrace_note("image asr", mi_.size, -2); }
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

static bool up_color_ok(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_R16G16B16A16_SFLOAT ||
           f == VK_FORMAT_R32G32B32A32_SFLOAT || f == VK_FORMAT_B10G11R11_UFLOAT_PACK32;
}

// (device.c adopt_device) whether this device can run it; enabled: its features were enabled (vk_setup.c d->temporal)
void vk_temporal_device(bool enabled) {
    const char *why = NULL;
    VkPhysicalDeviceSubgroupProperties sg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
    VkPhysicalDeviceShaderFloat16Int8Features f16 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f16};
    const VkPhysicalDeviceLimits *l = &g_vk.props.limits;
    uint32_t need = 4u * (VEL_LOC + 2);
    if (g_vk.props.apiVersion < VK_API_VERSION_1_2) why = "Vulkan 1.2 (SPIR-V 1.4)";
    else {
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &f2);
        if (g_vk.dq.asr_left_out) why = "Intel ANV (left out, CONTRACTS §1.38)";
        else if (!f16.shaderFloat16 || !f2.features.shaderInt16) why = "16-bit shader types (shaderFloat16, shaderInt16)";
        else if (!f2.features.shaderStorageImageExtendedFormats) why = "shaderStorageImageExtendedFormats";
        else if (!(sg.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) || !(sg.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT))
            why = "subgroup quad operations in compute";
        else if (l->maxVertexOutputComponents < need || l->maxFragmentInputComponents < need || l->maxColorAttachments < 2)
            why = "the motion vectors' varyings / colour attachments";
    }
    bool wanted = gfxhost__temporal_wanted();
    gfxhost__temporal_device(!why, why ? why : NULL);
    if (wanted && !why && !enabled) {
        gfxhost__temporal_on = 0;
        LOG("[temporal] Arm ASR off: its device features were not enabled\n");
    }
    if (gfxhost__temporal_on) gfxhost__temporal_params(&g_up.par);
}

// NXGLUE_DEBUG_TEST=asr_general_layouts=1 (diag, default 0): ASR's images stay in the GENERAL layout through its passes (its
// barriers then change no layout; on Mali no compression-state change) - an A/B knob until a device fact decides it
static bool up_general_layouts(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:asr_general_layouts");
    bool on = e && atoi(e) != 0;
    if (on) LOG("[asr] every image in the GENERAL layout (NXGLUE_DEBUG_TEST=asr_general_layouts)\n");
    return on;
}

// (device.c, once the GPU is picked and before the device is made) FSR 3.1's device fact fsr3_desktop (temporal.h): the
// GPU class marker and the features the generated blobs' SPIR-V capabilities need, read from the live device
void vk_fsr3_gpu(void) {
    GfxhostFsr3Dev fd = {.desktop_vendor = g_vk.dq.fsr3_desktop_vendor, .api12 = g_vk.props.apiVersion >= VK_API_VERSION_1_2};
    if (fd.api12) {
        bool mesh = gfxhost__vk_has_dev_ext(g_vk.phys, VK_EXT_MESH_SHADER_EXTENSION_NAME);
        VkPhysicalDeviceMeshShaderFeaturesEXT ms = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT};
        VkPhysicalDeviceVulkan11Features v11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = mesh ? &ms : NULL};
        VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &v11};
        VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v12};
        vkGetPhysicalDeviceFeatures2(g_vk.phys, &f2);
        VkPhysicalDeviceSubgroupProperties sg = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sg};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
        const VkPhysicalDeviceFeatures *f = &f2.features;
        fd.mesh_shader = mesh && ms.meshShader;
        fd.f16 = v12.shaderFloat16, fd.i16 = f->shaderInt16, fd.i64 = f->shaderInt64;
        fd.ext_formats = f->shaderStorageImageExtendedFormats;
        fd.read_no_format = f->shaderStorageImageReadWithoutFormat, fd.write_no_format = f->shaderStorageImageWriteWithoutFormat;
        fd.sg_compute = (sg.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0, fd.sg_ops = sg.supportedOperations;
        fd.sg_ext_types = v12.shaderSubgroupExtendedTypes;
        fd.storage16 = v11.storageBuffer16BitAccess, fd.ubo16 = v11.uniformAndStorageBuffer16BitAccess, fd.push16 = v11.storagePushConstant16;
    }
    const uint32_t *caps;
    int n = gfxhost__fsr3_caps(&caps);
    const char *why = gfxhost__fsr3_why(&fd, caps, n);
    gfxhost__temporal_fsr3(why);
    if (gfxhost__temporal_offered() || gfxhost__getenv("NXGLUE_UPSCALER_TEMPORAL"))
        LOG("[temporal] FSR 3.1 %s%s (fsr3_desktop: vendor %#x, mesh shaders %s)\n", why ? "unavailable on this GPU: " : "offered", why ? why : "",
            g_vk.dq.vendor, fd.mesh_shader ? "yes" : "no");
}

// before the frame's post passes (no recording): true when this frame is upscaled temporally (the context fits).
// part (the in-frame upscale, vk_inframe_up): b is the scene's game-size part (the draw view's texture fraction of a
// larger image: dynamic resolution, or a game size below the window's); the scene depth and the vectors may then be
// larger than b: their top-left b->width x b->height is the part, the one the game's viewport drew (the input pass and
// SGSR2 fetch texels there; ASR / FSR 3.1 read the render size's part of larger inputs, as with dynamic resolution)
// wide (an HDR frame above paper white, post_process): the output image R16G16B16A16_SFLOAT (else RGBA8), remade on a change
static bool up_prepare(TexBackend *b, uint32_t cw, uint32_t ch, uint32_t ow, uint32_t oh, bool part, bool wide) {
    if (g_up.failed) return false;
    UpIn in;
    if (!up_inputs(b, &in)) { up_skip("no motion vectors this frame"); return false; }
    uint32_t mw = in.mw, mh = in.mh;
    // (an outside frame: the content part cw x ch of its image renders; the depth and vectors are the image's size)
    if (in.ext ? cw > b->width || ch > b->height || !cw || !ch
               : cw != b->width || ch != b->height || (part ? mw < b->width || mh < b->height : mw != b->width || mh != b->height)) {
        up_skip("the scene's size is not the game image's");
        return false;
    }
    if (!up_color_ok(b->format)) { up_skip("the game image's format"); return false; }
    g_up.rw = in.ext ? cw : b->width, g_up.rh = in.ext ? ch : b->height;
    GfxhostTemporalShape want = {.render_w = b->width, .render_h = b->height, .out_w = ow, .out_h = oh,
                                 .preset = gfxhost__temporal_on, .flags = g_up.par.flags & (GFXHOST_TEMPORAL_DEPTH_INVERTED | GFXHOST_TEMPORAL_DEPTH_INFINITE)};
    bool sg = gfxhost__temporal_backend(want.preset) == GFXHOST__TEMPORAL_BACKEND_SGSR2;
    bool f3 = gfxhost__temporal_backend(want.preset) == GFXHOST__TEMPORAL_BACKEND_FSR3;
    int k = gfxhost__temporal_decide(g_up.ctx || g_up.sg || g_up.f3 ? &g_up.shape : NULL, &want);
    if (k == GFXHOST__UP_SKIP) { up_skip("not an upscale"); return false; }
    if (k != GFXHOST__UP_KEEP) {
        if (g_up.ctx || g_up.sg || g_up.f3) {   // (a resize: the old context may still be in flight)
            rec_drain();
            gfxhost__vk_device_idle();   // (under the queue lock when an outside renderer shares the queue)
            gfxhost__up_destroy(g_up.ctx);
            gfxhost__sgsr2_destroy(g_up.sg);
            gfxhost__fsr3_destroy(g_up.f3);
            g_up.ctx = NULL, g_up.sg = NULL, g_up.f3 = NULL;
        }
        VkImageUsageFlags use = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (!vk_up_image(&g_up.depth, VK_FORMAT_R32_SFLOAT, b->width, b->height, use) ||
            !vk_up_image(&g_up.reactive, VK_FORMAT_R8_UNORM, b->width, b->height, use) ||
            !vk_up_image(&g_up.out, wide ? PF : P8, ow, oh, use | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
            LOG("[%s] off: its images could not be made\n", up_tag());
            g_up.failed = true;
            return false;
        }
        char err[160] = "";
        GfxhostUpDesc d = {.dev = g_vk.dev, .phys = g_vk.phys, .max_render_w = b->width, .max_render_h = b->height, .out_w = ow,
                           .out_h = oh, .preset = gfxhost__temporal_preset(want.preset),
                           .depth_inverted = (want.flags & GFXHOST_TEMPORAL_DEPTH_INVERTED) != 0,
                           .depth_infinite = (want.flags & GFXHOST_TEMPORAL_DEPTH_INFINITE) != 0, .log = up_log,
                           .general_layouts = up_general_layouts()};
        if (sg) g_up.sg = gfxhost__sgsr2_create(&d, err, sizeof err);
        else if (f3) g_up.f3 = gfxhost__fsr3_create(&d, err, sizeof err);
        else g_up.ctx = gfxhost__up_create(&d, err, sizeof err);
        if (!g_up.ctx && !g_up.sg && !g_up.f3) {
            LOG("[%s] off: %s\n", up_tag(), err);
            g_up.failed = true;
            return false;
        }
        g_up.shape = want;
        g_up.frames = 0;
        LOG("[%s] context %ux%u -> %ux%u, preset %d%s%s\n", up_tag(), b->width, b->height, ow, oh, d.preset,
            d.depth_inverted ? ", depth inverted" : "", d.depth_infinite && !sg ? ", depth infinite" : "");
    }
    if (in.ext && !vk_up_image(&g_up.mvx, VK_FORMAT_R16G16B16A16_SFLOAT, b->width, b->height,
                               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        up_skip("the outside frame's vector image could not be made");
        return false;
    }
    // (ext-hdr-post-float) an HDR frame: the output float, its colour input tonemapped into tin (post_process up_wide_in).
    // Not on the first frame's path above: a format change only (the context keeps its history; the output is per frame)
    if (__builtin_expect(wide != (g_up.out.format == PF), 0)) {
        VkImageUsageFlags use = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (!vk_up_image(&g_up.out, wide ? PF : P8, ow, oh, use)) {
            LOG("[%s] off: its images could not be made\n", up_tag());
            g_up.failed = true;
            return false;
        }
    }
    static int out_logged = -1;   // (the output's format on a change; the first RGBA8 one not logged, as before)
    if (__builtin_expect((int)wide != out_logged, 0)) {
        if (out_logged >= 0 || wide)
            LOG("[%s] output %s\n", up_tag(), wide ? "R16G16B16A16_SFLOAT (an HDR frame above paper white; its input tonemapped)" : "RGBA8");
        out_logged = wide;
    }
    if (wide && !vk_up_image(&g_up.tin, PF, b->width, b->height, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        up_skip("the HDR frame's tonemapped input image could not be made");
        return false;
    }
    up_skip(NULL);
    return true;
}

// the input pass's pipeline: ext 0 the mv hook's (depth, reactive), 1 an outside frame's (HOST_ABI 48: + the vectors)
static VkPipeline up_prep_pipe(int ext) {
    static VkPipeline p[2];
    static bool tried[2];
    if (p[ext] || tried[ext]) return p[ext];
    tried[ext] = true;
    post_layout_init();
    VkFormat fm[3] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT};
    uint32_t nc = ext ? 3 : 2;
    VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = nc, .pColorAttachmentFormats = fm);
    VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
    VkPipelineColorBlendAttachmentState cba[3] = {{.colorWriteMask = 0xF}, {.colorWriteMask = 0xF}, {.colorWriteMask = 0xF}};
    VkFsPipe fp = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vk_builtin_shader("post.vert"),
                   .fs = vk_builtin_shader(ext ? "ext_prep.frag" : "asr_prep.frag"), .layout = post_layout, .ri = &ri, .ds = &ds,
                   .ncolor = nc, .cba = cba};
    if (vk_fs_pipeline(&fp, &p[ext]) != VK_SUCCESS) p[ext] = VK_NULL_HANDLE, LOG("[asr] the input pass's pipeline failed\n");
    return p[ext];
}

// NXGLUE_DEBUG_LOG=prof (diag kind; the bench's profiling flag): the temporal upscaler's own GPU time. Timestamps (after full barriers,
// so each marks the end of the work before it) at the start of the input pass, after it, and after ASR's passes; read
// UP_TS_RING frames later (not ready: counted as missed). One "[asr] gpu" line per 60 frames: each frame's whole-pass ms
// (input pass + ASR), the input pass's mean, the frame number of the last sample. Off: one int compare per upscaled frame.
#define UP_TS_RING 8u
static struct { VkQueryPool qp; int on; uint64_t n; uint32_t ns, missed; float ms[60]; double prep; } g_upts = {.on = -1};

static void up_ts_read(uint32_t slot) {
    uint64_t t[3];
    if (vkGetQueryPoolResults(g_vk.dev, g_upts.qp, slot * 3, 3, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) { g_upts.missed++; return; }
    if (g_vk.ts_bits < 64) { uint64_t m = (1ull << g_vk.ts_bits) - 1; t[0] &= m, t[1] &= m, t[2] &= m; }
    if (t[1] < t[0] || t[2] < t[1]) { g_upts.missed++; return; }   // (wrapped)
    double per = g_vk.props.limits.timestampPeriod / 1e6;
    g_upts.ms[g_upts.ns++] = (float)((t[2] - t[0]) * per);
    g_upts.prep += (t[1] - t[0]) * per;
    if (g_upts.ns == 60) {
        char line[60 * 8 + 160];
        int k = snprintf(line, sizeof line, "[asr] gpu ms per frame (input pass + ASR) to frame %llu:", (unsigned long long)g_up.frames);
        for (uint32_t i = 0; i < 60 && k < (int)sizeof line - 80; i++) k += snprintf(line + k, sizeof line - k, " %.3f", g_upts.ms[i]);
        snprintf(line + k, sizeof line - k, " | input pass mean %.3f | missed %u\n", g_upts.prep / 60, g_upts.missed);
        LOG("%s", line);
        g_upts.ns = 0, g_upts.prep = 0, g_upts.missed = 0;
    }
}

// mark 0, 1, 2 (see above); returns false when timing is off
static bool up_ts(VkCommandBuffer cb, int mark) {
    if (g_upts.on < 0) {
        g_upts.on = gfxhost__getenv("NXGLUE_DEBUG_LOG:prof") && g_vk.ts_bits && g_vk.props.limits.timestampComputeAndGraphics &&
                    g_vk.props.limits.timestampPeriod > 0;
        if (g_upts.on) {
            VkQueryPoolCreateInfo qi = VKI(QueryPoolCreateInfo, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = UP_TS_RING * 3);
            if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &g_upts.qp) != VK_SUCCESS) g_upts.on = 0;
        }
        LOG("[asr] pass GPU timing %s\n", g_upts.on ? "on (NXGLUE_DEBUG_LOG=prof)" : "off");
    }
    if (!g_upts.on) return false;
    uint32_t slot = (uint32_t)(g_upts.n % UP_TS_RING);
    if (mark == 0) {
        if (g_upts.n >= UP_TS_RING) up_ts_read(slot);   // (this slot's frame, UP_TS_RING frames ago)
        rec_CmdResetQueryPool(cb, g_upts.qp, slot * 3, 3);
    }
    rec_CmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, g_upts.qp, slot * 3 + (uint32_t)mark);
    if (mark == 2) g_upts.n++;
    return true;
}

// The temporal path's barriers, image barriers on the images that depend, in place of
// full barriers. What they need not cover: the game image, the scene depth and the vectors were written by the game's
// submission, before vk_frame_begin's barrier (device.c image_barrier: all writes before it visible to everything after);
// an outside frame's images: ext_present.c gfxhost__ext_begin's barrier from all earlier writes;
// ASR's own passes and its imported images' states are its backend's (ffxm_vk.cpp, every pass flushes its barriers).
// c: a third image (VK_NULL_HANDLE: none; an outside frame's vectors, mvx)
static void up_barrier(VkCommandBuffer cb, VkImage a, VkImage b2, VkImage c, VkPipelineStageFlags2 ss, VkAccessFlags2 sa,
                       VkPipelineStageFlags2 ds, VkAccessFlags2 da, VkImageLayout from) {
    VkImageMemoryBarrier2 ib[3];
    VkImage im[3] = {a, b2, c};
    uint32_t n = c ? 3 : 2;
    for (uint32_t i = 0; i < n; i++)
        ib[i] = VKI(ImageMemoryBarrier2, .srcStageMask = ss, .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da,
                    .oldLayout = from, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im[i], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = n, .pImageMemoryBarriers = ib);
    rec_CmdPipelineBarrier2(cb, &di);
}

// inside vk_frame_suspend: the input pass (depth -> R32F, the vectors' B -> R8; an outside frame: its vectors x their
// scale -> mvx, reactive 0), then ASR on the recorder thread. col: the colour the upscaler reads (b, or an HDR frame's
// tonemapped copy g_up.tin, b's size)
static VkImageView up_run(VkCommandBuffer cb, TexBackend *b, TexBackend *col) {
    UpIn in;
    uint32_t w = b->width, h = b->height;   // (the images' size; the render size: g_up.rw x rh)
    uint32_t rw = g_up.rw ? g_up.rw : w, rh = g_up.rh ? g_up.rh : h;
    if (!up_inputs(b, &in)) return VK_NULL_HANDLE;   // (up_prepare checked it)
    int ext = in.ext;
    VkPipeline pipe = up_prep_pipe(ext);
    if (!pipe) { g_up.failed = true; return VK_NULL_HANDLE; }
    static const VkComponentMapping id = {0};
    TexBackend *sc = (TexBackend *)in.scene;
    VkImageAspectFlags da = sc->format == VK_FORMAT_R32_SFLOAT ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
    VkImageView dv = vk_image_view(sc, VK_IMAGE_VIEW_TYPE_2D, sc->format, 0, 1, 0, 1, id, da);
    VkImageView mvv = in.mvv;
    if (ext) {   // (the port's vectors in, mvx out)
        TexBackend *pm = in.e.mv;
        mvv = vk_image_view(pm, VK_IMAGE_VIEW_TYPE_2D, pm->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
        in.mvi = g_up.mvx.image, in.mw = w, in.mh = h;
    }
    if (!dv || !mvv) { up_skip("the outside frame's depth or vectors could not be viewed"); return VK_NULL_HANDLE; }
    // the input pass overwrites its targets whole (DONT_CARE): after last frame's ASR reads (write after read: an
    // execution dependency only), the old contents dropped
    VkImage mx = ext ? g_up.mvx.image : VK_NULL_HANDLE;
    up_barrier(cb, g_up.depth.image, g_up.reactive.image, mx, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
               VK_IMAGE_LAYOUT_UNDEFINED);
    bool timed = __builtin_expect(g_upts.on != 0, 0) && up_ts(cb, 0);
    VkRenderingAttachmentInfo ca[3];
    TexBackend *dst[3] = {&g_up.depth, &g_up.reactive, &g_up.mvx};
    uint32_t nc = ext ? 3 : 2;
    for (uint32_t i = 0; i < nc; i++)
        ca[i] = VKI(RenderingAttachmentInfo, .imageView = post_view(dst[i]), .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                    .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = nc, .pColorAttachments = ca);
    rec_CmdBeginRendering(cb, &ri);
    VkDescriptorSet ds = vk_alloc_set(post_set_layout);
    VkDescriptorImageInfo ii[2] = {{vk_default_sampler(false), dv, VK_IMAGE_LAYOUT_GENERAL}, {vk_default_sampler(false), mvv, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[2];
    for (uint32_t i = 0; i < 2; i++)
        wr[i] = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = i, .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[i]);
    rec_UpdateDescriptorSets(2, wr);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc2 = {{0, 0}, {w, h}};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc2);
    float pc[8] = {g_up.par.reactive_max};
    if (ext) pc[0] = in.e.mv_sx, pc[1] = in.e.mv_sy;   // (ext_prep.frag: the vectors' scale)
    rec_CmdPushConstants(cb, post_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    // its colour writes -> ASR's reads (its imported state GENERIC_READ: fragment and compute shader reads; its own
    // barriers then move the layout)
    up_barrier(cb, g_up.depth.image, g_up.reactive.image, mx, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    if (timed) up_ts(cb, 1);
    uint64_t now = gfxhost__now_ns();
    bool inv = (g_up.shape.flags & GFXHOST_TEMPORAL_DEPTH_INVERTED) != 0;
    float n = g_up.par.camera_near, f = (g_up.shape.flags & GFXHOST_TEMPORAL_DEPTH_INFINITE) ? FLT_MAX : g_up.par.camera_far, fov = g_up.par.fov_y;
    bool reset = g_up.frames == 0 || in.scene != g_up.scene;
    if (ext) {   // (the frame's own planes and field of view where it gave them; its reset flag, not a depth image change)
        if (in.e.cam_near > 0) n = in.e.cam_near;
        if (in.e.cam_far > 0 && !(g_up.shape.flags & GFXHOST_TEMPORAL_DEPTH_INFINITE)) f = in.e.cam_far;
        if (in.e.fov_y > 0) fov = in.e.fov_y;
        reset = g_up.frames == 0 || in.e.reset;
        mvv = post_view(&g_up.mvx);
    }
    GfxhostUpFrame fr = {.ctx = g_up.ctx, .fsr3 = g_up.f3, .color = {col->image, col->format, w, h}, .depth = {g_up.depth.image, VK_FORMAT_R32_SFLOAT, w, h},
                         .mv = {in.mvi, VK_FORMAT_R16G16B16A16_SFLOAT, in.mw, in.mh}, .reactive = {g_up.reactive.image, VK_FORMAT_R8_UNORM, w, h},
                         .out = {g_up.out.image, g_up.out.format, g_up.out.width, g_up.out.height}, .render_w = rw, .render_h = rh,
                         .jitter_x = in.jx, .jitter_y = in.jy, .dt_ms = g_up.frames && g_up.t_ns ? (float)((now - g_up.t_ns) / 1e6) : 0,
                         .camera_near = inv ? f : n, .camera_far = inv ? n : f, .fov_y = fov, .sharpness = sharp_asr(sharp_level()),
                         .reset = reset};
    g_up.t_ns = now, g_up.scene = in.scene, g_up.frames++;
    if (g_up.sg) {   // SGSR2: the same inputs, its two passes recorded here (post_process's last barrier covers its output)
        GfxhostSgsr2Frame sf = {.ctx = g_up.sg, .color = raw_view(col), .depth = post_view(&g_up.depth), .mv = mvv,
                                .out = post_view(&g_up.out), .out_f16 = g_up.out.format == PF, .render_w = rw, .render_h = rh, .jitter_x = in.jx, .jitter_y = in.jy,
                                .fov_y = fov, .depth_inverted = inv, .reset = fr.reset};
        gfxhost__sgsr2_record(cb, &sf);
    } else {
        rec_call(cb, g_up.f3 ? gfxhost__fsr3_record : gfxhost__up_record, &fr, sizeof fr);   // (ASR or FSR 3.1: one frame record)
        // ASR: no barrier here (post_process's last one covers its output; the timestamp waits for all earlier work anyway)
        if (g_up.f3) BAR_FULL(cb, B_D11);
    }
    if (timed) up_ts(cb, 2);
    return post_view(&g_up.out);
}

// a blit of the whole of s (sw x sh) onto the whole of d (dw x dh), linear when it scales; full barriers around it
static void inframe_blit(VkCommandBuffer cb, TexBackend *s, uint32_t sw, uint32_t sh, TexBackend *d, uint32_t dw, uint32_t dh) {
    BAR_FULLM(cb, B_D11, "lib: inframe blit %ux%u -> %ux%u", sw, sh, dw, dh);
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(int32_t)sw, (int32_t)sh, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(int32_t)dw, (int32_t)dh, 1}}};
    rec_CmdBlitImage(cb, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl,
                     sw == dw && sh == dh ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    BAR_FULL(cb, B_D11);
}

// (exec_copy.c pass_skip_up; scene / UI split S3, research/scene-ui-split-20261129.md) the in-frame upscale, inside the
// game's frame with its pass ended: src's contents (sw x sh, the scene's image after the game's tonemap) into dst's
// (dw x dh, a UI image at the window's size) in one step. Temporal upscaler on (its row; the vectors of this frame's
// velocity passes): it alone, no AA (owner 11-29: the temporal upscaler anti-aliases). Else AA at the scene's size
// (fxaa.frag), then FSR 1 EASU + RCAS when the Upscaler row is fsr1, GSR 1 (one pass, its own sharpen) when it is gsr1,
// else a linear blit. The present then shows dst at its size: post_process upscales nothing more. aa false (pass rule
// action "up:noaa"): no fxaa.frag, FSR 1, GSR 1 or the blit alone. False: nothing recorded (the caller copies instead).
bool vk_inframe_up(VkCommandBuffer cb, TexBackend *src, uint32_t sw, uint32_t sh, TexBackend *dst, uint32_t dw, uint32_t dh, bool aa) {
    if (sw > 16384 || sh > 16384 || dw > 16384 || dh > 16384) return false;
    GPM(cb, "lib: inframe up (blit + post) %ux%u -> %ux%u", sw, sh, dw, dh);
    TexBackend *in = post_image(5, sw, sh, P8), *out = in;   // (RGBA8: what the post passes and the upscalers take)
    inframe_blit(cb, src, sw, sh, in, sw, sh);
    bool up = dw > sw + 1 || dh > sh + 1;
    bool temporal = false;
    if (__builtin_expect(gfxhost__temporal_on != 0, 0) && up) {
        mv_inputs_lag = 0;   // (this frame's vectors: its velocity passes ran before this pass)
        temporal = up_prepare(in, sw, sh, dw, dh, true, false);
        if (temporal && up_run(cb, in, in)) out = &g_up.out;   // (ASR / FSR 3.1: the Sharpness row through their own sharpness)
        else temporal = false;
        mv_inputs_lag = 1;
    }
    // the Sharpness row (the table above): RCAS stops of this frame's sharpen, < 0: none
    int lv = sharp_level();   // (the scene's upscale: the game row)
    sharp_split_frame = true;
    float st = -1.0f;
    bool fsr = false, gsr = false;
    if (temporal && g_up.sg) {   // (SGSR2: no sharpen of its own; a level adds one RCAS pass after it)
        st = sharp_extra_stops(lv);
        if (st >= 0) out = sharp_rcas(cb, post_view(&g_up.out), 8, g_up.out.width, g_up.out.height, st, false);
    }
    if (!temporal) {
        TexBackend *a = in;
        if (aa) {
            float m[8] = {1.0f / sw, 1.0f / sh, (float)sw, (float)sh};
            a = post_image(6, sw, sh, P8);
            VkImageView ai[3] = {post_view(in)};
            post_pass(cb, "fxaa.frag", ai, 1, a, m, false);
        }
        out = a;
        fsr = up && gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_FSR1;
        gsr = up && gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_GSR1;
        st = fsr ? sharp_fsr1_stops(lv) : sharp_extra_stops(lv);   // (GSR 1 sharpens itself: as bilinear, low+ only)
        if (gsr) {   // (GSR 1: one pass, its own edge sharpen)
            TexBackend *e = post_image(7, dw, dh, P8);
            float pg[8] = {1.0f / sw, 1.0f / sh, (float)sw, (float)sh, (float)dw, (float)dh, 1, 1};
            VkImageView gi[3] = {post_view(a)};
            post_pass(cb, "gsr1.frag", gi, 1, e, pg, false);
            out = e;
        } else if (fsr) {
            float iw = (float)sw, ih = (float)sh;
            TexBackend *e = post_image(7, dw, dh, P8);
            float pe[8] = {iw / dw, ih / dh, 0.5f * iw / dw - 0.5f, 0.5f * ih / dh - 0.5f, iw, ih};
            VkImageView ei[3] = {post_view(a)};
            post_pass(cb, "easu.frag", ei, 1, e, pe, false);
            out = e;
        } else if (up && st >= 0) {   // (the blit's bilinear upscale as a pass, so the RCAS below reads the upscaled image)
            TexBackend *u = post_image(7, dw, dh, P8);
            float pu[8] = {1.0f / dw, 1.0f / dh};
            VkImageView ui[3] = {post_view(a)};
            post_pass(cb, "upbil.frag", ui, 1, u, pu, false);
            out = u;
        }
        if (st >= 0) out = sharp_rcas(cb, post_view(out), 8, out->width, out->height, st, false);   // (auto fsr1: 0.2 stops, as before)
    }
    inframe_blit(cb, out, out->width, out->height, dst, dw, dh);
    static uint32_t psw, psh, pdw, pdh;
    static int pm = -1;
    static float pst = -2.0f;
    int mode = temporal ? (g_up.sg ? 3 : g_up.f3 ? 4 : 2) : fsr ? (aa ? 1 : 6) : gsr ? (aa ? 7 : 8) : aa ? 0 : 5;
    static const int fa_kind[] = {FA_K_AA_LINEAR, FA_K_AA_FSR1, FA_K_ASR, FA_K_SGSR2, FA_K_FSR3, FA_K_LINEAR, FA_K_FSR1, FA_K_AA_GSR1, FA_K_GSR1};
    fa_note_inframe(sw, sh, dw, dh, fa_kind[mode]);   // (the frame audit: frame_audit.h)
    if (sw != psw || sh != psh || dw != pdw || dh != pdh || mode != pm || st != pst) {
        static const char *const mn[] = {"aa + blit", "aa + fsr1", "asr", "sgsr2", "fsr3", "blit (no aa)", "fsr1 (no aa)", "aa + gsr1",
                                         "gsr1 (no aa)"};
        char rs[32] = "";
        bool f1 = mode == 1 || mode == 6;
        if (st >= 0 && !f1) snprintf(rs, sizeof rs, " + rcas %.1f stops", st);
        else if (f1 && st != 0.2f) snprintf(rs, sizeof rs, st < 0 ? " (rcas off)" : " (rcas %.1f stops)", st);
        LOG("[split-up] in-frame upscale: %ux%u (game image fmt %d) -> %ux%u (fmt %d): %s%s\n", sw, sh, src->format, dw, dh, dst->format, mn[mode], rs);
        psw = sw, psh = sh, pdw = dw, pdh = dh, pm = mode, pst = st;
    }
    return true;
}

// The input upscale's images (vk_inframe_upin), kept until the size or format changes: 0 the input in the upscale's
// space, 1 after AA, 2 EASU, 3 RCAS (all RGBA16F: an HDR input keeps its range and precision), 4 the result in the
// input's format. The fused chain makes only 1 (with AA), 2 and 4.
static TexBackend *upin_image(int i, uint32_t w, uint32_t h, VkFormat f) {
    static TexBackend img[5];
    TexBackend *d = &img[i];
    if (d->image && (d->width != w || d->height != h || d->format != f)) vk_image_drop(d);
    if (!d->image) {
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1}, .mipLevels = 1,
                                .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &d->image, &d->mem, NULL) != VK_SUCCESS) { d->image = VK_NULL_HANDLE; return NULL; }
        if (d->mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, d->mem, &mi_); gfxhost__memtrace_note("image upin", mi_.size, -2); }
        d->format = f; d->width = w; d->height = h; d->depth = 1; d->layers = 1; d->levels = 1;
        d->samples = 1; d->aspect = VK_IMAGE_ASPECT_COLOR_BIT; d->base_type = VK_IMAGE_VIEW_TYPE_2D;
        vk_image_init_layout(vk_cmd(), d->image, d->aspect);
    }
    return d;
}

// (exec_copy.c pass_upin; scene / UI split L3) the input upscale at a composite draw that is kept: src's contents (sw x sh,
// the scene image the game's composite samples, before or after its tonemap) to dw x dh (the composite's target), in
// src's format. HDR-safe: a float input is brought into [0, 1) by a reversible tonemap (c / (1 + max(rgb)), per pixel,
// hue kept), upscaled there in RGBA16F, and brought back (c / (1 - max(rgb))): the upscaler's luma analysis sees a
// perceptual image and no value is clamped to 1. A UNORM input is upscaled as is. Spatial only: AA at the input's size
// (fxaa.frag, owner 11-29: AA before the upscale; noaa: none), FSR 1 EASU + RCAS; alpha is the input's, bilinear.
// Fused (default; NXGLUE_DEBUG_FEATURE=upin_fuse=0: a pass per step): the tonemap is applied per texel read in the first pass and its
// inverse in the sharpen, 3 passes with AA and 2 without (shaders.c upin_aa / upin_easu / upin_rcas).
// The temporal HDR path (S2b) is a later milestone. Returns the result's view (NULL: nothing recorded, the draw samples
// the input as before: an sRGB, integer or other unsupported format, a size past 16384).
VkImageView vk_inframe_upin(VkCommandBuffer cb, TexBackend *src, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, bool noaa) {
    if (sw > 16384 || sh > 16384 || dw > 16384 || dh > 16384 || !sw || !sh || !dw || !dh) return VK_NULL_HANDLE;
    VkFormat f = src->format;
    bool hdr = f == VK_FORMAT_R16G16B16A16_SFLOAT || f == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || f == VK_FORMAT_R32G32B32A32_SFLOAT ||
               f == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    bool ldr = f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
               f == VK_FORMAT_A2R10G10B10_UNORM_PACK32 || f == VK_FORMAT_R16G16B16A16_UNORM;
    static VkFormat refused;
    if (!hdr && !ldr) {
        if (refused != f) LOG("[split-upin] input format %d: no input upscale (sRGB, integer or other format); the draw samples it as is\n", f);
        refused = f;
        return VK_NULL_HANDLE;
    }
    VkFormat of = f;   // (the result in the input's format where it can be a colour target, else RGBA16F)
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, of, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) || !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
        of = VK_FORMAT_R16G16B16A16_SFLOAT;
    const VkFormat hf = VK_FORMAT_R16G16B16A16_SFLOAT;
    static int fuse = -1;
    if (fuse < 0) {
        const char *ev = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:upin_fuse");
        fuse = !ev || atoi(ev) != 0;
    }
    // (fused chain only) the upscaler: FSR 1 (EASU + RCAS) or, the Upscaler row gsr1 or NXGLUE_DEBUG_TEST=upin_upscaler=gsr1, GSR 1 (one pass with its own
    // edge sharpen: no RCAS, the last pass is upin_out); FSR 1 in half precision where g_vk.easu_f16 (NXGLUE_DEBUG_FEATURE=easu_fp16)
    static int gsr_env = -1;
    if (gsr_env < 0) {
        const char *u = gfxhost__getenv("NXGLUE_DEBUG_TEST:upin_upscaler");
        gsr_env = u && !strcmp(u, "gsr1");
    }
    const bool gsr = gsr_env || gfxhost__option(GFXHOST_OPT_UPSCALER) == GFXHOST_UPSCALE_GSR1;   // (live: the row)
    const bool h16 = g_vk.easu_f16 && !gsr;
    static uint32_t psw, psh, pdw, pdh;
    static int pm = -1;
    int mode = (hdr ? 2 : 0) | (noaa ? 1 : 0) | (fuse ? 4 : 0) | (gsr ? 8 : 0) | (h16 ? 16 : 0);
    bool note = sw != psw || sh != psh || dw != pdw || dh != pdh || mode != pm;
    if (fuse) {
        // The fused chain: [AA + tonemap ->] EASU (+ tonemap without AA) -> RCAS + the tonemap's inverse + alpha, in the
        // input's format. Only the first pass waits for everything before it (the game wrote the input); the others and
        // the game's draw wait for the one image they read.
        TexBackend *b = noaa ? NULL : upin_image(1, sw, sh, hf), *e = upin_image(2, dw, dh, hf), *o = upin_image(4, dw, dh, of);
        if ((!noaa && !b) || !e || !o) return VK_NULL_HANDLE;
        VkImageView sv = raw_view(src);
        float iw = (float)sw, ih = (float)sh;
        float pe[8] = {iw / dw, ih / dh, 0.5f * iw / dw - 0.5f, 0.5f * ih / dh - 0.5f, iw, ih, hdr ? 1.0f : 0.0f};
        if (!noaa) {
            float m[8] = {0, 0, 0, 0, iw, ih, hdr ? 1.0f : 0.0f};
            VkImageView ai[3] = {sv}, ei[3] = {post_view(b)};
            gp_mark(cb, "upin: aa%s %ux%u", hdr ? " + tonemap" : "", sw, sh);
            post_pass(cb, "upin_aa.frag", ai, 1, b, m, false);
            post_after = b;
            if (gsr) {
                float pg[8] = {1.0f / sw, 1.0f / sh, iw, ih, (float)dw, (float)dh, 1, 1};
                gp_mark(cb, "upin: gsr1 %ux%u -> %ux%u", sw, sh, dw, dh);
                post_pass(cb, "gsr1.frag", ei, 1, e, pg, false);
            } else {
                gp_mark(cb, "upin: easu%s %ux%u -> %ux%u", h16 ? " fp16" : "", sw, sh, dw, dh);
                post_pass(cb, h16 ? "easu_h.frag" : "easu.frag", ei, 1, e, pe, false);
            }
        } else if (gsr) {   // (the input itself: its image's size, the contents' part in uv; HDR: upin_gsr1's tonemapped reads)
            VkImageView ei[3] = {sv};
            float pg[8] = {1.0f / src->width, 1.0f / src->height, (float)src->width, (float)src->height, (float)dw, (float)dh,
                           iw / src->width, ih / src->height};
            gp_mark(cb, "upin: gsr1%s %ux%u -> %ux%u", hdr ? " + tonemap" : "", sw, sh, dw, dh);
            post_pass(cb, hdr ? "upin_gsr1.frag" : "gsr1.frag", ei, 1, e, pg, false);
        } else {
            VkImageView ei[3] = {sv};
            gp_mark(cb, "upin: easu%s%s %ux%u -> %ux%u", h16 ? " fp16" : "", hdr ? " + tonemap" : "", sw, sh, dw, dh);
            post_pass(cb, h16 ? "upin_easu_h.frag" : "upin_easu.frag", ei, 1, e, pe, false);
        }
        float pr[8] = {exp2f(-0.2f), hdr ? 1.0f : 0.0f, (float)sw / src->width / dw, (float)sh / src->height / dh, (float)dw, (float)dh};   // (sharpness 0.2 stops, as at the present)
        VkImageView ri_[3] = {post_view(e), sv};
        post_after = e;
        if (gsr) {
            float po[8] = {1.0f / dw, 1.0f / dh, (float)sw / src->width, (float)sh / src->height, hdr ? 1.0f : 0.0f};
            gp_mark(cb, "upin: out%s %ux%u fmt %d", hdr ? " + inverse tonemap" : "", dw, dh, of);
            post_pass(cb, "upin_out.frag", ri_, 2, o, po, false);
        } else {
            gp_mark(cb, "upin: rcas%s%s + out %ux%u fmt %d", h16 ? " fp16" : "", hdr ? " + inverse tonemap" : "", dw, dh, of);
            post_pass(cb, h16 ? "upin_rcas_h.frag" : "upin_rcas.frag", ri_, 2, o, pr, false);
        }
        post_image_barrier(cb, o);   // (the result -> the game's draw that samples it; its pass start has the pass barrier too)
        gp_mark(cb, "upin: end (the game's draw follows)");
        if (note) {
            LOG("[split-upin] input upscale: %ux%u (fmt %d%s) -> %ux%u (fmt %d): %s%s%s, fused: %d passes\n", sw, sh, f, hdr ? ", HDR: reversible tonemap" : "",
                dw, dh, of, noaa ? "" : "aa + ", gsr ? "gsr1" : h16 ? "fsr1 (fp16)" : "fsr1",
                of != f ? " (result RGBA16F: the input's format is no colour target here)" : "", noaa ? 2 : 3);
            psw = sw, psh = sh, pdw = dw, pdh = dh, pm = mode;
        }
        return post_view(o);
    }
    // NXGLUE_DEBUG_FEATURE=upin_fuse=0: the chain as it was, a pass per step (5 with AA), each after a full barrier
    TexBackend *a = upin_image(0, sw, sh, hf), *b = noaa ? a : upin_image(1, sw, sh, hf), *e = upin_image(2, dw, dh, hf);
    TexBackend *r = upin_image(3, dw, dh, hf), *o = upin_image(4, dw, dh, of);
    if (!a || !b || !e || !r || !o) return VK_NULL_HANDLE;
    VkImageView sv = raw_view(src);
    float p0[8] = {hdr ? 1.0f : 0.0f, 0, 0, 0, (float)sw, (float)sh};
    VkImageView i0[3] = {sv};
    gp_mark(cb, "upin (5 passes): upin_in.frag");
    post_pass(cb, "upin_in.frag", i0, 1, a, p0, false);
    if (!noaa) {
        float m[8] = {1.0f / sw, 1.0f / sh, (float)sw, (float)sh};
        VkImageView ai[3] = {post_view(a)};
        gp_mark(cb, "upin (5 passes): fxaa.frag");
        post_pass(cb, "fxaa.frag", ai, 1, b, m, false);
    }
    float iw = (float)sw, ih = (float)sh;
    float pe[8] = {iw / dw, ih / dh, 0.5f * iw / dw - 0.5f, 0.5f * ih / dh - 0.5f, iw, ih};
    VkImageView ei[3] = {post_view(b)};
    gp_mark(cb, "upin (5 passes): easu.frag");
    post_pass(cb, "easu.frag", ei, 1, e, pe, false);
    float pr[8] = {exp2f(-0.2f), 0, 0, 0, (float)dw, (float)dh};   // (sharpness 0.2 stops, as at the present)
    VkImageView ri_[3] = {post_view(e)};
    gp_mark(cb, "upin (5 passes): rcas.frag");
    post_pass(cb, "rcas.frag", ri_, 1, r, pr, false);
    float po[8] = {1.0f / dw, 1.0f / dh, (float)sw / src->width, (float)sh / src->height, hdr ? 1.0f : 0.0f};
    VkImageView oi[3] = {post_view(r), sv};
    gp_mark(cb, "upin (5 passes): upin_out.frag");
    post_pass(cb, "upin_out.frag", oi, 2, o, po, false);
    vk_full_barrier(cb);   // (the result -> the game's draw that samples it)
    gp_mark(cb, "upin: end (the game's draw follows)");
    if (note) {
        LOG("[split-upin] input upscale: %ux%u (fmt %d%s) -> %ux%u (fmt %d): %sfsr1%s\n", sw, sh, f, hdr ? ", HDR: reversible tonemap" : "",
            dw, dh, of, noaa ? "" : "aa + ", of != f ? " (result RGBA16F: the input's format is no colour target here)" : "");
        psw = sw, psh = sh, pdw = dw, pdh = dh, pm = mode;
    }
    return post_view(o);
}

// the post passes' output this frame (NULL: the game image is presented as is); NXGLUE_DEBUG_SHOT=shot_at saves it too, as post_N.png
TexBackend *g_vk_post_out;
static int g_fa_post;   // (the frame audit: this frame's present upscaler, FA_K_*)
static VkImageView post_process(VkCommandBuffer cb, TexBackend *b, float fx, float fy, double ow_d, double oh_d, bool *upscaled,
                                bool rcas_present, bool *rcas_done) {
    VkImageView v = raw_view(b);
    g_vk_post_out = NULL;
    bool smaa = gfxhost__option(GFXHOST_OPT_ANTIALIAS) == GFXHOST_AA_SMAA;
    uint32_t ow = (uint32_t)lround(ow_d), oh = (uint32_t)lround(oh_d);
    if (ow > 16384) ow = 16384;
    if (oh > 16384) oh = 16384;
    uint32_t cw = (uint32_t)lroundf(b->width * fx), ch = (uint32_t)lroundf(b->height * fy);  // (the contents' size)
    int ups = gfxhost__option(GFXHOST_OPT_UPSCALER);
    bool fsr = ups == GFXHOST_UPSCALE_FSR1 && (ow > cw + 1 || oh > ch + 1);  // (an upscale only)
    bool gsr = ups == GFXHOST_UPSCALE_GSR1 && (ow > cw + 1 || oh > ch + 1);  // (GSR 1 in FSR 1's place: one pass, no RCAS)
    // (CONTRACTS §1.38) the temporal upscaler in place of SMAA + FSR 1 this frame: one int when it is off
    // (ext-hdr-post-float) an outside HDR frame kept above paper white (HDR output on): the post images R16G16B16A16_SFLOAT
    // (pf), RCAS and GSR 1 (which assume 0..1) as rcas_w / gsr1_w (the reversible tonemap in, its inverse out), the
    // temporal upscalers on its tonemapped copy into a float output, then the inverse (up_wide_in / up_wide_out).
    // SMAA's blend, EASU (clamped to its 4 nearest texels) and the scale filters keep values above 1 as they are.
    const bool wide = __builtin_expect(vk_hdr_wide_frame(), 0);
    const VkFormat pf = wide ? PF : P8;
    bool temporal = __builtin_expect(gfxhost__temporal_on != 0, 0) && (ow > cw + 1 || oh > ch + 1) && up_prepare(b, cw, ch, ow, oh, false, wide);
    if (temporal) smaa = fsr = gsr = false;
    // the Sharpness row (the table above): FSR 1's RCAS stops; the extra RCAS of the bilinear upscale (bil: then done as
    // a pass), of SGSR2 (below) and of an image at the native size (nat); < 0: none. Auto: all as before.
    // (split on: this image holds the UI, its upscale follows the UI sharpness row; never a native-size sharpen there,
    // which would sharpen the already sharpened scene again)
    bool split = sharp_split_frame;
    sharp_split_frame = false;
    int lv = split ? sharp_level_ui() : sharp_level();
    float fsr_st = sharp_fsr1_stops(lv), ex_st = sharp_extra_stops(lv);
    bool up = ow > cw + 1 || oh > ch + 1;
    bool bil = up && !fsr && !gsr && !temporal && ex_st >= 0, nat = !up && !split && ex_st >= 0;
    gfxhost__sv_win_lines(oh);   // (the UI sharpness row: 1440p / 1600p / 2160p windows; it acts when the UI image is below the window size)
    *upscaled = fsr || gsr || temporal || bil;
    g_fa_post = temporal ? (g_up.sg ? FA_K_SGSR2 : g_up.f3 ? FA_K_FSR3 : FA_K_ASR) : fsr ? FA_K_FSR1 : gsr ? FA_K_GSR1 : FA_K_LINEAR;
    static int rcas_pass = -1;
    if (rcas_pass < 0) rcas_pass = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:rcas_pass") && atoi(gfxhost__getenv("NXGLUE_DEBUG_FEATURE:rcas_pass"));
    // (the present's folded sharpen has AMD's 0.2 stops built in: Auto only; another level is a pass of its own; an HDR
    // frame above paper white: the pass, rcas_w)
    *rcas_done = !(fsr && rcas_present && !rcas_pass && lv == SHARP_AUTO && !wide);
    if (!smaa && !fsr && !gsr && !temporal && !bil && !nat) return v;
    extern void vk_frame_suspend(void);
    extern void vk_frame_resume(void);
    vk_frame_suspend();
    if (smaa) {  // SMAA 1x: luma edges -> blending weights -> neighbourhood blending
        float w = (float)b->width, h = (float)b->height;
        float m[8] = {1.0f / w, 1.0f / h, w, h};
        TexBackend *edges = post_image(0, b->width, b->height, P8), *weights = post_image(1, b->width, b->height, P8);
        TexBackend *out = post_image(2, b->width, b->height, pf);
        // Dynamic resolution: only the contents' part, and 64 pixels past it (the edge searches reach 2 x 16 pixels, so
        // the contents' pixels never read past it) - the window step's cost then scales with the factor like the game's
        post_area_w = cw + 64, post_area_h = ch + 64;
        // (g_vk.smaa_stencil, integrated GPUs) the weights only where the edge pass found edges (its shader discards
        // the others), as SMAA's reference integration does with a stencil
        TexBackend *sten = g_vk.smaa_stencil ? smaa_stencil_image(cb, b->width, b->height) : NULL;
        VkImageView in[3] = {v};
        post_pass_ex(cb, "smaa_edge.frag", in, 1, edges, m, true, sten, 1);
        VkImageView wi[3] = {post_view(edges), smaa_lut(0), smaa_lut(1)};
        post_pass_ex(cb, "smaa_weight.frag", wi, 3, weights, m, true, sten, 2);
        VkImageView bi[3] = {v, post_view(weights)};
        post_pass(cb, "smaa_blend.frag", bi, 2, out, m, false);
        post_area_w = post_area_h = 0;
        v = post_view(out);
        g_vk_post_out = out;
    }
    if (fsr) {
        float iw = (float)cw, ih = (float)ch;  // (EASU fetches texels of the contents: a larger texture needs no uv scale)
        TexBackend *e = post_image(3, ow, oh, pf);
        float pe[8] = {iw / ow, ih / oh, 0.5f * iw / ow - 0.5f, 0.5f * ih / oh - 0.5f, iw, ih};
        VkImageView ei[3] = {v};
        post_pass(cb, "easu.frag", ei, 1, e, pe, false);
        v = post_view(e);
        g_vk_post_out = e;
    }
    int bil_filt = 0;   // (the scale_filter row's kernel for that pass, SCALE_FILTER_*; 0 bilinear: upbil.frag)
    if (gsr) {   // Snapdragon GSR 1 (third_party/gsr1): upscale and edge sharpen in one pass, the contents' part to ow x oh
        float W = (float)b->width, H = (float)b->height;
        TexBackend *g = post_image(3, ow, oh, pf);
        float pg[8] = {1.0f / W, 1.0f / H, W, H, (float)ow, (float)oh, cw / W, ch / H};
        VkImageView gi[3] = {v};
        post_pass(cb, wide ? "gsr1_w.frag" : "gsr1.frag", gi, 1, g, pg, false);   // (gsr1_w: its 0..1 clamps on tonemapped values)
        v = post_view(g);
        g_vk_post_out = g;
    }
    if (bil) {   // (the present's bilinear upscale as a pass: the contents' part of the image to ow x oh)
        TexBackend *u = post_image(3, ow, oh, pf);
        float pu[8] = {(float)cw / ((float)b->width * ow), (float)ch / ((float)b->height * oh), 0, 0,
                       (float)cw / (float)b->width, (float)ch / (float)b->height, (float)ow, (float)oh};
        VkImageView ui[3] = {v};
        bil_filt = gfxhost__sv_scale_filter();
        if (bil_filt < 0 || bil_filt > SCALE_FILTER_AREA) bil_filt = 0;
        // (shaders.c UPSCALE_FILT_SRC: the present's kernel; static names: post_pipeline_kind caches by the name's pointer)
        static const char *const uf[] = {"upbil.frag", "upf1.frag", "upf2.frag", "upf3.frag", "upf4.frag", "upf5.frag"};
        post_pass(cb, uf[bil_filt], ui, 1, u, pu, false);
        v = post_view(u);
        g_vk_post_out = u;
    }
    bool sg_st = false;
    if (temporal) {   // (ASR / FSR 3.1 sharpen themselves: their RCAS at sharp_asr; SGSR2 has no sharpening pass)
        TexBackend *col = b;
        if (wide) {   // (up_wide_in: the frame tonemapped into [0, 1) for the upscaler, which assumes 0..1 as for SDR)
            float pt[8] = {0, 0, 0, 0, (float)b->width, (float)b->height};
            VkImageView ti[3] = {v};
            post_pass(cb, "hdr_tm.frag", ti, 1, &g_up.tin, pt, false);
            vk_full_barrier(cb);   // (its writes -> the upscaler's reads, fragment or compute)
            col = &g_up.tin;
        }
        VkImageView t = up_run(cb, b, col);
        if (t) v = t, g_vk_post_out = &g_up.out, sg_st = g_up.sg && ex_st >= 0;
        if (t && wide) {   // (up_wide_out: the tonemap undone, into a float post image at the output's size)
            TexBackend *o = post_image(10, g_up.out.width, g_up.out.height, PF);
            float pt[8] = {1, 0, 0, 0, (float)o->width, (float)o->height};
            VkImageView ti[3] = {t};
            post_pass(cb, "hdr_tm.frag", ti, 1, o, pt, false);
            v = post_view(o), g_vk_post_out = o;
        }
    }
    // (FSR 1 at AMD's 0.2 stops when Auto; every other path's RCAS at its level: one pass; GSR 1 sharpens itself, so
    // auto / off add none)
    float st = fsr ? (*rcas_done ? fsr_st : -1.0f) : bil || nat || sg_st || gsr ? ex_st : -1.0f;
    if (st >= 0) {
        uint32_t rw = nat ? b->width : temporal ? g_up.out.width : ow, rh = nat ? b->height : temporal ? g_up.out.height : oh;
        if (nat) post_area_w = cw + 1, post_area_h = ch + 1;   // (Dynamic resolution: only the contents' part)
        TexBackend *r = sharp_rcas(cb, v, nat ? 9 : 4, rw, rh, st, wide);
        post_area_w = post_area_h = 0;
        v = post_view(r);
        g_vk_post_out = r;
    }
    if (temporal) {
        // ASR's output (its last pass: a colour attachment; storage writes in its compute passes) -> the present's
        // fragment reads, and the window image's stores before vk_frame_suspend -> its load when it resumes
        VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                  .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                  .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                  .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT |
                                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
        rec_CmdPipelineBarrier2(cb, &di);
    } else
        vk_full_barrier(cb);
    vk_frame_resume();
    {
        static uint32_t piw, pih, pow_, poh;
        static int psm = -1, pfs = -1, ptm = -1, plv = -1, psp = -1, pbf = 0, pgs = -1, pwd = 0;
        if (b->width != piw || b->height != pih || ow != pow_ || oh != poh || smaa != psm || fsr != pfs || temporal != ptm || gsr != pgs ||
            lv != plv || (split != psp && lv != SHARP_AUTO) || bil_filt != pbf || wide != pwd) {
            static const char *const bn[] = {" bilinear", " nearest", " bicubic", " gaussian", " lanczos", " area"};
            char rs[48] = "";   // (Auto: the line as before)
            if (lv != SHARP_AUTO)
                snprintf(rs, sizeof rs, "%s%s%s", bil ? bn[bil_filt] : "", st >= 0 ? " rcas" : " no-rcas", split ? " (ui_sharpness)" : "");
            LOG("[post] %ux%u%s%s%s%s -> %ux%u%s%s\n", b->width, b->height, smaa ? " smaa" : "", fsr ? " fsr1" : "", gsr ? " gsr1" : "", temporal ? (g_up.sg ? " sgsr2" : g_up.f3 ? " fsr3" : " asr") : "", ow, oh, rs,
                wide ? " (HDR frame above paper white: float images)" : "");
        }
        piw = b->width; pih = b->height; pow_ = ow; poh = oh; psm = smaa; pfs = fsr; ptm = temporal; plv = lv; psp = split; pgs = gsr;
        pbf = bil_filt; pwd = wide;
    }
    return v;
}

// The game image as drawn into the window this frame (its view, the uv rect shown): NULL until vk_present_draw
// (device.c vk_frame_begin clears it)
VkImageView g_vk_scene_view;
float g_vk_scene_uv[4];

// 3D display output (VR V1 S1, stereo_pack.h; research/vr-v1-plan-20261202.md): this present's rows (settings_video.c
// gfxhost__sv_stereo), read once a present here; device.c reads them after vk_present_draw (a port's HUD layers once per
// eye, the window shot's check). Off (the default): one draw exactly as before; on: the game image once per eye.
StereoCfg g_vk_stereo;
static uint64_t stereo_n;     // the presents shown in 3D (the frame-sequential parity until S4b's vblank counter)
static float stereo_eye_w;    // the last eye's game width in window pixels (the shot check's expected shift)
static void stereo_rows(void) {
    extern void gfxhost__sv_stereo(int32_t v[5]);
    static int32_t seen[5] = {0, 0, -1, -1, 0};
    int32_t v[5];
    gfxhost__sv_stereo(v);
    g_vk_stereo = (StereoCfg){.mode = v[0], .format = v[1], .sep = v[2], .conv = v[3], .swap = v[4] != 0};
    if (__builtin_expect(memcmp(seen, v, sizeof seen) != 0, 0)) {
        if (v[0] || seen[0]) LOG("[stereo] mode %d format %d separation %d convergence %d swap %d (parallax %.4f of the eye width)\n",
                                 v[0], v[1], v[2], v[3], v[4], stereo_parallax(&g_vk_stereo, STEREO_TEST_INV_Z));
        memcpy(seen, v, sizeof seen);
    }
}
// The shift the window shot's halves should show (stereo_expected_shift for the eye's game width)
float vk_stereo_expected_shift(void) {
    return stereo_expected_shift(&g_vk_stereo, (int)(stereo_eye_w + 0.5f), STEREO_TEST_INV_Z);
}

// Inside the window image's rendering (device.c vk_frame_begin; a lazy begin's opens here): the game image into (vx, vy, vw, vh).
void vk_present_draw(VkCommandBuffer cb, TexBackend *b, float vx, float vy, float vw, float vh, const float pv[8]) {
    extern void vk_frame_open(void);   // (device.c: a lazy vk_frame_begin's rendering begins here, after the post passes)
    stereo_rows();
    if (__builtin_expect(g_rt_on > 0, 0)) { TexBackend *rv = rt_view_image(); if (rv) b = rv; }   // (exec_rt.c NXGLUE_DEBUG_TEST=rt_view: the debug view instead of the game image)
    if (!b || !b->image || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) { vk_frame_open(); return; }
    GPM(cb, "lib: present (post passes, scale, window draw)");
    if (tc_on > 0) tc_read(b, "a present");
    // Dynamic: the image occupies the top-left part of the texture; FSR maps that part to its whole output, otherwise
    // the present samples the part
    float fx = b->scalable && b->ax > 0 ? b->sx / b->ax : 1, fy = b->scalable && b->ay > 0 ? b->sy / b->ay : 1;
    bool upscaled = false, rcas_done = true;
    bool whole = pv[4] == 0 && pv[5] == 0 && pv[6] == 1 && pv[7] == 1;  // (no crop: the upscaled image lands 1:1)
    VkImageView src = post_process(cb, b, fx, fy, pv[6] > 0 ? vw / pv[6] : vw, pv[7] > 0 ? vh / pv[7] : vh, &upscaled, whole,
                                   &rcas_done);
    {   // (the frame audit, frame_audit.h: the presented contents (crop applied) against the game area, once per presented frame)
        extern uint64_t renderer_exec_frame(void);
        fa_present(renderer_exec_frame(), g_vk.sc_extent.width, g_vk.sc_extent.height, (uint32_t)lroundf(vw), (uint32_t)lroundf(vh),
                   (uint32_t)lroundf(b->width * fx * pv[6]), (uint32_t)lroundf(b->height * fy * pv[7]), b->scalable, g_fa_post);
    }
    // (the [video] scale_filter row: its kernel where the present scales the image itself; an upscaler's output lands
    // 1:1 and keeps the plain present)
    int filt = upscaled || !rcas_done ? 0 : gfxhost__sv_scale_filter();
    if (filt < 0 || filt > SCALE_FILTER_AREA) filt = 0;
    // NXGLUE_DITHER on / deband / grain: the blue-noise dither (grain: the grain) in the present, at one step of the
    // window image's format; deband: folded into the same present shader (deband-opt 12-04; no pass of its own). Not with
    // a scale_filter kernel in the present (filt > 0: present_f<N>.frag has no noise; the row then does nothing)
    int dmode = gfxhost__sv_dither();
    int dither = dmode && !filt ? dither_bits(g_vk.sc_format) : 0;
    bool db = dmode == 2 && !filt, grain = dmode == 3 && !filt;
    static bool bn_made;
    if ((dither || db) && !bn_made) {   // (the noise image's upload, once, outside the window image's rendering)
        extern void vk_frame_suspend(void);
        extern void vk_frame_resume(void);
        vk_frame_suspend();
        bluenoise_view();
        vk_frame_resume();
        bn_made = true;
    }
    {
        static int pd = -1;
        int dk = dmode | (filt && dmode ? 8 : 0);
        if (dk != pd) {   // (none while off from the start)
            if (pd >= 0 || dmode)
                LOG("[post] dither %s: %s%s\n", dmode == 3 ? "grain" : dmode == 2 ? "deband" : dmode ? "on" : "off",
                    !dmode ? "none (the HDR encode: its ordered dither)"
                    : filt ? "none in the present (the scale_filter kernel draws it)"
                    : dither ? (dither == 8 ? (grain ? "blue-noise grain, 8-bit window image" : "blue noise, 8-bit window image")
                                            : (grain ? "blue-noise grain, 10-bit window image" : "blue noise, 10-bit window image"))
                             : "blue noise in the HDR encode only (the window image is not 8/10-bit UNORM)",
                    db ? "; deband in the present" : "");
            pd = dk;
        }
    }
    vk_frame_open();   // (no post passes this frame: not begun yet)
    float pvc[8];
    memcpy(pvc, pv, sizeof pvc);
    if (!upscaled) { pvc[4] *= fx; pvc[5] *= fy; pvc[6] *= fx; pvc[7] *= fy; }
    pv = pvc;
    g_vk_scene_view = src;  // (the open menu's glare guard reads it: runtime/ui/plastic.mm)
    memcpy(g_vk_scene_uv, pv + 4, sizeof g_vk_scene_uv);
    VkPipeline p = present_pipeline_ex(g_vk.sc_format, !rcas_done, filt, dither, db, grain);
    VkDescriptorSet ds = vk_alloc_set(present_set_layout);
    VkDescriptorImageInfo ii[2] = {{vk_default_sampler(true), src, VK_IMAGE_LAYOUT_GENERAL},
                                   {vk_default_sampler(false), dither || db ? bluenoise_view() : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet w[2];
    for (uint32_t i = 0; i < 2; i++)
        w[i] = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = i, .descriptorCount = 1,
                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[i]);
    rec_UpdateDescriptorSets(dither || db ? 2 : 1, w);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &ds, 0, NULL);
    float pc[12];
    memcpy(pc, pv, 32);
    screen_filter_params(pc + 8);
    StereoPlan sp;   // (off: one draw into (vx, vy, vw, vh), du 0: the mono present's commands; 3D: one per eye, S1)
    stereo_plan(&g_vk_stereo, (int)g_vk.sc_extent.width, (int)g_vk.sc_extent.height, vx, vy, vw, vh, stereo_n, &sp);
    if (__builtin_expect(stereo_on(&g_vk_stereo), 0)) stereo_n++, stereo_eye_w = sp.vp[0].w;
    for (int i = 0; i < sp.n; i++) {
        VkViewport vp = {sp.vp[i].x, sp.vp[i].y, sp.vp[i].w, sp.vp[i].h, 0, 1};
        rec_CmdSetViewport(cb, 0, 1, &vp);
        pc[4] = pv[4] + sp.du[i] * pv[6];   // (the eye's shift: the crop's origin moved by du crop widths)
        if (filt) pc[9] = sp.vp[i].w, pc[10] = sp.vp[i].h;   // (present_f<N>.frag: the eye's window rectangle, for the texels-per-pixel ratio)
        rec_CmdPushConstants(cb, present_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48, pc);
        fullscreen_vertex_bind(cb);
        rec_CmdDraw(cb, 3, 1, 0, 0);
    }
    VkViewport full = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    rec_CmdSetViewport(cb, 0, 1, &full);
}

// Screenshot of a game texture (presented crop applied to build/frame_* shots), via the present shader into RGBA8.
// Only the part its contents occupy (Dynamic resolution: the top-left part; the rest holds older frames).
// renderer_read_texture_tex hands the pixels to sink instead of a PNG (capture: the frame digest, src/capture/).
static void save_png_sink(void *u, const uint8_t *rgba, uint32_t w, uint32_t h) { vk_save_png((const char *)u, rgba, w, h); }
void renderer_read_texture_tex(TexBackend *b, const char *path, void (*sink)(void *u, const uint8_t *rgba, uint32_t w, uint32_t h),
                               void *u);
void renderer_save_texture_tex(TexBackend *b, const char *path) { renderer_read_texture_tex(b, path, save_png_sink, (void *)path); }
// NXGLUE_DEBUG_SHOT=shot_at shots: the PNG is written on a thread of its own, so the frame is not held up by the encode (~150 ms
// for a 1080p image on x86; it was the periodic hitch of test routes with shots). The pixels are copied first; a shot
// still being written at exit is lost. No thread: written here as before.
typedef struct { char path[256]; uint32_t w, h; uint8_t px[]; } ShotJob;
static void *shot_job_run(void *a) { ShotJob *j = a; gfxhost__thread_name("nvnh-shot"); vk_save_png(j->path, j->px, j->w, j->h); free(j); return NULL; }
static void save_png_async_sink(void *u, const uint8_t *rgba, uint32_t w, uint32_t h) {
    ShotJob *j = malloc(sizeof *j + (size_t)w * h * 4);
    pthread_t t;
    pthread_attr_t at;
    if (j) {
        snprintf(j->path, sizeof j->path, "%s", (const char *)u);
        j->w = w, j->h = h;
        memcpy(j->px, rgba, (size_t)w * h * 4);
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        bool ok = pthread_create(&t, &at, shot_job_run, j) == 0;
        pthread_attr_destroy(&at);
        if (ok) return;
        free(j);
    }
    vk_save_png((const char *)u, rgba, w, h);
}
void renderer_save_texture_tex_async(TexBackend *b, const char *path) { renderer_read_texture_tex(b, path, save_png_async_sink, (void *)path); }
void renderer_read_texture_tex(TexBackend *b, const char *path, void (*sink)(void *u, const uint8_t *rgba, uint32_t w, uint32_t h),
                               void *u) {
    if (!b || !b->image || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) return;
    extern const float *vk_shot_crop(void);
    float crop[4] = {0, 0, 1, 1};
    if (strstr(path, "frame_")) memcpy(crop, vk_shot_crop(), sizeof crop);
    float fx = (float)content_extent((int)b->width, b->scalable, b->sx, b->ax) / (float)b->width;
    float fy = (float)content_extent((int)b->height, b->scalable, b->sy, b->ay) / (float)b->height;
    crop[0] *= fx; crop[1] *= fy; crop[2] *= fx; crop[3] *= fy;
    uint32_t w = (uint32_t)(b->width * crop[2]), h = (uint32_t)(b->height * crop[3]);
    if (!w || !h) return;
    vk_end_pass();
    VkImage img;
    VmaAllocation mem;
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &img, &mem, NULL));
    if (mem) { VmaAllocationInfo mi_; vmaGetAllocationInfo(g_vk.vma, mem, &mi_); gfxhost__memtrace_note("image exec.c:8216", mi_.size, -2); }
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D16);
    vk_image_init_layout(cb, img, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageViewCreateInfo vci = VKI(ImageViewCreateInfo, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    VkImageView tv;
    VK_CHECK(vkCreateImageView(g_vk.dev, &vci, NULL, &tv));
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = tv, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca);
    rec_CmdBeginRendering(cb, &ri);
    VkPipeline p = present_pipeline(VK_FORMAT_R8G8B8A8_UNORM);
    VkDescriptorSet ds = vk_alloc_set(present_set_layout);
    VkDescriptorImageInfo ii = {vk_default_sampler(true), raw_view(b), VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii);
    rec_UpdateDescriptorSets(1, &wr);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    float pv[12] = {renderer_origin_lower_left() && !strstr(path, "window") ? 1.0f : 0.0f, 0, 0, 0, crop[0], crop[1], crop[2], crop[3]};
    if (strstr(path, "frame_")) screen_filter_params(pv + 8);  // (shots of the game image: as shown)
    rec_CmdPushConstants(cb, present_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48, pv);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    BAR_FULL(cb, B_D16);
    VkSpan out = vk_readback((uint64_t)w * h * 4);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    rec_CmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    renderer_flush();
    vk_readback_sync((uint64_t)w * h * 4);
    sink(u, out.ptr, w, h);
    vkDestroyImageView(g_vk.dev, tv, NULL);
    vmaDestroyImage(g_vk.vma, img, mem);
}

// NXGLUE_DEBUG_LOG=log_frameskip=3 (frameskip_exec.h): texel 0 and the mean of a small RGBA32F target, read back (waits for the GPU)
bool fs_peek(TexBackend *b, float v[8]) {
    if (!b || !b->image || b->format != VK_FORMAT_R32G32B32A32_SFLOAT || (b->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) return false;
    uint32_t w = b->width, h = b->height;
    if (!w || !h || (uint64_t)w * h > 4096) return false;
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D16);
    VkSpan out = vk_readback((uint64_t)w * h * 16);
    VkBufferImageCopy c = {.bufferOffset = out.off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    rec_CmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, out.buf, 1, &c);
    BAR_FULL(cb, B_D16);
    renderer_flush();
    vk_readback_sync((uint64_t)w * h * 16);
    const float *f = (const float *)out.ptr;
    double s[4] = {0};
    for (uint32_t i = 0; i < w * h; i++) for (int k = 0; k < 4; k++) s[k] += f[i * 4 + k];
    for (int k = 0; k < 4; k++) v[k] = f[k], v[4 + k] = (float)(s[k] / (w * h));
    return true;
}

