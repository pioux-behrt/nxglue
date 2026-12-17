// gfx-host: rotation on the present path (CONTRACTS §1.6 present_set rotation). Two turns, both
// clockwise quarter turns: the frame's GFXHOST_ROTATE_* places the game's picture on the target (the output as the
// user sees it), and the surface's currentTransform turns the target into the swapchain image, which is made with
// preTransform = currentTransform (pre-rotated: the compositor does nothing). Even turns are blits (a half turn
// flips both axes); odd turns are a draw: a triangle over the destination rectangle sampling the source
// (shaders/rotate.vert, .frag). Everything here runs on the frame's thread under pt_mu.
// SPDX-License-Identifier: MIT
#include "api.h"

#include "shaders/rotate_spv.h"

uint32_t gfxhost__turns_of_transform(uint32_t t) {   // VkSurfaceTransformFlagBitsKHR -> clockwise quarter turns
    switch (t) {
    case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_90_BIT_KHR: return 1;
    case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_180_BIT_KHR: return 2;
    case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: case VK_SURFACE_TRANSFORM_HORIZONTAL_MIRROR_ROTATE_270_BIT_KHR: return 3;
    default: return 0;
    }
}

void gfxhost__rot_fini(GfxhostInstance *inst) {
    VkDevice d = inst->vk.dev;
    for (uint32_t i = 0; i < inst->rot_npipe; i++) vkDestroyPipeline(d, inst->rot_pipe[i].p, NULL);
    inst->rot_npipe = 0;
    for (int i = 0; i < 2; i++)
        if (inst->rot_smp[i]) vkDestroySampler(d, inst->rot_smp[i], NULL), inst->rot_smp[i] = VK_NULL_HANDLE;
    if (inst->rot_pl) vkDestroyPipelineLayout(d, inst->rot_pl, NULL);
    if (inst->rot_dsl) vkDestroyDescriptorSetLayout(d, inst->rot_dsl, NULL);
    if (inst->rot_vs) vkDestroyShaderModule(d, inst->rot_vs, NULL);
    if (inst->rot_fs) vkDestroyShaderModule(d, inst->rot_fs, NULL);
    inst->rot_pl = VK_NULL_HANDLE, inst->rot_dsl = VK_NULL_HANDLE;
    inst->rot_vs = VK_NULL_HANDLE, inst->rot_fs = VK_NULL_HANDLE;
}

static int rot_init(GfxhostInstance *inst) {
    if (inst->rot_pl) return 0;
    if (inst->rot_failed) return -1;
    VkDevice d = inst->vk.dev;
    VkShaderModuleCreateInfo vs = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof gfxhost__rot_vs,
                                   .pCode = gfxhost__rot_vs};
    VkShaderModuleCreateInfo fs = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof gfxhost__rot_fs,
                                   .pCode = gfxhost__rot_fs};
    VkDescriptorSetLayoutBinding b = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo dl = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1,
                                          .pBindings = &b};
    VkPushConstantRange pc = {.stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .size = 32};
    VkResult r = vkCreateShaderModule(d, &vs, NULL, &inst->rot_vs);
    if (r == VK_SUCCESS) r = vkCreateShaderModule(d, &fs, NULL, &inst->rot_fs);
    if (r == VK_SUCCESS) r = vkCreateDescriptorSetLayout(d, &dl, NULL, &inst->rot_dsl);
    if (r == VK_SUCCESS) {
        VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &inst->rot_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
        r = vkCreatePipelineLayout(d, &pl, NULL, &inst->rot_pl);
    }
    for (int i = 0; i < 2 && r == VK_SUCCESS; i++) {
        VkFilter f = i ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = f, .minFilter = f,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f};
        r = vkCreateSampler(d, &si, NULL, &inst->rot_smp[i]);
    }
    if (r == VK_SUCCESS) return 0;
    gfxhost__rot_fini(inst);
    inst->rot_failed = 1;
    gfxhost__log(inst, GFXHOST_LOG_WARN, "frames: the rotation draw's shaders or layouts couldn't be made (VkResult %d): "
                 "quarter turns are not applied", (int)r);
    return -1;
}

