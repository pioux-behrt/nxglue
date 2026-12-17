// SPDX-License-Identifier: MIT
// gfx-host PICA200 Vulkan raster (pica-vk G4): display transfers between surfaces on the GPU, the screens, the
// render scale.
// - A display transfer from a cached colour surface (8x8 tiles) into linear rows (the LCD framebuffer case) is a blit:
//   the output becomes a linear surface at the render scale, drawn on the GPU; memory gets it only when the CPU reads.
//   Everything else (linear input, tiled output, overlapping ends, an input not on the GPU) stays on the CPU path.
// - A screen: the scanned-out buffer (a linear surface: the GPU's when a transfer drew it, else uploaded from memory)
//   turned upright by a compute pass into the caller's storage image. The panel scans the buffer column-major and
//   bottom to top: screen pixel (x, y) is buffer row x, column 239 - y (zakuro-core lib.rs screen read).
// - Widescreen (pica_vk_set_wide): the top screen's surfaces carry side margins (vk_surf.c); a transfer out of one
//   keeps them in its linear output where the output has the same shape (else it takes the centre), and the screen
//   pass reads the margins: the top screen is the wide rows across, a buffer without margins sits in the centre.
// Design after UprisingRecompiled zakuro-gpu (MIT, (c) 2026 fearkov), re-implemented in C.
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

// ---- display transfer on the GPU ---------------------------------------------------------------------------------
int pvk_transfer(void *user, uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags)
{
    pica_vk *v = user;
    uint32_t in_w = in_dims & 0xFFFF, in_h = in_dims >> 16;
    int flip = flags & 1, in_linear = (flags >> 1) & 1, crop = (flags >> 2) & 1;
    int out_tiled = in_linear != ((flags >> 5) & 1);
    if (in_linear || out_tiled)   // the GPU path: a tiled colour buffer into linear rows only
        return 0;
    uint32_t in_cf = pica_cf_from_raw((flags >> 8) & 7), out_cf = pica_cf_from_raw((flags >> 12) & 7);
    uint32_t down = (flags >> 24) & 3, sx = down ? 2 : 1, sy = down == 2 ? 2 : 1;
    uint32_t in_bpp = pica_cf_bpp(in_cf), out_bpp = pica_cf_bpp(out_cf);
    // the same sizes and the same flipped-and-cropped start as the CPU path (xfer.c)
    uint32_t out_w = (out_dims & 0xFFFF) / sx, out_h = (out_dims >> 16) / sy;
    uint32_t cw = out_w < in_w / sx ? out_w : in_w / sx, ch = out_h < in_h / sy ? out_h : in_h / sy;
    if (flip && crop) {
        uint32_t ow = out_dims & 0xFFFF;
        uint32_t cut = in_w > ow ? in_w - ow : 0;
        out += cut * (out_h ? out_h - 1 : 0) * out_bpp;
    }
    if (!cw || !ch)
        return 0;
    int si = -1;
    for (int i = 0; i < PVK_SURFACES; i++) {
        const pvk_surf *s = &v->surf[i];
        if (s->used && s->valid && !s->linear && !(s->fmt & PVK_DEPTH) && s->addr == in && s->fmt == in_cf &&
            s->width == in_w && s->height == in_h)
            si = i;
    }
    if (si < 0)
        return 0;
    uint64_t in_len = (uint64_t)in_w * in_h * in_bpp, out_len = (uint64_t)out_w * out_h * out_bpp;
    if ((uint64_t)out < in + in_len && (uint64_t)in < out + out_len)
        return 0;
    int full = cw == out_w && ch == out_h;
    v->surf[si].last_use = ++v->tick;   // (the newest: the output's slot never takes it)
    // (widescreen) the source's margins go on into the output when the output's own margin is the same rows scaled
    uint32_t ms = v->surf[si].mrg, md = pvk_wide_margin(v, out_w, out_h);
    int wide = ms && md && md * sy == ms;
    if (!wide)
        md = 0;
    int di = pvk_surface_ex(v, out, out_cf, out_w, out_h,
                            PVK_SURF_LINEAR | (full ? PVK_SURF_DISCARD : 0) | (wide ? PVK_SURF_WIDE : 0));
    if (di < 0)
        return 0;
    pvk_surf *s = &v->surf[si], *d = &v->surf[di];
    if (!s->used || s->addr != in || s->linear || s->mrg != ms) {   // (made room by dropping it: the CPU path reads memory)
        d->valid = d->gpu_dirty;
        return 0;
    }
    pvk_end_rendering(v);
    if (pvk_begin(v))
        return 0;
    int32_t sc = (int32_t)v->scale;
    // the source rows: all of them with the margins when they go on, else memory's (the centre)
    int32_t s0 = wide ? 0 : (int32_t)ms, s1 = wide ? (int32_t)(ch * sy + 2 * ms) : (int32_t)(ms + ch * sy);
    VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .srcOffsets = {{0, s0 * sc, 0}, {(int32_t)(cw * sx) * sc, s1 * sc, 1}},
                     .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}};
    // image row r = memory row r on both ends (+ the margin); flipped, input row y lands on output row out_h - 1 - y
    // (the margins are the same on both sides: a flip keeps memory's rows in the centre)
    int32_t mh = 2 * (int32_t)md;
    if (flip) {
        b.dstOffsets[0] = (VkOffset3D){0, ((int32_t)out_h + mh) * sc, 0};
        b.dstOffsets[1] = (VkOffset3D){(int32_t)cw * sc, (int32_t)(out_h - ch) * sc, 1};
    } else {
        b.dstOffsets[0] = (VkOffset3D){0, 0, 0};
        b.dstOffsets[1] = (VkOffset3D){(int32_t)cw * sc, ((int32_t)ch + mh) * sc, 1};
    }
    vkCmdBlitImage(v->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, d->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &b,
                   down ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    pvk_barrier(v);
    d->valid = 1;
    d->gpu_dirty = 1;
    v->stats.gpu_transfers++;
    return 1;
}

