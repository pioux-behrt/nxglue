// gfx-host Vulkan executor: render passes, clears and the global barrier.
// Split out of exec.c (research/optimization-study-20261125.md row S1); shared state in exec_int.h.
#include "exec_int.h"
#include "../drs_watch.h"

static void ss_forget(void);
static void pass_open(VkCommandBuffer cb);
static void vbm_begin(VkCommandBuffer cb);

// NXGLUE_DEBUG_FEATURE=split_barrier=1 (default on Mali): the same barrier in two halves, so that the work after it may start
// its vertex / tiling stages while the fragment work before it is still running (on a tiler such as Mali an
// ALL_COMMANDS -> ALL_COMMANDS barrier at every pass drains the GPU: the next pass's geometry waits for the previous
// pass's last fragment). Fragment-stage writes (attachments, fragment storage writes) are made visible to the
// fragment / compute / transfer stages after; everything else (transfers, compute, geometry-stage reads) to all
// stages, as before. Assumes no vertex shader reads what a previous pass's fragments wrote (the game's passes
// don't: render targets are sampled in fragment / compute shaders). Mali-G610, Marin & Tarin's house: GPU frame (the
// game's own counters) 14.8 -> 13.65 ms.
static int split_barrier = -1;
// pass_start: the barrier at a render pass's start (begin_pass). There nothing reads fragment results from the
// compute / transfer stages (dispatches and copies have barriers of their own, whose source scope still covers every
// earlier pass), so fragment writes need to reach only the fragment stages: on Mali a fragment -> compute / transfer
// dependency waits in the vertex / compute hardware slot, which held the next pass's vertex and tiling work until the
// previous pass's fragment work was done (Arm's Mali best practices: srcStage ALL_GRAPHICS -> dstStage FRAGMENT
// between render passes). NXGLUE_DEBUG_FEATURE=pass_barrier=0: the split barrier's full destination there too.
static void vk_barrier_ex(VkCommandBuffer cb, bool pass_start);
void vk_full_barrier(VkCommandBuffer cb) { vk_barrier_ex(cb, false); }
static void vk_barrier_ex(VkCommandBuffer cb, bool pass_start) {
    static int pass_barrier = -1;
    if (pass_barrier < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:pass_barrier");
        pass_barrier = !e || atoi(e) != 0;
    }
    if (split_barrier < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:split_barrier");
        split_barrier = e ? atoi(e) != 0 : g_vk.dq.split_barrier_default;
        if (split_barrier) LOG("[vk] split pass barriers (fragment writes -> fragment / compute / transfer; at pass starts -> fragment%s)%s\n",
                               pass_barrier ? "" : ": off", e ? " (NXGLUE_DEBUG_FEATURE=split_barrier)" : ": Mali");
    }
    if (split_barrier) {
        const VkPipelineStageFlags2 frag = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                           VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        const VkPipelineStageFlags2 rest = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
                                           VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                           VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
        VkMemoryBarrier2 mb[2] = {
            {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = frag, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
             .dstStageMask = pass_start && pass_barrier ? frag : frag | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
             .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT},
            {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = rest, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
             .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT}};
        VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 2, .pMemoryBarriers = mb);
        rec_CmdPipelineBarrier2(cb, &di);  // (through the recorder, as the full barrier below)
        return;
    }
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
    rec_CmdPipelineBarrier2(cb, &di);
}
// ================================================================== render passes
VkFormat pass_color[8], pass_depth, pass_stencil;
uint32_t pass_ncolor, pass_samples = 1, pass_w, pass_h;
static int debug_pass_no;


__typeof__(ss) ss;
int ss_on = -1;