static VkPipeline rot_pipe(GfxhostInstance *inst, uint32_t format) {
    for (uint32_t i = 0; i < inst->rot_npipe; i++)
        if (inst->rot_pipe[i].format == format) return inst->rot_pipe[i].p;
    if (inst->rot_npipe == GFXHOST__ROT_PIPES) return VK_NULL_HANDLE;   // (more output formats than a port has)
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = inst->rot_vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = inst->rot_fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkFormat f = (VkFormat)format;
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &f};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                       .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                       .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &ds,
                                       .layout = inst->rot_pl};
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(inst->vk.dev, inst->pcache, 1, &pi, NULL, &p) != VK_SUCCESS) return VK_NULL_HANDLE;
    inst->rot_pipe[inst->rot_npipe].format = format, inst->rot_pipe[inst->rot_npipe].p = p;
    inst->rot_npipe++;
    return p;
}

// Slot s's per-frame objects: its descriptor pool reset and the views of the last frame destroyed (its fence has been
// waited, so the GPU is done with them)
void gfxhost__rot_slot_reset(GfxhostInstance *inst, GfxhostPtSlot *s) {
    for (uint32_t i = 0; i < s->njunk; i++) vkDestroyImageView(inst->vk.dev, s->junk[i], NULL);
    s->njunk = 0;
    if (s->dpool) vkResetDescriptorPool(inst->vk.dev, s->dpool, 0);
}
void gfxhost__rot_slot_free(GfxhostInstance *inst, GfxhostPtSlot *s) {
    gfxhost__rot_slot_reset(inst, s);
    if (s->dpool) vkDestroyDescriptorPool(inst->vk.dev, s->dpool, NULL);
    s->dpool = VK_NULL_HANDLE;
}

// A view of img for this frame (destroyed when the slot comes round again); VK_NULL_HANDLE on failure
VkImageView gfxhost__rot_view(GfxhostInstance *inst, GfxhostPtSlot *s, VkImage img, uint32_t format) {
    if (s->njunk == GFXHOST__ROT_JUNK) return VK_NULL_HANDLE;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = (VkFormat)format,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView v = VK_NULL_HANDLE;
    if (vkCreateImageView(inst->vk.dev, &vi, NULL, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    s->junk[s->njunk++] = v;
    return v;
}

// Records src (view, layout, size sw x sh; rectangle sr = x0, y0, x1, y1 in pixels) turned q quarter turns clockwise
// into dst (view in COLOR_ATTACHMENT_OPTIMAL, format; rectangle dr). The caller has the barriers around it. 0: done
int gfxhost__rot_draw(GfxhostInstance *inst, GfxhostPtSlot *s, VkCommandBuffer cb, VkImageView srcv, VkImageLayout srcl,
                      uint32_t sw, uint32_t sh, const int32_t sr[4], VkImageView dstv, uint32_t dfmt,
                      const int32_t dr[4], uint32_t q, VkFilter filter) {
    if (rot_init(inst)) return -1;
    VkPipeline p = rot_pipe(inst, dfmt);
    if (!p) return -1;
    VkDevice d = inst->vk.dev;
    if (!s->dpool) {
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4};
        VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4,
                                         .poolSizeCount = 1, .pPoolSizes = &ps};
        if (vkCreateDescriptorPool(d, &pi, NULL, &s->dpool) != VK_SUCCESS) return s->dpool = VK_NULL_HANDLE, -1;
    }
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s->dpool,
                                      .descriptorSetCount = 1, .pSetLayouts = &inst->rot_dsl};
    if (vkAllocateDescriptorSets(d, &ai, &set) != VK_SUCCESS) return -1;
    VkDescriptorImageInfo ii = {.sampler = inst->rot_smp[filter == VK_FILTER_LINEAR], .imageView = srcv, .imageLayout = srcl};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
                              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vkUpdateDescriptorSets(d, 1, &w, 0, NULL);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = dstv,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRect2D area = {{dr[0], dr[1]}, {(uint32_t)(dr[2] - dr[0]), (uint32_t)(dr[3] - dr[1])}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    inst->vk.fn.CmdBeginRendering(cb, &ri);   // (r24: the core or KHR entry point)
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, inst->rot_pl, 0, 1, &set, 0, NULL);
    VkViewport vp = {(float)dr[0], (float)dr[1], (float)(dr[2] - dr[0]), (float)(dr[3] - dr[1]), 0.0f, 1.0f};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &area);
    struct { float rect[4]; int32_t q, pad[3]; } pc = {
        {(float)sr[0] / (float)sw, (float)sr[1] / (float)sh, (float)sr[2] / (float)sw, (float)sr[3] / (float)sh},
        (int32_t)(q & 3u), {0, 0, 0}};
    vkCmdPushConstants(cb, inst->rot_pl, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, &pc);
    vkCmdDraw(cb, 3, 1, 0, 0);
    inst->vk.fn.CmdEndRendering(cb);
    return 0;
}
