// SPDX-License-Identifier: MIT
// gfx-host PICA200 Vulkan raster (pica-vk): shader modules (the vertex unit's program through sh_glsl, the carried
// raster.frag through fs_gen.c, both compiled by the caller's hook) and pipelines by state key.
// A pipeline holds the vertex module, the fragment form (the generic one, or specialised where the device fact says
// so), blend / logic op / write mask, depth and stencil tests and ops, culling and the attachments' formats; the
// viewport, scissor, blend constants and stencil masks / reference are set per draw.
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs (MIT, (c) 2026 fearkov), re-implemented in C.
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

static const VkCompareOp k_compare[8] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_EQUAL,
                                         VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_LESS, VK_COMPARE_OP_LESS_OR_EQUAL,
                                         VK_COMPARE_OP_GREATER, VK_COMPARE_OP_GREATER_OR_EQUAL};

VkShaderModule pvk_module(pica_vk *v, uint32_t stage, const char *glsl)
{
    uint32_t *words = NULL;
    size_t n = 0;
    if (v->cfg.compile(v->cfg.user, stage, glsl, &words, &n) || !words || !n) {
        free(words);
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n * 4,
                                   .pCode = words};
    VkShaderModule m = VK_NULL_HANDLE;
    if (vkCreateShaderModule(v->cfg.dev, &ci, NULL, &m) != VK_SUCCESS)
        m = VK_NULL_HANDLE;
    free(words);
    return m;
}

