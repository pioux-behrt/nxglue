// gfx-host: generic ambient occlusion at a matched pass (GFXHOST_PASS_RULES action "ao"; research/generic-ao-20261201.md).
// For games that ship no AO of their own: before the matched draw (a port picks the scene's first draw after its opaque
// geometry: its first transparent / fog draw), the scene image (the draw's colour target 0) is multiplied by a
// screen-space AO term computed from the scene depth (its depth target): Intel XeGTAO's main pass as fragment passes
// (third_party/xegtao, MIT; xegtao_ao.frag), at half size, normals from depth:
//   depth (half size, view depth) -> main (visibility) -> blur x -> blur y -> apply (multiply blend into the scene image)
// Once per frame and target (renderer_exec_frame), whatever number of draws the rule matches. The draw itself is made
// as usual after it. The AO applies in the linear scene, before the game's tone-map, so HDR output is unaffected.
//
// Profile value (the port's; never a library default): GFXHOST_AO = comma-separated key=value
//   fov=<deg>      vertical field of view (default 60; the temporal declaration's fov_y when the port made one)
//   near=, far=    the camera's planes (defaults 0.1 / 1000, or the temporal declaration's); radius is in the same units
//   depth=auto|std|rev   reversed depth: auto reads the depth test of the matched draw (GREATER / GEQUAL = reversed)
//   radius=<r>     effect radius in view units (default 1.0)   power=<p> final value power (2.2, XeGTAO's default)
//   strength=<s>   0..1 (1)   slices=<n> (2)   steps=<n> (3)   falloff=<f> (0.615, XeGTAO's default)
//   rt=on|off      ray-traced AO in place of XeGTAO's main pass while ray tracing is live (the RT setting; default off):
//                  exec_rt.c rt_ao_trace, radius in view units, rays=<n> a half-size pixel (1..16, default 4); the
//                  blur and apply passes are the same. Not live (off, probe not passed, nothing captured): XeGTAO.
// Allocations: four half-size images (kept until the size changes) and the pipelines (once per process / format).
// SPDX-License-Identifier: MIT
#include "exec_int.h"
#include "../temporal.h"
#include "../ao_par.h"
#include <math.h>

static const char k_ao_src[] =
#include "xegtao_ao_frag.inc"
    ;

static AoPar g_par;
static bool g_par_read;
uint64_t ps_aos;

static void ao_params(void) {
    if (g_par_read) return;
    g_par_read = true;
    AoPar p;
    ao_par_defaults(&p);
    GfxhostTemporal t;
    gfxhost__temporal_params(&t);   // (a port that declared its camera for the temporal upscaler: the same values)
    if (t.size && t.fov_y > 0) p.fov = t.fov_y * 57.29578f, p.nearp = t.camera_near, p.farp = t.camera_far;
    char bad[48];
    int nbad = ao_par_parse(&p, gfxhost__getenv("GFXHOST_AO"), bad, sizeof bad);   // (ao_par.c)
    if (nbad) LOG("[ao] GFXHOST_AO: %d key(s) not understood, first %s\n", nbad, bad);
    g_par = p;
    LOG("[ao] fov %.1f near %g far %g depth %s radius %g power %g strength %g slices %g steps %g falloff %g rt %s rays %g\n", p.fov,
        p.nearp, p.farp, p.depth == 2 ? "rev" : p.depth == 1 ? "std" : "auto", p.radius, p.power, p.strength, p.slices, p.steps,
        p.falloff, p.rt ? "on" : "off", p.rays);
}