// ---- vertex buffers and dynamic vertex input: the order (2026-11-11, radv-vb-order)
// RADV picks a vertex shader's attribute fetch (its "prolog": a typed load per attribute, or per-channel loads for an
// attribute whose address or stride isn't aligned to its format) from a misalignment mask. vkCmdSetVertexInputEXT
// computes the mask from the vertex buffers bound at that moment; after that only attributes marked "to re-check" are
// computed again, at the draw. vkCmdBindVertexBuffers marks them when a binding's low address bits change (or it was
// not bound before). Two ways that loses an attribute (Mesa 25.2.8, the buildhost; Mesa source read, no hang repro):
// - before Mesa 26.1 a bind call ASSIGNS its marks instead of adding them, so a later call in the same draw whose
//   bindings changed nothing wipes what an earlier call marked (radv_CmdBindVertexBuffers2);
// - before Mesa 26.2 a command buffer keeps its bindings' addresses across vkBeginCommandBuffer while it forgets which
//   are bound: vertex input set before the first bind of a recording computes nothing for them, and a first bind
//   whose address bits equal the stale ones marks nothing.
// Either way a misaligned attribute gets the plain typed load, which hung the GPU on GFX11 (Power Moon: stride-6
// R16G16 streams). draw_ used to set the vertex input right after the
// pipeline, then bind each changed stream in its own call: both cases could happen.
// Now (any driver: valid Vulkan, no extra calls) the streams a draw binds anew go in ONE call over the draw's stream
// range (the rest given again as bound; a stream in the range the draw doesn't read keeps what it has, or gets the
// first stream's buffer), and the vertex input is set AFTER that call, so it is computed from what the draw reads.
// RADV before 26.1 only (g_vk.dq.radv_vb_mask_bug): a pipeline change sets the vertex input again too, since a bind
// with no change also drops the marks the previous draw left for attributes past its own vertex shader's last one.
// NXGLUE_DEBUG_FEATURE=vb_order=0: the old order (vertex input after the pipeline, only on a layout change; a call per stream).
// NXGLUE_DEBUG_LOG=vb_order_log=1: a model of RADV 25.2's marks, run on the calls draw_ makes, logged every 600 frames: draws
// with an attribute the plain fetch misreads, and those of them whose mask bit was stale (the hang condition).
int vb_order = -1, vbm_on = -1;
// RADV's alignment rules per format (ac_vtx_format_info element and channel sizes), for the model only
static void vbm_fmt(uint32_t f, uint32_t *fmt_req, uint32_t *comp_req) {
    uint32_t el = 16, ch = 4;
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: el = 1; ch = 1; break;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT: el = 2; ch = 1; break;
    case VK_FORMAT_R8G8B8_UNORM: case VK_FORMAT_R8G8B8_SNORM: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_R8G8B8_SINT: el = 3; ch = 1; break;
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT:
        el = 4; ch = 1; break;
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
        el = 2; ch = 2; break;
    case VK_FORMAT_R16G16_SFLOAT: case VK_FORMAT_R16G16_UNORM: case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R16G16_SINT: el = 4; ch = 2; break;
    case VK_FORMAT_R16G16B16_SFLOAT: case VK_FORMAT_R16G16B16_UNORM: case VK_FORMAT_R16G16B16_SNORM: case VK_FORMAT_R16G16B16_UINT:
    case VK_FORMAT_R16G16B16_SINT: el = 6; ch = 2; break;
    case VK_FORMAT_R16G16B16A16_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM:
    case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT: el = 8; ch = 2; break;
    case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: el = 4; ch = 4; break;
    case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: el = 8; ch = 4; break;
    case VK_FORMAT_R32G32B32_SFLOAT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32_SINT: el = 12; ch = 4; break;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2B10G10R10_SNORM_PACK32: case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: el = 4; ch = 0; break;
    default: break;
    }
    uint32_t c = ch ? ch : el;
    *fmt_req = ch >= 4 ? 3 : el - 1;
    *comp_req = (c < 4 ? c : 4) - 1;
}
static VbmCb vbm_cbs[16], *vbm_c;
static uint64_t vbm_draws, vbm_mis, vbm_lost, vbm_calls, vbm_wipes, vbm_vi, vbm_frame0;
VbmCb *vbm_of(VkCommandBuffer cb) {
    if (vbm_c && vbm_c->cb == cb) return vbm_c;
    for (int i = 0; i < 16; i++) if (vbm_cbs[i].cb == cb) return vbm_c = &vbm_cbs[i];
    for (int i = 0; i < 16; i++) if (!vbm_cbs[i].cb) { vbm_cbs[i].cb = cb; return vbm_c = &vbm_cbs[i]; }
    memset(&vbm_cbs[0], 0, sizeof vbm_cbs[0]);  // (more than 16: forget one)
    vbm_cbs[0].cb = cb;
    return vbm_c = &vbm_cbs[0];
}
void vbm_set_vi(VkCommandBuffer cb, const VtxLayout *l) {  // vkCmdSetVertexInputEXT: computed from what is bound
    if (!vbm_enabled()) return;
    VbmCb *m = vbm_of(cb);
    vbm_vi++;
    m->inv = 0;
    m->known = 0;
    for (int i = 0; i < 32; i++)
        if ((l->attr_mask >> i & 1) && (m->bound >> l->attr_bind[i] & 1)) m->known |= 1u << i;
}
void vbm_bind(VkCommandBuffer cb, const VtxLayout *l, uint32_t first, uint32_t n, const VkDeviceSize *offs) {
    if (!vbm_enabled()) return;
    VbmCb *m = vbm_of(cb);
    bool match = true;  // RADV's bindings_match_attrib (the layout set last; draw_ binds with the draw's)
    for (int i = 0; i < 32; i++) if ((l->attr_mask >> i & 1) && l->attr_bind[i] != (uint32_t)i) match = false;
    uint32_t c = 0;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t b = first + k;
        uint8_t lo = (uint8_t)(offs[k] & 3);  // (buffers start aligned: an offset's low bits are its address's)
        if (!(m->has_addr >> b & 1) || m->lo[b] != lo) c |= match ? 1u << b : 0xFFFFFFFFu;
        m->has_addr |= 1u << b;
        m->bound |= 1u << b;
        m->lo[b] = lo;
    }
    vbm_calls++;
    if (c != m->inv) {
        if (m->inv & ~c) vbm_wipes++;
        m->inv = c;
        m->known &= ~c;
    }
}
void vbm_draw(VkCommandBuffer cb, const VtxLayout *l, const VkDeviceSize *offs) {  // offs: the used streams' offsets
    if (!vbm_enabled()) return;
    VbmCb *m = vbm_of(cb);
    uint32_t used = l->attr_mask ? (l->attr_mask >> 31 ? 0xFFFFFFFFu : (2u << (31 - __builtin_clz(l->attr_mask))) - 1) : 0;
    uint32_t mis = 0;
    for (int i = 0; i < 32; i++) {
        if (!(l->attr_mask >> i & 1)) continue;
        uint32_t b = l->attr_bind[i], fr, cr;
        vbm_fmt(l->attr_fmt[i], &fr, &cr);
        uint64_t a = (offs[b] + l->attr_off[i]) | l->stride[b];
        if (a & (fr | cr)) mis |= 1u << i;
    }
    vbm_draws++;
    if (mis) vbm_mis++;
    if (mis & ~(m->known | (m->inv & used))) vbm_lost++;
    m->known |= m->inv & used & l->attr_mask;
    m->inv &= ~used;
    uint64_t f = renderer_present_count();
    if (f >= vbm_frame0 + 600) {
        LOG("[vb] frame %llu: draws %llu, with an attribute the plain fetch misreads %llu, of them with a stale mask bit "
            "%llu | bind calls %llu (dropping pending re-checks %llu), vertex inputs set %llu (NXGLUE_DEBUG_FEATURE=vb_order=%d, also on "
            "a pipeline change %d)\n", (unsigned long long)f, (unsigned long long)vbm_draws, (unsigned long long)vbm_mis,
            (unsigned long long)vbm_lost, (unsigned long long)vbm_calls, (unsigned long long)vbm_wipes,
            (unsigned long long)vbm_vi, vb_new_order(), vb_vi_on_pipe());
        vbm_frame0 = f;
    }
}

