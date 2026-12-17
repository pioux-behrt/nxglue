// gfx-host Vulkan executor: programs, descriptor set reuse and prepared objects.
// Split out of exec.c (research/optimization-study-20261125.md row S1); shared state in exec_int.h.
#include "exec_int.h"

static bool key_memo_on(void);
static bool set_reuse_on(void);

// ================================================================== programs

// ---- descriptor set reuse (graphics programs; port of vk-draw-cpu-2 d50bbce)
// Every draw allocated and wrote two descriptor sets (~20 descriptors) although most repeat the previous draw's of
// the same program: the textures and samplers are the same, and the uniform buffers are copies in the same transient
// ring buffer at new offsets. With the uniform buffers that move per draw declared dynamic (their offsets go to
// vkCmdBindDescriptorSets), the set's contents (buffers, ranges, views, samplers) repeat, so stage_set keeps the last
// set of each program and set index and binds it again while what it would write is identical. A kept set belongs to
// the pending submission (its pools are reset with the slot) and to the current view generation; buffers bound in
// sets are destroyed deferred (after the submissions using them), or at a reboot (ds_gen).
// NXGLUE_DEBUG_FEATURE=-set_reuse: no dynamic buffers, a new set per draw, as before.
int set_reuse = -1;
uint32_t ds_gen;  // bumped when a buffer bound in sets may be destroyed at once (reboot)
// Up to the device's limit for the whole pipeline layout (8 or more; NVIDIA 15, AMD 16), the uniform buffers whose
// copies move most: the game's constant buffers (bindings 2-16), the scale table (18), the driver constants (0), the
// tint (19), then the compiler constants (1: one copy per submission). (Build workers: before the program is ready.)
static void mark_dynamic(Prog *p) {
    if (!set_reuse_on()) return;
    uint32_t lim = g_vk.props.limits.maxDescriptorSetUniformBuffersDynamic, n = 0;
    if (lim > 32) lim = 32;
    static const int8_t tier_of[20] = {2, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 1, 3};
    for (int tier = 0; tier <= 4; tier++)
        for (int i = 0; i < p->nbinds && n < lim; i++) {
            VkBindingInfo *b = &p->binds[i];
            if (b->set > 1 || b->type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b->binding >= 20 || tier_of[b->binding] != tier) continue;
            b->type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            n++;
        }
    p->reuse = true;
    static _Atomic int logged, logged_left;  // (the limit once; programs left with static buffers: the first 4)
    int left = 0;
    for (int i = 0; i < p->nbinds; i++) left += p->binds[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && p->binds[i].set <= 1;
    if (!atomic_exchange(&logged, 1) || (left && atomic_fetch_add(&logged_left, 1) < 4))
        LOG("[vk] set reuse: %u dynamic uniform buffers allowed; a program with %u dynamic, %d left static\n", lim, n, left);
}

VkPipelineLayout make_layout(Prog *p, int nsets, VkShaderStageFlags s0, VkShaderStageFlags s1) {
    p->set_layout[0] = vk_set_layout(p->binds, p->nbinds, 0, s0);
    if (nsets > 1) p->set_layout[1] = vk_set_layout(p->binds, p->nbinds, 1, s1);
    bool gm = gc_shift && ((p->vi && p->vi->uses_gmem) || (p->fi && p->fi->uses_gmem));
    if (gm) p->set_layout[nsets++] = gmem_chunk_layout();
    // (pool lookups) the pool set at POOL_SET: an empty set before it when the heap chunk set is not there
    p->pool_need = (p->vi ? p->vi->pool_mask : 0) | (p->fi && p->fi != p->vi ? p->fi->pool_mask : 0);
    if (p->pool_need) {
        int ps = s1 ? POOL_SET(STAGE_FRAGMENT) : POOL_SET(STAGE_COMPUTE);
        VkDescriptorSetLayout pl = vk_pool_layout();
        if (!pl) p->pool_need = 1u << 30;  // (no pool set: the program fails)
        else {
            static VkDescriptorSetLayout empty;  // (build threads: made once, under the lock)
            static pthread_mutex_t empty_lock = PTHREAD_MUTEX_INITIALIZER;
            pthread_mutex_lock(&empty_lock);
            if (!empty) {
                VkDescriptorSetLayoutCreateInfo eci = VKI(DescriptorSetLayoutCreateInfo);
                VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &eci, NULL, &empty));
            }
            pthread_mutex_unlock(&empty_lock);
            while (nsets < ps) p->set_layout[nsets++] = empty;
            p->set_layout[nsets++] = pl;
            p->pool_need |= 1u << 31;  // (set: the layout has it)
        }
    }
    // (lazy chunks, vertex / fragment: the storage buffers' chunks as push constants, shader.h GMEM_DIRECT_MAX)
    VkPushConstantRange gd = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 * GMEM_DIRECT_MAX};
    bool direct = gm && gc_lazy && s1 == VK_SHADER_STAGE_FRAGMENT_BIT;
    // (NXGLUE_DEBUG_FEATURE=push_cb: the shaders' promoted constant buffer words, ShaderInfo.npush: vertex from 0, fragment after)
    VkPushConstantRange pcr[2];
    uint32_t npcr = 0;
    if (!direct && p->vi && p->vi->npush) pcr[npcr++] = (VkPushConstantRange){VK_SHADER_STAGE_VERTEX_BIT, 0, p->vi->npush * 4u};
    if (!direct && p->fi && p->fi->npush) pcr[npcr++] = (VkPushConstantRange){VK_SHADER_STAGE_FRAGMENT_BIT, p->fi->push_base, p->fi->npush * 4u};
    VkPipelineLayoutCreateInfo ci = VKI(PipelineLayoutCreateInfo, .setLayoutCount = (uint32_t)nsets,
                                     .pSetLayouts = p->set_layout, .pushConstantRangeCount = direct ? 1 : npcr,
                                     .pPushConstantRanges = direct ? &gd : npcr ? pcr : NULL);
    VkPipelineLayout l;
    VK_CHECK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &l));
    return l;
}