// ---- the render scale ----------------------------------------------------------------------------------------------
uint32_t pica_vk_scale(const pica_vk *v) { return v ? v->scale : 0; }

int pica_vk_set_scale(pica_vk *v, uint32_t s)
{
    if (!v)
        return -1;
    s = s < 1 ? 1 : s > 4 ? 4 : s;
    if (s == v->scale)
        return 0;
    pvk_surf_drop_all(v);   // (drawn pixels go to memory first; the next use makes each surface again at s)
    v->scale = s;
    v->stats.rescales++;
    return 0;
}

// ---- widescreen ------------------------------------------------------------------------------------------------------
uint32_t pica_vk_wide(const pica_vk *v) { return v ? v->wide : 0; }

int pica_vk_set_wide(pica_vk *v, uint32_t rows)
{
    if (!v || (rows && (rows <= 400u || rows > 1024u || (rows & 1u))))
        return -1;
    if (rows == v->wide)
        return 0;
    pvk_surf_drop_all(v);   // (drawn pixels go to memory first; the next use makes each surface again with its margins)
    v->wide = rows;
    return 0;
}

// ---- the screens ---------------------------------------------------------------------------------------------------
void pica_vk_screen_size(const pica_vk *v, uint32_t screen, uint32_t *w, uint32_t *h)
{
    uint32_t s = v ? v->scale : 1;
    *w = (screen ? 320u : v && v->wide ? v->wide : 400u) * s;
    *h = 240u * s;
}

// a.x, a.y: the screen image's size; a.z: the buffer's columns that show (240 x scale); a.w: the colour format
// (PICA_CF_*: its precision) | 0x100: no buffer (black); b.x: the image rows the screen starts before the buffer's
// first (widescreen: the screen's margin less the buffer's, x scale), b.y: the buffer image's rows
static const char scr_glsl[] =
    "#version 450\n"
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(set = 0, binding = 0) uniform sampler2D src;\n"
    "layout(set = 0, binding = 1, rgba8) uniform writeonly image2D dst;\n"
    "layout(push_constant) uniform P { ivec4 a; ivec4 b; } pc;\n"
    "uint q(uint u, uint bits) {\n"
    "    uint v = u >> (8u - bits);\n"
    "    return bits == 8u ? u : bits == 4u ? v * 17u : bits == 5u ? (v << 3) | (v >> 2) : (v << 2) | (v >> 4);\n"
    "}\n"
    "void main() {\n"
    "    ivec2 o = ivec2(gl_GlobalInvocationID.xy);\n"
    "    if (o.x >= pc.a.x || o.y >= pc.a.y) return;\n"
    "    vec4 c = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "    int row = o.x - pc.b.x;\n"
    "    if ((pc.a.w & 0x100) == 0 && row >= 0 && row < pc.b.y) {\n"
    "        uvec3 u = uvec3(texelFetch(src, ivec2(pc.a.z - 1 - o.y, row), 0).rgb * 255.0 + 0.5);\n"
    "        int f = pc.a.w & 7;\n"
    "        uvec3 b = f == 2 ? uvec3(5u, 6u, 5u) : f == 3 ? uvec3(5u) : f == 4 ? uvec3(4u) : uvec3(8u);\n"
    "        c.rgb = vec3(q(u.r, b.r), q(u.g, b.g), q(u.b, b.b)) / 255.0;\n"
    "    }\n"
    "    imageStore(dst, o, c);\n"
    "}\n";