void (vk_end_pass)(void) { vk_end_pass_at(0); }  // (vk.h, outside the executor; the executor's calls: exec_int.h)
void vk_end_pass_at(int line) {
    if (!in_pass) return;
    if (prof && line < 4096) prof_end_line[line]++;
    if (tc_on > 0) tc_end(line);
    in_pass = false;
    if (pass_pending) {  // (lazy pass begin) nothing was recorded into it
        bool clears = pend_ri.pDepthAttachment && pend_da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
        clears |= pend_ri.pStencilAttachment && pend_sa.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
        for (uint32_t i = 0; i < pend_ri.colorAttachmentCount; i++)
            clears |= pend_ca[i].imageView && pend_ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
        if (!clears) { pass_pending = false; stat_lazy_elided++; pass_mv = -1; return; }
    }
    rec_CmdEndRendering(vk_cmd());
    for (int ci = 0; ci < 8; ci++)   // (colour targets a shadow sampler reads: their depth twins follow, textures.c)
        if (open_tex[ci] && open_tex[ci]->backend && ((TexBackend *)open_tex[ci]->backend)->dtwin)
            vk_depth_twin_pass_end(vk_cmd(), open_tex[ci]->backend);
    if (pass_mv >= 0) mv_pass_end(open_tex[0] ? open_tex[0]->backend : NULL);   // (exec_mv.c: dumps; the pass's own colour 0)
    if (g_debug_frame && st.rt.ncolor && st.rt.color[0] && st.rt.color[0]->backend) {
        char path[256];
        static uint64_t debug_pass_frame = ~0ull;
        static int multi = -1;
        if (multi < 0) multi = gfxhost__getenv("NXGLUE_DEBUG_TRACE:debug_frames") != NULL;
        if (multi && renderer_present_count() != debug_pass_frame) { debug_pass_frame = renderer_present_count(); debug_pass_no = 0; }
        if (multi) snprintf(path, sizeof path, "build/pass_%llu_%03d.png", (unsigned long long)debug_pass_frame, debug_pass_no++);
        else snprintf(path, sizeof path, "build/pass_%03d.png", debug_pass_no++);
        renderer_save_texture_tex(st.rt.color[0]->backend, path);
        for (int ci = 1; ci < st.rt.ncolor; ci++)   // (the other colour attachments: pass_..._cN.png)
            if (st.rt.color[ci] && st.rt.color[ci]->backend) {
                char p2[300];
                snprintf(p2, sizeof p2, "%.*s_c%d.png", (int)strlen(path) - 4, path, ci);
                renderer_save_texture_tex(st.rt.color[ci]->backend, p2);
            }
    }
}



