// White-box tests of the sparse GPU layout (src/api/gmem_sparse.c): the
// policy rows GFXHOST_GUEST_LAYOUT (default chunks: sparse is opt-in) and GFXHOST_GUEST_CHUNK_MB; the windows and the
// chunk size; binding follows the pools (a chunk is bound when a pool covers it and the CPU touched it or a lookup
// referenced it; chunks no pool covers never are, and a reference to one counts); the binds go out batched at the next
// submit, which waits on the timeline; a pool's removal unbinds its chunks and keeps the CPU contents; the base-address
// form reaches the windows by device address, across a window's end (gbase_rw.comp); the translator option is in the
// shader key and makes buffer-reference SPIR-V; the usage manifest's rows. Shadow chunks run on lavapipe; udmabuf, host
// import and placed chunks, and the 2 MB / 4 MB pair, are hw_* tests the bench harness runs on the boards (TH_HW=1).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"
#include "mx.h"
#include "gbase_rw_spv.h"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#define PG 4096u
static const uint64_t MB = 1ull << 20;

static GfxhostGuestRegion g_r[1];
static B2Env g_e;
static GfxhostSetting g_set[4];
// one GPU region of len bytes; NULL values leave a setting out
static GfxhostInstance *env_at(uint64_t len, const char *layout, const char *chunk_mb, const char *memory, unsigned opts,
                               const char *usage) {
    b2_env_init(&g_e, B2_SYNC | opts);
    b2_region(&g_r[0], 1, 0x80000000ull, len);
    g_r[0].flags = GFXHOST_MEM_GPU;
    const char *kv[4][2] = { { "GFXHOST_GUEST_LAYOUT", layout }, { "GFXHOST_GUEST_CHUNK_MB", chunk_mb },
                             { "GFXHOST_GUEST_MEMORY", memory }, { "GFXHOST_GUEST_TRACKING", "auto" } };
    uint32_t n = 0;
    for (int i = 0; i < 4; i++) {
        if (!kv[i][1]) continue;
        memset(&g_set[n], 0, sizeof g_set[n]);
        g_set[n].size = (uint32_t)sizeof g_set[n], g_set[n].origin = GFXHOST_SETTING_ORIGIN_USER;
        g_set[n].key = kv[i][0], g_set[n].value = kv[i][1];
        n++;
    }
    g_e.cfg.regions = g_r, g_e.cfg.region_count = 1;
    g_e.cfg.settings = g_set, g_e.cfg.setting_count = n;
    g_e.cfg.usage_manifest = usage;
    return b2_create(&g_e);
}

static GfxhostInstance *g_fi;
static void on_segv(int sig, siginfo_t *si, void *uc) {
    (void)sig, (void)uc;
    if (gfxhost_handle_fault(g_fi, si->si_addr, 1, GFXHOST_GUEST_FAULT_ACCESS)) return;
    _exit(78);
}
static void handler_on(GfxhostInstance *inst) {
    g_fi = inst;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
}

