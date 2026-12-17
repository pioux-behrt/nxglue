// The pool set (GFXHOST_POOL_TEXTURES=1; translate.c / shader.h maxwell_pool_textures): Tier C bindless lookups -
// a handle that is computed, written under a predicate or carried by a flat varying - index descriptor arrays that
// mirror the NVN texture and sampler pools (set POOL_SET: graphics 3, compute 2). One set per (texture pool, sampler
// pool) pair the game draws with, kept from draw to draw: no descriptor is written while nothing changes.
//
// What a set holds (shader.h): POOL_META_BINDING a storage buffer {uvec4 n; vec4 m[]} (n.x / n.y: the valid texture /
// sampler entries, the index of the dummy past them; m[tic]: the texture's rscale row), POOL_SMP_BINDING the pool's
// samplers, POOL_SMPC_BINDING the same with compare on (a shadow tap through a compare-off sampler compares, as on the
// console: textures.c vk_sampler_shadow), POOL_TEX_BINDING + type each texture's view of that type, POOL_DEP_BINDING +
// type the same for shadow taps (depth formats only; the 1x1 depth dummy elsewhere, as exec.c shadow_slot_check).
//
// Two ways to keep a set (src/device/vk_setup.c picks; g_vk.pool_uab): update-after-bind, as described below, or
// plain - no binding flags and no descriptor-indexing binding feature, so drivers that pay for those features on
// every submission (RADV before 26: the global buffer list) pay nothing. A plain set is written only while no
// command buffer uses it, the open one included: a stale set the open command buffer has bound is left for another
// (idle, or waited for); when every set is bound in the open command buffer, that command buffer is submitted first
// (exec.c asks for the set before the draw's pass begins), the oldest set is waited for and written: a draw never
// reads a stale set (counted, `flushes`).
// Every entry of a binding a shader declares is always written (the real view or the dummy), so plain needs no
// partially-bound flag.
//
// Updates: NVN registrations (objects.c register_texture / pool_entries_forget / the sampler registrations) mark the
// entry in every set of the pair (backend_pool_entry); a view destroyed under a set (textures.c defer) marks the
// entries that held it. A set is brought up to date at the first pool draw that uses it, only while no submitted
// work uses it (update-after-bind covers the open command buffer: the GPU sees the descriptors as they are at
// submit, which is what the console does with pool memory); a set still in flight is left for one of the others
// (POOL_SETS per pair, each with its own dirty bits), or waited for when all are.
//
// Residency is lazy and bounded: an entry whose texture has no image yet reads the dummy, and is created (vk_tex:
// image + upload) within NXGLUE_DEBUG_TUNE=pool_ms per frame (default 2), and only while the GPU heaps' use is under 85 %
// of their budget and under NXGLUE_DEBUG_TUNE=mem_cap_mb (90 % of it), the test machines' cap. Each frame the live
// resident entries get the upload check bound textures get from their lookups (vk_tex: page-tracked, cheap). The
// fps line shows `pool <resident>/<live>`.
//
// Not followed per draw (a pool entry is one view for every draw): feedback snapshots, frame interpolation's entry
// swaps and copy aliases.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "record.h"
#include "ext_present.h"

extern uint64_t vk_frame_counter(void);
void renderer_texture_scale(NvnTexture *t, float *sx, float *sy);
void renderer_texture_fraction(NvnTexture *t, float *fx, float *fy);

// The pool's shadow sampler binding (psmpc, samplerShadow) needs a compare sampler for every entry: an entry whose
// sampler has compare off gets a copy with compare on (its own compare function), made once per base sampler.
static VkSampler shadow_default(void) {  // (an entry past the sampler pool: compare LEQUAL, clamp)
    static VkSampler s;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if (!s) {
        VkSamplerCreateInfo si = VKI(SamplerCreateInfo, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f,
                                  .compareEnable = VK_TRUE, .compareOp = VK_COMPARE_OP_LESS_OR_EQUAL);
        VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s));
    }
    pthread_mutex_unlock(&mu);
    return s;
}
static VkSampler shadow_variant(NvnSamplerDesc *d) {
    VkSampler base = vk_sampler(d);
    if (d->compare_mode) return base;
    enum { NMAP = 4096 };
    static struct { VkSampler base, cmp; } map[NMAP];
    static int nmap;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    uint32_t h = (uint32_t)(((uint64_t)(uintptr_t)base * 0x9E3779B97F4A7C15ull) >> 52) & (NMAP - 1);
    for (int k = 0; k < NMAP; k++, h = (h + 1) & (NMAP - 1)) {
        if (map[h].base == base) { VkSampler c = map[h].cmp; pthread_mutex_unlock(&mu); return c; }
        if (!map[h].base) break;
    }
    VkSampler c = base;  // (the map full: the plain sampler - logged once)
    if (nmap < NMAP * 3 / 4) {
        NvnSamplerDesc q = *d;
        q.compare_mode = 1;
        q.backend = NULL;
        c = vk_sampler(&q);
        map[h].base = base, map[h].cmp = c, nmap++;
    } else {
        static int nlog;
        if (!nlog++) LOG("[vk] pool textures: shadow sampler map full: plain samplers in the shadow binding\n");
    }
    pthread_mutex_unlock(&mu);
    return c;
}