void begin_pass(void);
// the open pass's depth / stencil target gets a stencil-tested draw or a partial stencil clear
void stencil_use(void) {
    TexBackend *b = st.rt.depth ? st.rt.depth->backend : NULL;
    if (!b) return;
    int prev = b->sten_state;
    sten_keep(b);
    if (!pass_sten_dc || !in_pass) return;
    pass_sten_dc = false;
    if (pass_pending) {
        pend_sa.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (prev == 1 && pend_sa.loadOp != VK_ATTACHMENT_LOAD_OP_CLEAR) {
            pend_sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            pend_sa.clearValue.depthStencil.stencil = b->sten_val;
        }
        return;
    }
    stat_sops_reopen++;
    sten_reload = prev == 1 ? b->sten_val + 1 : 0;
    st.rt_dirty = true;
    begin_pass();
}
// b's stencil is about to be read outside a pass that loads it: put the cleared value back
void sten_restore(TexBackend *b) {
    if (!b || b->sten_state != 1) return;
    if (b->uploaded) { sten_keep(b); return; }  // (guest data came in over the clear since)
    vk_end_pass();
    st.rt_dirty = true;
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D8);
    VkClearDepthStencilValue v = {.stencil = b->sten_val};
    VkImageSubresourceRange r = {VK_IMAGE_ASPECT_STENCIL_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    rec_CmdClearDepthStencilImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &r);
    BAR_FULL(cb, B_D8);
    sten_keep(b);
    stat_sops_restored++;
}
void begin_pass(void) {
    if (in_pass && !st.rt_dirty) return;
    tc_enabled();
    ctd_before_pass();
    vk_end_pass(); tc_begin_line = __LINE__;
    if (dl_on == 2) renderer_flush();  // (NXGLUE_DEBUG_TRACE=devlost_trace=2: each pass its own submission)
    else {
        // Submit the frame in chunks (as Metal, renderer.m begin_pass): the game puts a whole frame in one command
        // list and waits for its fence early in the next frame, so with one submission per list the GPU sat idle
        // while the list was translated, and the game's wait covered translation + GPU time - with the render thread
        // the translation left the game thread but came back as that wait. NXGLUE_DEBUG_TUNE=chunk_passes=<n>: a submission
        // every n render passes (0 = one per list). Default 8 with the render thread (RTX 3080 Ti + i9, Field_11C:
        // gpu wait 0.6 -> 0.25 ms, game thread busy 3.4-3.5 ms vs 4.9 without the render thread); without it,
        // off (chunks cost that thread 0.1-0.3 ms there). Also off by default while the whole heap is one userptr
        // import (heap_whole_userptr): amdgpu checks all of its pages again on every submission, ~5 ms each for the
        // 3.2 GB heap, so ten chunks a frame cost ~50 ms (issue #92: RX 6800 XT, 12 fps at the title screen, where
        // 0c26936 - one submission per list - got 29-41).
        static int chunk = -1;
        static bool chunk_env;
        if (chunk < 0) {
            extern bool rq_on(void);
            const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:chunk_passes");
            chunk_env = e != NULL;
            // (device policy NXGLUE_DEBUG_TUNE=chunk_passes) Adreno: one submission per list. With 8-pass chunks Turnip on an
            // Adreno 650 hung the GPU at 720p in LAS Recomp's bloom passes, and every submission there ends in a
            // flush and an idle gap (same approach as LAS Recomp ada688d)
            const char *from = "NXGLUE_DEBUG_TUNE:chunk_passes", *pv = vk_device_policy("NXGLUE_DEBUG_TUNE:chunk_passes", &from);
            chunk = e ? atoi(e) : rq_on() ? atoi(pv ? pv : "8") : 0;
            LOG("[vk] submission chunks: %d render passes (%s)\n", chunk,
                e ? "NXGLUE_DEBUG_TUNE:chunk_passes" : rq_on() ? from : "no render thread");
        }
        int c = chunk;
        if (c > 0 && !chunk_env && heap_whole_userptr()) {  // (decided at boot: asked here, not cached before it)
            static bool logged;
            if (!logged) { logged = true; LOG("[vk] submission chunks off: the guest heap is one userptr import (AMD)\n"); }
            c = 0;
        }
        if (c > 0 && ++passes_in_sub >= c) renderer_submit();
        else if (dec_window_bytes >= DEC_FLUSH_BYTES && ring_trim_on()) {  // (decoded staging past its budget: vk_ring_note_decoded)
            dec_early_flushes++;
            static int nlog;
            if (nlog++ < 5) LOG("[vk] transient ring: %llu MB of decoded texels staged in one submission: submitted early "
                                "(%llu so far)\n", (unsigned long long)(dec_window_bytes >> 20), (unsigned long long)dec_early_flushes);
            renderer_submit();
        }
    }
    st.rt_dirty = false;
    VkCommandBuffer cb = vk_cmd();
    stat_bar[B_D2]++; vk_barrier_ex(cb, true);  // passes, copies and dispatches see each other's results
    gw_inval_finished();  // (non-coherent heap: the GPU's finished writes)
    {
        NvnTexture *t0n = st.rt.ncolor ? st.rt.color[0] : NULL;
        dl_note("pass %d color %ux%u fmt %#x depth %p", st.rt.ncolor, t0n ? t0n->width : 0, t0n ? t0n->height : 0, t0n ? t0n->format : 0,
                (void *)st.rt.depth);
    }
    // the scene size watch (../drs_watch.h): a pass with a depth target hands its first colour target (the game's size); per pass, not per draw
    // (and the size of its image: a smaller view of a larger image is the image's top-left part, textures.c size alias)
    if (st.rt.depth && st.rt.ncolor && st.rt.color[0]) {
        const NvnTexture *d0 = st.rt.color[0];
        const TexBackend *db = d0->backend;
        gfxhost__drs_pass(d0->width, d0->height, db && db->gw ? db->gw : d0->width, db && db->gh ? db->gh : d0->height);
    }
    if (g_gpuprof_frame) {
        NvnTexture *t0 = st.rt.ncolor ? st.rt.color[0] : NULL;
        // (color: the game's size for the target; drawn: what is rendered - the render scale applied, as the pass's area)
        const TexBackend *tb = t0 ? t0->backend : NULL;
        float dsx = tb && tb->scalable ? tb->sx : 1, dsy = tb && tb->scalable ? tb->sy : 1;
        gp_mark(cb, "pass: %d color %ux%u (drawn %.0fx%.0f) fmt %#x, depth %s", st.rt.ncolor, t0 ? t0->width : 0,
                t0 ? t0->height : 0, t0 ? t0->width * dsx : 0, t0 ? t0->height * dsy : 0, t0 ? t0->format : 0,
                st.rt.depth ? "yes" : "no");
    }
    {   // a target left at its guest size among scaled ones of the same size: scaled first (textures.c vk_tex_promote_target)
        extern bool vk_tex_promote_target(NvnTexture *t, const NvnTexture *like);
        NvnTexture *like = NULL;
        for (int i = 0; i <= st.rt.ncolor && i <= 8 && !like; i++) {
            NvnTexture *t = i < st.rt.ncolor ? st.rt.color[i] : st.rt.depth;
            const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
            if (b && b->scalable) like = t;
        }
        // (none scaled yet: a scaled target made anew this frame has no image until its view below, so the pass found no
        // scaled target and promoted none. One game makes its tonemap target (render-target flag) and its luma target (none)
        // anew each frame and draws both in one pass: the luma stayed at its guest size, the pass area with it, and the
        // tonemap filled only that top-left part of the scaled image (the scene in the top-left corner at any scale above 1).
        // The image is made now, as the view would make it.)
        for (int i = 0; i <= st.rt.ncolor && i <= 8 && !like; i++) {
            NvnTexture *t = i < st.rt.ncolor ? st.rt.color[i] : st.rt.depth;
            const TexBackend *b = t && !t->backend ? vk_tex(t, true) : NULL;
            if (b && b->scalable) like = t;
        }
        for (int i = 0; like && i <= st.rt.ncolor && i <= 8; i++) {
            NvnTexture *t = i < st.rt.ncolor ? st.rt.color[i] : st.rt.depth;
            const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
            if (!t || t == like || (b && b->scalable)) continue;
            NvnTexture *same = like;   // (scale-role: a scaled sibling of t's own guest size, when the first one is not)
            for (int k = 0; k <= st.rt.ncolor && k <= 8 && (same->width != t->width || same->height != t->height); k++) {
                NvnTexture *o = k < st.rt.ncolor ? st.rt.color[k] : st.rt.depth;
                const TexBackend *ob = o ? (const TexBackend *)o->backend : NULL;
                if (ob && ob->scalable && o->width == t->width && o->height == t->height) same = o;
            }
            vk_tex_promote_target(t, same);  // (no image yet: new objects each frame)
        }
    }
    VkRenderingAttachmentInfo ca[8], da = {0}, sa = {0};
    uint32_t w = 0, minw = UINT32_MAX, minh = UINT32_MAX;  // w: first attachment seen
    pass_ncolor = (uint32_t)st.rt.ncolor;
    pass_samples = 1;
    for (int i = 0; i < st.rt.ncolor; i++) {
        NvnTexture *t = st.rt.color[i];
        ca[i] = VKI(RenderingAttachmentInfo);
        pass_color[i] = VK_FORMAT_UNDEFINED;
        if (!t) continue;
        renderer_mark_gpu_owned(t);
        VkImageView v = vk_view(t, &st.rt.cview[i], st.rt.has_cview[i], true, TEXTYPE_2D);
        TexBackend *b = t->backend;
        if (!v) continue;
        if (b && nvn_flags_linear(t->flags)) vk_lrt_note(t, b);  // (the CPU may read it: copied to guest memory)
        if (b) {
            extern uint64_t renderer_exec_frame(void);
            extern NvnTexture *g_dbg_big_rt; extern TexBackend *g_dbg_big_rt_b; extern uint64_t g_dbg_big_rt_frame;
            uint64_t f = renderer_exec_frame();
            if (b->dbg_rt_frame != f) b->rt_prev_frame = b->dbg_rt_frame, b->dbg_rt_frame = f;
            if (t->width >= 1280) g_dbg_big_rt = t, g_dbg_big_rt_b = b, g_dbg_big_rt_frame = b->dbg_rt_frame;
            if (renderer_texture_frame_shaped(t))   // (the frame audit, frame_audit.h: the frame's chain on the host)
                fa_note_target((uint32_t)content_extent((int)b->width, b->scalable, b->sx, b->ax),
                               (uint32_t)content_extent((int)b->height, b->scalable, b->sy, b->ay), b->scalable, vk_tex_ui_group(b));
        }
        ca[i].imageView = v;
        ca[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        bool fresh = (int)renderer_texture_level_fresh(t) | (int)renderer_texture_frame_fresh(t);  // both: each marks its state
        if (renderer_texture_first_write(t) || fresh) {
            ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca[i].clearValue.color.float32[3] = fresh ? 0.0f : 1.0f;
        }
        if (ctd_n) { int k = ctd_find(t); if (k >= 0) ctd_fold(k, &ca[i]); }  // (a held ClearTexture: ctd_before_pass checked it)
        if (hd_n && ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD && hd_take(t)) ca[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        pass_color[i] = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 4) && vk_format(t->format) == b->format
                      ? vk_format(st.rt.cview[i].format) : b->format;
        pass_color[i] = vk_view_format(b, pass_color[i]);  // (g_vk.lean_usage: the format the view really has)
        uint32_t lv = st.rt.has_cview[i] && (st.rt.cview[i].setmask & 1) ? st.rt.cview[i].base_level : 0;
        uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
        vk_tex_user_extent(t, b, lv, &ew, &eh);   // (a smaller view of a larger texture: its part)
        if (!lv) vk_tex_note_write(t, b);
        if (!w) { renderer_texture_scale(t, &pass_sx, &pass_sy); w = ew; }
        if (ew < minw) minw = ew;
        if (eh < minh) minh = eh;
        pass_samples = b->samples;
    }
    // Bound color slots without a texture / view stay as VK_NULL_HANDLE attachments (legal), but Intel's Windows
    // driver for UHD 630 (Vulkan 1.3.215) crashes in vkCmdBeginRendering reading near a null pointer on the title
    // screen's first clear (issues #8, #46). Empty slots at the end are left out (pipelines and clears follow
    // pass_ncolor); one in the middle, or a pass with no attachment at all, is logged once for the next report.
    while (pass_ncolor && !ca[pass_ncolor - 1].imageView) pass_ncolor--;
    static bool logged_hole;
    for (uint32_t i = 0; i < pass_ncolor && !logged_hole; i++)
        if (!ca[i].imageView) {
            logged_hole = true;
            LOG("[vk] pass with an empty color slot %u of %u (texture %s)\n", i, pass_ncolor, st.rt.color[i] ? "without a view" : "none");
        }
    pass_mv = -1;
    if (mv_on() && st.rt.depth) {   // (NXGLUE_DEBUG_FEATURE=temporal_mv, exec_mv.c) a velocity pass: the motion-vector attachment
        int mi = mv_pass_index();
        if (mi >= 0) pass_mv = mv_attach(mi, ca, pass_color, &pass_ncolor);
    }
    pass_depth = pass_stencil = VK_FORMAT_UNDEFINED;
    pass_sten_dc = false;
    int reload = sten_reload;
    sten_reload = 0;
    bool has_d = false, has_s = false;
    if (st.rt.depth) {
        renderer_mark_gpu_owned(st.rt.depth);
        VkImageView v = vk_view(st.rt.depth, &st.rt.dview, st.rt.has_dview, true, TEXTYPE_2D);
        TexBackend *b = st.rt.depth->backend;
        if (v && renderer_format_is_depth(st.rt.depth->format)) {
            VkRenderingAttachmentInfo a = VKI(RenderingAttachmentInfo, .imageView = v,
                                           .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                           .storeOp = VK_ATTACHMENT_STORE_OP_STORE);
            if (hd_n && hd_take(st.rt.depth)) a.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // (NXGLUE_DEBUG_TEST=honor_discards)
            if (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) { da = a; has_d = true; pass_depth = b->format; }
            if (b->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) {
                sa = a; has_s = true; pass_stencil = b->format;
                if (b->sten_state != 2 && !b->uploaded && sops_on()) {  // (NXGLUE_DEBUG_TUNE=stencil_ops: nothing to keep)
                    sa.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                    sa.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                    if (stencil_ops == 2) {  // (=2, a test: what such a pass would load is 0xA5, on any GPU)
                        sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                        sa.clearValue.depthStencil.stencil = 0xA5;
                    }
                    pass_sten_dc = true;
                    stat_sops_dc++;
                } else if (reload) {  // (begun again by stencil_use: the cleared value comes back as the load op)
                    sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    sa.clearValue.depthStencil.stencil = (uint32_t)(reload - 1);
                }
            }
            uint32_t lv = st.rt.has_dview && (st.rt.dview.setmask & 1) ? st.rt.dview.base_level : 0;
            uint32_t ew = level_extent(b->width, lv), eh = level_extent(b->height, lv);
            vk_tex_user_extent(st.rt.depth, b, lv, &ew, &eh);
            if (!lv) vk_tex_note_write(st.rt.depth, b);
            if (!w) { renderer_texture_scale(st.rt.depth, &pass_sx, &pass_sy); w = ew; }
            if (ew < minw) minw = ew;
            if (eh < minh) minh = eh;
            if (!pass_ncolor) pass_samples = b->samples;
        }
    }
    if (!w) {
        pass_sx = pass_sy = 1; minw = minh = 16;
        static bool logged_none;
        if (!logged_none) logged_none = true, LOG("[vk] pass with no attachments (%d color slots bound)\n", st.rt.ncolor);
    }
    // A pass with depth / stencil but no color attachment gets a throwaway one on Intel (NXGLUE_DEBUG_FEATURE=placeholder_color=0 /
    // 1 overrides): the UHD 630's Windows driver (Vulkan 1.3.215) crashes in the vkCmdBeginRendering after such a pass,
    // reading near a null pointer (issues #8, #46). Pipelines and clears follow pass_ncolor / pass_color as usual.
    static int placeholder = -1;
    if (placeholder < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:placeholder_color");
        placeholder = e ? atoi(e) != 0 : g_vk.dq.placeholder_color_default;
    }
    bool placed = false;
    if (placeholder && !pass_ncolor && (has_d || has_s)) {
        VkImageView v = vk_dummy_color_view(minw, minh, pass_samples);
        if (v) {
            ca[0] = VKI(RenderingAttachmentInfo, .imageView = v,
                                                .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                                .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE);
            pass_color[0] = VK_FORMAT_R8_UNORM;
            pass_ncolor = 1;
            placed = true;
        }
    }
    pass_wiped = pass_drawn = 0;
    for (uint32_t i = 0; i < pass_ncolor && i < 8 && !placed; i++)
        if (ca[i].imageView && ca[i].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD) pass_wiped |= (uint16_t)(1u << i);
    if (has_d && da.loadOp != VK_ATTACHMENT_LOAD_OP_LOAD) pass_wiped |= 1u << 8;
    pass_w = minw; pass_h = minh;
    if (g_debug_frame) {   // (prop/gfx-host/scale-diag: diagnostic only) every attachment's guest size, image size and scale
        LOG("[scale] pass %ux%u:", minw, minh);
        for (uint32_t i = 0; i < pass_ncolor && i < 8 && !placed; i++) {
            const NvnTexture *t = st.rt.color[i]; const TexBackend *b = t ? t->backend : NULL;
            if (b) LOG(" c%u guest %ux%u img %ux%u scalable %d s %.3f %.3f fmt %d;", i, t->width, t->height, b->width, b->height, b->scalable, b->sx, b->sy, b->format);
        }
        if (st.rt.depth && st.rt.depth->backend) {
            const NvnTexture *t = st.rt.depth; const TexBackend *b = t->backend;
            LOG(" d guest %ux%u img %ux%u scalable %d s %.3f %.3f", t->width, t->height, b->width, b->height, b->scalable, b->sx, b->sy);
        }
        LOG("\n");
        // (scale-role debug check) attachments at different scales: the pass area is the smallest image, the others are
        // drawn into a part that stands for a different guest area
        float s0 = -1; bool mix = false;
        for (int i = 0; i <= st.rt.ncolor && i <= 8 && !placed; i++) {
            const NvnTexture *t = i < st.rt.ncolor ? st.rt.color[i] : st.rt.depth; const TexBackend *b = t ? t->backend : NULL;
            if (!b) continue;
            float s = b->scalable ? b->sx : 1;
            if (s0 < 0) s0 = s; else if (fabsf(s - s0) > 0.001f) mix = true;
        }
        if (mix) LOG("[scale-check] FAIL pass %ux%u: attachments at different scales (the [scale] pass line above)\n", minw, minh);
    }
    for (int i = 0; i < 9; i++) open_tex[i] = i < 8 ? (i < st.rt.ncolor ? st.rt.color[i] : NULL) : st.rt.depth;
    VkRenderingInfo ri = VKI(RenderingInfo, .renderArea = {{0, 0}, {minw, minh}}, .layerCount = 1,
                          .colorAttachmentCount = pass_ncolor, .pColorAttachments = pass_ncolor ? ca : NULL,
                          .pDepthAttachment = has_d ? &da : NULL, .pStencilAttachment = has_s ? &sa : NULL);
    // NXGLUE_DEBUG_LOG=log_passes=<n> (default 300 with =1): each of the first n passes before it begins - an Intel crash
    // inside vkCmdBeginRendering (issues #8, #46) ends the log on the pass the driver choked on
    static long log_passes = -1;
    if (log_passes < 0) {
        log_passes = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_passes") ? atol(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_passes")) : 0;
        if (log_passes == 1) log_passes = 300;
    }
    if (log_passes > 0) {
        log_passes--;
        LOG("[vk] pass %ux%u: %u color", minw, minh, pass_ncolor);
        for (uint32_t i = 0; i < pass_ncolor; i++) {
            TexBackend *b = !placed && st.rt.color[i] ? st.rt.color[i]->backend : NULL;
            LOG(" [%u: fmt %d view %s %s", i, pass_color[i], ca[i].imageView ? "yes" : "none", placed ? "placeholder"
                : ca[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? "clear" : "load");
            // (the image under it: its own format, size, levels / layers, samples; the view's first level and layer)
            if (b) LOG(", image fmt %d %ux%u lv %u ly %u s %u, view lv %u ly %u", b->format, b->width, b->height, b->levels,
                       b->layers, b->samples, st.rt.has_cview[i] && (st.rt.cview[i].setmask & 1) ? st.rt.cview[i].base_level : 0,
                       st.rt.has_cview[i] && (st.rt.cview[i].setmask & 2) ? st.rt.cview[i].min_layer : 0);
            LOG("]");
        }
        if (has_d || has_s)
            LOG(", depth %s fmt %d, stencil %s fmt %d (same view %s, layout %d, load op %d / %d)", has_d ? "yes" : "no",
                pass_depth, has_s ? "yes" : "no", pass_stencil, has_d && has_s && da.imageView == sa.imageView ? "yes" : "no",
                has_d ? da.imageLayout : sa.imageLayout, has_d ? da.loadOp : -1, has_s ? sa.loadOp : -1);
        else LOG(", no depth / stencil");
        LOG(", samples %u\n", pass_samples);
    }
    if (tc_on > 0) tc_begin(ca, pass_ncolor, placed, has_d ? &da : NULL, has_s ? &sa : NULL, minw, minh);
    if (lazy_pass < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:lazy_pass");
        lazy_pass = !e || atoi(e) != 0;
        LOG("[vk] lazy pass begin + clear load ops: %s (NXGLUE_DEBUG_FEATURE=lazy_pass)\n", lazy_pass ? "on" : "off");
    }
    if (lazy_pass) {
        pend_cb = cb;
        pend_ri = ri;
        memcpy(pend_ca, ca, sizeof pend_ca);
        pend_da = da; pend_sa = sa;
        pend_ri.pColorAttachments = pend_ri.colorAttachmentCount ? pend_ca : NULL;
        pend_ri.pDepthAttachment = has_d ? &pend_da : NULL;
        pend_ri.pStencilAttachment = has_s ? &pend_sa : NULL;
        pass_pending = true;
    } else rec_CmdBeginRendering(cb, &ri);
    ss_forget();  // (whatever ran between the passes may have set its own state)
    in_pass = true;
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    stat_passes++;
}