void save_glsl(const char *src, uint64_t addr, const char *suffix) {
    if (!gfxhost__env_on("NXGLUE_DEBUG_TRACE:save_msl", 0)) return;
    mkdir("build/glsl", 0755);
    char path[256];
    snprintf(path, sizeof path, "build/glsl/%llx_%s.glsl", (unsigned long long)addr, suffix);
    FILE *f = fopen(path, "w");
    if (f) { fputs(src, f); fclose(f); }
}

// NXGLUE_DEBUG_TEST=glsl_override=<dir> (debugging): <dir>/<code addr>_<vs|fs>.glsl (prepared programs: <fragment hash>_pfs.glsl)
// replaces the translated GLSL of that shader. (The SPIR-V cache is keyed by the source, so no cache flag is needed.)
static void glsl_override(char **msl, uint64_t addr, const char *suffix) {
    const char *dir = gfxhost__getenv("NXGLUE_DEBUG_TEST:glsl_override");
    if (!dir || !*msl) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%llx_%s.glsl", dir, (unsigned long long)addr, suffix);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *src = malloc((size_t)n + 1);
    if (src && fread(src, 1, (size_t)n, f) == (size_t)n) { src[n] = 0; *msl = src; LOG("[shader] GLSL override %s\n", path); }
    else free(src);
    fclose(f);
}

void slow_note_build(const char *what, uint64_t ns);  // (slowframe.h: the slow-frame log's counts; every build,
void slow_note_cache_hit(void);                       // and the pipelines the driver's cache had)
ShaderInfo *slow_translate(const uint8_t *code, size_t max_size, int stage, const ShaderKey *key);
// (after the create call, ns its time: a cache hit is the feedback bit or under 5 ms, stat_pipe_note)