// ---- a GPU helper: a host-visible buffer, copies and fills through the library's submit (which sends the binds)
typedef struct Gpu {
    GfxhostInstance *inst;
    VkDevice dev;
    VkCommandPool pool;
    VkBuffer rb;
    VkDeviceMemory rbm;
    uint32_t *rbp;
} Gpu;
static int host_type(GfxhostInstance *inst, uint32_t bits) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(inst->vk.phys, &mp);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}
static void host_buffer(GfxhostInstance *inst, uint64_t size, VkBufferUsageFlags usage, VkBuffer *b, VkDeviceMemory *m, void **p) {
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    CHECK(vkCreateBuffer(inst->vk.dev, &bi, NULL, b) == VK_SUCCESS);
    VkMemoryRequirements rq;
    vkGetBufferMemoryRequirements(inst->vk.dev, *b, &rq);
    int t = host_type(inst, rq.memoryTypeBits);
    CHECK(t >= 0);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = (uint32_t)t };
    CHECK(vkAllocateMemory(inst->vk.dev, &ai, NULL, m) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(inst->vk.dev, *b, *m, 0) == VK_SUCCESS);
    CHECK(vkMapMemory(inst->vk.dev, *m, 0, VK_WHOLE_SIZE, 0, p) == VK_SUCCESS);
}
static void gpu_init(Gpu *x, GfxhostInstance *inst, uint64_t size) {
    memset(x, 0, sizeof *x);
    x->inst = inst, x->dev = inst->vk.dev;
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = inst->vk.qfam };
    CHECK(vkCreateCommandPool(x->dev, &pi, NULL, &x->pool) == VK_SUCCESS);
    host_buffer(inst, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                &x->rb, &x->rbm, (void **)&x->rbp);
}
static void gpu_fini(Gpu *x) {
    vkDestroyBuffer(x->dev, x->rb, NULL);
    vkFreeMemory(x->dev, x->rbm, NULL);
    vkDestroyCommandPool(x->dev, x->pool, NULL);
}
static VkCommandBuffer cb_begin(Gpu *x) {
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = x->pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(x->dev, &ai, &cb) == VK_SUCCESS);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    vkBeginCommandBuffer(cb, &bi);
    return cb;
}
// ends cb with a barrier to the host, submits it through the library (v2: the binds' wait in the submit; v1: on the
// host) and waits
static void cb_run(Gpu *x, VkCommandBuffer cb, int v2) {
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vkEndCommandBuffer(cb);
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence f;
    CHECK(vkCreateFence(x->dev, &fi, NULL, &f) == VK_SUCCESS);
    if (v2) {
        VkCommandBufferSubmitInfo ci = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cb };
        VkSubmitInfo2 si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &ci };
        CHECK(gfxhost__queue_submit2(x->inst, &si, f) == VK_SUCCESS);
    } else {
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
        CHECK(gfxhost__queue_submit(x->inst, 1, &si, f) == VK_SUCCESS);
    }
    CHECK(vkWaitForFences(x->dev, 1, &f, VK_TRUE, 10ull * 1000 * 1000 * 1000) == VK_SUCCESS);
    vkDestroyFence(x->dev, f, NULL);
    vkFreeCommandBuffers(x->dev, x->pool, 1, &cb);
}
static void gpu_copy(Gpu *x, VkBuffer buf, uint64_t soff, uint64_t n, int v2) {   // buf[soff, +n) -> rb at 0
    VkCommandBuffer cb = cb_begin(x);
    VkBufferCopy c = { .srcOffset = soff, .dstOffset = 0, .size = n };
    vkCmdCopyBuffer(cb, buf, x->rb, 1, &c);
    cb_run(x, cb, v2);
}
static void gpu_fill(Gpu *x, VkBuffer buf, uint64_t off, uint64_t n, uint32_t v) {
    VkCommandBuffer cb = cb_begin(x);
    vkCmdFillBuffer(cb, buf, off, n, v);
    cb_run(x, cb, 1);
}

static uint32_t pat(uint64_t i) { return (uint32_t)(i * 2654435761u) ^ 0x5a5a1234u; }
static int usage_has(const char *path, const char *line) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char l[512];
    int found = 0;
    while (fgets(l, sizeof l, f)) found |= strcmp(l, line) == 0;
    fclose(f);
    return found;
}
static GfxhostGmemLayoutStats stats(GfxhostInstance *inst) {
    GfxhostGmemLayoutStats s;
    CHECK_EQ(gfxhost__gmem_layout_stats(inst, 1, &s), 0);
    return s;
}