void pass_size(int *w, int *h) {
    *w = *h = 0;
    for (int i = 0; i < st.rt.ncolor && !*w; i++)
        if (st.rt.color[i]) { *w = (int)st.rt.color[i]->width; *h = (int)st.rt.color[i]->height; }
    if (!*w && st.rt.depth) { *w = (int)st.rt.depth->width; *h = (int)st.rt.depth->height; }
    *w = (int)lroundf(*w * pass_sx);
    *h = (int)lroundf(*h * pass_sy);
}

VkRect2D scissor_rect(void) {
    int w, h;
    pass_size(&w, &h);
    if (!w) return (VkRect2D){{0, 0}, {pass_w, pass_h}};
    int x = st.scissor[0][0], y = st.scissor[0][1], sw = st.scissor[0][2], sh = st.scissor[0][3];
    if (vp_sx != 1 || vp_sy != 1 || vp_ox != 0 || vp_oy != 0) {
        double x0 = floor(x * (double)vp_sx + vp_ox), y0 = floor(y * (double)vp_sy + vp_oy);
        double x1 = ceil(((double)x + sw) * vp_sx + vp_ox), y1 = ceil(((double)y + sh) * vp_sy + vp_oy);
        if (sw >= 16384) x1 = 1e9;
        if (sh >= 16384) y1 = 1e9;
        if (x1 > 1e9) x1 = 1e9;
        if (y1 > 1e9) y1 = 1e9;
        x = (int)x0; y = (int)y0; sw = (int)(x1 - x0); sh = (int)(y1 - y0);
    }
    if (x < 0) { sw += x; x = 0; }
    if (y < 0) { sh += y; y = 0; }
    if (w > (int)pass_w) w = (int)pass_w;
    if (h > (int)pass_h) h = (int)pass_h;
    if (x >= w || y >= h) { x = y = 0; sw = sh = 0; }
    if (x + sw > w) sw = w - x;
    if (y + sh > h) sh = h - y;
    if (sw < 0) sw = 0;
    if (sh < 0) sh = 0;
    return (VkRect2D){{x, y}, {(uint32_t)sw, (uint32_t)sh}};
}


