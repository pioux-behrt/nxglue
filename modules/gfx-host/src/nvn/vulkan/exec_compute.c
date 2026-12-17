// gfx-host Vulkan executor: compute programs and dispatches.
// Split out of exec.c (research/optimization-study-20261125.md row S2); shared state in exec_int.h.
#include "exec_int.h"

// ================================================================== compute
// (NXGLUE_DEBUG_FEATURE=cs_fold) a 1x1x1 compute shader's packed form for one grid size: its workgroups as the lanes of 64-wide
// workgroups (cs_fold_glsl), the grid's counts as specialization constants 3-5
#define CS_FOLD_LOCAL 64u

// A compute shader with 1x1x1 workgroups runs one lane of each wave. If its workgroups can't see each other (no
// shared memory, barriers, subgroup operations, group counts, group size or global IDs in the GLSL), a second module
// runs each workgroup as one lane of a 64-wide group: the workgroup ID comes from the global index (lanes past the
// grid return), the local ID is 0. Built once per grid size (up to CS_FOLD_MAX); dispatches use the plain pipeline
// until the packed one is ready. Device policy NXGLUE_DEBUG_FEATURE=cs_fold (Mali, Adreno); NXGLUE_DEBUG_FEATURE=cs_fold=1 / =0 overrides.
// Same approach as LAS Recomp 482d678 (the field's 30x17 tile pass on an Adreno 650: 1.01 -> 0.11 ms).
static bool cs_fold_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:cs_fold"), *from = "NXGLUE_DEBUG_FEATURE:cs_fold";
        const char *v = e ? e : vk_device_policy("NXGLUE_DEBUG_FEATURE:cs_fold", &from);
        on = v && atoi(v) != 0;
        LOG("[vk] 1x1x1 compute workgroups packed into %u-wide ones: %s (%s)\n", CS_FOLD_LOCAL, on ? "on" : "off", from);
    }
    return on;
}
static char *cs_fold_glsl(const char *src) {   // NULL: the workgroups may share something, not packed
    static const char main_line[] = "void main() {\n";
    const char *main_ = strstr(src, main_line);
    if (!main_ || strstr(main_ + 1, main_line) || strstr(src, "shared ") || strstr(src, "barrier(") ||
        strstr(src, "gl_NumWorkGroups") || strstr(src, "gl_GlobalInvocationID") || strstr(src, "gl_Subgroup") ||
        strstr(src, "gl_WorkGroupSize"))
        return NULL;
    for (const char *p = strstr(src, "subgroup"); p; p = strstr(p + 1, "subgroup"))
        if (p < src + 14 || strncmp(p - 14, "GL_KHR_shader_", 14) != 0) return NULL;   // (a call; not an #extension line)
    // the IDs are only valid inside main (lg_wg is main's): a use before it leaves the shader as it is
    const char *first = strstr(src, "gl_WorkGroupID"), *first_l = strstr(src, "gl_LocalInvocation");
    if ((first && first < main_) || (first_l && first_l < main_)) return NULL;
    static const char *const from[] = {"gl_WorkGroupID", "gl_LocalInvocationIndex", "gl_LocalInvocationID"};
    static const char *const to[] = {"lg_wg", "0u", "uvec3(0u)"};
    size_t cap = strlen(src) * 2 + 1024, n = 0;
    char *o = malloc(cap);
    if (!o) return NULL;
    for (const char *p = src; *p;) {
        if (n + 512 > cap) {
            char *g = realloc(o, cap *= 2);
            if (!g) { free(o); return NULL; }
            o = g;
        }
        if (p == main_) {
            n += (size_t)snprintf(o + n, cap - n,
                "layout(constant_id = 3) const uint LG_GX = 1u;\nlayout(constant_id = 4) const uint LG_GY = 1u;\n"
                "layout(constant_id = 5) const uint LG_GZ = 1u;\nvoid main() {\n"
                "  uint lg_i = gl_GlobalInvocationID.x;\n  if (lg_i >= LG_GX * LG_GY * LG_GZ) return;\n"
                "  uvec3 lg_wg = uvec3(lg_i %% LG_GX, (lg_i / LG_GX) %% LG_GY, lg_i / (LG_GX * LG_GY));\n");
            p += sizeof main_line - 1;
            continue;
        }
        int k = -1;
        for (int i = 0; i < 3 && k < 0; i++) if (!strncmp(p, from[i], strlen(from[i]))) k = i;
        if (k >= 0) { n += (size_t)snprintf(o + n, cap - n, "%s", to[k]); p += strlen(from[k]); }
        else o[n++] = *p++;
    }
    o[n] = 0;
    return o;
}
static void build_cs_fold(void *arg) {
    CsFold *f = arg;
    CsProg *cp = f->cp;
    uint32_t sv[6] = {CS_FOLD_LOCAL, 1, 1, f->g[0], f->g[1], f->g[2]};
    VkSpecializationMapEntry me[6] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}, {3, 12, 4}, {4, 16, 4}, {5, 20, 4}};
    VkSpecializationInfo spec = {6, me, sizeof sv, sv};
    VkComputePipelineCreateInfo ci = VKI(ComputePipelineCreateInfo,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cp->fold_mod, .pName = "main",
                                                .pSpecializationInfo = &spec},
                                      .layout = cp->p.layout);
    VkResult r = vk_create_compute_pipeline(&ci, &f->pipe);
    if (r != VK_SUCCESS) LOG("[compute] cs %llx: packed pipeline for %ux%ux%u failed: %d\n", (unsigned long long)cp->code,
                             f->g[0], f->g[1], f->g[2], r);
    atomic_store(&f->state, r == VK_SUCCESS ? 1 : 2);
}