// ---- the rows and the layout's shape
static void t_lib_gmem_sparse_rows(void) {   // D50, D51: chunks by default (opt-in), 4 MB, the feature on lavapipe
    GfxhostInstance *inst = env_at(16 * MB, NULL, NULL, NULL, 0, NULL);
    char v[32];
    uint32_t src = 0;
    CHECK_RES(gfxhost_setting_get(inst, "GFXHOST_GUEST_LAYOUT", v, sizeof v, &src), GFXHOST_OK);
    EXPECT_STR(v, "chunks");
    EXPECT_EQ(src, GFXHOST_SETTING_FROM_DEFAULT);
    CHECK_RES(gfxhost_setting_get(inst, "GFXHOST_GUEST_CHUNK_MB", v, sizeof v, &src), GFXHOST_OK);
    EXPECT_STR(v, "4");
    EXPECT(inst->feat.sparse);                        // (lavapipe: sparse binding on its one queue family)
    EXPECT_EQ(inst->gm_layout, GFXHOST__GL_CHUNKS);
    EXPECT(inst->gmem[0].sp == NULL);
    EXPECT(!inst->vk.sparse);                         // (not asked for: the device was made without it)
    EXPECT_EQ(gfxhost__gmem_layout_stats(inst, 1, &(GfxhostGmemLayoutStats){ 0 }), 0);
    uint32_t bases[4 * GFXHOST__SPARSE_WINDOWS];
    EXPECT_EQ(gfxhost__gmem_sparse_bases(inst, 1, bases), -1);
    b2_destroy(&g_e);
    // a value that is neither: the chunk table
    inst = env_at(16 * MB, "bogus", NULL, NULL, 0, NULL);
    EXPECT_EQ(inst->gm_layout, GFXHOST__GL_CHUNKS);
    b2_destroy(&g_e);
    // the floor: a device without the features would read "chunks" from POLICY; lavapipe has them
    const GfxhostDevKnob *k = gfxhost__dev_knob_find("GFXHOST_GUEST_LAYOUT");
    CHECK(k != NULL);
    GfxhostDevFeat none = { 0 };
    EXPECT(gfxhost__dev_policy(k, GFXHOST__DEV_PANVK, &none) == NULL);   // (the default already is the fallback)
    EXPECT_EQ(k->need, GFXHOST__FEAT_SPARSE);
}

static void t_lib_gmem_sparse_shape(void) {   // D50, D51: windows, the chunk size, the bases
    static const struct { const char *mb; uint64_t want; } cases[] = { { NULL, 4 }, { "2", 2 }, { "3", 4 }, { "0", 4 }, { "64", 64 } };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        GfxhostInstance *inst = env_at(64 * MB, "sparse", cases[i].mb, "shadow", 0, NULL);
        GfxhostGmem *g = &inst->gmem[0];
        CHECK_EQ(inst->gm_layout, GFXHOST__GL_SPARSE);
        CHECK(g->sp != NULL);
        EXPECT(g->layout == &gfxhost__gmem_sparse_layout);
        CHECKF(g->chunk == cases[i].want * MB, "GFXHOST_GUEST_CHUNK_MB=%s: %llu", cases[i].mb ? cases[i].mb : "(unset)",
               (unsigned long long)g->chunk);
        EXPECT_EQ(g->nchunks, (uint32_t)(64 * MB / g->chunk));
        EXPECT(g->chunk >= g->sp->align && g->chunk % g->sp->align == 0);
        EXPECT_EQ(g->sp->nwin, 1u);
        EXPECT(g->sp->win[0].addr != 0);
        EXPECT(inst->vk.sparse && inst->gm_sq.on && inst->gm_sq.sem);
        uint32_t b[4 * GFXHOST__SPARSE_WINDOWS];
        CHECK_EQ(gfxhost__gmem_sparse_bases(inst, 1, b), 1);
        EXPECT_EQ(((uint64_t)b[1] << 32) | b[0], g->sp->win[0].addr);
        EXPECT_EQ(b[2], g->sp->win_shift - 2);
        EXPECT_EQ(b[4] | b[5], 0);
        GfxhostGmemLayoutStats s = stats(inst);
        EXPECT_EQ(s.layout, GFXHOST__GL_SPARSE);
        EXPECT_EQ(s.chunk_bytes, g->chunk);
        EXPECT_EQ(s.binds | s.bound_bytes, 0);
        b2_destroy(&g_e);
    }
}