// Metal convention (y up in NDC, origin top-left) through a negative-height viewport.
void set_viewport(float x, float y, float w, float h, float zn, float zf) {
    if (w <= 0) w = 1;
    if (h == 0) h = 1;
    VkViewport vp = {x, y + h, w, -h, fminf(fmaxf(zn, 0), 1), fminf(fmaxf(zf, 0), 1)};
    if (!ss_need(SS_VP, !memcmp(&vp, &ss.vp, sizeof vp))) return;
    ss.vp = vp;
    rec_CmdSetViewport(vk_cmd(), 0, 1, &vp);
}

// ================================================================== clears
static VkPipelineLayout pc_layout(void) {  // push constants only (clears)
    static VkPipelineLayout l;
    if (!l) {
        VkPushConstantRange r = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .pushConstantRangeCount = 1,
                                         .pPushConstantRanges = &r);
        VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l));
    }
    return l;
}


// Fixed-function state that isn't part of a pipeline is set explicitly on every bind (it persists across pipelines).
static void dyn_defaults(VkCommandBuffer cb) {
    rec_CmdSetDepthBias(cb, 0, 0, 0);
    rec_CmdSetDepthBiasEnable(cb, VK_FALSE);
    float bc[4] = {0, 0, 0, 0};
    rec_CmdSetBlendConstants(cb, bc);
    rec_CmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    rec_CmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0xFF);
    rec_CmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    rec_CmdSetCullMode(cb, VK_CULL_MODE_NONE);
    rec_CmdSetFrontFace(cb, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    rec_CmdSetPrimitiveTopology(cb, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    rec_CmdSetDepthTestEnable(cb, VK_FALSE);
    rec_CmdSetDepthWriteEnable(cb, VK_FALSE);
    rec_CmdSetDepthCompareOp(cb, VK_COMPARE_OP_ALWAYS);
    rec_CmdSetStencilTestEnable(cb, VK_FALSE);
    rec_CmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP,
                      VK_COMPARE_OP_ALWAYS);
    rec_CmdSetPrimitiveRestartEnable(cb, VK_FALSE);
}