void build_compute(void *arg) {
    CsProg *cp = arg;
    uint64_t t0 = gfxhost__now_ns();
    int bs = build_begin("pipeline cs", cp->code, 0);
    size_t n = 0;
    uint32_t *spv = vk_glsl_to_spirv(cp->si->msl, STAGE_COMPUTE, "cs", &n);
    if (!spv) { atomic_store(&cp->p.state, 2); build_end(bs); return; }
    cp->p.nbinds = vk_reflect(spv, n, cp->p.binds, MAX_BIND);
    VkShaderModule m = vk_module(spv, n);
    free(spv);
    if (!m) {
        LOG("[compute] cs %llx: shader module creation failed\n", (unsigned long long)cp->code);
        atomic_store(&cp->p.state, 2);
        build_end(bs);
        return;
    }
    cp->p.layout = make_layout(&cp->p, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0);
    if (cp->p.pool_need & (1u << 30)) {
        LOG("[compute] cs %llx: pool lookups, but no pool set: failed\n", (unsigned long long)cp->code);
        vkDestroyShaderModule(g_vk.dev, m, NULL);
        atomic_store(&cp->p.state, 2);
        build_end(bs);
        return;
    }
    VkSpecializationMapEntry me[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    VkSpecializationInfo spec = {3, me, 12, cp->local};
    VkComputePipelineCreateInfo ci = VKI(ComputePipelineCreateInfo,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main",
                                                .pSpecializationInfo = &spec},
                                      .layout = cp->p.layout);
    SLOW_FEEDBACK(ci);
    extern bool g_shader_stats;
    extern __thread char g_stats_label[128];
    if (g_shader_stats) snprintf(g_stats_label, sizeof g_stats_label, "cs %llx", (unsigned long long)cp->code);
    uint64_t tc = gfxhost__now_ns();
    VkResult r = vk_create_compute_pipeline(&ci, &cp->pipe);
    SLOW_FEEDBACK_HIT(gfxhost__now_ns() - tc);
    stat_compile_note();
    if (r == VK_SUCCESS && cp->local[0] == 1 && cp->local[1] == 1 && cp->local[2] == 1 && cs_fold_on()) {
        char *fg = cs_fold_glsl(cp->si->msl);   // (the packed module before the state says ready: dispatch reads it then)
        size_t fn = 0;
        uint32_t *fs = fg ? vk_glsl_to_spirv(fg, STAGE_COMPUTE, "cs fold", &fn) : NULL;
        if (fs) cp->fold_mod = vk_module(fs, fn);
        free(fs);
        free(fg);
        LOG("[compute] cs %llx: 1x1x1 workgroups %s\n", (unsigned long long)cp->code,
            cp->fold_mod ? "packed" : "not packed (they may share state)");
    }
    atomic_store(&cp->p.state, r == VK_SUCCESS ? 1 : 2);
    build_end(bs);
    if (r != VK_SUCCESS) LOG("[compute] cs %llx: pipeline failed: %d\n", (unsigned long long)cp->code, r);
    slow_build(t0, "pipeline cs", cp->code, 0);
}