// pipelines: passes 1-3 into RGBA16F (the library's own images), pass 4 into the scene image's format with a multiply blend
static VkPipeline ao_pipe(int pass, VkFormat fmt) {
    static struct { int pass; VkFormat f; VkPipeline p; } cache[8];
    static VkShaderModule fs[5];
    static bool failed[5];
    for (int i = 0; i < 8; i++) if (cache[i].p && cache[i].pass == pass && cache[i].f == fmt) return cache[i].p;
    if (failed[pass]) return VK_NULL_HANDLE;
    if (!fs[pass]) {
        static char src[sizeof k_ao_src + 64];
        snprintf(src, sizeof src, "#version 450\n#define AO_PASS %d\n%s", pass, k_ao_src);
        char nm[24];
        snprintf(nm, sizeof nm, "xegtao_ao_%d.frag", pass);
        fs[pass] = vk_compile_glsl(src, STAGE_FRAGMENT, nm);
        if (!fs[pass]) { failed[pass] = true; return VK_NULL_HANDLE; }
    }
    VkPipelineLayout pl;
    VkDescriptorSetLayout sl;
    vk_post_layout(&pl, &sl);
    VkPipelineRenderingCreateInfo ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt);
    VkPipelineDepthStencilStateCreateInfo ds = VKI(PipelineDepthStencilStateCreateInfo);
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xF};
    if (pass == 4)   // (dst x src on colour, alpha kept)
        cba = (VkPipelineColorBlendAttachmentState){.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ZERO,
              .dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR, .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
              .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0x7};
    VkFsPipe fp = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vk_builtin_shader("post.vert"), .fs = fs[pass],
                   .layout = pl, .ri = &ri, .ds = &ds, .ncolor = 1, .cba = &cba};
    VkPipeline p;
    if (vk_fs_pipeline(&fp, &p) != VK_SUCCESS) { failed[pass] = true; LOG("[ao] pass %d pipeline failed: AO off\n", pass); return VK_NULL_HANDLE; }
    for (int i = 0; i < 8; i++) if (!cache[i].p) { cache[i].pass = pass, cache[i].f = fmt, cache[i].p = p; break; }
    return p;
}

static VkImageView ao_view(TexBackend *t, VkImageAspectFlags asp) {
    static const VkComponentMapping id = {0};
    return vk_image_view(t, VK_IMAGE_VIEW_TYPE_2D, t->format, 0, 1, 0, 1, id, asp);
}

// one fullscreen draw into dst (w x h) reading src[0..2) at bindings 0, 1
static void ao_draw(VkCommandBuffer cb, VkPipeline p, VkImageView dst, uint32_t w, uint32_t h, const VkImageView src[2],
                    const VkSampler smp[2], const float pc[8]) {
    VkPipelineLayout pl;
    VkDescriptorSetLayout sl;
    vk_post_layout(&pl, &sl);
    BAR_FULLM(cb, B_D12, "lib: ao draw %ux%u", w, h);
    VkRenderingAttachmentInfo ca = VKI(RenderingAttachmentInfo, .imageView = dst, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca);
    rec_CmdBeginRendering(cb, &ri);
    VkDescriptorSet ds = vk_alloc_set(sl);
    VkDescriptorImageInfo ii[3];
    VkWriteDescriptorSet wr[3];
    for (uint32_t i = 0; i < 3; i++) {   // (binding 2 unused: given the first input so the set is complete)
        ii[i] = (VkDescriptorImageInfo){smp[i < 2 ? i : 0], src[i < 2 ? i : 0], VK_IMAGE_LAYOUT_GENERAL};
        wr[i] = VKI(WriteDescriptorSet, .dstSet = ds, .dstBinding = i, .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[i]);
    }
    rec_UpdateDescriptorSets(3, wr);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 0, NULL);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    rec_CmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
}

static bool ao_depth_fmt(VkFormat f) {
    return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32 ||
           f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D16_UNORM_S8_UINT;
}

static void ao_skip(const char *why) {
    static int n;
    if (n++ < 4) LOG("[ao] not applied: %s\n", why);
}