enum { POOL_PAIRS = 4, POOL_SETS = 3, NBIND = 32 };
// the bindings a set has (shader.h): tex types 1D..1D_ARRAY and 2D_MS (no buffer), dep types that take a compare
static bool bind_tex(int b) { return b >= POOL_TEX_BINDING && b <= POOL_TEX_BINDING + TEXTYPE_2D_MS && b != POOL_TEX_BINDING + TEXTYPE_BUFFER; }
static bool bind_dep(int b) {
    int t = b - POOL_DEP_BINDING;
    return t == TEXTYPE_1D || t == TEXTYPE_2D || t == TEXTYPE_CUBE || t == TEXTYPE_2D_ARRAY || t == TEXTYPE_CUBE_ARRAY || t == TEXTYPE_1D_ARRAY;
}
static bool bind_img(int b) { return bind_tex(b) || bind_dep(b); }
static int bind_type(int b) { return bind_tex(b) ? b - POOL_TEX_BINDING : b - POOL_DEP_BINDING; }

typedef struct {
    VkDescriptorSet set;
    VkBuffer meta;
    VmaAllocation mmem;
    float *mptr;                 // (mapped) uvec4 n, then vec4 rows
    uint64_t last_seq;           // the last submission that uses it (0: none yet)
    uint32_t init;               // bindings written in full
    _Atomic uint64_t *dirty_t, *dirty_s;
    VkImageView *wview[NBIND];   // (image bindings, once written) the view at each entry
    uint32_t wn, wns;            // the n.x / n.y written
} PSet;
typedef struct {
    NvnDescPool *tp, *sp;
    PSet s[POOL_SETS];
    int cur;
    uint64_t frame;
    _Atomic uint64_t *want;      // entries whose texture has no image yet
    uint32_t live, resident;
} PPair;

static VkDescriptorSetLayout g_layout;
static VkDescriptorPool g_dpool;
static uint32_t g_tcap, g_scap;  // entries per texture / sampler binding (the dummy at the last one)
static PPair g_pairs[POOL_PAIRS];
static int g_npairs;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;  // (pairs: registrations come from the game's threads)
static VkImageView g_dead[256];
static int g_ndead;
static bool g_dead_overflow;
static uint64_t g_base_use;  // (GPU heap use when the first pool set was made: the peak lines' baseline)
static uint64_t st_created_bytes, st_created, st_budget_hits, st_writes, st_waits, st_switches, st_peak_resident, st_mem_stops, st_flushes;
static PSet *g_last;  // (vk_pool_bound) the set vk_pool_set returned last

static inline void bit_set(_Atomic uint64_t *m, uint32_t i) { atomic_fetch_or_explicit(&m[i >> 6], 1ull << (i & 63), memory_order_relaxed); }
static uint32_t words(uint32_t n) { return (n + 63) / 64; }

// (textures.c defer) a view on its way out: the entries that hold it are written again before their sets' next use
void vk_pool_view_dead(VkImageView v) {
    if (!maxwell_pool_textures || !g_layout || !v) return;
    pthread_mutex_lock(&g_mu);
    if (g_ndead < 256) g_dead[g_ndead++] = v;
    else g_dead_overflow = true;
    pthread_mutex_unlock(&g_mu);
}

// (textures.c vk_tex_note_write) the rscale rows of these textures' entries changed: written again before next use.
// Each texture's entries come from its slot list (objects.c nvn_tex_slot_entries): O(entries x pairs). The walk of
// every row of every pair (rows_dirty_walk) is left for a texture whose list overflowed. It was 6-9 % of the
// translating thread in one game (12-05 profile): a size-aliased target that flips between
// whole and part writes marks its users at every pass start, each time a walk of ~3400 rows per pair.
static void rows_dirty_walk(NvnTexture *const *ts, uint32_t n, bool mark, bool *seen) {
    for (int p = 0; p < g_npairs; p++) {
        PPair *pp = &g_pairs[p];
        if (!pp->tp) continue;
        uint32_t cnt = (uint32_t)pp->tp->count < g_tcap ? (uint32_t)pp->tp->count : g_tcap;
        NvnTexEntry *ents = pp->tp->entries;
        for (uint32_t i = 0; i < cnt; i++) {
            NvnTexture *t = ents[i].tex;
            if (!t) continue;
            for (uint32_t k = 0; k < n; k++)
                if (ts[k] == t) {
                    if (mark) for (int s = 0; s < POOL_SETS; s++) bit_set(pp->s[s].dirty_t, i);
                    // (NXGLUE_DEBUG_TEST=texref_check: a row naming the texture that the slot-list path did not mark)
                    else if (!(atomic_load_explicit(&pp->s[0].dirty_t[i >> 6], memory_order_relaxed) & (1ull << (i & 63)))) *seen = true;
                    break;
                }
        }
    }
}
void vk_pool_tex_rows_dirty(NvnTexture *const *ts, uint32_t n) {
    if (!maxwell_pool_textures || !g_layout || !n) return;
    extern int nvn_tex_slot_entries(const NvnTexture *t, NvnTexEntry **out, int max);
    extern bool nvn_texref_check(void);
    for (uint32_t k = 0; k < n; k++) {
        NvnTexEntry *es[8];
        int ne = ts[k] ? nvn_tex_slot_entries(ts[k], es, 8) : 0;
        if (ne < 0) { rows_dirty_walk(ts + k, 1, true, NULL); continue; }
        for (int j = 0; j < ne; j++)
            for (int p = 0; p < g_npairs; p++) {
                PPair *pp = &g_pairs[p];
                if (!pp->tp) continue;
                uint32_t cnt = (uint32_t)pp->tp->count < g_tcap ? (uint32_t)pp->tp->count : g_tcap;
                NvnTexEntry *ents = pp->tp->entries;
                if (es[j] < ents || es[j] >= ents + cnt) continue;
                uint32_t i = (uint32_t)(es[j] - ents);
                for (int s = 0; s < POOL_SETS; s++) bit_set(pp->s[s].dirty_t, i);
            }
    }
    if (nvn_texref_check()) {
        bool missed = false;
        rows_dirty_walk(ts, n, false, &missed);
        if (missed) FATAL("[vk] NXGLUE_DEBUG_TEST=texref_check: a pool row naming a rewritten texture was not marked through its slot list\n");
    }
}