int pvk_pipe_init(pica_vk *v)
{
    VkDescriptorSetLayoutBinding b[6];
    for (uint32_t i = 0; i < 6; i++) {
        b[i] = (VkDescriptorSetLayoutBinding){.binding = i, .descriptorCount = 1,
                                              .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        b[i].descriptorType = i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                              : i == 4 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    }
    b[5].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutCreateInfo dl = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = 6, .pBindings = b};
    if (vkCreateDescriptorSetLayout(v->cfg.dev, &dl, NULL, &v->dsl) != VK_SUCCESS)
        return -1;
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &v->dsl};
    if (vkCreatePipelineLayout(v->cfg.dev, &pl, NULL, &v->layout) != VK_SUCCESS)
        return -1;
    v->fs_mod[0] = pvk_module(v, 1, pica_fs_text(0));
    v->fs_mod[1] = pvk_module(v, 1, pica_fs_text(1));
    v->pass_vs = pvk_module(v, 0, pica_fs_passthrough_vs());
    if (!v->fs_mod[0] || !v->fs_mod[1] || !v->pass_vs)
        return -1;
    if (pvk_image_make(v, &v->dummy, VK_FORMAT_R8G8B8A8_UNORM, 1, 1,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
        return -1;
    VkClearColorValue c = {.float32 = {0, 0, 0, 1}};
    VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(v->cmd, v->dummy.img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &rr);
    pvk_barrier(v);
    pica_fs_sampler s0 = {0};
    v->dummy_sampler = pvk_sampler_get(v, &s0);
    return v->dummy_sampler ? 0 : -1;
}

void pvk_pipe_free(pica_vk *v)
{
    VkDevice d = v->cfg.dev;
    for (uint32_t i = 0; i < v->npipes; i++)
        vkDestroyPipeline(d, v->pipes[i].pipe, NULL);
    v->npipes = 0;
    for (uint32_t i = 0; i < v->nvs; i++)
        if (v->vs[i].mod)
            vkDestroyShaderModule(d, v->vs[i].mod, NULL);
    v->nvs = 0;
    for (uint32_t i = 0; i < v->nsamplers; i++)
        vkDestroySampler(d, v->samplers[i].s, NULL);
    v->nsamplers = 0;
    for (int i = 0; i < 2; i++)
        if (v->fs_mod[i])
            vkDestroyShaderModule(d, v->fs_mod[i], NULL);
    if (v->pass_vs)
        vkDestroyShaderModule(d, v->pass_vs, NULL);
    pvk_image_free(v, &v->dummy);
    if (v->layout)
        vkDestroyPipelineLayout(d, v->layout, NULL);
    if (v->dsl)
        vkDestroyDescriptorSetLayout(d, v->dsl, NULL);
}

VkSampler pvk_sampler_get(pica_vk *v, const pica_fs_sampler *s)
{
    uint32_t key = s->wrap_s | s->wrap_t << 4 | s->mag_linear << 8 | s->min_linear << 9;
    for (uint32_t i = 0; i < v->nsamplers; i++)
        if (v->samplers[i].key == key)
            return v->samplers[i].s;
    if (v->nsamplers == PVK_SAMPLERS)
        return v->samplers[0].s;
    // the border is the shader's to draw: past the edge the sampler clamps
    static const VkSamplerAddressMode mode[4] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                                 VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                 VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
    VkSamplerCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                              .magFilter = s->mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                              .minFilter = s->min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                              .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                              .addressModeU = mode[s->wrap_s & 3], .addressModeV = mode[s->wrap_t & 3],
                              .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
    VkSampler out;
    if (vkCreateSampler(v->cfg.dev, &ci, NULL, &out) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    v->samplers[v->nsamplers].key = key;
    v->samplers[v->nsamplers++].s = out;
    return out;
}

// ---- the vertex unit -------------------------------------------------------------------------------------------
VkShaderModule pvk_vs_module(pica_vk *v, const pica_unit *u, const pica_outmap *om, int *cpu)
{
    // the program's hash only when its words changed (the unit's generation), not per draw
    if (!v->vs_gen_valid || v->vs_gen != u->code_gen) {
        v->vs_hash = pica_sh_hash(u->code, u->desc);
        v->vs_gen = u->code_gen;
        v->vs_gen_valid = 1;
    }
    for (uint32_t i = 0; i < v->nvs; i++) {
        pvk_vs *e = &v->vs[i];
        if (e->hash == v->vs_hash && e->entry == u->entry && !memcmp(&e->outmap, om, sizeof *om)) {
            *cpu = e->cpu;
            return e->mod;
        }
    }
    pvk_vs *e = v->nvs < PVK_VS_MODULES ? &v->vs[v->nvs++] : &v->vs[0];
    if (e->mod) {   // full: the oldest goes (pipelines made with it go too)
        pica_vk_flush(v);
        for (uint32_t i = 0; i < v->npipes; i++)
            vkDestroyPipeline(v->cfg.dev, v->pipes[i].pipe, NULL);
        v->npipes = 0;
        vkDestroyShaderModule(v->cfg.dev, e->mod, NULL);
    }
    memset(e, 0, sizeof *e);
    e->hash = v->vs_hash, e->entry = u->entry, e->outmap = *om;
    pica_sh_decode(u->code, u->desc, v->prog);
    v->prog_hash = v->vs_hash, v->prog_valid = 1;
    pica_sh_glsl_cfg gc = {.mode = PICA_SH_GLSL_VS, .set = 0, .binding = 5, .outmap = om};
    char *glsl = NULL, err[128];
    if (pica_sh_glsl(v->prog, u->entry, &gc, &glsl, NULL, err, sizeof err) == 0)
        e->mod = pvk_module(v, 0, glsl);
    free(glsl);
    e->cpu = !e->mod;
    v->stats.vs_modules++;
    *cpu = e->cpu;
    return e->mod;
}

// ---- pipelines ----------------------------------------------------------------------------------------------------
static uint64_t key_hash(const pvk_pipe_key *k)
{
    const uint8_t *p = (const uint8_t *)k;
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof *k; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static VkBlendFactor factor(uint32_t raw)
{
    // the PICA numbers its factors as Vulkan does; 15 reads as one
    raw &= 0xF;
    return raw == 15 ? VK_BLEND_FACTOR_ONE : (VkBlendFactor)raw;
}
static VkBlendOp blend_op(uint32_t raw) { raw &= 7; return raw > 4 ? VK_BLEND_OP_ADD : (VkBlendOp)raw; }

VkPipeline pvk_pipeline(pica_vk *v, const pvk_pipe_key *k)
{
    uint64_t h = key_hash(k);
    for (uint32_t i = 0; i < v->npipes; i++)
        if (v->pipes[i].hash == h && !memcmp(&v->pipes[i].key, k, sizeof *k))
            return v->pipes[i].pipe;
    if (v->npipes == PVK_PIPELINES) {   // full: start over (the batch first, it may use them)
        pica_vk_flush(v);
        for (uint32_t i = 0; i < v->npipes; i++)
            vkDestroyPipeline(v->cfg.dev, v->pipes[i].pipe, NULL);
        v->npipes = 0;
    }
    VkSpecializationMapEntry me[PICA_FS_CONSTANTS];
    for (uint32_t i = 0; i < PICA_FS_CONSTANTS; i++)
        me[i] = (VkSpecializationMapEntry){i, i * 4, 4};
    VkSpecializationInfo spec = {PICA_FS_CONSTANTS, me, sizeof k->frag, k->frag};
    int writes_depth = (k->frag[28] & PICA_FS_WRITES_DEPTH) != 0;
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = (VkShaderModule)(uintptr_t)k->vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = v->fs_mod[writes_depth], .pName = "main", .pSpecializationInfo = &spec}};
    VkVertexInputAttributeDescription at[16];
    uint32_t nat = k->cpu_vertices ? 6 : 16;
    for (uint32_t i = 0; i < nat; i++)
        at[i] = (VkVertexInputAttributeDescription){i, 0, VK_FORMAT_R32G32B32A32_SFLOAT, i * 16};
    VkVertexInputBindingDescription bd = {0, k->cpu_vertices ? PVK_VTX_CPU : PVK_VTX_GPU,
                                          VK_VERTEX_INPUT_RATE_VERTEX};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                               .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &bd,
                                               .vertexAttributeDescriptionCount = nat,
                                               .pVertexAttributeDescriptions = at};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1, .scissorCount = 1};
    // the image is top-down and the viewport flips it, which flips the winding: the reference's clockwise front
    // face is counter-clockwise here
    VkPipelineRasterizationStateCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = k->cull == 1 ? VK_CULL_MODE_FRONT_BIT : k->cull == 2 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkStencilOpState so = {.failOp = (VkStencilOp)(k->stencil_ops & 7),
                           .passOp = (VkStencilOp)((k->stencil_ops >> 8) & 7),
                           .depthFailOp = (VkStencilOp)((k->stencil_ops >> 4) & 7),
                           .compareOp = k_compare[k->stencil_func & 7]};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                .depthTestEnable = k->depth_test, .depthWriteEnable = k->depth_write,
                                                .depthCompareOp = k_compare[k->depth_func & 7],
                                                .stencilTestEnable = k->stencil_test, .front = so, .back = so};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = k->color_mask};
    if (k->blend) {
        ba.blendEnable = VK_TRUE;
        ba.colorBlendOp = blend_op(k->blend_func);
        ba.alphaBlendOp = blend_op(k->blend_func >> 8);
        ba.srcColorBlendFactor = factor(k->blend_func >> 16);
        ba.dstColorBlendFactor = factor(k->blend_func >> 20);
        ba.srcAlphaBlendFactor = factor(k->blend_func >> 24);
        ba.dstAlphaBlendFactor = factor(k->blend_func >> 28);
    }
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &ba};
    if (k->logic_op != 3 && v->logic_ops) {
        cb.logicOpEnable = VK_TRUE;
        cb.logicOp = (VkLogicOp)pica_fs_vk_logic_op(k->logic_op);
    }
    VkDynamicState dyn[6] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                             VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
                             VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 6, .pDynamicStates = dyn};
    VkFormat color = VK_FORMAT_R8G8B8A8_UNORM, depth = (VkFormat)k->depth_format;
    int stencil = depth == VK_FORMAT_D24_UNORM_S8_UINT || depth == VK_FORMAT_D32_SFLOAT_S8_UINT;
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &color,
                                        .depthAttachmentFormat = depth,
                                        .stencilAttachmentFormat = stencil ? depth : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                       .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                       .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb,
                                       .pDynamicState = &dy, .layout = v->layout};
    VkPipeline pipe;
    if (vkCreateGraphicsPipelines(v->cfg.dev, v->cfg.pcache, 1, &ci, NULL, &pipe) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    pvk_pipe *e = &v->pipes[v->npipes++];
    e->key = *k, e->hash = h, e->pipe = pipe;
    v->stats.pipelines++;
    return pipe;
}