int pvk_screen_init(pica_vk *v)
{
    VkDescriptorSetLayoutBinding b[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo dl = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = 2, .pBindings = b};
    if (vkCreateDescriptorSetLayout(v->cfg.dev, &dl, NULL, &v->scr_dsl) != VK_SUCCESS)
        return -1;
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &v->scr_dsl, .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(v->cfg.dev, &pl, NULL, &v->scr_layout) != VK_SUCCESS)
        return -1;
    VkShaderModule m = pvk_module(v, 2, scr_glsl);
    if (!m)
        return -1;
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = m, .pName = "main"},
        .layout = v->scr_layout};
    VkResult r = vkCreateComputePipelines(v->cfg.dev, v->cfg.pcache, 1, &ci, NULL, &v->scr_pipe);
    vkDestroyShaderModule(v->cfg.dev, m, NULL);
    return r == VK_SUCCESS ? 0 : -1;
}

void pvk_screen_free(pica_vk *v)
{
    if (v->scr_pipe)
        vkDestroyPipeline(v->cfg.dev, v->scr_pipe, NULL);
    if (v->scr_layout)
        vkDestroyPipelineLayout(v->cfg.dev, v->scr_layout, NULL);
    if (v->scr_dsl)
        vkDestroyDescriptorSetLayout(v->cfg.dev, v->scr_dsl, NULL);
    v->scr_pipe = VK_NULL_HANDLE, v->scr_layout = VK_NULL_HANDLE, v->scr_dsl = VK_NULL_HANDLE;
}

int pica_vk_screen(pica_vk *v, uint32_t screen, VkImageView dst)
{
    if (!v || screen > 1 || !dst)
        return -1;
    uint32_t rows = screen ? 320u : 400u, cf = 0, w, h;
    int si = -1;
    gfxhost_pica_fb fb;
    if (v->p && !gfxhost_pica_framebuffer(v->p, screen, &fb) && fb.left) {
        cf = pica_cf_from_raw(fb.format & 7);
        uint32_t bpp = pica_cf_bpp(cf), stride = fb.stride ? fb.stride : 240u * bpp;
        if (stride % bpp == 0 && stride / bpp >= 240u) {   // (other strides show black: a follow-up)
            // (widescreen) a transfer's output with margins is taken as it is; otherwise memory's rows
            int had = pvk_surf_find(v, fb.left, cf, stride / bpp, rows, 1);
            uint32_t wf = had >= 0 && v->surf[had].mrg ? PVK_SURF_WIDE : 0;
            si = pvk_surface_ex(v, fb.left, cf, stride / bpp, rows, PVK_SURF_LINEAR | wf);
        }
    }
    pvk_end_rendering(v);
    if (v->sets_used >= PVK_SETS)
        pica_vk_flush(v);
    if (pvk_begin(v))
        return -1;
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool = v->dpool, .descriptorSetCount = 1, .pSetLayouts = &v->scr_dsl};
    if (vkAllocateDescriptorSets(v->cfg.dev, &ai, &set) != VK_SUCCESS)
        return -1;
    v->sets_used++;
    VkDescriptorImageInfo src = {v->dummy_sampler, si >= 0 ? v->surf[si].im.view : v->dummy.view,
                                 VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo out = {VK_NULL_HANDLE, dst, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &src},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &out}};
    vkUpdateDescriptorSets(v->cfg.dev, 2, wr, 0, NULL);
    pica_vk_screen_size(v, screen, &w, &h);
    uint32_t smrg = screen == 0 && v->wide ? (v->wide - 400u) / 2u : 0u, bmrg = si >= 0 ? v->surf[si].mrg : 0u;
    int32_t pc[8] = {(int32_t)w, (int32_t)h, (int32_t)(240u * v->scale), (int32_t)(cf | (si < 0 ? 0x100u : 0u)),
                     ((int32_t)smrg - (int32_t)bmrg) * (int32_t)v->scale,
                     si >= 0 ? (int32_t)v->surf[si].im.h : 0, 0, 0};
    vkCmdBindPipeline(v->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v->scr_pipe);
    vkCmdBindDescriptorSets(v->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v->scr_layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(v->cmd, v->scr_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatch(v->cmd, (w + 7) / 8, (h + 7) / 8, 1);
    v->bound = VK_NULL_HANDLE;   // (a graphics bind may be needed again)
    pvk_barrier(v);
    v->stats.screens++;
    return 0;
}
