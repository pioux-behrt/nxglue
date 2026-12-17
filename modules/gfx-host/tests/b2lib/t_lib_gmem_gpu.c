// White-box tests of the GPU side of library-owned guest memory (src/api/gmem_gpu.c; "Backings",
// "Cache maintenance"; D44, D45): the backing choice and GFXHOST_GUEST_MEMORY; per backing, a round trip
// through the chunk's GPU buffer: CPU writes before and after the chunk gets GPU memory reach a GPU copy (for_gpu:
// shadow copies, cleans on non-coherent memory), a GPU fill reaches the CPU (from_gpu), decommit and zero read 0 on
// both sides, tracking still sees writes, and a pool's removal keeps the contents. The shadow round trip runs on
// lavapipe; udmabuf, host import and placed maps are hw_* tests (CONTRACTS §4): the bench harness runs them on the
// boards with TH_HW=1, and make test-hw on the build host's devices.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

#include <signal.h>
#include <unistd.h>

#define PG 4096u
static const uint64_t MB = 1ull << 20;

static GfxhostGuestRegion g_r[1];
static B2Env g_e;
static GfxhostSetting g_set[2];
static GfxhostInstance *env(uint32_t flags, uint64_t len, const char *memory, const char *tracking) {
    b2_env_init(&g_e, B2_SYNC);
    b2_region(&g_r[0], 1, 0x80000000ull, len);
    g_r[0].flags = flags;
    const char *kv[2][2] = { { "GFXHOST_GUEST_MEMORY", memory }, { "GFXHOST_GUEST_TRACKING", tracking } };
    for (int i = 0; i < 2; i++) {
        memset(&g_set[i], 0, sizeof g_set[i]);
        g_set[i].size = (uint32_t)sizeof g_set[i], g_set[i].origin = GFXHOST_SETTING_ORIGIN_USER;
        g_set[i].key = kv[i][0], g_set[i].value = kv[i][1];
    }
    g_e.cfg.regions = g_r, g_e.cfg.region_count = 1;
    g_e.cfg.settings = g_set, g_e.cfg.setting_count = 2;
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

// ---- a GPU helper on the instance's device: a host-visible readback buffer, copies and fills
typedef struct Gpu {
    VkDevice dev;
    VkQueue q;
    VkCommandPool pool;
    VkBuffer rb;
    VkDeviceMemory rbm;
    uint32_t *rbp;
    uint64_t rbsize;
} Gpu;
static void gpu_init(Gpu *x, GfxhostInstance *inst, uint64_t size) {
    memset(x, 0, sizeof *x);
    x->dev = inst->vk.dev, x->q = inst->vk.queue, x->rbsize = size;
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = inst->vk.qfam };
    CHECK(vkCreateCommandPool(x->dev, &pi, NULL, &x->pool) == VK_SUCCESS);
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT };
    CHECK(vkCreateBuffer(x->dev, &bi, NULL, &x->rb) == VK_SUCCESS);
    VkMemoryRequirements rq;
    vkGetBufferMemoryRequirements(x->dev, x->rb, &rq);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(inst->vk.phys, &mp);
    uint32_t t = UINT32_MAX;
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp.memoryTypeCount && t == UINT32_MAX; i++)
        if ((rq.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) t = i;
    CHECK(t != UINT32_MAX);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rq.size, .memoryTypeIndex = t };
    CHECK(vkAllocateMemory(x->dev, &ai, NULL, &x->rbm) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(x->dev, x->rb, x->rbm, 0) == VK_SUCCESS);
    CHECK(vkMapMemory(x->dev, x->rbm, 0, VK_WHOLE_SIZE, 0, (void **)&x->rbp) == VK_SUCCESS);
}
static void gpu_fini(Gpu *x) {
    vkDestroyBuffer(x->dev, x->rb, NULL);
    vkFreeMemory(x->dev, x->rbm, NULL);
    vkDestroyCommandPool(x->dev, x->pool, NULL);
}
// src[soff, +n) -> the readback buffer at 0 (fill: n bytes of value at buf[soff] instead)
static void gpu_run(Gpu *x, VkBuffer buf, uint64_t soff, uint64_t n, int fill, uint32_t value) {
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = x->pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(x->dev, &ai, &cb) == VK_SUCCESS);
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    vkBeginCommandBuffer(cb, &bi);
    if (fill) {
        vkCmdFillBuffer(cb, buf, soff, n, value);
    } else {
        VkBufferCopy c = { .srcOffset = soff, .dstOffset = 0, .size = n };
        vkCmdCopyBuffer(cb, buf, x->rb, 1, &c);
    }
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    vkEndCommandBuffer(cb);
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence f;
    CHECK(vkCreateFence(x->dev, &fi, NULL, &f) == VK_SUCCESS);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };
    CHECK(vkQueueSubmit(x->q, 1, &si, f) == VK_SUCCESS);
    CHECK(vkWaitForFences(x->dev, 1, &f, VK_TRUE, 10ull * 1000 * 1000 * 1000) == VK_SUCCESS);
    vkDestroyFence(x->dev, f, NULL);
    vkFreeCommandBuffers(x->dev, x->pool, 1, &cb);
}