// (objects.c) entry id of pool d changed: a texture (sampler false) or sampler registered, or a texture's slot emptied
void backend_pool_entry(NvnDescPool *d, int id, bool sampler) {
    if (!maxwell_pool_textures || !g_layout || id < 0) return;
    for (int p = 0; p < g_npairs; p++) {
        PPair *pp = &g_pairs[p];
        if ((sampler ? pp->sp : pp->tp) != d) continue;
        if ((uint32_t)id >= (sampler ? g_scap : g_tcap)) continue;
        for (int k = 0; k < POOL_SETS; k++) bit_set(sampler ? pp->s[k].dirty_s : pp->s[k].dirty_t, (uint32_t)id);
        if (!sampler) bit_set(pp->want, (uint32_t)id);
    }
}

// The device's update-after-bind limits (plain sets: its plain limits): the set's sizes. Every texture pool registered so far fits (count + 1, in
// 256s), within NXGLUE_DEBUG_TUNE=pool_cap when set; a later, larger pool's entries past the capacity read the dummy.
static bool make_layout(void) {
    extern NvnDescPool *g_texture_pools[64], *g_sampler_pools[64];
    uint32_t tmax = 0, smax = 0;
    for (int i = 0; i < 64; i++) {
        if (g_texture_pools[i] && (uint32_t)g_texture_pools[i]->count > tmax) tmax = (uint32_t)g_texture_pools[i]->count;
        if (g_sampler_pools[i] && (uint32_t)g_sampler_pools[i]->count > smax) smax = (uint32_t)g_sampler_pools[i]->count;
    }
    uint32_t tcap = ((tmax ? tmax : 4096) + 1 + 255) & ~255u, scap = ((smax ? smax : 4096) + 1 + 255) & ~255u;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_cap");
    if (e && atol(e) > 0) tcap = scap = (uint32_t)atol(e);
    // (r48) the descriptor-indexing limits (core 1.2 or VK_EXT_descriptor_indexing: pool_on means the device has one)
    VkPhysicalDeviceDescriptorIndexingProperties p12 = VKI(PhysicalDeviceDescriptorIndexingProperties);
    VkPhysicalDeviceProperties2 p2 = VKI(PhysicalDeviceProperties2, .pNext = g_vk.pool_on ? &p12 : NULL);
    vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
    int nimg = 0;
    for (int b = 0; b < NBIND; b++) nimg += bind_img(b);
    uint32_t lim_img = p12.maxPerStageDescriptorUpdateAfterBindSampledImages < p12.maxDescriptorSetUpdateAfterBindSampledImages
                           ? p12.maxPerStageDescriptorUpdateAfterBindSampledImages : p12.maxDescriptorSetUpdateAfterBindSampledImages;
    uint32_t lim_smp = p12.maxPerStageDescriptorUpdateAfterBindSamplers < p12.maxDescriptorSetUpdateAfterBindSamplers
                           ? p12.maxPerStageDescriptorUpdateAfterBindSamplers : p12.maxDescriptorSetUpdateAfterBindSamplers;
    uint32_t lim_res = p12.maxPerStageUpdateAfterBindResources;
    if (!g_vk.pool_uab) {
        const VkPhysicalDeviceLimits *l = &p2.properties.limits;
        lim_img = l->maxPerStageDescriptorSampledImages < l->maxDescriptorSetSampledImages ? l->maxPerStageDescriptorSampledImages : l->maxDescriptorSetSampledImages;
        lim_smp = l->maxPerStageDescriptorSamplers < l->maxDescriptorSetSamplers ? l->maxPerStageDescriptorSamplers : l->maxDescriptorSetSamplers;
        lim_res = l->maxPerStageResources;
    }
    _Static_assert(NBIND == 32, "pool bindings");
    if (nimg != GFXHOST_POOL_PLAIN_IMAGES) LOG("[vk] pool textures: %d image bindings, vk_setup.c assumes %d\n", nimg, GFXHOST_POOL_PLAIN_IMAGES);
    uint32_t t0 = tcap, s0 = scap;
    if (tcap * (uint64_t)nimg > lim_img) tcap = lim_img / nimg;
    if (scap * 2ull > lim_smp) scap = lim_smp / 2;
    if (tcap * (uint64_t)nimg + scap * 2ull + 1 > lim_res) tcap = (lim_res - scap * 2 - 1) / nimg;
    if (tcap < 2 || scap < 2) {
        LOG("[vk] pool textures: the driver's %s limits (%u sampled images, %u samplers, %u resources per "
            "stage) leave no room for the pool set: pool lookups off\n", g_vk.pool_uab ? "update-after-bind" : "descriptor", lim_img, lim_smp, lim_res);
        return false;
    }
    if (tcap < t0 || scap < s0)
        LOG("[vk] pool textures: pool of %u textures / %u samplers over the driver's limit: %u / %u entries, the rest read the dummy\n",
            t0 - 1, s0 - 1, tcap - 1, scap - 1);
    VkDescriptorSetLayoutBinding lb[NBIND];
    VkDescriptorBindingFlags fl[NBIND];
    uint32_t n = 0;
    const VkShaderStageFlags all = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorBindingFlags uab = !g_vk.pool_uab ? 0 : VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                                                  VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    lb[n] = (VkDescriptorSetLayoutBinding){POOL_META_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, NULL}; fl[n++] = 0;
    lb[n] = (VkDescriptorSetLayoutBinding){POOL_SMP_BINDING, VK_DESCRIPTOR_TYPE_SAMPLER, scap, all, NULL}; fl[n++] = uab;
    lb[n] = (VkDescriptorSetLayoutBinding){POOL_SMPC_BINDING, VK_DESCRIPTOR_TYPE_SAMPLER, scap, all, NULL}; fl[n++] = uab;
    for (int b = 0; b < NBIND; b++)
        if (bind_img(b)) { lb[n] = (VkDescriptorSetLayoutBinding){(uint32_t)b, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, tcap, all, NULL}; fl[n++] = uab; }
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf = VKI(DescriptorSetLayoutBindingFlagsCreateInfo,
                                                      .bindingCount = n, .pBindingFlags = fl);
    VkDescriptorSetLayoutCreateInfo ci = VKI(DescriptorSetLayoutCreateInfo, .pNext = g_vk.pool_uab ? &bf : NULL,
                                          .flags = g_vk.pool_uab ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0,
                                          .bindingCount = n, .pBindings = lb);
    if (vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &g_layout) != VK_SUCCESS) {
        LOG("[vk] pool textures: the pool set layout failed: pool lookups off\n");
        g_layout = VK_NULL_HANDLE;
        return false;
    }
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, POOL_PAIRS * POOL_SETS},
                                  {VK_DESCRIPTOR_TYPE_SAMPLER, 2 * scap * POOL_PAIRS * POOL_SETS},
                                  {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, (uint32_t)nimg * tcap * POOL_PAIRS * POOL_SETS}};
    VkDescriptorPoolCreateInfo pi = VKI(DescriptorPoolCreateInfo, .flags = g_vk.pool_uab ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0,
                                     .maxSets = POOL_PAIRS * POOL_SETS, .poolSizeCount = 3, .pPoolSizes = ps);
    VK_CHECK(vkCreateDescriptorPool(g_vk.dev, &pi, NULL, &g_dpool));
    g_tcap = tcap, g_scap = scap;
    LOG("[vk] pool textures: set layout %u textures x %d views, %u samplers x 2 (largest pools %u / %u), %s\n", tcap, nimg, scap, tmax, smax,
        g_vk.pool_uab ? "update-after-bind" : "plain sets");
    return true;
}