// A build the driver takes over a second for is logged with its shaders: draws and dispatches are skipped until it
// is done, which looked like a rendering bug (the chain chomps' compute with the heap in chunks: never ready). Such a
// build also has the pipeline cache saved a few seconds later (device.c vk_pipeline_cache_save_soon), not only every
// few minutes and at exit: a run killed in a long first scene kept none of its slow builds.
void vk_pipeline_cache_save_soon(void);  // (device.c)
void slow_build(uint64_t t0, const char *what, uint64_t code0, uint64_t code1) {
    slow_note_build(what, gfxhost__now_ns() - t0);
    uint64_t ms = (gfxhost__now_ns() - t0) / 1000000;
    if (ms < 1000) return;
    vk_pipeline_cache_save_soon();
    static int n;
    if (n++ < 40) LOG("[shader] slow build: %s %llx %llx took %llu ms\n", what, (unsigned long long)code0, (unsigned long long)code1, (unsigned long long)ms);
}

// A fragment shader the translator gave early fragment tests (lazy chunks, translate.c glsl_early_tests): removes the
// OpExecutionMode EarlyFragmentTests (in place; true if there was one). Alpha to coverage drops samples after the
// shader, and with early tests their depth / stencil would already be written: those pipelines take this module.
static bool spirv_strip_early_tests(uint32_t *w, size_t *nwords) {
    for (size_t i = 5; i < *nwords;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xFFFF;
        if (!n || i + n > *nwords) return false;
        if (op == 54) return false;  // OpFunction: past the execution modes
        if (op == 16 && n == 3 && w[i + 2] == 9) {  // OpExecutionMode %main EarlyFragmentTests
            memmove(w + i, w + i + n, (*nwords - i - n) * sizeof *w);
            *nwords -= n;
            return true;
        }
        i += n;
    }
    return false;
}

// The varying renumbering (g_vk.varying_compact: Mesa drivers by default; spirv_varyings.c says why):
// the pair's varyings renumbered from 0 when a fragment input sits at Location 16 or above. The core's programs are
// vertex + fragment only, so the vertex shader is the producer. Once per program, on the translated SPIR-V after
// shader rules and replacements (they are in the GLSL), before its modules are made. The SPIR-V cache keeps the
// shaders as translated (vk_glsl_to_spirv stored them already; this is the caller's copy), and the driver's pipeline
// cache keys on the modules' words, so its entries follow. A pair the pass can't handle is kept as it was, logged
// (the first 8) and counted (gfxhost__core_varying_counts: the usage manifest's varying.bailout).
static _Atomic uint64_t varying_done, varying_kept;
void gfxhost__core_varying_counts(uint64_t *renumbered, uint64_t *kept) {
    if (renumbered) *renumbered = atomic_load(&varying_done);
    if (kept) *kept = atomic_load(&varying_kept);
}
static void compact_varyings(Prog *p, uint32_t *sv, size_t nv, uint32_t *sf, size_t nf) {
    char info[256];
    int r = gfxhost__spv_compact_varyings(sv, nv, sf, nf, GFXHOST__VARYING_LIMIT, info, sizeof info);
    uint64_t v = p->code[0] ? p->code[0] : p->prep_vh, f = p->code[1] ? p->code[1] : p->prep_fh;
    if (r > 0 && atomic_fetch_add(&varying_done, 1) < 16)
        LOG("[vk] varyings renumbered, vs/fs %llx %llx: %s\n", (unsigned long long)v, (unsigned long long)f, info);
    else if (r < 0 && atomic_fetch_add(&varying_kept, 1) < 8)
        LOG("[vk] varyings not renumbered, vs/fs %llx %llx: %s\n", (unsigned long long)v, (unsigned long long)f, info);
}