static uint32_t pat(uint64_t i) { return (uint32_t)(i * 2654435761u) ^ 0x5a5a1234u; }
static uint64_t mismatches(const uint32_t *a, uint64_t from, uint64_t n) {   // words of a[0, n) against pat(from + k)
    uint64_t bad = 0;
    for (uint64_t k = 0; k < n; k++) bad += a[k] != pat(from + k);
    return bad;
}

static const char *const kind_names[] = { "none", "shadow", "udmabuf", "import", "placed" };
// the round trip for one backing; the region is 8 MB (one chunk)
static void round_trip(const char *memory, uint32_t want_kind, const char *tracking) {
    const uint64_t len = 8 * MB;
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, len, memory, tracking);
    handler_on(inst);
    GfxhostGmem *g = &inst->gmem[0];
    uint32_t *w = g_r[0].host_base;
    const uint64_t base = g_r[0].guest_base, half = MB / 4;   // (words in 1 MB: written before and after backing)
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4 * MB, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    if (want_kind == GFXHOST__GK_PLACED && g->gkind == want_kind && !gfxhost__gmem_placed_split_ok(inst)) {
        gpu_init(&(Gpu){ 0 }, inst, 4096);
        TH_SKIP("hw: this driver's placed maps lose pages when split: placed chunks are shadowed (D46)");
    }
    if (g->gkind != want_kind) {
        gpu_init(&(Gpu){ 0 }, inst, 4096);   // (unused: keeps the helper's checks identical)
        TH_SKIP("hw: this device or kernel has no %s backing (chosen: %s)", memory, kind_names[g->gkind]);
    }
    for (uint64_t i = 0; i < half; i++) w[i] = pat(i);   // the CPU writes first (placed copies these in)
    CHECK_EQ(gfxhost__gmem_pool_add(inst, base, len), 0);
    VkBuffer buf = VK_NULL_HANDLE;
    uint64_t boff = 1;
    uint32_t kind = 0;
    CHECK_EQ(gfxhost__gmem_buffer(inst, base, 4 * MB, &buf, &boff, &kind), 0);
    CHECKF(kind == want_kind, "the chunk fell back to %s (see the log)", kind_names[kind]);
    EXPECT_EQ(boff, 0);
    EXPECT_EQ(w[7], pat(7));                           // (placed: the copy-in kept the contents)
    for (uint64_t i = half; i < 2 * half; i++) w[i] = pat(i);   // and after the chunk got its GPU memory
    EXPECT(gfxhost__gmem_for_gpu(inst, 1, NULL, 0) > 0);
    Gpu x;
    gpu_init(&x, inst, 4 * MB);
    gpu_run(&x, buf, 0, 4 * MB, 0, 0);
    EXPECT_EQ(mismatches(x.rbp, 0, 2 * half), 0);       // every word the CPU wrote, before and after
    EXPECT_EQ(x.rbp[2 * half + 5], 0);                  // committed, never written: 0
    // the GPU writes; the CPU reads after from_gpu (invalidated or copied back)
    gpu_run(&x, buf, 3 * MB, 64 * 1024, 1, 0xdeadbeefu);
    CHECK_EQ(gfxhost__gmem_from_gpu(inst, base + 3 * MB, 64 * 1024), 0);
    EXPECT_EQ(w[3 * MB / 4], 0xdeadbeefu);
    EXPECT_EQ(w[3 * MB / 4 + 16383], 0xdeadbeefu);
    EXPECT_EQ(w[3 * MB / 4 + 16384], 0);
    // the copy back isn't a guest write; a host import may report pages the GPU reached (amdgpu's userptr faults
    // them writable at each submit, which userfaultfd sees as written: D44)
    int64_t after = gfxhost__gmem_take(inst, 1, NULL, 0);
    if (want_kind != GFXHOST__GK_IMPORT) EXPECT_EQ(after, 0);
    // tracking still sees writes (userfaultfd, or mprotect and the fault handler)
    w[5 * 1024] = 1;
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, NULL, 0), 1);
    // decommit and recommit: 0 on both sides
    CHECK_RES(gfxhost_guest_decommit(inst, 1, 0, PG), GFXHOST_OK);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    EXPECT_EQ(w[3], 0);
    EXPECT_EQ(w[1024], pat(1024));                      // the next page is untouched
    gfxhost__gmem_for_gpu(inst, 1, NULL, 0);
    gpu_run(&x, buf, 0, 2 * PG, 0, 0);
    EXPECT_EQ(x.rbp[3], 0);
    EXPECT_EQ(x.rbp[1024], pat(1024));
    // a commit past the old ones inside the backed chunk reads 0
    CHECK_RES(gfxhost_guest_commit(inst, 1, 6 * MB, PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    EXPECT_EQ(w[6 * MB / 4 + 9], 0);
    // the pool goes: the CPU keeps the contents (placed: copied back), and the chunk can be backed again
    gfxhost__gmem_pool_remove(inst, base, len);
    EXPECT(g->chunks[0].gpu == NULL);
    EXPECT_EQ(w[1024 + 9], pat(1024 + 9));
    EXPECT_EQ(w[3 * MB / 4], 0xdeadbeefu);
    w[2048] = 7;
    EXPECT_EQ(w[2048], 7u);
    CHECK_EQ(gfxhost__gmem_pool_add(inst, base, len), 0);
    CHECK_EQ(gfxhost__gmem_buffer(inst, base, 4 * MB, &buf, &boff, &kind), 0);
    gfxhost__gmem_for_gpu(inst, 1, NULL, 0);
    gpu_run(&x, buf, 0, 3 * PG, 0, 0);
    EXPECT_EQ(x.rbp[2048], 7u);
    EXPECT_EQ(x.rbp[1024 + 9], pat(1024 + 9));
    // zero: 0 on both sides
    CHECK_RES(gfxhost_guest_zero(inst, 1), GFXHOST_OK);
    EXPECT_EQ(w[1024 + 9], 0);
    gfxhost__gmem_for_gpu(inst, 1, NULL, 0);
    gpu_run(&x, buf, 0, 4 * PG, 0, 0);
    EXPECT_EQ(x.rbp[1024 + 9] | x.rbp[2048], 0);
    gpu_fini(&x);
    b2_destroy(&g_e);
}

static void t_lib_gmem_backing_choice(void) {   // D44: choose_backing and the GFXHOST_GUEST_MEMORY knob
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, 2 * MB, "shadow", "auto");
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, PG, GFXHOST_PROT_READ), GFXHOST_OK);
    EXPECT_EQ(inst->gmem[0].gkind, GFXHOST__GK_SHADOW);
    EXPECT_EQ(inst->gmem[0].backing, GFXHOST__BK_MEMFD);
    b2_destroy(&g_e);
    inst = env(GFXHOST_MEM_GPU, 2 * MB, "bogus", "auto");   // not a value: auto, which never picks NONE
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, PG, GFXHOST_PROT_READ), GFXHOST_OK);
    EXPECT(inst->gmem[0].gkind != GFXHOST__GK_NONE);
    uint32_t automatic = inst->gmem[0].gkind;
    b2_destroy(&g_e);
    // auto follows 's order from what the device has
    inst = env(GFXHOST_MEM_GPU, 2 * MB, "auto", "auto");
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, PG, GFXHOST_PROT_READ), GFXHOST_OK);
    EXPECT_EQ(inst->gmem[0].gkind, automatic);
    uint32_t want = inst->gmem[0].udmabuf_dev >= 0 ? GFXHOST__GK_UDMABUF
                  : inst->vk.host_import ? GFXHOST__GK_IMPORT : GFXHOST__GK_SHADOW;   // (D46: placed only when asked)
    EXPECT_EQ(automatic, want);
    if (want == GFXHOST__GK_IMPORT || want == GFXHOST__GK_PLACED) EXPECT_EQ(inst->gmem[0].backing, GFXHOST__BK_ANON);
    char v[32];
    CHECK_RES(gfxhost_setting_get(inst, "GFXHOST_GUEST_MEMORY", v, sizeof v, NULL), GFXHOST_OK);
    EXPECT_STR(v, "auto");
    b2_destroy(&g_e);
    inst = env(0, 2 * MB, "shadow", "auto");                // not a GPU region: no GPU side at all
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, PG, GFXHOST_PROT_READ), GFXHOST_OK);
    EXPECT_EQ(inst->gmem[0].gkind, GFXHOST__GK_NONE);
    b2_destroy(&g_e);
}