// ---- binding follows the pools (D50), batched per submit (D51), the stats (D52)
static void round_trip(const char *memory, uint32_t want_kind, const char *chunk_mb) {
    const uint64_t len = 32 * MB;
    char usage[300];
    snprintf(usage, sizeof usage, "%s/usage.txt", th_tmpdir());
    GfxhostInstance *inst = env_at(len, "sparse", chunk_mb, memory, 0, usage);
    handler_on(inst);
    GfxhostGmem *g = &inst->gmem[0];
    CHECK_EQ(inst->gm_layout, GFXHOST__GL_SPARSE);
    const uint64_t c = g->chunk, base = g_r[0].guest_base;
    uint32_t *w = g_r[0].host_base;
    CHECK(8 * c <= len);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 6 * c, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    if (!want_kind) want_kind = g->gkind;   // (auto: whatever the device has)
    if (g->gkind != want_kind) TH_SKIP("hw: this device or kernel has no %s backing (chosen: %u)", memory, g->gkind);
    // the CPU writes chunk 2 before any pool exists: nothing is bound, but the take remembers it
    for (uint64_t i = 0; i < 1024; i++) w[2 * c / 4 + i] = pat(2 * c / 4 + i);
    EXPECT(gfxhost__gmem_for_gpu(inst, 1, NULL, 0) > 0);
    EXPECT_EQ(stats(inst).binds, 0);
    // a pool over chunks 0-5; the CPU touches 0 and 1
    CHECK_EQ(gfxhost__gmem_pool_add(inst, base, 6 * c), 0);
    for (uint64_t i = 0; i < 2048; i++) w[i] = pat(i), w[c / 4 + i] = pat(c / 4 + i);
    EXPECT(gfxhost__gmem_for_gpu(inst, 1, NULL, 0) > 0);
    GfxhostGmemLayoutStats s = stats(inst);
    EXPECT_EQ(s.binds, 3);                            // 0, 1 (written) and 2 (written before the pool)
    EXPECT_EQ(s.bound_bytes, 3 * c);
    EXPECT(g->chunks[0].backed && g->chunks[1].backed && g->chunks[2].backed && !g->chunks[3].backed);
    const VkExternalMemoryHandleTypeFlags need = want_kind == GFXHOST__GK_UDMABUF ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
                                               : want_kind == GFXHOST__GK_IMPORT  ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT
                                                                                  : 0;
    if (need && !(g->sp->ext & need))
        TH_SKIP("hw: this driver's sparse windows don't see imported pages (checked at create): shadowed");
    CHECKF(g->chunks[0].gpu->kind == want_kind, "chunk 0 fell back to kind %u (see the log)", g->chunks[0].gpu->kind);
    EXPECT_EQ(inst->gm_sq.nops, 3u);                  // queued: they go out with the next submit
    // a lookup references chunk 3 (pool, untouched): bound; one past every pool: refused and counted
    VkBuffer buf = VK_NULL_HANDLE;
    uint64_t boff = 0;
    uint32_t kind = 0;
    CHECK_EQ(gfxhost__gmem_buffer(inst, base + 3 * c, 64 * 1024, &buf, &boff, &kind), 0);
    EXPECT(buf == g->sp->win[0].buf);
    EXPECT_EQ(boff, 3 * c);
    EXPECT_EQ(kind, want_kind);
    EXPECT(g->chunks[3].backed);
    EXPECT_EQ(gfxhost__gmem_buffer(inst, base + 7 * c, 4096, &buf, &boff, &kind), -1);
    s = stats(inst);
    EXPECT_EQ(s.binds, 4);
    EXPECT_EQ(s.unbound_refs, 1);
    EXPECT(!g->chunks[4].backed && !g->chunks[5].backed);   // (pool, never touched: never bound)
    // the GPU reads what the CPU wrote (the submit sends the binds and waits on them)
    Gpu x;
    gpu_init(&x, inst, 4 * c);
    gpu_copy(&x, g->sp->win[0].buf, 0, 3 * c, 0);
    EXPECT_EQ(inst->gm_sq.nops, 0u);
    EXPECT_EQ(stats(inst).batches, 1);
    uint64_t bad = 0;
    for (uint64_t i = 0; i < 2048; i++) bad += x.rbp[i] != pat(i) || x.rbp[c / 4 + i] != pat(c / 4 + i);
    for (uint64_t i = 0; i < 1024; i++) bad += x.rbp[2 * c / 4 + i] != pat(2 * c / 4 + i);
    EXPECT_EQ(bad, 0);
    EXPECT_EQ(x.rbp[2048 + 5], 0);                    // committed, never written
    // the CPU writes again after the bind: for_gpu brings it over (shadow copies; cleans where not coherent)
    w[c / 4 + 4096] = 0x1234u;
    EXPECT(gfxhost__gmem_for_gpu(inst, 1, NULL, 0) > 0);
    gpu_copy(&x, g->sp->win[0].buf, c, c, 1);
    EXPECT_EQ(x.rbp[4096], 0x1234u);
    // the GPU writes chunk 3; the CPU reads it after from_gpu
    gpu_fill(&x, g->sp->win[0].buf, 3 * c + 4096, 64 * 1024, 0xdeadbeefu);
    CHECK_EQ(gfxhost__gmem_from_gpu(inst, base + 3 * c + 4096, 64 * 1024), 0);
    EXPECT_EQ(w[(3 * c + 4096) / 4], 0xdeadbeefu);
    EXPECT_EQ(w[(3 * c + 4096) / 4 + 16384], 0);
    // a placed chunk takes the region off userfaultfd (gmem_untrack): the mprotect fallback counts every committed
    // page as written once, so the next take touches chunks 4 and 5 too and they are bound (correct, just more)
    const uint64_t extra = (uint64_t)g->chunks[4].backed + g->chunks[5].backed;
    if (want_kind != GFXHOST__GK_PLACED) EXPECT_EQ(extra, 0);
    // the pool goes (the GPU is done): its bound chunks are unbound, the CPU keeps the contents
    gfxhost__gmem_pool_remove(inst, base, 6 * c);
    s = stats(inst);
    EXPECT_EQ(s.unbinds, 4 + extra);
    EXPECT_EQ(s.bound_bytes, 0);
    EXPECT_EQ(s.bound_peak, (4 + extra) * c);
    EXPECT(!g->chunks[0].backed && g->chunks[0].gpu == NULL);
    EXPECT_EQ(w[7], pat(7));
    EXPECT_EQ(w[(3 * c + 4096) / 4], 0xdeadbeefu);
    EXPECT_EQ(inst->gm_sq.nfree, 4u + (uint32_t)extra);                 // (freed once the unbind batch has run)
    VkSemaphore sem;
    uint64_t val;
    EXPECT_EQ(gfxhost__gmem_sparse_flush(inst, &sem, &val), 1);
    VkSemaphoreWaitInfo wi = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &sem, .pValues = &val };
    CHECK(vkWaitSemaphores(inst->vk.dev, &wi, 10ull * 1000 * 1000 * 1000) == VK_SUCCESS);
    EXPECT_EQ(gfxhost__gmem_sparse_flush(inst, &sem, &val), 0);   // (nothing queued, nothing to wait for)
    EXPECT_EQ(inst->gm_sq.nfree, 0u);
    // the pool again: rebound from the CPU's contents
    CHECK_EQ(gfxhost__gmem_pool_add(inst, base, 6 * c), 0);
    CHECK_EQ(gfxhost__gmem_buffer(inst, base, 2 * c, &buf, &boff, &kind), 0);
    gpu_copy(&x, buf, 0, PG, 1);
    EXPECT_EQ(x.rbp[7], pat(7));
    gpu_fini(&x);
    b2_destroy(&g_e);
    char line[64];
    snprintf(line, sizeof line, "mech\tgmem.sparse.bind\t%llu\n", 6ull + extra);
    EXPECT(usage_has(usage, line));
    snprintf(line, sizeof line, "mech\tgmem.sparse.unbind\t%llu\n", 4ull + extra);
    EXPECT(usage_has(usage, line));
    EXPECT(usage_has(usage, "mech\tgmem.sparse.unbound_ref\t1\n"));
    EXPECT(usage_has(usage, "policy\tGFXHOST_GUEST_LAYOUT\tsparse\tsnapshot\n"));
    unlink(usage);
}

