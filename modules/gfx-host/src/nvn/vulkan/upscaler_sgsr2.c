// gfx-host: the temporal upscaler's SGSR2 backend (upscaler.h; CONTRACTS §1.38). Snapdragon Game Super Resolution 2,
// its 2-pass fragment variant (Qualcomm's recommended one for mobile GPUs): third_party/sgsr2 (BSD-3-Clause; the two
// shaders with a small gfx-host patch, PROVENANCE), compiled at the context's creation by the library's GLSL compiler
// (shaders.c, as the FSR 1 passes: no shader compiler or Python at build time).
//
// Per frame, after up_run's input pass (the scene depth as R32F; the vectors as they are):
//   convert (render size): depth + vectors -> motion, depth clip (RGBA16F `mda`);
//   upscale (output size): history (last frame's, RGBA16F) + mda + the game image -> this frame's history and the
//   output (RGBA8, the image up_run returns). The two histories alternate.
// One image barrier between the passes (mda: colour attachment write -> fragment read). What it need not cover: the
// game image, scene depth and vectors (written before the frame's post passes: up_run's input pass barrier and
// vk_frame_begin's), last frame's history (post_process's last barrier, every frame). No sharpening pass.
// Allocations only in gfxhost__sgsr2_create (the context, its three images; the two pipelines once per process);
// a frame records two draws with the library's per-frame descriptor sets, nothing on the heap.
// SPDX-License-Identifier: MIT
#include "exec_int.h"
#include "upscaler.h"
#include "../temporal_math.h"

static const char k_convert_src[] =
#include "sgsr2_convert_frag.inc"
    ;
static const char k_upscale_src[] =
#include "sgsr2_upscale_frag.inc"
    ;

struct GfxhostSgsr2 {
    TexBackend mda, hist[2];   // RGBA16F: mda at the render size, the histories at the output's
    uint32_t rw, rh, ow, oh;
    uint64_t n;                // frames recorded (which history is this frame's)
};

// the push constants of both passes (third_party/sgsr2/gfxhost/*.frag `Push`; 32 bytes, post_layout's range)
typedef struct {
    float jitter[2];   // render pixels, y down (upstream jitterOffset)
    float scale[2];    // upstream scaleRatio: output / render width; min(20, (output / render area)^3)
    float fov_hor;     // upstream cameraFovAngleHor: tan(fov_y / 2) x render width / height
    float min_lerp;    // upstream minLerpContribution (0: the library has no still-camera signal)
    float reset;       // 1: drop the history this frame
    float depth_inv;   // 1: reversed depth (flipped in the convert pass)
} Sgsr2Push;
_Static_assert(sizeof(Sgsr2Push) == 32, "post_layout's push constant range is 32 bytes");

static VkPipeline g_convert, g_upscale;
static VkPipeline g_upscale_f;   // (ext-hdr-post-float) the upscale pass into an RGBA16F output, made at its first use
static bool g_tried, g_tried_f;

static VkPipeline sg_pipe(const char *src, const char *name, const VkFormat *fmts, uint32_t n) {
    VkPipelineLayout pl;
    VkDescriptorSetLayout sl;
    vk_post_layout(&pl, &sl);
    VkShaderModule fs = vk_compile_glsl(src, STAGE_FRAGMENT, name);
    if (!fs) return VK_NULL_HANDLE;
    VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = n, .pColorAttachmentFormats = fmts);
    VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
    VkPipelineColorBlendAttachmentState cba[2] = {{.colorWriteMask = 0xF}, {.colorWriteMask = 0xF}};
    VkFsPipe fp = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vk_builtin_shader("post.vert"), .fs = fs,
                   .layout = pl, .ri = &ri, .ds = &ds, .ncolor = n, .cba = cba};
    VkPipeline p;
    if (vk_fs_pipeline(&fp, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    vkDestroyShaderModule(g_vk.dev, fs, NULL);
    return p;
}

GfxhostSgsr2 *gfxhost__sgsr2_create(const GfxhostUpDesc *d, char *err, uint32_t errn) {
    if (!g_tried) {
        g_tried = true;
        static const VkFormat fc[1] = {VK_FORMAT_R16G16B16A16_SFLOAT};
        static const VkFormat fu[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM};
        g_convert = sg_pipe(k_convert_src, "sgsr2_convert.frag", fc, 1);
        g_upscale = sg_pipe(k_upscale_src, "sgsr2_upscale.frag", fu, 2);
    }
    if (!g_convert || !g_upscale) { snprintf(err, errn, "its pipelines failed (the shader log above)"); return NULL; }
    GfxhostSgsr2 *c = calloc(1, sizeof *c);
    if (!c) { snprintf(err, errn, "out of memory"); return NULL; }
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!vk_up_image(&c->mda, VK_FORMAT_R16G16B16A16_SFLOAT, d->max_render_w, d->max_render_h, u) ||
        !vk_up_image(&c->hist[0], VK_FORMAT_R16G16B16A16_SFLOAT, d->out_w, d->out_h, u) ||
        !vk_up_image(&c->hist[1], VK_FORMAT_R16G16B16A16_SFLOAT, d->out_w, d->out_h, u)) {
        gfxhost__sgsr2_destroy(c);
        snprintf(err, errn, "its images could not be made");
        return NULL;
    }
    c->rw = d->max_render_w, c->rh = d->max_render_h, c->ow = d->out_w, c->oh = d->out_h;
    return c;
}

