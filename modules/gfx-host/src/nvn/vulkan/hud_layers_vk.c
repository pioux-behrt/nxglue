// HUD layers on the GPU (hud_layers_vk.h). One pipeline (attribute-less quads: 6 vertices from gl_VertexIndex, the
// rectangles and the alpha as push constants), one combined image sampler set per image (a pool of our own, sets
// written only while no command uses them), raw device memory (at most GFXHOST_HUD_IMAGES small images). The fragment
// shader filters by hand: bilinear between the source rectangle's texels with texelFetch, clamped to the rectangle, so
// an atlas never bleeds and scale 1 at whole pixels is exact. Premultiplied out, blended ONE / ONE_MINUS_SRC_ALPHA.
// Nothing here is made before the first upload.
// SPDX-License-Identifier: MIT
#include <stdlib.h>
#include <string.h>
#include "vk.h"
#include "record.h"
#include "shaders.h"
#include "../host.h"
#include "../maxwell/shader.h"
#include "hud_layers_vk.h"

void vk_hud_vertex_bind(VkCommandBuffer cb);  // exec.c

typedef struct {
    float fb[2], p0[2], p1[2], pad[2];
    float src[4];                    // u0, v0, u1, v1 (texels)
    float alpha, pad2[3];
} HlPC;
_Static_assert(sizeof(HlPC) == 64, "push constants");

static const char *hl_vs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 fb; vec2 p0; vec2 p1; vec2 pad; vec4 src; float alpha; } pc;\n"
    "layout(location = 0) out vec2 v_t;\n"
    "void main() {\n"
    "  uint k = uint(gl_VertexIndex) % 6u;\n"
    "  vec2 c = vec2(float(k == 1u || k == 3u || k == 4u), float(k == 2u || k == 4u || k == 5u));\n"
    "  gl_Position = vec4(mix(pc.p0, pc.p1, c) / pc.fb * 2.0 - 1.0, 0.0, 1.0);\n"
    "  v_t = mix(pc.src.xy, pc.src.zw, c);\n"
    "}\n";
static const char *hl_fs =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec2 fb; vec2 p0; vec2 p1; vec2 pad; vec4 src; float alpha; } pc;\n"
    "layout(set = 0, binding = 0) uniform sampler2D img;\n"
    "layout(location = 0) in vec2 v_t;\n"
    "layout(location = 0) out vec4 o;\n"
    "vec4 tap(ivec2 p, ivec2 lo, ivec2 hi) { vec4 c = texelFetch(img, clamp(p, lo, hi), 0); return vec4(c.rgb * c.a, c.a); }\n"
    "void main() {\n"
    "  ivec2 lo = ivec2(pc.src.xy), hi = ivec2(pc.src.zw) - 1;\n"
    "  vec2 t = v_t - 0.5, f = fract(t);\n"
    "  ivec2 i = ivec2(floor(t));\n"
    "  vec4 a = mix(tap(i, lo, hi), tap(i + ivec2(1, 0), lo, hi), f.x);\n"
    "  vec4 b = mix(tap(i + ivec2(0, 1), lo, hi), tap(i + ivec2(1, 1), lo, hi), f.x);\n"
    "  o = mix(a, b, f.y) * pc.alpha;\n"
    "}\n";

typedef struct {
    VkImage img;
    VkImageView view;
    VkDeviceMemory mem;
    VkDescriptorSet set;
    VkBuffer buf;                    // (a staging buffer: img etc. are NULL)
    uint64_t ver;
} HlGpuImage;
typedef struct { HlGpuImage g; uint64_t seq; } HlRetired;
#define HL_RETIRED 96

static HlGpuImage gimg[GFXHOST_HUD_IMAGES];
static HlRetired ret[HL_RETIRED];
static int nret;
static VkDescriptorSetLayout hl_dsl;
static VkDescriptorPool hl_pool;
static VkSampler hl_smp;
static VkPipelineLayout hl_layout;
static VkPipeline hl_pipe;
static VkFormat hl_pipe_fmt;
static bool hl_failed;

