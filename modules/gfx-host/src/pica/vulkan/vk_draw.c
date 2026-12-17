// SPDX-License-Identifier: MIT
// gfx-host PICA200 Vulkan raster (pica-vk): one draw. The vertices are fetched on the CPU (pica_vtx_*, sixteen input
// registers each) and shaded by the vertex unit's translated program, or shaded on the CPU by the reference
// interpreter where the translator refused the program (then the pass-through vertex form); strips and fans become
// a triangle list (pica_assemble); the fragment stages are the carried raster.frag. Geometry-shader draws are not
// drawn yet (counted as skipped; the CPU path through sh_ref's emit callback is the next step).
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs (MIT, (c) 2026 fearkov), re-implemented in C.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

enum { PICA_REG_FB_DEPTH_FORMAT = PICA_REG_DEPTH_BUFFER_FORMAT, PICA_REG_FB_COLOR_FORMAT = PICA_REG_COLOR_BUFFER_FORMAT };

static VkDeviceSize up(VkDeviceSize x, VkDeviceSize a) { return (x + a - 1) & ~(a - 1); }

static int32_t sext10(uint32_t v) { return (int32_t)((v & 0x3FF) << 22) >> 22; }

static float sem_default(uint32_t s) { return (s >= 8 && s < 12) || s == 16 ? 1.0f : 0.0f; }

// the six semantic vec4 of a vertex the CPU shaded
static void cpu_vertex(const pica_outmap *om, const pica_vec4 out[PICA_OUTPUTS], float sem[24])
{
    for (uint32_t s = 0; s < 24; s++) {
        uint32_t slot = om->slot[s];
        sem[s] = slot != 0xFF && (slot >> 2) < PICA_OUTPUTS ? out[slot >> 2][slot & 3] : sem_default(s);
    }
}

static int begin_rendering(pica_vk *v, int ci, int di)
{
    if (v->rendering && v->r_color == ci && v->r_depth == di)
        return 0;
    pvk_end_rendering(v);
    if (pvk_begin(v))
        return -1;
    pvk_surf *c = &v->surf[ci];
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = c->im.view,
                                    .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo da = ca;
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {c->im.w, c->im.h}},
                          .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    if (di >= 0) {
        pvk_surf *d = &v->surf[di];
        da.imageView = d->im.view;
        ri.pDepthAttachment = &da;
        if (d->im.format != VK_FORMAT_D16_UNORM)
            ri.pStencilAttachment = &da;
        // a depth buffer smaller than the colour one limits the area
        if (d->im.w < ri.renderArea.extent.width)
            ri.renderArea.extent.width = d->im.w;
        if (d->im.h < ri.renderArea.extent.height)
            ri.renderArea.extent.height = d->im.h;
    }
    vkCmdBeginRendering(v->cmd, &ri);
    v->rendering = 1, v->r_color = ci, v->r_depth = di;
    v->bound = VK_NULL_HANDLE;
    return 0;
}