// shared_bytes: the program's workgroup shared memory size (its control section's word at 0x754, beside the local
// size at 0x748: One game's 8x8 / 256 / 32x9 programs give 0x100 / 0x400 / 0x210, 0 without LDS / STS);
// 0 = unknown (a prepared record): the translator sizes the array from the code (smem_size)
bool translate_compute(CsProg *cp, const uint8_t *code, size_t max, uint64_t addr, uint32_t shared_bytes) {
    maxwell_gmem_base = HEAP_BASE;
    maxwell_gmem_size = HEAP_MAX;
    maxwell_gmem_chunk_shift = gmem_chunk_shift();
    ShaderKey k = {0};
    k.glsl = 1;
    pthread_mutex_lock(&translate_lock);
    maxwell_cs_shared_bytes = shared_bytes;
    maxwell_cs_shared_max = g_vk.props.limits.maxComputeSharedMemorySize ? g_vk.props.limits.maxComputeSharedMemorySize : 16384;
    cp->si = maxwell_translate(code, max, STAGE_COMPUTE, &k);
    pthread_mutex_unlock(&translate_lock);
    cp->p.vi = cp->si;
    if (!cp->si->msl) {
        LOG("[compute] translate failed: %s (code %llx)\n", cp->si->error, (unsigned long long)addr);
        tierc_hint(cp->si->error);
        atomic_store(&cp->p.state, 2);
        return false;
    }
    return true;
}

static CsProg *compute_program(NvnProgram *np) {
    NvnShaderStage *ss = &np->stages[5];
    if (!ss->code_addr) return NULL;
    CsProg *hit = kt_get(&cs_kt, ss->code_addr);  // compute programs by code address
    if (hit) {
        if (shader_fp_check(&hit->p.fp[0], ss, "cs")) return hit;  // (keyed by code address: shader_prep.h)
        // new code under the address: as for graphics programs (get_program_)
        kt_note(&cs_alias_kt, kt_put(&cs_alias_kt, alias_key(ss->code_addr, hit->p.fp[0].hash, 0), hit));
        CsProg *alt = kt_get(&cs_alias_kt, alias_key(ss->code_addr, shader_stage_hash(ss), 0));
        if (alt && shader_fp_check(&alt->p.fp[0], ss, "cs")) {
            kt_note(&cs_kt, kt_put(&cs_kt, ss->code_addr, alt));
            return alt;
        }
    }
    uint32_t local[3];
    for (int i = 0; i < 3; i++) {
        local[i] = ss->control ? *(const uint32_t *)(ss->control + 0x748 + 4 * i) : 1;
        if (!local[i]) local[i] = 1;
    }
    if (shader_rec_recording()) {
        ShaderRec rec = {.kind = 'C', .vs = shader_stage_hash(ss), .local = {local[0], local[1], local[2]}};
        shader_rec_note(&rec);
    }
    uint64_t ch = shader_stage_hash(ss);
    CsProg *cp = ch && prep_cs_n ? PREP_GET(prep_cs, cs_content_key(ch, local)) : NULL;  // prepared before the game
    if (cp && shader_fp_check(&cp->p.fp[0], ss, "cs")) {
        kt_note(&cs_kt, kt_put(&cs_kt, ss->code_addr, cp));
        return cp;
    }
    shader_first_visit("compute", ch, 0, cs_content_key(ch, local));
    shader_code_note(ch, (const uint8_t *)(uintptr_t)ss->code_addr, ss->const_offset, ss->const_size);
    cp = calloc(1, sizeof *cp);
    shader_fp_check(&cp->p.fp[0], ss, "cs");  // (takes the fingerprint)
    cp->code = ss->code_addr;  // (for the build logs)
    kt_note(&cs_kt, kt_put(&cs_kt, ss->code_addr, cp));
    memcpy(cp->local, local, sizeof local);
    if (!translate_compute(cp, (const uint8_t *)(uintptr_t)ss->code_addr, ss->const_offset ? ss->const_offset : 0x10000, ss->code_addr,
                           ss->control ? *(const uint32_t *)(ss->control + 0x754) : 0))
        return cp;
    save_glsl(cp->si->msl, ss->code_addr, "cs");
    run_job(build_compute, cp);
    return cp;
}