// The set layout (pipeline layouts of programs with pool lookups); VK_NULL_HANDLE: pool lookups are off
VkDescriptorSetLayout vk_pool_layout(void) {
    static int tried;
    pthread_mutex_lock(&g_mu);
    if (!g_layout && !tried) { tried = 1; if (!make_layout()) maxwell_pool_textures = false; }
    pthread_mutex_unlock(&g_mu);
    return g_layout;
}

static PSet *new_set(PSet *s) {
    VkDescriptorSetAllocateInfo ai = VKI(DescriptorSetAllocateInfo, .descriptorPool = g_dpool,
                                      .descriptorSetCount = 1, .pSetLayouts = &g_layout);
    VK_CHECK(vkAllocateDescriptorSets(g_vk.dev, &ai, &s->set));
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = 16 + 16ull * g_tcap,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VmaAllocationCreateInfo mi = {.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                                  .usage = VMA_MEMORY_USAGE_AUTO, .requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
    VmaAllocationInfo info;
    VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &mi, &s->meta, &s->mmem, &info));
    s->mptr = info.pMappedData;
    uint32_t *n = (uint32_t *)s->mptr;
    n[0] = n[1] = n[2] = n[3] = 0;
    for (uint32_t i = 0; i < g_tcap; i++) { float *r = s->mptr + 4 + 4 * i; r[0] = r[1] = r[2] = r[3] = 1; }
    s->dirty_t = calloc(words(g_tcap), 8);
    s->dirty_s = calloc(words(g_scap), 8);
    for (uint32_t i = 0; i < words(g_tcap); i++) s->dirty_t[i] = ~0ull;
    for (uint32_t i = 0; i < words(g_scap); i++) s->dirty_s[i] = ~0ull;
    VkDescriptorBufferInfo mb = {s->meta, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w = VKI(WriteDescriptorSet, .dstSet = s->set, .dstBinding = POOL_META_BINDING,
                              .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &mb);
    rec_UpdateDescriptorSets(1, &w);
    return s;
}