void compile_program(void *arg) {
    Prog *p = arg;
    uint64_t t0 = gfxhost__now_ns();
    int bs = build_begin("modules vs/fs", p->code[0] ? p->code[0] : p->prep_vh, p->code[1] ? p->code[1] : p->prep_fh);
    size_t nv = 0, nf = 0;
    uint32_t *sv = vk_glsl_to_spirv(p->vi->msl, STAGE_VERTEX, "vs", &nv);
    uint32_t *sf = sv ? vk_glsl_to_spirv(p->fi->msl, STAGE_FRAGMENT, "fs", &nf) : NULL;
    if (!sv || !sf) { free(sv); free(sf); atomic_store(&p->state, 2); build_end(bs); return; }
    p->nbinds = vk_reflect(sv, nv, p->binds, MAX_BIND);
    p->nbinds += vk_reflect(sf, nf, p->binds + p->nbinds, MAX_BIND - p->nbinds);
    if (g_vk.varying_compact && !p->vi->xfb_mask) compact_varyings(p, sv, nv, sf, nf);
    p->vs = vk_module(sv, nv);
    p->fs = vk_module(sf, nf);
    if (spirv_strip_early_tests(sf, &nf)) p->fs_late = vk_module(sf, nf);
    free(sv);
    free(sf);
    mark_dynamic(p);
    p->layout = make_layout(p, 2, VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT);
    if (p->pool_need & (1u << 30)) {
        LOG("[shader] vs/fs %llx %llx: pool lookups, but no pool set: failed\n", (unsigned long long)p->code[0], (unsigned long long)p->code[1]);
        atomic_store(&p->state, 2);
        build_end(bs);
        return;
    }
    stat_compile_note();
    if (!p->vs || !p->fs) LOG("[shader] vs/fs %llx %llx: shader module creation failed\n", (unsigned long long)p->code[0], (unsigned long long)p->code[1]);
    atomic_store(&p->state, p->vs && p->fs ? 1 : 2);
    build_end(bs);
    slow_build(t0, "modules vs/fs", p->code[0], p->code[1]);
}

// A Tier C program (translate.c bindless_slot: a computed, predicated or attribute texture handle) with pool lookups
// off fails by name; the first one in a run also says how to turn them on. Pool lookups are a port default for the
// games that have Tier C programs (the descriptor-indexing features stay off for the others): the port
// sets GFXHOST_POOL_TEXTURES=1 among its port-origin settings; =0 / =1 in the environment still win.
void tierc_hint(const char *err) {
    static atomic_int once;
    if (!err || !strstr(err, "(Tier C, pool lookups off)") || atomic_exchange(&once, 1)) return;
    LOG("[shader] Tier C program with pool lookups off: this game needs GFXHOST_POOL_TEXTURES=1 (a port default in "
        "its settings; docs/SETTINGS.md) to draw it\n");
}