static void destroy(const HudGpuCtx *c, HlGpuImage *g) {
    if (g->view) vkDestroyImageView(c->dev, g->view, NULL);
    if (g->img) vkDestroyImage(c->dev, g->img, NULL);
    if (g->buf) vkDestroyBuffer(c->dev, g->buf, NULL);
    if (g->set) vkFreeDescriptorSets(c->dev, hl_pool, 1, &g->set);
    if (g->mem) vkFreeMemory(c->dev, g->mem, NULL);
    memset(g, 0, sizeof *g);
}
static void retire_done(const HudGpuCtx *c) {  // the retired copies the GPU is done with go
    uint64_t done = c->completed_seq();
    int k = 0;
    for (int i = 0; i < nret; i++) {
        if (ret[i].seq <= done) destroy(c, &ret[i].g);
        else ret[k++] = ret[i];
    }
    nret = k;
}
static void retire(const HudGpuCtx *c, HlGpuImage *g) {  // after the submission being recorded (it may use it)
    if (!g->img && !g->buf) return;
    if (nret == HL_RETIRED) {
        c->wait_seq(ret[0].seq);
        retire_done(c);
        if (nret == HL_RETIRED) c->wait_seq(c->pending_seq() - 1), retire_done(c);
    }
    if (nret < HL_RETIRED) ret[nret++] = (HlRetired){*g, c->pending_seq()};
    memset(g, 0, sizeof *g);
}

static uint32_t mem_type(const HudGpuCtx *c, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(c->phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits >> i & 1u) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

static bool base_init(const HudGpuCtx *c) {  // the set layout, the pool, the sampler, the pipeline layout
    if (hl_layout) return true;
    VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = 1, .pBindings = &b);
    if (vkCreateDescriptorSetLayout(c->dev, &li, NULL, &hl_dsl) != VK_SUCCESS) return hl_dsl = VK_NULL_HANDLE, false;
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, GFXHOST_HUD_IMAGES + HL_RETIRED};
    VkDescriptorPoolCreateInfo pi = VKI(DescriptorPoolCreateInfo,
                                     .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
                                     .maxSets = GFXHOST_HUD_IMAGES + HL_RETIRED, .poolSizeCount = 1, .pPoolSizes = &ps);
    if (vkCreateDescriptorPool(c->dev, &pi, NULL, &hl_pool) != VK_SUCCESS) return hl_pool = VK_NULL_HANDLE, false;
    VkSamplerCreateInfo si = VKI(SamplerCreateInfo, .magFilter = VK_FILTER_NEAREST,
                              .minFilter = VK_FILTER_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0);
    if (vkCreateSampler(c->dev, &si, NULL, &hl_smp) != VK_SUCCESS) return hl_smp = VK_NULL_HANDLE, false;
    VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HlPC)};
    VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = 1,
                                     .pSetLayouts = &hl_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &r);
    if (vkCreatePipelineLayout(c->dev, &ci, NULL, &hl_layout) != VK_SUCCESS) return hl_layout = VK_NULL_HANDLE, false;
    return true;
}

static VkShaderModule module(const HudGpuCtx *c, const char *src, int stage, const char *name) {
    size_t n = 0;
    uint32_t *spv = vk_glsl_to_spirv(src, stage, name, &n);
    if (!spv) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci = VKI(ShaderModuleCreateInfo, .codeSize = n * 4, .pCode = spv);
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(c->dev, &ci, NULL, &m) != VK_SUCCESS) m = VK_NULL_HANDLE;
    free(spv);
    return m;
}
static bool make_pipeline(const HudGpuCtx *c) {  // into the window image's format (a pipeline for an older one is left
    VkShaderModule vs = module(c, hl_vs, STAGE_VERTEX, "hudlayer.vert");   //  to the device's destroy, as the HUD's)
    VkShaderModule fs = module(c, hl_fs, STAGE_FRAGMENT, "hudlayer.frag");
    bool ok = false;
    if (vs && fs) {
        VkPipelineColorBlendAttachmentState cba = {.blendEnable = VK_TRUE, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
                                                   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                                   .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xF};
        VkFsPipe fp = {.dev = c->dev, .pcache = c->pcache, .vids = c->vids, .vs = vs, .fs = fs, .layout = hl_layout, .fmt = c->fmt,
                       .ncolor = 1, .cba = &cba};
        VkPipeline p;
        if (vk_fs_pipeline(&fp, &p) == VK_SUCCESS) hl_pipe = p, hl_pipe_fmt = c->fmt, ok = true;
    }
    if (vs) vkDestroyShaderModule(c->dev, vs, NULL);
    if (fs) vkDestroyShaderModule(c->dev, fs, NULL);
    return ok;
}