void dispatch_compute(uint32_t gx, uint32_t gy, uint32_t gz) {
    snap_reason = "compute"; snapshots_invalidate(NULL);
    if (!st.program || !gx || !gy || !gz) return;
    CsProg *cp = compute_program(st.program);
    if (cp) fs_dispatch(cp->si);  // (NXGLUE_DEBUG_TEST=frameskip: what it reads is must-run)
    if (!cp || atomic_load(&cp->p.state) != 1) { SKIP_CS(!cp ? SK_NO_STAGES : atomic_load(&cp->p.state) == 2 ? SK_CS_FAILED : SK_CS_BUILDING); return; }
    {   // NXGLUE_DEBUG_TEST=skip_cs=<code address hex> (debug): skip that compute shader's dispatches, to see what it does
        static uint64_t skip = ~0ull;
        if (skip == ~0ull) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:skip_cs"); skip = e ? strtoull(e, NULL, 16) : 0; }
        if (skip && st.program->stages[5].code_addr == skip) { SKIP_CS(SK_DEBUG_SKIP); return; }
    }
    if (cp->si->uses_gmem && gfxhost__getenv("NXGLUE_DEBUG_LOG:log_cs_sbuf")) {  // (debug) the storage buffers bound to gmem dispatches
        static uint64_t seen_cs[16];
        static int seen_n[16];
        int k = 0;
        while (k < 15 && seen_cs[k] && seen_cs[k] != st.program->stages[5].code_addr) k++;
        seen_cs[k] = st.program->stages[5].code_addr;
        if (seen_n[k]++ < 24) {
            LOG("[cs] %llx %ux%ux%u:", (unsigned long long)st.program->stages[5].code_addr, gx, gy, gz);
            for (int i = 0; i < 16; i++)
                if (st.sbuf[5][i].addr) LOG(" sb%d %llx+%llx", i, (unsigned long long)st.sbuf[5][i].addr, (unsigned long long)st.sbuf[5][i].size);
            LOG("\n");
        }
    }
    st_cs_stores = cp->si->uses_gmem_store;
    snap_apply(5, 0xFFFF);  // (overlap) every bound slot: the probe / copy decision per range, before gfast and the sets read the table
    VkDescriptorSet pset = VK_NULL_HANDLE;  // (pool lookups: pool.c; before the command buffer is taken - it may be submitted)
    if (cp->p.pool_need) {
        pset = vk_pool_set(st.tpool, st.spool, cp->p.pool_need & ~(3u << 30));
        if (!pset) { SKIP_CS(SK_NO_POOL); return; }
    }
    vk_end_pass();
    VkCommandBuffer cb = vk_cmd();
    BAR_FULL(cb, B_D5);
    gp_mark(cb, "dispatch %ux%ux%u (local %ux%ux%u) cs %llx gmem %d", gx, gy, gz, cp->local[0], cp->local[1], cp->local[2],
            (unsigned long long)st.program->stages[5].code_addr, cp->si->uses_gmem);
    dl_note("dispatch %ux%ux%u cs %llx gmem %d", gx, gy, gz, (unsigned long long)st.program->stages[5].code_addr, cp->si->uses_gmem);
    nfeedback = 0;
    if (exec_ct_on()) {
        LOG("[ct] dispatch cs %llx %ux%ux%u | tex", (unsigned long long)st.program->stages[5].code_addr, gx, gy, gz);
        for (int i = 0; i < cp->si->ntex; i++) {
            NvnTexture *t = shader_texture_object(5, &cp->si->tex[i]);
            if (t) LOG(" %s%p/%#x", cp->si->tex[i].is_image ? "I:" : "", (void *)t, t->format);
        }
        LOG("\n");
    }
    if (cp->si->uses_gmem_map && gmir_on()) gmir_table(5, cp->si->uses_gmem_store, cb, gmap_tab);
    else if (cp->si->uses_gmem_map) gfast_prepare(cb);
    g_ind_cs_drv_set = false;
    if (g_debug_frame) LOG("[scale] dispatch %u %u %u (its images are the [scale] storage lines that follow)\n", gx, gy, gz);
    VkDescriptorSet ds = stage_set(&cp->p, cp->p.set_layout[0], 0, 5, cp->si, NULL, gx, gy, gz, NULL, NULL, NULL);
    if (vk_storage_sides_pending()) BAR_FULL(cb, B_D4D);   // (scaled storage images: their contents blitted into side images)
    CsFold *fold = NULL;   // (NXGLUE_DEBUG_FEATURE=cs_fold) this grid's packed pipeline, once built
    if (cp->fold_mod && !g_ind_cs.on) {  // (indirect: the grid isn't known here)
        for (int i = 0; i < cp->nfold && !fold; i++)
            if (cp->fold[i].g[0] == gx && cp->fold[i].g[1] == gy && cp->fold[i].g[2] == gz) fold = &cp->fold[i];
        if (!fold && cp->nfold < CS_FOLD_MAX) {
            fold = &cp->fold[cp->nfold++];
            fold->cp = cp, fold->g[0] = gx, fold->g[1] = gy, fold->g[2] = gz;
            run_job(build_cs_fold, fold);
        }
        if (fold && atomic_load(&fold->state) != 1) fold = NULL;   // (building, or failed: the plain pipeline)
    }
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, fold ? fold->pipe : cp->pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp->p.layout, 0, 1, &ds, 0, NULL);
    if (pset) rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp->p.layout, POOL_SET(STAGE_COMPUTE), 1, &pset, 0, NULL), vk_pool_bound(pset);
    if (gc_shift && cp->si->uses_gmem) gmem_chunk_bind(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cp->p.layout, GMEM_CHUNK_SET(STAGE_COMPUTE), 1u << STAGE_COMPUTE);
    if (g_ind_cs.on) {  // (ind_dispatch) the group counts from the GPU buffer, into the driver constants too (c0[0x200])
        if (g_ind_cs_drv_set) {
            VkBufferCopy gc = {g_ind_cs.off, g_ind_cs_drv.offset + 0x200, 12};
            rec_CmdCopyBuffer(cb, g_ind_cs.buf, g_ind_cs_drv.buffer, 1, &gc);
            BAR_FULL(cb, B_D5);
        }
        rec_CmdDispatchIndirect(cb, g_ind_cs.buf, g_ind_cs.off);
    } else if (fold) rec_CmdDispatch(cb, (gx * gy * gz + CS_FOLD_LOCAL - 1) / CS_FOLD_LOCAL, 1, 1);
    else rec_CmdDispatch(cb, gx, gy, gz);
    if (cp->si->uses_gmem_map && cp->si->uses_gmem_store) {
        if (gmir_on()) gmir_after_dispatch(cb);  // (its slots: readbacks; what follows reads the slots)
        else gfast_finish(cb);
    }
    vk_storage_sides_finish(cb);   // (side images blitted back onto the scaled textures: storage_side.h)
    if (cp->si->uses_gmem_store) vc_mark_sbufs(5);
    stat_dispatches++;
}