void gfxhost__sgsr2_destroy(GfxhostSgsr2 *c) {
    if (!c) return;
    vk_image_drop(&c->mda);
    vk_image_drop(&c->hist[0]);
    vk_image_drop(&c->hist[1]);
    free(c);
}

static VkImageView sg_view(TexBackend *t) {
    static const VkComponentMapping id = {0};
    return vk_image_view(t, VK_IMAGE_VIEW_TYPE_2D, t->format, 0, 1, 0, 1, id, VK_IMAGE_ASPECT_COLOR_BIT);
}

// one fullscreen draw into att[0..n) (w x h) reading src[0..ns) at bindings 0..
static void sg_draw(VkCommandBuffer cb, VkPipeline p, const VkImageView *att, uint32_t n, const VkImageView *src, uint32_t ns,
                    uint32_t w, uint32_t h, const Sgsr2Push *pc) {
    VkPipelineLayout pl;
    VkDescriptorSetLayout sl;
    vk_post_layout(&pl, &sl);
    VkRenderingAttachmentInfo ca[2];
    for (uint32_t i = 0; i < n; i++)
        ca[i] = VKI(RenderingAttachmentInfo, .imageView = att[i], .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                    .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = n, .pColorAttachments = ca);
    rec_CmdBeginRendering(cb, &ri);
    VkDescriptorSet ds = vk_alloc_set(sl);
    VkDescriptorImageInfo ii[3];
    VkWriteDescriptorSet wr[3];
    for (uint32_t i = 0; i < ns; i++) {
        ii[i] = (VkDescriptorImageInfo){vk_default_sampler(true), src[i], VK_IMAGE_LAYOUT_GENERAL};
        wr[i] = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = i, .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[i]);
    }
    rec_UpdateDescriptorSets(ns, wr);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    rec_CmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *pc, pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
}

void gfxhost__sgsr2_record(VkCommandBuffer cb, const GfxhostSgsr2Frame *f) {
    GfxhostSgsr2 *c = f->ctx;
    if (!c) return;
    if (f->out_f16 && !g_tried_f) {   // (before any rendering begins)
        g_tried_f = true;
        static const VkFormat ff[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT};
        g_upscale_f = sg_pipe(k_upscale_src, "sgsr2_upscale_f.frag", ff, 2);
        if (!g_upscale_f) LOG("[sgsr2] the RGBA16F output's pipeline failed: no SGSR2 output for HDR frames\n");
    }
    VkPipeline up = f->out_f16 ? g_upscale_f : g_upscale;
    if (!up) return;
    Sgsr2Push pc;
    gfxhost__sgsr2_push(f->render_w, f->render_h, c->ow, c->oh, f->jitter_x, f->jitter_y, f->fov_y, f->reset, f->depth_inverted,
                        (float *)&pc);
    TexBackend *cur = &c->hist[c->n & 1], *prev = &c->hist[(c->n & 1) ^ 1];
    c->n++;
    VkImageView mda = sg_view(&c->mda);
    VkImageView in1[2] = {f->depth, f->mv};
    sg_draw(cb, g_convert, &mda, 1, in1, 2, f->render_w, f->render_h, &pc);
    VkImageMemoryBarrier2 ib = VKI(ImageMemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                   .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                   .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                                   .oldLayout = VK_IMAGE_LAYOUT_GENERAL, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = c->mda.image,
                                   .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED);
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib);
    rec_CmdPipelineBarrier2(cb, &di);
    VkImageView att[2] = {sg_view(cur), f->out};
    VkImageView in2[3] = {sg_view(prev), mda, f->color};
    sg_draw(cb, up, att, 2, in2, 3, c->ow, c->oh, &pc);
}