// Translates both stages (false: failed, logged). Holds the translator for the whole program.
bool translate_program_now(Prog *p) {
    maxwell_gmem_base = HEAP_BASE;
    maxwell_gmem_size = HEAP_MAX;
    maxwell_gmem_chunk_shift = gmem_chunk_shift();
    pthread_mutex_lock(&translate_lock);
    maxwell_const_data = (const uint8_t *)(uintptr_t)(p->code[0] + p->cmax[0]), maxwell_const_size = p->cmax[0] != 0x10000 ? p->csize[0] : 0;
    // (NXGLUE_DEBUG_FEATURE=push_cb: the vertex shader's words first; vertex and fragment together within the device's limit,
    // which Vulkan only guarantees at 128 bytes, and at most 64 words)
    uint32_t pc_words = g_vk.props.limits.maxPushConstantsSize / 4;
    maxwell_push_base = 0, maxwell_push_cap = pc_words < 64 ? pc_words : 64;
    maxwell_xfb = p->vkey.xfb ? &p->xfb : NULL;
    p->vi = maxwell_translate((const uint8_t *)(uintptr_t)p->code[0], p->cmax[0], STAGE_VERTEX, &p->vkey);
    maxwell_xfb = NULL;
    if (p->vi->msl) {
        p->fkey.vs_out_mask = p->vi->out_mask;
        maxwell_const_data = (const uint8_t *)(uintptr_t)(p->code[1] + p->cmax[1]), maxwell_const_size = p->cmax[1] != 0x10000 ? p->csize[1] : 0;
        maxwell_push_base = p->vi->npush * 4u;  // (the fragment shader's words after them)
        p->fi = maxwell_translate((const uint8_t *)(uintptr_t)p->code[1], p->cmax[1], STAGE_FRAGMENT, &p->fkey);
        if (p->fi->msl && p->fi->uint_in_mask) {
            // (pool lookups) the fragment shader reads a handle from these varyings as flat uvec4: the vertex shader
            // writes them that way (shader.h maxwell_vs_uint_outs), translated again
            maxwell_const_data = (const uint8_t *)(uintptr_t)(p->code[0] + p->cmax[0]), maxwell_const_size = p->cmax[0] != 0x10000 ? p->csize[0] : 0;
            maxwell_push_base = 0;
            maxwell_vs_uint_outs = p->fi->uint_in_mask;
            maxwell_xfb = p->vkey.xfb ? &p->xfb : NULL;
            ShaderInfo *vi = maxwell_translate((const uint8_t *)(uintptr_t)p->code[0], p->cmax[0], STAGE_VERTEX, &p->vkey);
            maxwell_xfb = NULL;
            maxwell_vs_uint_outs = 0;
            if (vi->msl && vi->npush == p->vi->npush) {
                maxwell_free(p->vi);
                p->vi = vi;
                static int nlog;
                if (nlog < 8)
                    LOG("[shader] vs %llx: generic outputs %#x as flat uvec4 (pool handles in fs %llx)%s\n", (unsigned long long)p->code[0],
                        p->fi->uint_in_mask, (unsigned long long)p->code[1], ++nlog == 8 ? " (further ones not logged)" : "");
            }
            else {
                snprintf(p->fi->error, sizeof p->fi->error, "pool handle varyings: the vertex shader as flat uvec4 %s",
                         vi->msl ? "moved its push constants" : vi->error);
                free(p->fi->msl);
                p->fi->msl = NULL;
                maxwell_free(vi);
            }
        }
    }
    maxwell_const_data = NULL, maxwell_const_size = 0;
    pthread_mutex_unlock(&translate_lock);
    if (!p->vi->msl) {
        LOG("[shader] VS translate failed: %s (code %llx)\n", p->vi->error, (unsigned long long)p->code[0]);
        tierc_hint(p->vi->error);
        atomic_store(&p->state, 2);
        return false;
    }
    if (!p->fi->msl) {
        LOG("[shader] FS translate failed: %s\n", p->fi->error);
        tierc_hint(p->fi->error);
        atomic_store(&p->state, 2);
        return false;
    }
    glsl_override(&p->vi->msl, p->code[0], "vs");  // (by code address; prepared programs by their fragment hash)
    glsl_override(&p->fi->msl, p->code[1], "fs");
    if (p->fs_rt_hash) glsl_override(&p->fi->msl, p->fs_rt_hash, "pfs");
    p->vs_uses_vid = strstr(p->vi->msl, "gl_VertexIndex") != NULL;
    return true;
}

static void translate_program(void *arg) {
    Prog *p = arg;
    if (!translate_program_now(p)) return;
    save_glsl(p->vi->msl, p->code[0], p->vkey.rt_cap ? "vsr" : p->vkey.velocity ? "vsv" : p->vkey.point_size ? "vsp" : "vs");  // (vsp: the point list variant; vsv / fsv: velocity)
    save_glsl(p->fi->msl, p->code[1], p->fkey.velocity ? "fsv" : "fs");
    run_job(compile_program, p);
}

// ================================================================== prepared objects (shader_prep.h)
// Built before the game from the shipped variant list; found by content (code hashes + keys) at first use, as code
// addresses differ from run to run. Kept for the whole process (reboots included). prep_lock guards the tables.
pthread_mutex_t prep_lock = PTHREAD_MUTEX_INITIALIZER;
PrepEnt *prep_progs, *prep_pipes, *prep_cs;  // program / pipeline / compute content key -> Prog / Pipe / CsProg
size_t prep_progs_cap, prep_pipes_cap, prep_cs_cap, prep_progs_n, prep_pipes_n, prep_cs_n;
_Atomic int prep_pending;