// The backend's object caches (keytab.h): they grow, so a long session never runs out of slots. A table that grows
// or (at its cap) fills says so in the log; vk_exec_tables_report logs every table's use (device.c: a minute in, then
// every 10 minutes).
static KeyTab clear_kt = KEYTAB_INIT("clear pipeline", 256, 1u << 16);
KeyTab prog_kt = KEYTAB_INIT("program", 4096, 1u << 22);
KeyTab pipe_kt = KEYTAB_INIT("pipeline", 8192, 1u << 22);
KeyTab cs_kt = KEYTAB_INIT("compute program", 256, 1u << 20);
// Alias tables: programs whose code address was reused for other code (shader_prep.h, the stale-program check),
// keyed by the address key mixed with the code's full hashes. The address tables above hold the program of the code
// seen last; when the old code comes back, its program is found here instead of being built again.
KeyTab prog_alias_kt = KEYTAB_INIT("program alias", 64, 1u << 16);
KeyTab cs_alias_kt = KEYTAB_INIT("compute alias", 64, 1u << 14);
uint64_t alias_key(uint64_t k, uint64_t a, uint64_t b) {
    uint64_t h = k ^ 0x9e3779b97f4a7c15ull;
    const uint64_t c[2] = {a, b};
    const uint8_t *p = (const uint8_t *)c;
    for (size_t i = 0; i < sizeof c; i++) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}

void kt_note(KeyTab *t, int rc) {
    if (rc == KT_GREW)
        LOG("[vk] %s table grew to %u slots (%u entries)\n", t->name, t->cap, t->n);
    else if (rc == KT_FULL && !t->full_told) {
        t->full_told = 1;
        LOG("[vk] %s table full (%u entries in %u slots, the cap): new ones are used uncached\n", t->name, t->n, t->cap);
    }
}

void vk_exec_tables_report(const char *why) {
    const KeyTab *t[] = {&prog_kt, &pipe_kt, &cs_kt, &clear_kt, &prog_alias_kt, &cs_alias_kt};
    char buf[512];
    size_t n = 0;
    for (int i = 0; i < 6; i++)
        n += (size_t)snprintf(buf + n, sizeof buf - n, "%s%s %u/%u (peak %u, grew %u)", i ? ", " : "", t[i]->name, t[i]->n,
                              t[i]->cap, t[i]->peak, t[i]->grows);
    LOG("[vk] tables (%s): %s\n", why, buf);
}

void fullscreen_vertex_bind(VkCommandBuffer cb) {
    if (!g_vk.vids) return;
    VkVertexInputBindingDescription2EXT b = VKI(VertexInputBindingDescription2EXT);
    VkVertexInputAttributeDescription2EXT a = VKI(VertexInputAttributeDescription2EXT);
    rec_CmdSetVertexInputEXT(cb, 0, &b, 0, &a);
    if (vbm_on > 0) { VbmCb *m = vbm_of(cb); m->inv = m->known = 0; }
    ss_forget();  // the next game draw must set its own layout again
}

void vk_hud_vertex_bind(VkCommandBuffer cb) { fullscreen_vertex_bind(cb); }  // (vulkan/hud.c: an attribute-less draw)