static void t_lib_gmem_shadow_gpu(void) { round_trip("shadow", GFXHOST__GK_SHADOW, "auto"); }
static void t_lib_gmem_shadow_gpu_mprotect(void) { round_trip("shadow", GFXHOST__GK_SHADOW, "mprotect"); }
static void hw_gmem_udmabuf(void) { round_trip("udmabuf", GFXHOST__GK_UDMABUF, "auto"); }
static void hw_gmem_udmabuf_mprotect(void) { round_trip("udmabuf", GFXHOST__GK_UDMABUF, "mprotect"); }
static void hw_gmem_import(void) { round_trip("import", GFXHOST__GK_IMPORT, "auto"); }
static void hw_gmem_placed(void) { round_trip("placed", GFXHOST__GK_PLACED, "auto"); }

static const th_case cases[] = {
    TH_CASE(t_lib_gmem_backing_choice, " backings, GFXHOST_GUEST_MEMORY (D44); B3 hw (white-box)"),
    TH_CASE(t_lib_gmem_shadow_gpu, " shadow backing round trip (D44); B3 hw (white-box)"),
    TH_CASE(t_lib_gmem_shadow_gpu_mprotect, " shadow backing, mprotect tracking (D44); B3 hw (white-box)"),
    TH_CASE(hw_gmem_udmabuf, " udmabuf backing, cache maintenance (D44, D45); CONTRACTS §4 hw"),
    TH_CASE(hw_gmem_udmabuf_mprotect, " udmabuf backing, mprotect tracking (D44); CONTRACTS §4 hw"),
    TH_CASE(hw_gmem_import, " host-import backing, commit rounding (D44, D45); CONTRACTS §4 hw"),
    TH_CASE(hw_gmem_placed, " placed backing, copy in / back (D44); CONTRACTS §4 hw"),
};
TH_MAIN(cases)