static PPair *pair_for(NvnDescPool *tp, NvnDescPool *sp) {
    for (int i = 0; i < g_npairs; i++) if (g_pairs[i].tp == tp && g_pairs[i].sp == sp) return &g_pairs[i];
    pthread_mutex_lock(&g_mu);
    PPair *p = NULL;
    if (g_npairs < POOL_PAIRS) {
        p = &g_pairs[g_npairs];
        memset(p, 0, sizeof *p);
        p->tp = tp, p->sp = sp;
        p->frame = UINT64_MAX;  // (pair_frame at its first draw, frame counter 0 included)
        p->want = calloc(words(g_tcap), 8);
        for (uint32_t i = 0; i < words(g_tcap); i++) p->want[i] = ~0ull;
        if (!g_npairs) {
            const VkPhysicalDeviceMemoryProperties *mp;
            vmaGetMemoryProperties(g_vk.vma, &mp);
            VmaBudget bud[VK_MAX_MEMORY_HEAPS];
            vmaGetHeapBudgets(g_vk.vma, bud);
            for (uint32_t h = 0; h < mp->memoryHeapCount; h++) g_base_use += bud[h].usage;
        }
        for (int k = 0; k < POOL_SETS; k++) new_set(&p->s[k]);
        g_npairs++;
        LOG("[vk] pool textures: set %d for texture pool %p (%d entries), sampler pool %p (%d)\n", g_npairs - 1, (void *)tp,
            tp ? tp->count : 0, (void *)sp, sp ? sp->count : 0);
    }
    pthread_mutex_unlock(&g_mu);
    if (!p) {
        static int nlog;
        if (!nlog++) LOG("[vk] pool textures: more than %d texture / sampler pool pairs: draws with a new pair use the first\n", POOL_PAIRS);
        p = &g_pairs[0];
    }
    return p;
}

static bool resident(NvnTexture *t) { return t && t->backend && ((TexBackend *)t->backend)->image; }