// (exec_draw.c, the "ao" action) before the matched draw, once per frame and target
void pass_ao(Prog *pr) {
    (void)pr;
    NvnTexture *dst = st.rt.ncolor ? st.rt.color[0] : NULL, *dep = st.rt.depth;
    static uint64_t last_frame;
    static NvnTexture *last_dst;
    uint64_t fr = renderer_exec_frame();
    if (!dst || (fr == last_frame && dst == last_dst)) return;
    if (!dep) { ao_skip("the matched draw has no depth target"); return; }
    ao_params();
    ctd_flush_tex(dst);
    ctd_flush_tex(dep);
    TexBackend *c = vk_tex(dst, true), *d = vk_tex(dep, true);
    if (!c || !d || !c->image || !d->image || c->dec.kind || d->samples > 1 || c->samples > 1) { ao_skip("unusable targets"); return; }
    if (!ao_depth_fmt(d->format) || !(c->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) { ao_skip("not a depth / colour pair"); return; }
    uint32_t cw = (uint32_t)content_extent((int)c->width, c->scalable, c->sx, c->ax), ch = (uint32_t)content_extent((int)c->height, c->scalable, c->sy, c->ay);
    uint32_t dw = (uint32_t)content_extent((int)d->width, d->scalable, d->sx, d->ax), dh = (uint32_t)content_extent((int)d->height, d->scalable, d->sy, d->ay);
    if (!cw || !ch || cw != dw || ch != dh) { ao_skip("the scene image and its depth differ in size"); return; }
    uint32_t hw = (cw + 1) / 2, hh = (ch + 1) / 2;
    VkFormat hf = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkPipeline p1 = ao_pipe(1, hf), p2 = ao_pipe(2, hf), p3 = ao_pipe(3, hf), p4 = ao_pipe(4, c->format);
    if (!p1 || !p2 || !p3 || !p4) return;
    static TexBackend img[3];   // view depth, visibility A, visibility B (half size)
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    for (int i = 0; i < 3; i++)   // (visibility A: also the ray-traced pass's storage image)
        if (!vk_up_image(&img[i], hf, hw, hh, u | (i == 1 && g_par.rt ? VK_IMAGE_USAGE_STORAGE_BIT : 0))) { ao_skip("its images could not be made"); return; }
    last_frame = fr, last_dst = dst;
    vk_end_pass();
    tc_read_tex(dep, "ambient occlusion reads it");
    tc_read_tex(dst, "ambient occlusion multiplies it");
    // reversed depth: the profile's, else the matched draw's depth test (GREATER / GEQUAL: NVN compare 5 / 7 as GL - 0x200)
    bool rev = g_par.depth == 2 || (!g_par.depth && st.ds[0] && (st.ds[2] == 5 || st.ds[2] == 7));
    float n = g_par.nearp, f = g_par.farp;
    float th_y = tanf(g_par.fov * 0.5f * 0.0174532925f), th_x = th_y * (float)cw / (float)ch;
    float dmul = n * f / (f - n), dadd = f / (f - n);
    VkCommandBuffer cb = vk_cmd();
    VkImageView dv = ao_view(d, VK_IMAGE_ASPECT_DEPTH_BIT), v0 = ao_view(&img[0], VK_IMAGE_ASPECT_COLOR_BIT),
                va = ao_view(&img[1], VK_IMAGE_ASPECT_COLOR_BIT), vb = ao_view(&img[2], VK_IMAGE_ASPECT_COLOR_BIT);
    VkSampler sn = vk_default_sampler(false), sm[2] = {sn, sn};
    float pc1[8] = {0, 0, dmul, dadd, 0, 0, 0, rev ? 1.0f : 0.0f};
    ao_draw(cb, p1, v0, hw, hh, (VkImageView[2]){dv, dv}, sm, pc1);
    float rtp[4] = {g_par.fov * 0.0174532925f, g_par.radius, g_par.rays, g_par.power};
    bool traced = g_par.rt && g_rt_on > 0 && rt_ao_trace(v0, va, hw, hh, rtp);   // (exec_rt.c; else XeGTAO's main pass)
    if (!traced) {
        float pc2[8] = {th_x, th_y, g_par.radius, g_par.power, g_par.slices, g_par.steps, g_par.falloff, 0};
        ao_draw(cb, p2, va, hw, hh, (VkImageView[2]){v0, v0}, sm, pc2);
    }
    float pcx[8] = {1, 0, 0, 0, 0, 0, 0, 0}, pcy[8] = {0, 1, 0, 0, 0, 0, 0, 0};
    ao_draw(cb, p3, vb, hw, hh, (VkImageView[2]){va, va}, sm, pcx);
    ao_draw(cb, p3, va, hw, hh, (VkImageView[2]){vb, vb}, sm, pcy);
    float pc4[8] = {0, 0, dmul, dadd, g_par.strength, 0, 0, rev ? 1.0f : 0.0f};
    ao_draw(cb, p4, ao_view(c, VK_IMAGE_ASPECT_COLOR_BIT), cw, ch, (VkImageView[2]){va, dv}, sm, pc4);
    BAR_FULL(cb, B_D12);
    st.rt_dirty = true;
    static int logged;
    if (logged++ < 2 || (traced && logged < 4)) LOG("[ao] applied: scene %ux%u (format %d), depth format %d (%s), AO at %ux%u, %s\n", cw, ch,
                          c->format, d->format, rev ? "reversed" : "standard", hw, hh, traced ? "ray traced" : "XeGTAO");
    ps_count(&ps_aos);
}