static void barrier(const HudGpuCtx *c, VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b = vk_color_layout_barrier(img, from, to);
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b);
    if (c->barrier2) c->barrier2(cb, &di);
    else rec_CmdPipelineBarrier2(cb, &di);
}
static bool fmt_srgb(VkFormat f) {
    return f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

// One image: device memory, the pixels through a staging buffer, its set. false: nothing is left made (logged)
static bool upload_one(const HudGpuCtx *c, VkCommandBuffer cb, const HudUpload *u, HlGpuImage *g, HlGpuImage *stage) {
    VkDeviceSize bytes = (VkDeviceSize)u->w * u->h * 4;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = bytes, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VkMemoryRequirements mr;
    if (vkCreateBuffer(c->dev, &bi, NULL, &stage->buf) != VK_SUCCESS) return stage->buf = VK_NULL_HANDLE, false;
    vkGetBufferMemoryRequirements(c->dev, stage->buf, &mr);
    VkMemoryAllocateInfo ai = VKI(MemoryAllocateInfo, .allocationSize = mr.size,
                               .memoryTypeIndex = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
    void *map = NULL;
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(c->dev, &ai, NULL, &stage->mem) != VK_SUCCESS) return stage->mem = VK_NULL_HANDLE, false;
    if (vkBindBufferMemory(c->dev, stage->buf, stage->mem, 0) != VK_SUCCESS ||
        vkMapMemory(c->dev, stage->mem, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS) return false;
    memcpy(map, u->px, (size_t)bytes);
    vkUnmapMemory(c->dev, stage->mem);
    VkFormat f = fmt_srgb(c->fmt) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;  // (the window's encoding: bytes in = bytes out)
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                            .extent = {u->w, u->h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    if (vkCreateImage(c->dev, &ci, NULL, &g->img) != VK_SUCCESS) return g->img = VK_NULL_HANDLE, false;
    vkGetImageMemoryRequirements(c->dev, g->img, &mr);
    ai.allocationSize = mr.size, ai.memoryTypeIndex = mem_type(c, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX) ai.memoryTypeIndex = mem_type(c, mr.memoryTypeBits, 0);
    if (vkAllocateMemory(c->dev, &ai, NULL, &g->mem) != VK_SUCCESS) return g->mem = VK_NULL_HANDLE, false;
    if (vkBindImageMemory(c->dev, g->img, g->mem, 0) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vi = VKI(ImageViewCreateInfo, .image = g->img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = f, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    if (vkCreateImageView(c->dev, &vi, NULL, &g->view) != VK_SUCCESS) return g->view = VK_NULL_HANDLE, false;
    VkDescriptorSetAllocateInfo sa = VKI(DescriptorSetAllocateInfo, .descriptorPool = hl_pool,
                                      .descriptorSetCount = 1, .pSetLayouts = &hl_dsl);
    if (vkAllocateDescriptorSets(c->dev, &sa, &g->set) != VK_SUCCESS) return g->set = VK_NULL_HANDLE, false;
    VkDescriptorImageInfo ii = {hl_smp, g->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w = VKI(WriteDescriptorSet, .dstSet = g->set, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii);
    vkUpdateDescriptorSets(c->dev, 1, &w, 0, NULL);   // (a new set: no command uses it yet)
    barrier(c, cb, g->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy cp = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {u->w, u->h, 1}};
    rec_CmdCopyBufferToImage(cb, stage->buf, g->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    barrier(c, cb, g->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g->ver = u->ver;
    return true;
}

void gfxhost__hud_layers_upload(const HudGpuCtx *c, VkCommandBuffer cb, HudLayerSnap *snap) {
    bool base = !hl_failed && base_init(c);
    if (!base && !hl_failed) LOG("[hud] HUD layers: the descriptor layout, pool or sampler could not be made: no HUD layers\n"), hl_failed = true;
    retire_done(c);
    for (int i = 0; i < snap->nup; i++) {
        HudUpload *u = &snap->up[i];
        if (base) {
            retire(c, &gimg[u->slot]);   // (the replaced copy)
            HlGpuImage g = {0}, st = {0};
            if (upload_one(c, cb, u, &g, &st)) gimg[u->slot] = g;
            else {
                static int nlog;
                if (nlog++ < 8) LOG("[hud] HUD layer image %ux%u: no GPU copy (out of memory?): not drawn\n", u->w, u->h);
                destroy(c, &g);   // (nothing of it was recorded: the copy is the last command)
            }
            retire(c, &st);   // (the staging buffer: after this submission)
        }
        free(u->px), u->px = NULL;
    }
    snap->nup = 0;
}

void gfxhost__hud_layers_record(const HudGpuCtx *c, VkCommandBuffer cb, const HudLayerSnap *snap) {
    if (nret) retire_done(c);
    for (uint32_t s = 0; s < GFXHOST_HUD_IMAGES; s++)
        if (gimg[s].img && gimg[s].ver != snap->ver[s] && snap->ver[s] == 0) retire(c, &gimg[s]);   // (freed)
    if (!snap->n || hl_failed || !hl_layout) return;
    if (!hl_pipe || hl_pipe_fmt != c->fmt) {
        if (!make_pipeline(c)) {
            LOG("[hud] the HUD layer pipeline could not be made: no HUD layers\n");
            hl_failed = true;
            return;
        }
    }
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hl_pipe);
    if (c->vids) vk_hud_vertex_bind(cb);
    VkViewport vp = {0, 0, (float)c->ext.width, (float)c->ext.height, 0, 1};
    VkRect2D sc = {{0, 0}, c->ext};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    uint32_t bound = UINT32_MAX;
    for (int i = 0; i < snap->n; i++) {
        const HudQuad *q = &snap->q[i];
        const HlGpuImage *g = &gimg[q->slot];
        if (!g->set || g->ver != q->ver) continue;   // (no GPU copy of that version: its upload failed)
        if (bound != q->slot) {
            rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, hl_layout, 0, 1, &g->set, 0, NULL);
            bound = q->slot;
        }
        HlPC pc = {.fb = {(float)c->ext.width, (float)c->ext.height}, .p0 = {q->x0, q->y0}, .p1 = {q->x1, q->y1},
                   .src = {q->u0, q->v0, q->u1, q->v1}, .alpha = q->alpha};
        rec_CmdPushConstants(cb, hl_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        rec_CmdDraw(cb, 6, 1, 0, 0);
    }
}

void gfxhost__hud_layers_gpu_release(const HudGpuCtx *c) {
    for (int i = 0; i < nret; i++) destroy(c, &ret[i].g);
    nret = 0;
    for (uint32_t s = 0; s < GFXHOST_HUD_IMAGES; s++) destroy(c, &gimg[s]);
    if (hl_pipe) vkDestroyPipeline(c->dev, hl_pipe, NULL), hl_pipe = VK_NULL_HANDLE;
    if (hl_layout) vkDestroyPipelineLayout(c->dev, hl_layout, NULL), hl_layout = VK_NULL_HANDLE;
    if (hl_smp) vkDestroySampler(c->dev, hl_smp, NULL), hl_smp = VK_NULL_HANDLE;
    if (hl_pool) vkDestroyDescriptorPool(c->dev, hl_pool, NULL), hl_pool = VK_NULL_HANDLE;
    if (hl_dsl) vkDestroyDescriptorSetLayout(c->dev, hl_dsl, NULL), hl_dsl = VK_NULL_HANDLE;
    hl_failed = false;
}