// GPU heap use under the bound (85 % of the budget, 90 % of NXGLUE_DEBUG_TUNE=mem_cap_mb)
static bool memory_ok(void) {
    static long cap = -1;
    if (cap < 0) cap = gfxhost__mem_cap_mb(g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
    const VkPhysicalDeviceMemoryProperties *mp;
    vmaGetMemoryProperties(g_vk.vma, &mp);
    VmaBudget bud[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(g_vk.vma, bud);
    uint64_t use = 0, budget = 0, lib = 0;
    for (uint32_t i = 0; i < mp->memoryHeapCount; i++) use += bud[i].usage, budget += bud[i].budget, lib += bud[i].statistics.blockBytes;
    // (HOST_ABI 44) an outside renderer's declared memory it does not use yet counts as used
    if (atomic_load_explicit(&gfxhost__ext_mem_reserve, memory_order_relaxed)) use += gfxhost__ext_mem_headroom(use, lib);
    bool ok = use < budget / 100 * 85 && (cap <= 0 || use < ((uint64_t)cap << 20) / 10 * 9);
    static int nlog;
    if (!ok && nlog++ < 4)
        LOG("[vk] pool textures: GPU heaps at %llu of %llu MB%s: textures not resident yet stay the dummy\n", (unsigned long long)(use >> 20),
            (unsigned long long)(budget >> 20), cap > 0 ? " (NXGLUE_DEBUG_TUNE=mem_cap_mb)" : "");
    return ok;
}

// Once a frame per pair: textures not resident yet are created within the time and memory bound; the resident live
// entries get their upload check.
static void pair_frame(PPair *p) {
    static double budget_ms = -1;
    if (budget_ms < 0) budget_ms = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_ms") ? atof(gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_ms")) : 2.0;
    NvnTexEntry *ents = (NvnTexEntry *)p->tp->entries;
    uint32_t n = (uint32_t)p->tp->count < g_tcap - 1 ? (uint32_t)p->tp->count : g_tcap - 1;
    uint64_t t0 = gfxhost__now_ns(), lim = (uint64_t)(budget_ms * 1e6);
    bool stop = false, mem = true;
    int since_mem = 0;
    uint32_t live = 0, res = 0;
    for (uint32_t w = 0; w < words(n) && !stop; w++) {
        uint64_t m = atomic_load_explicit(&p->want[w], memory_order_relaxed);
        for (int b = 0; m && !stop; b++, m >>= 1) {
            if (!(m & 1)) continue;
            uint32_t i = w * 64 + (uint32_t)b;
            if (i >= n) break;
            NvnTexture *t = ents[i].tex;
            if (!t) { atomic_fetch_and(&p->want[w], ~(1ull << b)); continue; }
            if (!resident(t)) {
                if (gfxhost__now_ns() - t0 > lim) { stop = true; st_budget_hits++; break; }
                if (since_mem-- <= 0) { since_mem = 16; mem = memory_ok(); }
                if (!mem) { stop = true; st_mem_stops++; break; }
                vk_tex(t, false);
                st_created++;
                if (resident(t) && ((TexBackend *)t->backend)->mem) {
                    VmaAllocationInfo ai;
                    vmaGetAllocationInfo(g_vk.vma, ((TexBackend *)t->backend)->mem, &ai);
                    st_created_bytes += ai.size;
                }
            }
            atomic_fetch_and(&p->want[w], ~(1ull << b));
            for (int k = 0; k < POOL_SETS; k++) bit_set(p->s[k].dirty_t, i);
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        NvnTexture *t = ents[i].tex;
        if (!t) continue;
        live++;
        if (resident(t)) { res++; vk_tex(t, false); }  // (the upload check)
    }
    p->live = live, p->resident = res;
    if (res > st_peak_resident) {
        st_peak_resident = res;
        static uint32_t logged;  // (the peak at each doubling: resident entries and the GPU heaps' use then)
        if (res >= 2 * logged || !logged) {
            logged = res;
            const VkPhysicalDeviceMemoryProperties *mp;
            vmaGetMemoryProperties(g_vk.vma, &mp);
            VmaBudget bud[VK_MAX_MEMORY_HEAPS];
            vmaGetHeapBudgets(g_vk.vma, bud);
            uint64_t use = 0;
            for (uint32_t h = 0; h < mp->memoryHeapCount; h++) use += bud[h].usage;
            LOG("[vk] pool textures: peak %u resident of %u live entries, GPU heaps %llu MB (%+lld MB since the first pool set); "
                "%llu textures made resident by the pool set, %.1f MB\n", res, live, (unsigned long long)(use >> 20),
                (long long)(use >> 20) - (long long)(g_base_use >> 20), (unsigned long long)st_created, st_created_bytes / 1048576.0);
        }
    }
}

// the dead views: the entries holding one, in every set, are dirty
static void dead_scan(void) {
    pthread_mutex_lock(&g_mu);
    int nd = g_ndead;
    bool all = g_dead_overflow;
    VkImageView dv[256];
    memcpy(dv, g_dead, sizeof dv[0] * nd);
    g_ndead = 0, g_dead_overflow = false;
    pthread_mutex_unlock(&g_mu);
    if (!nd && !all) return;
    for (int p = 0; p < g_npairs; p++)
        for (int k = 0; k < POOL_SETS; k++) {
            PSet *s = &g_pairs[p].s[k];
            for (int b = 0; b < NBIND; b++) {
                if (!s->wview[b]) continue;
                for (uint32_t i = 0; i < g_tcap; i++) {
                    VkImageView v = s->wview[b][i];
                    bool hit = all;
                    for (int d = 0; d < nd && !hit; d++) hit = v == dv[d];
                    if (hit) bit_set(s->dirty_t, i);
                }
            }
        }
}

// entry i's rscale row (allocation scale, content part; 1 for the dummy and textures not resident yet)
static void entry_row(PPair *p, uint32_t i, uint32_t n, float row[4]) {
    row[0] = row[1] = row[2] = row[3] = 1;
    NvnTexEntry *e = i < n ? &((NvnTexEntry *)p->tp->entries)[i] : NULL;
    if (e && e->tex && resident(e->tex)) {
        renderer_texture_scale(e->tex, &row[0], &row[1]);
        renderer_texture_fraction(e->tex, &row[2], &row[3]);
    }
}

// the view entry i of image binding b should hold
static VkImageView entry_view(PPair *p, uint32_t i, uint32_t n, int b) {
    int type = bind_type(b);
    NvnTexEntry *e = i < n ? &((NvnTexEntry *)p->tp->entries)[i] : NULL;
    VkImageView v = VK_NULL_HANDLE;
    if (e && e->tex && resident(e->tex)) {
        TexBackend *tb = e->tex->backend;
        bool depth = tb->aspect & VK_IMAGE_ASPECT_DEPTH_BIT;
        if (!bind_dep(b) || depth) v = vk_view(e->tex, &e->view, e->has_view, false, type);
    } else if (e && e->tex) {
        bit_set(p->want, i);
    }
    if (!v) v = bind_dep(b) ? vk_dummy_depth_view(type) : vk_dummy_view(type);
    return v;
}

static void write_images(PSet *s, int b, uint32_t first, uint32_t count, const VkDescriptorImageInfo *ii) {
    rec_UpdateDescriptorArray(s->set, (uint32_t)b, first, count, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, ii);
    st_writes += count;
}

static void set_update(PPair *p, PSet *s, uint32_t need) {
    uint32_t n = (uint32_t)p->tp->count < g_tcap - 1 ? (uint32_t)p->tp->count : g_tcap - 1;
    uint32_t ns = p->sp ? ((uint32_t)p->sp->count < g_scap - 1 ? (uint32_t)p->sp->count : g_scap - 1) : 0;
    enum { CH = 512 };
    VkDescriptorImageInfo ii[CH];
    float row[4];
    // image bindings first used now: every entry (the real view or the dummy)
    for (int b = 0; b < NBIND; b++) {
        if (!bind_img(b) || !(need & (1u << b)) || (s->init & (1u << b))) continue;
        if (!s->wview[b]) s->wview[b] = calloc(g_tcap, sizeof(VkImageView));
        for (uint32_t i0 = 0; i0 < g_tcap; i0 += CH) {
            uint32_t c = g_tcap - i0 < CH ? g_tcap - i0 : CH;
            for (uint32_t j = 0; j < c; j++) {
                VkImageView v = entry_view(p, i0 + j, n, b);
                s->wview[b][i0 + j] = v;
                ii[j] = (VkDescriptorImageInfo){VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
            }
            write_images(s, b, i0, c, ii);
        }
        s->init |= 1u << b;
    }
    // dirty texture entries: the bindings written so far, and the meta rows
    for (uint32_t w = 0; w < words(g_tcap); w++) {
        uint64_t m = atomic_exchange_explicit(&s->dirty_t[w], 0, memory_order_relaxed);
        for (int bit = 0; m; bit++, m >>= 1) {
            if (!(m & 1)) continue;
            uint32_t i = w * 64 + (uint32_t)bit;
            if (i >= g_tcap) break;
            for (int b = 0; b < NBIND; b++) {
                if (!(s->init & (1u << b)) || !bind_img(b)) continue;
                VkImageView v = entry_view(p, i, n, b);
                if (v == s->wview[b][i]) continue;
                s->wview[b][i] = v;
                VkDescriptorImageInfo one = {VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL};
                write_images(s, b, i, 1, &one);
            }
            entry_row(p, i, n, row);
            memcpy(s->mptr + 4 + 4 * i, row, 16);
        }
    }
    // samplers (both arrays, once either is used)
    if (need & (1u << POOL_SMP_BINDING | 1u << POOL_SMPC_BINDING)) {
        bool full = !(s->init & (1u << POOL_SMP_BINDING));
        for (uint32_t i0 = 0; i0 < g_scap; i0 += CH) {
            uint32_t c = g_scap - i0 < CH ? g_scap - i0 : CH, nw = 0, first = i0;
            VkDescriptorImageInfo ic[CH];
            for (uint32_t j = 0; j < c; j++) {
                uint32_t i = i0 + j;
                bool d = full || (atomic_load_explicit(&s->dirty_s[i >> 6], memory_order_relaxed) >> (i & 63) & 1);
                if (!d) {
                    if (nw) { rec_UpdateDescriptorArray(s->set, POOL_SMP_BINDING, first, nw, VK_DESCRIPTOR_TYPE_SAMPLER, ii);
                              rec_UpdateDescriptorArray(s->set, POOL_SMPC_BINDING, first, nw, VK_DESCRIPTOR_TYPE_SAMPLER, ic); st_writes += 2 * nw; }
                    nw = 0, first = i + 1;
                    continue;
                }
                NvnSamplerDesc *sd = i < ns ? &((NvnSamplerDesc *)p->sp->entries)[i] : NULL;
                ii[nw] = (VkDescriptorImageInfo){sd ? vk_sampler(sd) : vk_default_sampler(true), VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
                ic[nw] = (VkDescriptorImageInfo){sd ? shadow_variant(sd) : shadow_default(),
                                                 VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
                nw++;
            }
            if (nw) { rec_UpdateDescriptorArray(s->set, POOL_SMP_BINDING, first, nw, VK_DESCRIPTOR_TYPE_SAMPLER, ii);
                      rec_UpdateDescriptorArray(s->set, POOL_SMPC_BINDING, first, nw, VK_DESCRIPTOR_TYPE_SAMPLER, ic); st_writes += 2 * nw; }
        }
        for (uint32_t w = 0; w < words(g_scap); w++) atomic_store_explicit(&s->dirty_s[w], 0, memory_order_relaxed);
        s->init |= 1u << POOL_SMP_BINDING | 1u << POOL_SMPC_BINDING;
    }
    uint32_t *hdr = (uint32_t *)s->mptr;
    hdr[0] = n, hdr[1] = ns;
    s->wn = n, s->wns = ns;
}

static bool set_stale(PPair *p, PSet *s, uint32_t need) {
    if ((need & ~s->init) & ~1u) return true;
    for (uint32_t w = 0; w < words(g_tcap); w++) if (atomic_load_explicit(&s->dirty_t[w], memory_order_relaxed)) return true;
    for (uint32_t w = 0; w < words(g_scap); w++) if (atomic_load_explicit(&s->dirty_s[w], memory_order_relaxed)) return true;
    uint32_t n = (uint32_t)p->tp->count < g_tcap - 1 ? (uint32_t)p->tp->count : g_tcap - 1;
    return s->wn != n;
}

// The pool set for a draw / dispatch with these pools whose shaders declare `need` (ShaderInfo.pool_mask, both
// stages), brought up to date; VK_NULL_HANDLE: no texture pool bound or pool lookups off (the caller skips the draw).
VkDescriptorSet vk_pool_set(NvnDescPool *tp, NvnDescPool *sp, uint32_t need) {
    if (!maxwell_pool_textures || !vk_pool_layout() || !tp) {
        static int nlog;
        if (!tp && maxwell_pool_textures && nlog++ < 4) LOG("[vk] pool textures: a pool draw with no texture pool bound: skipped\n");
        return VK_NULL_HANDLE;
    }
    PPair *p = pair_for(tp, sp);
    uint64_t frame = vk_frame_counter();
    if (p->frame != frame) { p->frame = frame; pair_frame(p); }
    dead_scan();
    PSet *s = &p->s[p->cur];
    uint64_t pend = vk_pending_seq();
    VkDone d = vk_done_begin();
    // (plain sets: the open command buffer's use counts as well - a set it has bound is not written)
    bool busy = s->last_seq && (s->last_seq != pend || !g_vk.pool_uab) && !vk_done(&d, s->last_seq);
    if (busy && set_stale(p, s, need)) {
        // in flight with work already submitted: another set, idle (or waited for)
        int best = -1;
        for (int k = 1; k < POOL_SETS && best < 0; k++) {
            int j = (p->cur + k) % POOL_SETS;
            if (!p->s[j].last_seq || vk_done(&d, p->s[j].last_seq)) best = j;
        }
        if (best < 0 && g_vk.pool_uab) {
            best = (p->cur + 1) % POOL_SETS;
            for (int k = 0; k < POOL_SETS; k++) if (p->s[k].last_seq < p->s[best].last_seq) best = k;
        } else if (best < 0) {  // (plain: the oldest submitted one)
            for (int k = 0; k < POOL_SETS; k++)
                if (p->s[k].last_seq != pend && (best < 0 || p->s[k].last_seq < p->s[best].last_seq)) best = k;
            if (best < 0) {
                // every set bound in the open command buffer: it is submitted now (the caller has recorded nothing of
                // this draw yet: exec.c asks before the pass begins), then the oldest set is waited for and written
                renderer_submit();
                if (st_flushes++ < 4)
                    LOG("[vk] pool textures: every set of the pair bound in the open command buffer: submitted first (flush %llu)\n",
                        (unsigned long long)st_flushes);
                dead_scan();  // (views the submission let go of)
                pend = vk_pending_seq(), d = vk_done_begin();
                for (int k = 0; k < POOL_SETS; k++)
                    if (best < 0 || p->s[k].last_seq < p->s[best].last_seq) best = k;
            }
        }
        if (!vk_done(&d, p->s[best].last_seq)) {
            vk_wait_seq(p->s[best].last_seq);
            st_waits++;
        }
        p->cur = best;
        s = &p->s[best];
        st_switches++;
    }
    set_update(p, s, need);
    s->last_seq = pend;
    g_last = s;
    return s->set;
}

// (exec.c, where the set is bound) the submission the set is bound in: a chunk submitted between vk_pool_set and the
// bind (begin_pass) moved it on
void vk_pool_bound(VkDescriptorSet set) {
    if (g_last && g_last->set == set) g_last->last_seq = vk_pending_seq();
}

// (renderer_stats) for the fps line: "" when no pool draw ran
const char *vk_pool_stats(void) {
    static char buf[256];
    if (!g_npairs) return "";
    uint32_t live = 0, res = 0;
    for (int i = 0; i < g_npairs; i++) live += g_pairs[i].live, res += g_pairs[i].resident;
    snprintf(buf, sizeof buf, ", pool %u/%u (peak %llu, created %llu / %.0f MB, budget %llu, mem %llu, writes %llu, set switches %llu, waits %llu, flushes %llu)", res,
             live, (unsigned long long)st_peak_resident, (unsigned long long)st_created, st_created_bytes / 1048576.0, (unsigned long long)st_budget_hits,
             (unsigned long long)st_mem_stops, (unsigned long long)st_writes, (unsigned long long)st_switches, (unsigned long long)st_waits,
             (unsigned long long)st_flushes);
    st_writes = 0;
    return buf;
}