void pvk_draw(void *user, gfxhost_pica *p, const pica_draw *d)
{
    pica_vk *v = user;
    v->p = p;
    const uint32_t *r = d->regs;
    uint32_t n = d->count;
    if (!n || n > PICA_MAX_DRAW_VERTICES)
        return;
    // geometry-shader draws: not yet (sh_ref's emit callback on the CPU is the next step)
    if ((r[PICA_REG_GEOSTAGE_CONFIG] & 3) == 2) {
        v->stats.skipped++;
        return;
    }
    // ---- target
    uint32_t dims = r[PICA_REG_FB_DIMENSIONS], w = dims & 0x7FF, h = ((dims >> 12) & 0x3FF) + 1;
    uint32_t caddr = (r[PICA_REG_COLOR_BUFFER_ADDR] & 0x0FFFFFFF) << 3;
    uint32_t cf = pica_cf_from_color_buffer(r[PICA_REG_FB_COLOR_FORMAT] >> 16);
    uint32_t daddr = (r[PICA_REG_DEPTH_BUFFER_ADDR] & 0x0FFFFFFF) << 3, df = r[PICA_REG_FB_DEPTH_FORMAT] & 3;
    int has_depth = daddr && df != 1;
    pica_fs_state st;
    pica_fs_state_read(r, has_depth, df == 3, &st);
    if (!v->logic_ops && !st.blend && st.logic_op == 6)   // without logic ops, keeping the colours = not writing them
        st.color_mask = 0;
    if (!st.color_mask && !st.depth_write && !(st.stencil_test && st.writable)) {
        v->stats.skipped++;
        return;
    }
    if (v->sets_used >= PVK_SETS)
        pica_vk_flush(v);
    int ci = pvk_surface(v, caddr, cf, w, h);
    if (ci < 0) {
        v->stats.skipped++;
        return;
    }
    int di = -1;
    if (st.uses_depth) {
        di = pvk_surface(v, daddr, PVK_DEPTH | df, w, h);
        if (di < 0)
            st.uses_depth = 0;
    } else if (v->rendering && v->r_color == ci) {
        di = v->r_depth;   // keep the open rendering; the draw leaves depth alone
    }
    // ---- textures (may flush the batch: before anything is staged in the ring)
    uint32_t enabled = 0;
    VkImageView views[3] = {v->dummy.view, v->dummy.view, v->dummy.view};
    VkSampler samplers[3] = {v->dummy_sampler, v->dummy_sampler, v->dummy_sampler};
    for (uint32_t u = 0; u < 3; u++) {
        if (!((r[PICA_REG_TEXTURE_CONFIG] >> u) & 1))
            continue;
        pica_tex_unit t;
        pica_tex_unit_read(r, u, &t);
        VkImageView view = pvk_texture(v, &t, ci);
        if (!view)
            continue;
        pica_fs_sampler fsamp;
        pica_fs_sampler_read(r, u, &fsamp);
        VkSampler smp = pvk_sampler_get(v, &fsamp);
        if (!smp)
            continue;
        views[u] = view, samplers[u] = smp;
        enabled |= 1u << u;
    }
    // the surfaces may have moved in the cache while the textures came up (an eviction drops images): look again
    ci = pvk_surface(v, caddr, cf, w, h);
    if (ci < 0)
        return;
    if (st.uses_depth)
        di = pvk_surface(v, daddr, PVK_DEPTH | df, w, h);
    else if (!(v->rendering && v->r_color == ci))
        di = -1;
    if (st.uses_depth && di < 0)
        st.uses_depth = 0;
    // ---- vertex stage
    pica_outmap om;
    pica_outmap_read(r, &om);
    int cpu = 0;
    VkShaderModule vsm = pvk_vs_module(v, d->vs, &om, &cpu);
    // ---- pipeline
    pvk_pipe_key k;
    memset(&k, 0, sizeof k);
    k.vs = (uint64_t)(uintptr_t)(cpu ? v->pass_vs : vsm);
    k.cpu_vertices = (uint32_t)cpu;
    uint32_t consts[PICA_FS_CONSTANTS];
    pica_fs_constants(r, enabled, st.writes_depth, consts);
    if (v->cfg.spec_constants)
        memcpy(k.frag, consts, sizeof consts);
    else
        pica_fs_generic(consts, k.frag);
    k.color_mask = st.color_mask;
    k.blend = st.blend;
    k.blend_func = st.blend ? st.blend_func : 0;
    k.logic_op = !st.blend && v->logic_ops ? st.logic_op : 3;
    if (di >= 0) {
        k.depth_format = (uint32_t)v->surf[di].im.format;
        if (st.uses_depth) {
            k.depth_test = st.depth_test, k.depth_write = st.depth_write, k.depth_func = st.depth_func;
            if (st.stencil_test && v->surf[di].im.format != VK_FORMAT_D16_UNORM) {
                k.stencil_test = 1;
                k.stencil_func = (r[PICA_REG_STENCIL_TEST] >> 4) & 7;
                k.stencil_ops = r[PICA_REG_STENCIL_OP] & 0x777;
            }
        }
    }
    k.cull = st.cull;
    VkPipeline pipe = pvk_pipeline(v, &k);   // may flush (a full cache): before the ring
    if (!pipe) {
        v->stats.skipped++;
        return;
    }
    // ---- vertices and indices
    uint32_t *idx = malloc(sizeof(uint32_t) * (size_t)n * 4);
    if (!idx)
        return;
    uint32_t *tri = idx + n;
    uint32_t nv = n;
    pica_vtx_plan plan;
    if (d->kind != PICA_DRAW_IMMEDIATE) {
        nv = pica_vtx_indices(r, &p->mem, d->kind == PICA_DRAW_ELEMENTS, idx);
        pica_vtx_plan_build(&plan, r, d->fixed);
    }
    uint32_t ntri = nv ? pica_assemble(d->topology == 3 ? 0 : d->topology, nv, tri) : 0;
    if (!ntri) {
        free(idx);
        return;
    }
    // ---- one block of the ring for everything this draw stages
    VkDeviceSize al = v->ubo_align > v->ssbo_align ? v->ubo_align : v->ssbo_align;
    if (al < 16)
        al = 16;
    VkDeviceSize vstride = cpu ? PVK_VTX_CPU : PVK_VTX_GPU;
    VkDeviceSize o_vtx = 0, o_idx = up(o_vtx + vstride * nv, al), o_vs = up(o_idx + 4ull * ntri, al),
                 o_fs = up(o_vs + PICA_SH_UBO_SIZE, al), o_tab = up(o_fs + PICA_FS_UBO_WORDS * 4, al),
                 total = o_tab + (VkDeviceSize)PICA_FS_TABLE_VEC2 * 8, base;
    if (pvk_ring(v, total, al, &base)) {
        free(idx);
        v->stats.skipped++;
        return;
    }
    uint8_t *m = v->ring.map + base;
    pica_vec4 in[PICA_INPUTS];
    if (!cpu) {
        for (uint32_t i = 0; i < nv; i++) {
            pica_vec4 *dst = (pica_vec4 *)(m + o_vtx + (VkDeviceSize)i * PVK_VTX_GPU);
            if (d->kind == PICA_DRAW_IMMEDIATE)
                pica_vtx_map_inputs(r, d->imm[i], dst);
            else
                pica_vtx_fetch(&plan, &p->mem, idx[i], dst);
        }
    } else {
        if (!v->prog_valid || v->prog_hash != v->vs_hash) {
            pica_sh_decode(d->vs->code, d->vs->desc, v->prog);
            v->prog_hash = v->vs_hash, v->prog_valid = 1;
        }
        pica_sh_state *s = calloc(1, sizeof *s);
        if (!s) {
            free(idx);
            return;
        }
        for (uint32_t i = 0; i < nv; i++) {
            if (d->kind == PICA_DRAW_IMMEDIATE)
                pica_vtx_map_inputs(r, d->imm[i], in);
            else
                pica_vtx_fetch(&plan, &p->mem, idx[i], in);
            memcpy(s->in, in, sizeof in);
            pica_sh_run(d->vs, v->prog, s);
            cpu_vertex(&om, (const pica_vec4 *)s->out, (float *)(m + o_vtx + (VkDeviceSize)i * PVK_VTX_CPU));
        }
        free(s);
        v->stats.draws_cpu_vs++;
    }
    memcpy(m + o_idx, tri, 4ull * ntri);
    free(idx);
    // the vertex form's uniforms: the unit's, the viewport and the depth map
    pica_sh_ubo(d->vs, 0, m + o_vs);
    pica_depth_map dm;
    pica_fs_depth_map(r, &dm);
    uint32_t xy = r[PICA_REG_VIEWPORT_XY];
    float vx = (float)sext10(xy), vy = (float)sext10(xy >> 16);
    float vw = pica_f24(r[PICA_REG_VIEWPORT_WIDTH]) * 2.0f, vh = pica_f24(r[PICA_REG_VIEWPORT_HEIGHT]) * 2.0f;
    // (widescreen) a top-screen target has mg rows with no memory on each side (image row = memory row + mg): a
    // viewport over all the buffer's rows widens into them, the vertex form scaling clip y by vh / (vh + 2 mg) (each
    // vertex keeps its pixel; the guest's frustum goes on into the sides); any other viewport only moves by mg
    float mg = (float)v->surf[ci].mrg, ys = 0.0f;
    int widen = mg > 0.0f && vy == 0.0f && fabsf(vh - (float)h) < 0.5f;
    if (widen)
        ys = vh / (vh + 2.0f * mg);
    float vp[8] = {vx, vy, vw, vh, dm.scale, dm.offset, ys, 0};
    memcpy(m + o_vs + PICA_SH_UBO_VP, vp, sizeof vp);
    pica_fs_ubo(p, r, enabled, (uint32_t *)(m + o_fs));
    // the tables: once per batch while they stay the same
    uint64_t tgen = pica_fs_tables_gen(p);
    if (!v->tables_staged || v->tables_gen != tgen) {
        pica_fs_tables(p, (float *)(m + o_tab));
        v->tables_at = base + o_tab, v->tables_gen = tgen, v->tables_staged = 1;
    }
    // ---- descriptors
    VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = v->dpool, .descriptorSetCount = 1, .pSetLayouts = &v->dsl};
    VkDescriptorSet set;
    if (vkAllocateDescriptorSets(v->cfg.dev, &dai, &set) != VK_SUCCESS) {
        v->stats.skipped++;
        return;
    }
    v->sets_used++;
    VkDescriptorImageInfo ii[3];
    for (int u = 0; u < 3; u++)
        ii[u] = (VkDescriptorImageInfo){samplers[u], views[u], VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bi[3] = {{v->ring.buf, base + o_fs, PICA_FS_UBO_WORDS * 4},
                                    {v->ring.buf, v->tables_at, (VkDeviceSize)PICA_FS_TABLE_VEC2 * 8},
                                    {v->ring.buf, base + o_vs, PICA_SH_UBO_SIZE}};
    VkWriteDescriptorSet wr[6];
    for (uint32_t i = 0; i < 6; i++) {
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set,
                                       .dstBinding = i, .descriptorCount = 1};
        if (i < 3) {
            wr[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            wr[i].pImageInfo = &ii[i];
        } else {
            wr[i].descriptorType = i == 4 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            wr[i].pBufferInfo = &bi[i - 3];
        }
    }
    vkUpdateDescriptorSets(v->cfg.dev, 6, wr, 0, NULL);
    // ---- record
    if (begin_rendering(v, ci, di))
        return;
    uint32_t sc = v->scale;
    VkViewport vpt = {.x = vx * (float)sc, .y = ((float)h - vy + mg) * (float)sc, .width = vw * (float)sc,
                      .height = -vh * (float)sc, .minDepth = st.depth_min, .maxDepth = st.depth_max};
    if (widen)
        vpt.y = ((float)h + 2.0f * mg) * (float)sc, vpt.height = -(vh + 2.0f * mg) * (float)sc;
    VkRect2D sci = {{0, 0}, {w * sc, (h + 2u * v->surf[ci].mrg) * sc}};
    uint32_t bc = r[PICA_REG_BLEND_COLOR], stt = r[PICA_REG_STENCIL_TEST];
    float bcf[4] = {(bc & 0xFF) / 255.0f, ((bc >> 8) & 0xFF) / 255.0f, ((bc >> 16) & 0xFF) / 255.0f,
                    ((bc >> 24) & 0xFF) / 255.0f};
    if (v->bound != pipe) {
        vkCmdBindPipeline(v->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        v->bound = pipe;
    }
    vkCmdSetViewport(v->cmd, 0, 1, &vpt);
    vkCmdSetScissor(v->cmd, 0, 1, &sci);
    vkCmdSetBlendConstants(v->cmd, bcf);
    vkCmdSetStencilCompareMask(v->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, (stt >> 24) & 0xFF);
    vkCmdSetStencilWriteMask(v->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, st.writable ? (stt >> 8) & 0xFF : 0);
    vkCmdSetStencilReference(v->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, (stt >> 16) & 0xFF);
    vkCmdBindDescriptorSets(v->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, v->layout, 0, 1, &set, 0, NULL);
    VkDeviceSize vo = base + o_vtx;
    vkCmdBindVertexBuffers(v->cmd, 0, 1, &v->ring.buf, &vo);
    vkCmdBindIndexBuffer(v->cmd, v->ring.buf, base + o_idx, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(v->cmd, ntri, 1, 0, 0, 0);
    v->stats.draws++;
    v->stats.wide_draws += widen;
    if (st.color_mask)
        v->surf[ci].gpu_dirty = 1;
    if (di >= 0 && st.uses_depth && (st.depth_write || (st.stencil_test && st.writable)))
        v->surf[di].gpu_dirty = 1;
}