static VkPipeline clear_pipeline(int index, int kind, uint32_t mask, bool depth, bool stencil) {
    uint64_t key = 0xcbf29ce484222325ull;
#define MIX(v) do { uint64_t v_ = (uint64_t)(v); for (int b_ = 0; b_ < 8; b_++) { key ^= (v_ >> (b_ * 8)) & 0xFF; key *= 0x100000001B3ull; } } while (0)
    MIX(index); MIX(kind); MIX(mask); MIX(depth); MIX(stencil); MIX(pass_ncolor); MIX(pass_depth); MIX(pass_stencil); MIX(pass_samples);
    for (uint32_t i = 0; i < pass_ncolor; i++) MIX(pass_color[i]);
    {
        void *hit = kt_get(&clear_kt, key);
        if (hit) return (VkPipeline)(uintptr_t)hit;
    }
    char fsname[32];
    if (index >= 0) snprintf(fsname, sizeof fsname, "clear.frag.%c%d", kind == 1 ? 'i' : kind == 2 ? 'u' : 'f', index);
    else snprintf(fsname, sizeof fsname, "clear.frag.none");
    VkPipelineColorBlendAttachmentState cba[8] = {0};
    for (uint32_t i = 0; i < pass_ncolor; i++)
        if ((int)i == index) cba[i].colorWriteMask = mask & 0xF;
    VkPipelineRenderingCreateInfo rinfo = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = pass_ncolor,
                                           .pColorAttachmentFormats = pass_color, .depthAttachmentFormat = pass_depth,
                                           .stencilAttachmentFormat = pass_stencil);
    VkFsPipe fp = {.dev = g_vk.dev, .pcache = g_vk.pcache, .vids = g_vk.vids, .vs = vk_builtin_shader("clear.vert"),
                   .fs = vk_builtin_shader(fsname), .layout = pc_layout(), .ri = &rinfo,
                   .samples = (VkSampleCountFlagBits)pass_samples, .ncolor = pass_ncolor, .cba = cba, .dyn = DYN, .ndyn = NDYN};
    VkPipeline p = VK_NULL_HANDLE;
    if (vk_fs_pipeline(&fp, &p) != VK_SUCCESS) LOG("[vk] clear pipeline failed\n");
    if (p) {
        kt_note(&clear_kt, kt_put(&clear_kt, key, (void *)(uintptr_t)p));  // (a failed one is tried again next time)
        static int nclear;  // distinct clear pipelines built so far (a stray key input shows up as a count that keeps growing)
        static int logit = -1;
        if (logit < 0) logit = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_clearpipe", 0);
        nclear++;
        if (logit) LOG("[vk] clear pipeline #%d: index %d kind %d mask %x depth %d stencil %d\n", nclear, index, kind, mask, depth, stencil);
    }
    return p;
}

void clear(int index, int kind, const void *color, uint32_t mask, bool depth, float dval, bool stencil, uint32_t sval,
                  uint32_t smask) {
    begin_pass();
    if (hd_n) hd_open_written();
    vp_sx = pass_sx; vp_sy = pass_sy; vp_ox = 0; vp_oy = 0;
    VkRect2D rect = scissor_rect();
    if (!rect.extent.width || !rect.extent.height) return;
    if (index >= 0 && (index >= (int)pass_ncolor || pass_color[index] == VK_FORMAT_UNDEFINED)) return;
    if (index >= 0 && index < 8) pass_wiped |= (uint16_t)(1u << index);  // (see pass_wiped)
    if (depth && pass_depth) pass_wiped |= 1u << 8;
    if (depth && pass_depth && __builtin_expect(g_mv_on > 0, 0)) mv_note_depth_clear(st.rt.depth ? st.rt.depth->backend : NULL, dval);
    bool simple = (index < 0 || (mask & 0xF) == 0xF) && (!stencil || (smask & 0xFF) == 0xFF);
    if (stencil && pass_stencil && sops_on()) {  // (NXGLUE_DEBUG_TUNE=stencil_ops) a whole clear: the value is all it holds
        TexBackend *db = st.rt.depth ? st.rt.depth->backend : NULL;
        bool whole = db && simple && !rect.offset.x && !rect.offset.y && rect.extent.width >= pass_w &&
                     rect.extent.height >= pass_h && pass_w == db->width && pass_h == db->height;
        if (!(whole && sten_set1(db, (uint8_t)sval))) stencil_use();
    } else if (stencil && pass_stencil) stencil_use();
    if (tc_on > 0)
        tc_clear(index, depth && pass_depth, stencil && pass_stencil, simple && !rect.offset.x && !rect.offset.y &&
                 rect.extent.width >= pass_w && rect.extent.height >= pass_h);
    if (pass_pending && simple && rect.offset.x == 0 && rect.offset.y == 0 && rect.extent.width >= pass_w &&
        rect.extent.height >= pass_h) {  // (lazy pass begin) nothing recorded yet: the clear becomes the load op
        bool any = false;
        if (index >= 0 && (uint32_t)index < pend_ri.colorAttachmentCount && pend_ca[index].imageView) {
            pend_ca[index].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            memcpy(pend_ca[index].clearValue.color.float32, color, 16);
            any = true;
        }
        if (depth && pass_depth && pend_ri.pDepthAttachment) {
            pend_da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            pend_da.clearValue.depthStencil.depth = dval;
            any = true;
        }
        if (stencil && pass_stencil && pend_ri.pStencilAttachment) {
            pend_sa.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            pend_sa.clearValue.depthStencil.stencil = sval;
            any = true;
        }
        if (any) { stat_lazy_folded++; return; }
    }
    VkCommandBuffer cb = vk_cmd();  // (after the load op fold: this opens a pending pass)
    if (simple) {
        VkClearAttachment a[2];
        uint32_t n = 0;
        if (index >= 0) {
            a[n] = (VkClearAttachment){.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = (uint32_t)index};
            memcpy(a[n].clearValue.color.float32, color, 16);
            n++;
        }
        VkImageAspectFlags dsa = (depth && pass_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (stencil && pass_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (dsa) a[n++] = (VkClearAttachment){.aspectMask = dsa, .clearValue.depthStencil = {dval, sval}};
        VkClearRect cr = {rect, 0, 1};
        if (n) rec_CmdClearAttachments(cb, n, a, 1, &cr);
        return;
    }
    VkPipeline p = clear_pipeline(index, kind, mask, depth, stencil);
    if (!p) return;
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    ss_forget();  // (its own pipeline and state: the next draw sets everything again)
    dyn_defaults(cb);
    if (depth) { rec_CmdSetDepthTestEnable(cb, VK_TRUE); rec_CmdSetDepthWriteEnable(cb, VK_TRUE); }
    if (stencil) {
        rec_CmdSetStencilTestEnable(cb, VK_TRUE);
        rec_CmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_REPLACE,
                          VK_COMPARE_OP_ALWAYS);
        rec_CmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, smask);
        rec_CmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, sval);
    }
    int w, h;
    pass_size(&w, &h);
    VkViewport vp = {0, 0, (float)(w ? w : (int)pass_w), (float)(h ? h : (int)pass_h), 0, 1};
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &rect);
    float pc[8] = {0};
    if (color) memcpy(pc, color, 16);
    pc[4] = dval;
    rec_CmdPushConstants(cb, pc_layout(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
    fullscreen_vertex_bind(cb);
    rec_CmdDraw(cb, 3, 1, 0, 0);
}