// ---- the base-address form (D53) through a window's end: 8 MB windows (white-box: lavapipe's sparse address space
// has no room for two 2 GiB ones), a region of three
static void t_lib_gmem_sparse_bda(void) {
    gfxhost__gmem_test_win_shift = 23;
    const uint64_t win = 8 * MB, len = 3 * win;
    GfxhostInstance *inst = env_at(len, "sparse", "2", "shadow", 0, NULL);
    handler_on(inst);
    GfxhostGmem *g = &inst->gmem[0];
    CHECK_EQ(inst->gm_layout, GFXHOST__GL_SPARSE);
    CHECK_EQ(g->sp->nwin, 3u);
    CHECK_EQ(g->sp->win_shift, 23);
    const uint64_t at = win - 2 * MB, base = g_r[0].guest_base;   // [at, at + 4 MB): the last chunk of window 0 and the first of 1
    uint32_t *w = (uint32_t *)((uint8_t *)g_r[0].host_base + at);
    CHECK_RES(gfxhost_guest_commit(inst, 1, at, 4 * MB, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    CHECK_EQ(gfxhost__gmem_pool_add(inst, base + at, 4 * MB), 0);
    const uint32_t n = 64, first = (uint32_t)((win - 128) / 4);   // 32 words before the end, 32 after
    for (uint32_t k = 0; k < n; k++) w[(win - 128 - at) / 4 + k] = pat(first + k);
    EXPECT(gfxhost__gmem_for_gpu(inst, 1, NULL, 0) > 0);
    EXPECT_EQ(stats(inst).binds, 2);
    // the dispatch: gbase from the library, the words read through it, then written through it
    Gpu x;
    gpu_init(&x, inst, 4096);
    VkBuffer ub;
    VkDeviceMemory um;
    uint32_t *up;
    host_buffer(inst, 4 * GFXHOST__SPARSE_WINDOWS * 4, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &ub, &um, (void **)&up);
    CHECK_EQ(gfxhost__gmem_sparse_bases(inst, 1, up), 3);
    EXPECT_EQ(up[2], 21);   // (log2 of a window's words)
    VkDevice dev = inst->vk.dev;
    VkShaderModuleCreateInfo mi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof gfxhost_test_gbase_rw,
                                    .pCode = gfxhost_test_gbase_rw };
    VkShaderModule sm;
    CHECK(vkCreateShaderModule(dev, &mi, NULL, &sm) == VK_SUCCESS);
    VkDescriptorSetLayoutBinding lb[2] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT } };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = lb };
    VkDescriptorSetLayout dsl;
    CHECK(vkCreateDescriptorSetLayout(dev, &li, NULL, &dsl) == VK_SUCCESS);
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl,
                                       .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    VkPipelineLayout pl;
    CHECK(vkCreatePipelineLayout(dev, &pli, NULL, &pl) == VK_SUCCESS);
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" },
                                       .layout = pl };
    VkPipeline p;
    CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p) == VK_SUCCESS);
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = ps };
    VkDescriptorPool dp;
    CHECK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp) == VK_SUCCESS);
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
                                        .descriptorSetCount = 1, .pSetLayouts = &dsl };
    VkDescriptorSet ds;
    CHECK(vkAllocateDescriptorSets(dev, &dai, &ds) == VK_SUCCESS);
    VkDescriptorBufferInfo bu = { ub, 0, VK_WHOLE_SIZE }, bo = { x.rb, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wr[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bu },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bo } };
    vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);
    VkCommandBuffer cb = cb_begin(&x);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
    const uint32_t pc[4] = { first, n, first + 8, 0x7000u };   // (the stores start 8 words in: after the reads)
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatch(cb, 1, 1, 1);
    cb_run(&x, cb, 1);   // (submit2: the binds' semaphore in the submit's waits)
    EXPECT(stats(inst).waits >= 1);
    uint64_t bad = 0;
    for (uint32_t k = 0; k < n; k++) bad += x.rbp[k] != pat(first + k);
    CHECKF(bad == 0, "%llu of %u words read through the windows differ (word 0: %#x, want %#x)", (unsigned long long)bad, n,
           x.rbp[0], pat(first));
    // the stores reached the shadow chunks of both windows; from_gpu brings them back to the CPU
    CHECK_EQ(gfxhost__gmem_from_gpu(inst, base + at, 4 * MB), 0);
    bad = 0;
    for (uint32_t k = 0; k < n; k++) bad += w[(win - 128 - at) / 4 + 8 + k] != 0x7000u + k;
    EXPECT_EQ(bad, 0);
    vkDestroyPipeline(dev, p, NULL), vkDestroyPipelineLayout(dev, pl, NULL), vkDestroyDescriptorPool(dev, dp, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl, NULL), vkDestroyShaderModule(dev, sm, NULL);
    vkDestroyBuffer(dev, ub, NULL), vkFreeMemory(dev, um, NULL);
    gpu_fini(&x);
    b2_destroy(&g_e);
}