void *prep_get(PrepEnt *t, size_t cap, uint64_t key) {
    if (!cap) return NULL;
    if (!key) key = 1;
    for (size_t j = key & (cap - 1); t[j].key; j = (j + 1) & (cap - 1))
        if (t[j].key == key) return t[j].obj;
    return NULL;
}
void prep_put(PrepEnt **t, size_t *cap, size_t *n, uint64_t key, void *obj) {
    if (!key) key = 1;
    if (*n * 2 >= *cap) {
        size_t nc = *cap ? *cap * 2 : 1024;
        PrepEnt *nt = calloc(nc, sizeof *nt);
        for (size_t i = 0; i < *cap; i++)
            if ((*t)[i].key) {
                size_t j = (*t)[i].key & (nc - 1);
                while (nt[j].key) j = (j + 1) & (nc - 1);
                nt[j] = (*t)[i];
            }
        free(*t);
        *t = nt, *cap = nc;
    }
    size_t j = key & (*cap - 1);
    while ((*t)[j].key && (*t)[j].key != key) j = (j + 1) & (*cap - 1);
    if (!(*t)[j].key) (*n)++;
    (*t)[j] = (PrepEnt){key, obj};
}

uint64_t prog_content_key(uint64_t vh, uint64_t fh, const ShaderKey *vkey, const ShaderKey *fkey) {
    uint64_t h = 0xcbf29ce484222325ull;
    const uint64_t c[2] = {vh, fh};
    const uint8_t *b = (const uint8_t *)c;
    for (size_t i = 0; i < sizeof c; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    b = (const uint8_t *)vkey;
    for (size_t i = 0; i < SHADERKEY_BASE; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    if (vkey->xfb) { h ^= 0xFB00u + vkey->xfb; h *= 0x100000001B3ull; }  // (none: as before)
    for (int i = 0; i < 8; i++) { h ^= fkey->rt_kind[i]; h *= 0x100000001B3ull; }
    if (fkey->alpha_func) { h ^= 0xA0u + fkey->alpha_func; h *= 0x100000001B3ull; }  // (none: as before)
    if (maxwell_key_stencil(fkey)) { h ^= 0x5700000u + maxwell_key_stencil(fkey); h *= 0x100000001B3ull; }  // (none: as before)
    if (fkey->depth_keep) { h ^= 0xD0u; h *= 0x100000001B3ull; }  // (none: as before)
    if (vkey->velocity | fkey->velocity) { h ^= 0x7E100000u + (vkey->velocity << 8) + fkey->velocity; h *= 0x100000001B3ull; }  // (none: as before)
    if (vkey->rt_cap) { h ^= 0x52540000u + vkey->rt_cap; h *= 0x100000001B3ull; }  // (exec_rt.c capture variant; none: as before)
    h ^= g_vk.varying_compact; h *= 0x100000001B3ull;  // (the program's modules depend on the row)
    return h;
}

static bool prog_fp_check(Prog *p, NvnProgram *np) {  // (the lookups below are by code address: shader_prep.h)
    bool v = shader_fp_check(&p->fp[0], &np->stages[0], "vs");
    bool f = shader_fp_check(&p->fp[1], &np->stages[1], "fs");
    return v && f;  // false: other code now under one of its addresses
}

// Key memo: draws mostly repeat the program and pipeline state of a recent draw. draw_ compares the inputs of the
// program lookup with the previous lookup's, and those of the pipeline lookup with the last ones of that program
// (plain compares of everything the keys are made from), and reuses the answer instead of hashing the program key
// byte by byte and filling + hashing the ~700-byte PipeKey. The answers are the objects the tables give. key_gen:
// bumped by vk_exec_reset (tables cleared). NXGLUE_DEBUG_FEATURE=-key_memo: off.
int key_memo = -1;
uint32_t key_gen = 1;

static Prog *get_program_(NvnProgram *np, ShaderKey *vkey, ShaderKey *fkey);
Prog *get_program(NvnProgram *np, ShaderKey *vkey, ShaderKey *fkey) {
    static struct { uint64_t code[2]; ShaderKey vkey; uint8_t rt[8], afn, dkeep; uint32_t sten, gen, vel; uint8_t rtc; Prog *prog; } m;
    bool on = key_memo_on();
    if (on && m.prog && m.gen == key_gen && (np->stage_mask & 3) == 3 && m.code[0] == np->stages[0].code_addr &&
        m.code[1] == np->stages[1].code_addr && !memcmp(&m.vkey, vkey, SHADERKEY_BASE) && m.vkey.xfb == vkey->xfb && !memcmp(m.rt, fkey->rt_kind, 8) &&
        m.afn == fkey->alpha_func && m.sten == maxwell_key_stencil(fkey) && m.dkeep == fkey->depth_keep &&
        m.vel == (vkey->velocity << 8 | fkey->velocity) && m.rtc == vkey->rt_cap) {
        prof_prog_memo++;
        if (prog_fp_check(m.prog, np)) return m.prog;  // (as a table hit; else the code changed: look it up again)
    }
    Prog *p = get_program_(np, vkey, fkey);
    if (on && p) {
        m.code[0] = np->stages[0].code_addr; m.code[1] = np->stages[1].code_addr;
        m.vkey = *vkey; memcpy(m.rt, fkey->rt_kind, 8); m.afn = fkey->alpha_func; m.sten = maxwell_key_stencil(fkey); m.dkeep = fkey->depth_keep; m.vel = vkey->velocity << 8 | fkey->velocity; m.rtc = vkey->rt_cap; m.gen = key_gen; m.prog = p;
    }
    return p;
}

// A program without a fragment stage (depth-only passes: One game's shadow maps bind a vertex-only program)
// draws with this one: an NVN stage blob (0x30-byte header, a fragment SPH that writes no output, EXIT), so the
// pipeline's colour write masks are all 0 (pipe key write_mask from fi->out_mask) and depth / stencil work as bound.
// A host address in Prog.code[1] (log names, save_glsl, glsl_override key it like a game address).
#define NULL_FS_SIZE 0x100
static uint8_t null_fs[0x400] __attribute__((aligned(256)));  // (0x400: the stats label hashes 0x200 bytes from +0x30)
static void null_fs_init(void) {
    uint32_t magic = 0x12345678u, sph0 = 2u | 3u << 5 | 5u << 10;  // (fragment SPH, version 3, type 5; omap 0)
    memcpy(null_fs, &magic, 4);
    memcpy(null_fs + 0x30, &sph0, 4);
    const uint64_t code[4] = {0x001f8000fc0007e0ull /* scheduling */, 0xe30000000007000full /* EXIT */,
                              0xe2400fffff87000full /* BRA self */, 0};
    memcpy(null_fs + 0x80, code, sizeof code);
}
static const uint8_t *null_fs_blob(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, null_fs_init);
    return null_fs;
}

static Prog *get_program_(NvnProgram *np, ShaderKey *vkey, ShaderKey *fkey) {
    if (!(np->stage_mask & 1)) return NULL;
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 2; i++) { uint64_t a = np->stages[i].code_addr; for (int k = 0; k < 8; k++) { h ^= (a >> (k * 8)) & 0xFF; h *= 0x100000001B3ull; } }
    const uint8_t *vb = (const uint8_t *)vkey;
    for (size_t i = 0; i < SHADERKEY_BASE; i++) { h ^= vb[i]; h *= 0x100000001B3ull; }
    if (vkey->xfb) { h ^= 0xFB00u + vkey->xfb; h *= 0x100000001B3ull; }  // (none: as before)
    for (int i = 0; i < 8; i++) { h ^= fkey->rt_kind[i]; h *= 0x100000001B3ull; }
    if (fkey->alpha_func) { h ^= 0xA0u + fkey->alpha_func; h *= 0x100000001B3ull; }
    if (maxwell_key_stencil(fkey)) { h ^= 0x5700000u + maxwell_key_stencil(fkey); h *= 0x100000001B3ull; }  // (none: as before)
    if (fkey->depth_keep) { h ^= 0xD0u; h *= 0x100000001B3ull; }  // (none: as before)
    if (vkey->velocity | fkey->velocity) { h ^= 0x7E100000u + (vkey->velocity << 8) + fkey->velocity; h *= 0x100000001B3ull; }  // (none: as before)
    if (vkey->rt_cap) { h ^= 0x52540000u + vkey->rt_cap; h *= 0x100000001B3ull; }  // (exec_rt.c capture variant; none: as before)
    if (!h) h = 1;
    Prog *hit = kt_get(&prog_kt, h);
    uint64_t vh = 0, fh = 0;
    if (hit) {
        if (prog_fp_check(hit, np)) return hit;
        // New code under the same address(es) (shader_prep.h): keep the old program for its code, use or build the
        // program of the code there now
        kt_note(&prog_alias_kt, kt_put(&prog_alias_kt, alias_key(h, hit->fp[0].hash, hit->fp[1].hash), hit));
        vh = shader_stage_hash(&np->stages[0]), fh = shader_stage_hash(&np->stages[1]);
        Prog *alt = kt_get(&prog_alias_kt, alias_key(h, vh, fh));
        if (alt && prog_fp_check(alt, np)) {
            kt_note(&prog_kt, kt_put(&prog_kt, h, alt));
            return alt;
        }
    }
    {   // prepared before the game (the same code and keys)
        if (!hit) vh = shader_stage_hash(&np->stages[0]), fh = shader_stage_hash(&np->stages[1]);
        uint64_t ck = prog_content_key(vh, fh, vkey, fkey);
        if (vkey->xfb && np->xfb) {  // (the layout comes from the control section, not the code: in the key too)
            const uint8_t *xb = (const uint8_t *)np->xfb;
            for (size_t i = 0; i < sizeof *np->xfb; i++) { ck ^= xb[i]; ck *= 0x100000001B3ull; }
        }
        Prog *pp = vh && fh && prep_progs_n ? PREP_GET(prep_progs, ck) : NULL;
        if (pp && prog_fp_check(pp, np)) {
            kt_note(&prog_kt, kt_put(&prog_kt, h, pp));
            return pp;
        }
        shader_first_visit("program", vh, fh, ck);
        // the code store (shader_prep.h): the stages' code while it is in guest memory, for the next start's replay
        shader_code_note(vh, (const uint8_t *)(uintptr_t)np->stages[0].code_addr, np->stages[0].const_offset, np->stages[0].const_size);
        if (np->stage_mask & 2)
            shader_code_note(fh, (const uint8_t *)(uintptr_t)np->stages[1].code_addr, np->stages[1].const_offset, np->stages[1].const_size);
    }
    Prog *p = calloc(1, sizeof *p);
    prog_fp_check(p, np);  // (takes the fingerprint)
    kt_note(&prog_kt, kt_put(&prog_kt, h, p));
    for (int i = 0; i < 2; i++) {
        p->code[i] = np->stages[i].code_addr;
        p->cmax[i] = np->stages[i].const_offset ? np->stages[i].const_offset : 0x10000;
        p->csize[i] = np->stages[i].const_size;
    }
    if (!(np->stage_mask & 2) || !p->code[1]) {  // (vertex only: the null fragment stage)
        p->code[1] = (uint64_t)(uintptr_t)null_fs_blob(), p->cmax[1] = NULL_FS_SIZE, p->csize[1] = 0;
        static _Atomic int logged;
        if (atomic_fetch_add(&logged, 1) < 4) LOG("[shader] vs %llx without a fragment stage: null fragment shader (no colour writes)\n", (unsigned long long)p->code[0]);
    }
    p->vkey = *vkey;
    if (vkey->xfb && np->xfb) p->xfb = *np->xfb, p->xfb_discard = !(np->stage_mask & 2);
    p->fkey = *fkey;
    run_translate(translate_program, p);
    return p;
}