// ---- the translator option (D53): part of the key; the form uses buffer references. In children: the translator's
// options are fixed for the process at its first translation
static uint8_t g_cs[0x400];
static int has_cap(const uint32_t *w, uint64_t words, uint32_t cap) {
    for (uint64_t i = 5; i < words && (w[i] >> 16);) {
        if ((w[i] & 0xffff) == 17 && w[i + 1] == cap) return 1;   // OpCapability
        if ((w[i] & 0xffff) == 54) break;                          // (OpFunction: past the declarations)
        i += w[i] >> 16;
    }
    return 0;
}
// a child: translate a compute shader with a global store under the layout; writes its key and whether the SPIR-V has
// PhysicalStorageBufferAddresses (5347) to fd
static void xlat_child(const char *layout, int fd) {
    uint64_t c[] = { mx_mov32i(2, 0x11223344u), mx_mov32i(0, 0x100u), mx_mov32i(1, 0), mx_stg32(2, 0, 0), mx_exit() };
    memset(g_cs, 0, sizeof g_cs);
    uint32_t off = mx_compute_blob(g_cs, c, 5);
    GfxhostShaderBlob b = { .size = sizeof b, .stage = GFXHOST_STAGE_CS, .code = g_cs, .len = off + 0x100, .const_offset = off,
                            .const_size = 0x100 };
    b2_env_init(&g_e, B2_SYNC);
    b2_region(&g_r[0], 1, 0x80000000ull, 16 * MB);
    g_r[0].flags = GFXHOST_MEM_GPU;
    GfxhostSetting s = { .size = sizeof s, .origin = GFXHOST_SETTING_ORIGIN_USER, .key = "GFXHOST_GUEST_LAYOUT", .value = layout };
    g_e.cfg.regions = g_r, g_e.cfg.region_count = 1, g_e.cfg.settings = &s, g_e.cfg.setting_count = 1;
    g_e.cfg.flags |= GFXHOST_CFG_NO_PREWARM;
    GfxhostInstance *inst = b2_create(&g_e);
    CHECK_RES(gfxhost_prep_add(inst, &b, 1, 0), GFXHOST_OK);
    CHECK_EQ(gfxhost_run_jobs(inst, 0), 1);
    uint8_t out[17] = { 0 };
    pthread_mutex_lock(&inst->lock);
    GfxhostShader *sh = gfxhost__shader_find(inst, gfxhost__hash_v1(b.code, b.const_offset + b.const_size));
    uint32_t st = sh ? sh->state : 0, feat = sh ? sh->features : 0;
    if (sh) memcpy(out, sh->key, 16);
    pthread_mutex_unlock(&inst->lock);
    CHECKF(st == GFXHOST__SH_READY, "layout %s: the shader isn't READY (%u; see the log)", layout, st);
    CHECK(feat & (1u << GFXHOST__XF_GMEM_STORE));
    void *spv = NULL;
    uint64_t len = 0;
    CHECK_EQ(gfxhost__spirv_get(inst, out, &spv, &len), 0);
    out[16] = (uint8_t)has_cap(spv, len / 4, 5347);
    gfxhost__free(spv);
    b2_destroy(&g_e);
    CHECK(write(fd, out, sizeof out) == (ssize_t)sizeof out);
}
static void run_child(const char *layout, uint8_t out[17]) {
    int p[2];
    CHECK(pipe(p) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        close(p[0]);
        xlat_child(layout, p[1]);
        _exit(th__soft_failures ? 1 : 0);
    }
    close(p[1]);
    int st = 0;
    waitpid(pid, &st, 0);
    CHECKF(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the %s child failed (status %#x)", layout, st);
    CHECK(read(p[0], out, 17) == 17);
    close(p[0]);
}
static void t_lib_gmem_sparse_xlat(void) {
    uint8_t chunks[17], sparse[17];
    run_child("chunks", chunks);
    run_child("sparse", sparse);
    EXPECT(memcmp(chunks, sparse, 16) != 0);          // the form is in the key
    EXPECT_EQ(chunks[16], 0);                         // one storage buffer
    EXPECT_EQ(sparse[16], 1);                         // buffer references to the windows
}

// ---- lavapipe: shadow chunks at the default size; hw: the zero-copy kinds and the 2 MB / 4 MB pair (2 MB, 4 MB)
static void t_lib_gmem_sparse_shadow(void) { round_trip("shadow", GFXHOST__GK_SHADOW, NULL); }
static void t_lib_gmem_sparse_shadow2(void) { round_trip("shadow", GFXHOST__GK_SHADOW, "2"); }
static void hw_gmem_sparse_udmabuf(void) { round_trip("udmabuf", GFXHOST__GK_UDMABUF, NULL); }
static void hw_gmem_sparse_import(void) { round_trip("import", GFXHOST__GK_IMPORT, NULL); }
static void hw_gmem_sparse_placed(void) {
    GfxhostInstance *inst = env_at(4 * MB, "sparse", NULL, "placed", 0, NULL);
    int ok = inst->vk.map_placed && gfxhost__gmem_placed_split_ok(inst);
    b2_destroy(&g_e);
    if (!ok) TH_SKIP("hw: no placed maps here, or they lose pages when split (D46)");
    round_trip("placed", GFXHOST__GK_PLACED, NULL);
}
static void hw_gmem_sparse_chunk2(void) { round_trip("auto", 0, "2"); }
static void hw_gmem_sparse_chunk4(void) { round_trip("auto", 0, "4"); }

static const th_case cases[] = {
    TH_CASE(t_lib_gmem_sparse_rows, " sparse layout rows, opt-in (D50, D51); B3 sparse (white-box)"),
    TH_CASE(t_lib_gmem_sparse_shape, " sparse windows, chunk size (D50, D51); B3 sparse (white-box)"),
    TH_CASE(t_lib_gmem_sparse_shadow, " binding follows the pools, batched binds (D50-D52); B3 sparse (white-box)"),
    TH_CASE(t_lib_gmem_sparse_shadow2, " the same at 2 MB chunks (D51); B3 sparse (white-box)"),
    TH_CASE(t_lib_gmem_sparse_bda, " base-address form across windows (D53); B3 sparse (white-box)"),
    TH_CASE(t_lib_gmem_sparse_xlat, " translator option in the key (D53); B3 sparse (white-box)"),
    TH_CASE(hw_gmem_sparse_udmabuf, " sparse layout, udmabuf chunks (D50); CONTRACTS §4 hw"),
    TH_CASE(hw_gmem_sparse_import, " sparse layout, host-import chunks (D50); CONTRACTS §4 hw"),
    TH_CASE(hw_gmem_sparse_placed, " sparse layout, placed chunks (D50, D46); CONTRACTS §4 hw"),
    TH_CASE(hw_gmem_sparse_chunk2, " sparse layout, 2 MB chunks, auto backing; CONTRACTS §4 hw"),
    TH_CASE(hw_gmem_sparse_chunk4, " sparse layout, 4 MB chunks, auto backing; CONTRACTS §4 hw"),
};
TH_MAIN(cases)
