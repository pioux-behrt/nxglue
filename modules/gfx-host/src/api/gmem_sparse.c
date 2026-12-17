// gfx-host: the sparse GPU layout of library-owned guest memory ("Sparse layout and commit-only GPU
// backing"-D53). The second GfxhostChunkLayout beside the chunk table (gmem.c):
//   windows  one sparse buffer (SPARSE_BINDING | SPARSE_RESIDENCY, shader device address) per 2 GiB of a GPU region
//            (less where maxBufferSize is smaller), made at create; shaders reach them by device address (D53)
//   chunks   small (GFXHOST_GUEST_CHUNK_MB, default 4; never below the window's sparse block), backed by the region's
//            kind (udmabuf, host import, placed, shadow: gmem_gpu.c, memory only) and bound into the window when an
//            NVN pool covers the chunk and the CPU touched it (a take found it written) or a submit referenced it;
//            unbound when its last pool goes (the caller has waited for the GPU), the memory freed once the unbind ran
//   binds    queued per instance and sent in one vkQueueBindSparse per GPU submit (lost.c), which signals the next
//            value of a timeline semaphore the submit waits on (D51)
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __linux__
#  include <linux/udmabuf.h>
#endif

#include "api.h"

#define WIN_SHIFT_MAX 31u   // 2 GiB: a power of two under every driver's maxBufferSize we know (PanVK 4 GiB - 1)
#ifdef GFXHOST_TESTING
uint32_t gfxhost__gmem_test_win_shift;   // (white-box tests: smaller windows, so an access over a window's end fits
#endif                                   //  lavapipe's sparse address space)

// ---- the layout
static uint64_t sp_chunk_bytes(const GfxhostGmem *g) { return g->chunk; }
static int sp_pool_add(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len) {
    (void)inst;
    for (uint64_t c = off / g->chunk; c <= (off + len - 1) / g->chunk; c++) g->chunks[c].pools++;
    return 0;
}
static void sp_pool_remove(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len) {
    for (uint64_t c = off / g->chunk; c <= (off + len - 1) / g->chunk; c++) {
        GfxhostGmemChunk *k = &g->chunks[c];
        if (k->pools && !--k->pools && k->backed) gfxhost__gmem_gpu_unback(inst, g, (uint32_t)c, 0), k->backed = 0;
    }
}
static int back_bind(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c) {
    if (gfxhost__gmem_gpu_back(inst, g, c) != 0) return 0;
    g->chunks[c].backed = 1;
    gfxhost__gmem_sparse_bind(inst, g, c);
    return 1;
}
static int sp_touch(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len) {
    int n = 0;
    gfxhost__gmem_backing(inst, g);
    for (uint64_t c = off / g->chunk; c <= (off + len - 1) / g->chunk; c++) {
        GfxhostGmemChunk *k = &g->chunks[c];
        if (!k->pools) g->sp->unbound_refs++;   // (D52: never bound; without residencyNonResidentStrict it reads garbage)
        else if (!k->backed) n += back_bind(inst, g, (uint32_t)c);
    }
    return n;
}
static int sp_locate(const GfxhostGmem *g, uint64_t off, uint64_t len, uint32_t *chunk, uint64_t *chunk_off) {
    uint64_t w = off >> g->sp->win_shift;
    if (!len || (off + len - 1) >> g->sp->win_shift != w) return -1;
    *chunk = UINT32_MAX, *chunk_off = off - (w << g->sp->win_shift);
    return 0;
}
const GfxhostChunkLayout gfxhost__gmem_sparse_layout = { "sparse", sp_chunk_bytes, sp_pool_add, sp_pool_remove, sp_touch,
                                                         sp_locate };

uint32_t gfxhost__gmem_sparse_back_touched(GfxhostInstance *inst, GfxhostGmem *g) {
    uint32_t n = 0;
    for (uint32_t c = 0; c < g->nchunks; c++) {
        GfxhostGmemChunk *k = &g->chunks[c];
        if (k->pools && k->touched && !k->backed) n += (uint32_t)back_bind(inst, g, c);
    }
    return n;
}

// ---- the queue (D51)
static uint64_t bind_size(const GfxhostGmem *g, uint32_t c) {
    uint64_t off = (uint64_t)c * g->chunk, n = g->len - off < g->chunk ? g->len - off : g->chunk;
    return (n + g->sp->align - 1) & ~(g->sp->align - 1);
}
// one op per chunk and batch: a later op replaces a queued one (a bind replaces whatever is bound, an unbind of a range
// that was never bound is harmless). Under q->mu.
static int queue_op(GfxhostGmemSparseQ *q, uint32_t region, uint32_t chunk, VkDeviceMemory mem, uint64_t size) {
    for (uint32_t i = 0; i < q->nops; i++)
        if (q->ops[i].region == region && q->ops[i].chunk == chunk) {
            q->ops[i] = q->ops[--q->nops];
            break;
        }
    if (q->nops == q->cops) {
        uint32_t nc = q->cops ? 2 * q->cops : 64;
        GfxhostGmemSparseOp *o = gfxhost__calloc(NULL, nc, sizeof *o);
        if (!o) return -1;
        if (q->nops) memcpy(o, q->ops, q->nops * sizeof *o);
        gfxhost__free(q->ops);
        q->ops = o, q->cops = nc;
    }
    q->ops[q->nops++] = (GfxhostGmemSparseOp){ region, chunk, mem, size };
    return 0;
}
void gfxhost__gmem_sparse_bind(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c) {
    GfxhostGmemSparseQ *q = &inst->gm_sq;
    GfxhostGmemGpu *o = g->chunks[c].gpu;
    pthread_mutex_lock(&q->mu);
    int r = queue_op(q, (uint32_t)(g - inst->gmem), c, o->mem, o->bind);
    pthread_mutex_unlock(&q->mu);
    if (r) {   // (no host memory for the op: the chunk stays unbound, the GPU reads what an unbound range reads)
        gfxhost__log(inst, GFXHOST_LOG_ERROR, "guest region %u chunk %u: out of memory queueing its bind", g->r->id, c);
        return;
    }
    g->sp->binds++, g->sp->bound_bytes += o->bind;
    if (g->sp->bound_bytes > g->sp->bound_peak) g->sp->bound_peak = g->sp->bound_bytes;
}
void gfxhost__gmem_sparse_unbind(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, VkDeviceMemory mem) {
    GfxhostGmemSparseQ *q = &inst->gm_sq;
    uint64_t sz = bind_size(g, c);
    pthread_mutex_lock(&q->mu);
    int r = queue_op(q, (uint32_t)(g - inst->gmem), c, VK_NULL_HANDLE, sz);
    if (q->nfree == q->cfree) {
        uint32_t nc = q->cfree ? 2 * q->cfree : 64;
        GfxhostGmemSparseFree *f = gfxhost__calloc(NULL, nc, sizeof *f);
        if (f && q->nfree) memcpy(f, q->frees, q->nfree * sizeof *f);
        if (f) gfxhost__free(q->frees), q->frees = f, q->cfree = nc;
    }
    int kept = q->nfree < q->cfree;
    if (kept) q->frees[q->nfree++] = (GfxhostGmemSparseFree){ mem, q->value + 1 };   // (the next batch carries the unbind)
    pthread_mutex_unlock(&q->mu);
    if (r || !kept)   // (no host memory: the memory stays allocated, and bound if the op was lost, until teardown)
        gfxhost__log(inst, GFXHOST_LOG_ERROR, "guest region %u chunk %u: out of memory queueing its unbind", g->r->id, c);
    g->sp->unbinds++, g->sp->bound_bytes -= g->sp->bound_bytes >= sz ? sz : g->sp->bound_bytes;
}

int gfxhost__gmem_sparse_flush(GfxhostInstance *inst, VkSemaphore *sem, uint64_t *value) {
    GfxhostGmemSparseQ *q = &inst->gm_sq;
    if (!q->on) return 0;
    VkDevice dev = inst->vk.dev;
    pthread_mutex_lock(&q->mu);
    uint64_t done = 0;
    inst->vk.fn.GetSemaphoreCounterValue(dev, q->sem, &done);
    for (uint32_t i = 0; i < q->nfree;)   // memory whose unbind has run
        if (q->frees[i].value <= done) vkFreeMemory(dev, q->frees[i].mem, NULL), q->frees[i] = q->frees[--q->nfree];
        else i++;
    int rc = 0;
    if (q->nops) {   // one VkSparseBufferMemoryBindInfo per window that has binds, all in one batch
        VkSparseMemoryBind *mb = gfxhost__calloc(NULL, q->nops, sizeof *mb);
        VkSparseBufferMemoryBindInfo *bb = gfxhost__calloc(NULL, q->nops, sizeof *bb);
        uint32_t nb = 0, nm = 0;
        if (!mb || !bb) rc = -1;
        for (uint32_t i = 0; !rc && i < q->nops; i++) {
            const GfxhostGmemSparseOp *op = &q->ops[i];
            const GfxhostGmem *g = &inst->gmem[op->region];
            uint64_t off = (uint64_t)op->chunk * g->chunk, w = off >> g->sp->win_shift;
            uint32_t k = 0;
            while (k < nb && bb[k].buffer != g->sp->win[w].buf) k++;
            if (k < nb) continue;   // (its window's binds were gathered with the first op on it)
            bb[nb].buffer = g->sp->win[w].buf, bb[nb].pBinds = mb + nm;
            for (uint32_t j = i; j < q->nops; j++) {
                const GfxhostGmemSparseOp *x = &q->ops[j];
                const GfxhostGmem *h = &inst->gmem[x->region];
                uint64_t xo = (uint64_t)x->chunk * h->chunk;
                if (h != g || xo >> h->sp->win_shift != w) continue;
                mb[nm++] = (VkSparseMemoryBind){ .resourceOffset = xo - (w << g->sp->win_shift), .size = x->size,
                                                 .memory = x->mem, .memoryOffset = 0 };
                bb[nb].bindCount++;
            }
            nb++;
        }
        uint64_t next = q->value + 1;
        VkTimelineSemaphoreSubmitInfo ts = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                             .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &next };
        VkBindSparseInfo bi = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, .pNext = &ts, .bufferBindCount = nb,
                                .pBufferBinds = bb, .signalSemaphoreCount = 1, .pSignalSemaphores = &q->sem };
        VkResult vr = VK_ERROR_OUT_OF_HOST_MEMORY;
        if (!rc) {
            if (q->shared) pthread_mutex_lock(&inst->submit_mu);   // (the main queue: externally synchronised)
            vr = vkQueueBindSparse(q->q, 1, &bi, VK_NULL_HANDLE);
            if (q->shared) pthread_mutex_unlock(&inst->submit_mu);
        }
        gfxhost__free(mb), gfxhost__free(bb);
        if (vr == VK_SUCCESS) {
            q->value = next, q->nops = 0, q->batches++;
        } else {
            rc = -1;
            pthread_mutex_unlock(&q->mu);
            if (vr == VK_ERROR_DEVICE_LOST) gfxhost__device_lost(inst, "vkQueueBindSparse returned VK_ERROR_DEVICE_LOST");
            else gfxhost__log(inst, GFXHOST_LOG_ERROR, "vkQueueBindSparse: %d (the binds stay queued)", vr);
            return -1;
        }
    }
    int need = q->value > done;
    if (need) *sem = q->sem, *value = q->value, q->waits++;
    pthread_mutex_unlock(&q->mu);
    return need;
}

// ---- create (D50)
int gfxhost__gmem_want_sparse(GfxhostInstance *inst) {
    int gpu = 0;
    for (uint32_t i = 0; i < inst->region_count; i++)
        gpu |= (inst->regions[i].flags & GFXHOST_MEM_GPU) && !(inst->regions[i].flags & GFXHOST_MEM_PORT_BACKED);
    const char *v = gfxhost__setting_lookup(inst, "GFXHOST_GUEST_LAYOUT", NULL);
    return gpu && v && !strcmp(v, "sparse");
}

// the chunk: GFXHOST_GUEST_CHUNK_MB as a power of two, at least the sparse block, at most the window
static uint64_t chunk_of(GfxhostInstance *inst, uint64_t align, uint32_t win_shift) {
    const char *v = gfxhost__setting_lookup(inst, "GFXHOST_GUEST_CHUNK_MB", NULL);
    long mb = v ? atol(v) : 4;
    if (mb < 1 || mb > 1024) {
        gfxhost__log(inst, GFXHOST_LOG_WARN, "GFXHOST_GUEST_CHUNK_MB=%s is not 1-1024: 4", v ? v : "");
        mb = 4;
    }
    uint64_t c = 1ull << 20;
    while (c < ((uint64_t)mb << 20)) c <<= 1;
    if (c != ((uint64_t)mb << 20))
        gfxhost__log(inst, GFXHOST_LOG_WARN, "GFXHOST_GUEST_CHUNK_MB=%ld is not a power of two: %llu", mb,
                     (unsigned long long)(c >> 20));
    while (c < align) c <<= 1;
    if (c > (1ull << win_shift)) c = 1ull << win_shift;
    return c;
}

static void windows_drop(GfxhostInstance *inst, GfxhostGmemSparse *sp) {
    for (uint32_t k = 0; sp && k < sp->nwin; k++)
        if (sp->win[k].buf) vkDestroyBuffer(inst->vk.dev, sp->win[k].buf, NULL);
}
static const VkBufferUsageFlags WIN_USAGE = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                            VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
static const VkBufferCreateFlags WIN_FLAGS = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT;
// (D50) Does a sparse bind of imported memory show the GPU the imported pages? Not everywhere: lavapipe (Mesa 25.2)
// imports both kinds and binds them without an error, but its window then reads zeros. Checked once per device and
// import type at create, only for the sparse layout: 64 KB of host pages with a pattern (a memfd through udmabuf, or
// anonymous memory), imported, bound into a scratch window, copied to a host-visible buffer by the GPU after the
// bind's semaphore, compared. 0: that kind of chunk is shadowed in the windows (sparse_refuses in gmem_gpu.c).
static int import_seen(GfxhostInstance *inst, VkExternalMemoryHandleTypeFlagBits t, const char **why) {
    VkDevice dev = inst->vk.dev;
    const uint64_t n = 64 * 1024;
    int ok = 0, dfd = -1, mfd = -1, udev = -1;
    uint8_t *host = MAP_FAILED, *raw = MAP_FAILED;
    VkBuffer win = VK_NULL_HANDLE, rb = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE, rbm = VK_NULL_HANDLE;
    VkSemaphore sem = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    *why = "setup failed";
    VkExternalMemoryBufferCreateInfo eb = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = t };
    uint32_t qf[2] = { inst->vk.qfam, inst->vk.sparse_qfam };
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb,
                              .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT, .size = n,
                              .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                              .sharingMode = qf[0] != qf[1] ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
                              .queueFamilyIndexCount = qf[0] != qf[1] ? 2u : 0u, .pQueueFamilyIndices = qf };
    if (vkCreateBuffer(dev, &bi, NULL, &win) != VK_SUCCESS) { win = VK_NULL_HANDLE; goto out; }
    VkMemoryRequirements rq;
    vkGetBufferMemoryRequirements(dev, win, &rq);
    if (n % rq.alignment) { *why = "the sparse block is over 64 KB"; goto out; }
    uint32_t bits = 0;
    VkImportMemoryFdInfoKHR ifd = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .handleType = t };
    VkImportMemoryHostPointerInfoEXT ihp = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, .handleType = t };
    void *imp = NULL;
#ifdef __linux__
    if (t == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
        if ((udev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC)) < 0) { *why = "no /dev/udmabuf"; goto out; }
        mfd = memfd_create("gfxhost-sparse-check", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (mfd < 0 || ftruncate(mfd, (off_t)n) != 0 || fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK) != 0) goto out;
        if ((host = mmap(NULL, (size_t)n, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0)) == MAP_FAILED) goto out;
        for (uint64_t i = 0; i < n / 4; i++) ((uint32_t *)host)[i] = (uint32_t)i * 2654435761u + 1u;
        gfxhost__gmem_cpu_cache(host, n, 0);
        struct udmabuf_create uc = { .memfd = (uint32_t)mfd, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = 0, .size = n };
        if ((dfd = ioctl(udev, UDMABUF_CREATE, &uc)) < 0) { *why = "UDMABUF_CREATE failed"; goto out; }
        PFN_vkGetMemoryFdPropertiesKHR fdp = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(dev, "vkGetMemoryFdPropertiesKHR");
        VkMemoryFdPropertiesKHR fp = { .sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
        if (!fdp || fdp(dev, t, dfd, &fp) != VK_SUCCESS) goto out;
        bits = fp.memoryTypeBits, ifd.fd = dfd, imp = &ifd;
    } else
#endif
    {
        if ((raw = mmap(NULL, (size_t)(2 * n), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)) == MAP_FAILED) goto out;
        host = (uint8_t *)(((uintptr_t)raw + n - 1) & ~(uintptr_t)(n - 1));   // (64 KB-aligned: every driver's import alignment)
        for (uint64_t i = 0; i < n / 4; i++) ((uint32_t *)host)[i] = (uint32_t)i * 2654435761u + 1u;
        gfxhost__gmem_cpu_cache(host, n, 0);
        PFN_vkGetMemoryHostPointerPropertiesEXT hpp =
            (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
        VkMemoryHostPointerPropertiesEXT hp = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
        if (!hpp || hpp(dev, t, host, &hp) != VK_SUCCESS) goto out;
        bits = hp.memoryTypeBits, ihp.pHostPointer = host, imp = &ihp;
    }
    bits &= rq.memoryTypeBits;
    if (!bits) { *why = "no memory type both the import and the window take"; goto out; }
    VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = imp,
                                     .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &fl, .allocationSize = n,
                                .memoryTypeIndex = (uint32_t)__builtin_ctz(bits) };
    if (vkAllocateMemory(dev, &ai, NULL, &mem) != VK_SUCCESS) { mem = VK_NULL_HANDLE; *why = "the import failed"; goto out; }
    dfd = -1;   // (the driver's now)
    VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
    if (vkCreateSemaphore(dev, &si, NULL, &sem) != VK_SUCCESS) { sem = VK_NULL_HANDLE; goto out; }
    uint64_t one = 1;
    VkSparseMemoryBind mb = { .resourceOffset = 0, .size = n, .memory = mem };
    VkSparseBufferMemoryBindInfo bb = { .buffer = win, .bindCount = 1, .pBinds = &mb };
    VkTimelineSemaphoreSubmitInfo ts = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .signalSemaphoreValueCount = 1,
                                         .pSignalSemaphoreValues = &one };
    VkBindSparseInfo bs = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, .pNext = &ts, .bufferBindCount = 1, .pBufferBinds = &bb,
                            .signalSemaphoreCount = 1, .pSignalSemaphores = &sem };
    VkQueue sq = inst->vk.sparse_queue;
    if (sq == inst->vk.queue) pthread_mutex_lock(&inst->submit_mu);
    VkResult vr = vkQueueBindSparse(sq, 1, &bs, VK_NULL_HANDLE);
    if (sq == inst->vk.queue) pthread_mutex_unlock(&inst->submit_mu);
    if (vr != VK_SUCCESS) { *why = "vkQueueBindSparse failed"; goto out; }
    // the GPU copies the window into a host-visible buffer, after the bind
    VkBufferCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    if (vkCreateBuffer(dev, &ri, NULL, &rb) != VK_SUCCESS) { rb = VK_NULL_HANDLE; goto out; }
    VkMemoryRequirements rr;
    vkGetBufferMemoryRequirements(dev, rb, &rr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(inst->vk.phys, &mp);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int rt = -1;
    for (uint32_t i = 0; i < mp.memoryTypeCount && rt < 0; i++)
        if ((rr.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & hv) == hv) rt = (int)i;
    VkMemoryAllocateInfo ra = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rr.size, .memoryTypeIndex = (uint32_t)rt };
    if (rt < 0 || vkAllocateMemory(dev, &ra, NULL, &rbm) != VK_SUCCESS) { rbm = VK_NULL_HANDLE; goto out; }
    vkBindBufferMemory(dev, rb, rbm, 0);
    VkCommandPoolCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = inst->vk.qfam };
    if (vkCreateCommandPool(dev, &pi, NULL, &pool) != VK_SUCCESS) { pool = VK_NULL_HANDLE; goto out; }
    VkCommandBufferAllocateInfo ca = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer cb;
    if (vkAllocateCommandBuffers(dev, &ca, &cb) != VK_SUCCESS) goto out;
    VkCommandBufferBeginInfo cbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    vkBeginCommandBuffer(cb, &cbi);
    VkBufferCopy cp = { 0, 0, n };
    vkCmdCopyBuffer(cb, win, rb, 1, &cp);
    VkMemoryBarrier bar = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &bar, 0, NULL, 0, NULL);
    vkEndCommandBuffer(cb);
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (vkCreateFence(dev, &fi, NULL, &fence) != VK_SUCCESS) { fence = VK_NULL_HANDLE; goto out; }
    VkPipelineStageFlags st = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkTimelineSemaphoreSubmitInfo tw = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1,
                                         .pWaitSemaphoreValues = &one };
    VkSubmitInfo sub = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &tw, .waitSemaphoreCount = 1, .pWaitSemaphores = &sem,
                         .pWaitDstStageMask = &st, .commandBufferCount = 1, .pCommandBuffers = &cb };
    pthread_mutex_lock(&inst->submit_mu);
    vr = vkQueueSubmit(inst->vk.queue, 1, &sub, fence);
    pthread_mutex_unlock(&inst->submit_mu);
    if (vr != VK_SUCCESS || vkWaitForFences(dev, 1, &fence, VK_TRUE, 5ull * 1000 * 1000 * 1000) != VK_SUCCESS) {
        *why = "the check's copy didn't finish";
        goto out;
    }
    uint32_t *got = NULL;
    if (vkMapMemory(dev, rbm, 0, VK_WHOLE_SIZE, 0, (void **)&got) != VK_SUCCESS) goto out;
    uint64_t bad = 0;
    for (uint64_t i = 0; i < n / 4; i++) bad += got[i] != (uint32_t)i * 2654435761u + 1u;
    vkUnmapMemory(dev, rbm);
    ok = bad == 0;
    *why = ok ? NULL : "the GPU read other data than the imported pages through the window";
out:
    if (fence) vkDestroyFence(dev, fence, NULL);
    if (pool) vkDestroyCommandPool(dev, pool, NULL);
    if (rb) vkDestroyBuffer(dev, rb, NULL);
    if (rbm) vkFreeMemory(dev, rbm, NULL);
    if (sem) vkDeviceWaitIdle(dev), vkDestroySemaphore(dev, sem, NULL);   // (the bind may still run on a failed path)
    if (win) vkDestroyBuffer(dev, win, NULL);
    if (mem) vkFreeMemory(dev, mem, NULL);
    if (dfd >= 0) close(dfd);
    if (udev >= 0) close(udev);
    if (t == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT && host != MAP_FAILED) munmap(host, (size_t)n);
    if (raw != MAP_FAILED) munmap(raw, (size_t)(2 * n));
    if (mfd >= 0) close(mfd);
    return ok;
}

// the imports a sparse window may take on this device: dma-bufs (udmabuf) and host allocations (host import), where
// the window takes the type and import_seen finds the pages through it
static VkExternalMemoryHandleTypeFlags window_imports(GfxhostInstance *inst) {
    VkExternalMemoryHandleTypeFlags ext = 0;
    const VkExternalMemoryHandleTypeFlagBits t[2] = { VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
                                                      VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT };
    const int have[2] = { inst->vk.dmabuf, inst->vk.host_import };
    for (int i = 0; i < 2; i++) {
        if (!have[i]) continue;
        VkPhysicalDeviceExternalBufferInfo bi = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
                                                  .flags = WIN_FLAGS, .usage = WIN_USAGE, .handleType = t[i] };
        VkExternalBufferProperties ep = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES };
        vkGetPhysicalDeviceExternalBufferProperties(inst->vk.phys, &bi, &ep);
        if (!(ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)) continue;
        const char *why = NULL;
        if (import_seen(inst, t[i], &why)) ext |= t[i];
        else gfxhost__log(inst, GFXHOST_LOG_WARN, "sparse layout: %s chunks are shadowed in the windows (%s)",
                          i ? "host-import" : "udmabuf", why);
    }
    return ext;
}
// the windows of one region; NULL (and why) when the device can't make them
static GfxhostGmemSparse *windows_make(GfxhostInstance *inst, GfxhostGmem *g, uint32_t win_shift,
                                       VkExternalMemoryHandleTypeFlags ext, const char **why) {
    GfxhostGmemSparse *sp = gfxhost__calloc(NULL, 1, sizeof *sp);
    if (!sp) return *why = "out of host memory", NULL;
    uint64_t w = 1ull << win_shift;
    sp->win_shift = win_shift, sp->nwin = (uint32_t)((g->len + w - 1) / w), sp->mem_bits = ~0u, sp->ext = ext;
    if (sp->nwin > GFXHOST__SPARSE_WINDOWS) {
        gfxhost__free(sp);
        return *why = "the region needs more than 8 windows (the shaders' word index reaches 16 GiB)", NULL;
    }
    PFN_vkGetBufferDeviceAddress bda = (PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(inst->vk.dev, "vkGetBufferDeviceAddress");
    for (uint32_t k = 0; k < sp->nwin; k++) {
        uint64_t size = g->len - (uint64_t)k * w < w ? g->len - (uint64_t)k * w : w;
        VkExternalMemoryBufferCreateInfo eb = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = ext };
        VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = ext ? &eb : NULL, .flags = WIN_FLAGS,
                                  .size = size, .usage = WIN_USAGE, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
        uint32_t qf[2] = { inst->vk.qfam, inst->vk.sparse_qfam };
        if (qf[1] != qf[0]) bi.sharingMode = VK_SHARING_MODE_CONCURRENT, bi.queueFamilyIndexCount = 2, bi.pQueueFamilyIndices = qf;
        if (!bda || vkCreateBuffer(inst->vk.dev, &bi, NULL, &sp->win[k].buf) != VK_SUCCESS) {
            sp->win[k].buf = VK_NULL_HANDLE;
            windows_drop(inst, sp), gfxhost__free(sp);
            return *why = "vkCreateBuffer of a sparse window failed", NULL;
        }
        VkMemoryRequirements rq;
        vkGetBufferMemoryRequirements(inst->vk.dev, sp->win[k].buf, &rq);
        sp->mem_bits &= rq.memoryTypeBits;
        if (rq.alignment > sp->align) sp->align = rq.alignment;
        VkBufferDeviceAddressInfo ai = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = sp->win[k].buf };
        sp->win[k].addr = bda(inst->vk.dev, &ai), sp->win[k].size = size;
    }
    if (!sp->mem_bits || !sp->align || (sp->align & (sp->align - 1))) {
        windows_drop(inst, sp), gfxhost__free(sp);
        return *why = "the sparse windows take no memory type (or a block that isn't a power of two)", NULL;
    }
    return sp;
}

void gfxhost__gmem_layout_init(GfxhostInstance *inst) {
    inst->gm_layout = GFXHOST__GL_CHUNKS;
    uint32_t src = 0;
    const char *v = gfxhost__setting_lookup(inst, "GFXHOST_GUEST_LAYOUT", &src);
    if (v && strcmp(v, "chunks") && strcmp(v, "sparse"))
        gfxhost__log(inst, GFXHOST_LOG_WARN, "GFXHOST_GUEST_LAYOUT=%s is not sparse or chunks: chunks", v);
    if (!v || strcmp(v, "sparse") || !gfxhost__gmem_want_sparse(inst)) return;
    const char *why = NULL;
    if (!inst->vk.dev || !inst->vk.sparse) why = "the device lacks sparseBinding, sparseResidencyBuffer, "
                                                 "bufferDeviceAddress or a sparse-binding queue";
    // (r24) maintenance4's struct: Vulkan 1.3 and VK_KHR_maintenance4 both have it; r48: maintenance4 is optional,
    // without it the windows are at most 1 GiB (no maxBufferSize to read; the spec's minimum maxStorageBufferRange
    // is far lower, but every driver we know takes 1 GiB buffers)
    VkPhysicalDeviceMaintenance4Properties p13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_PROPERTIES,
                                                   .maxBufferSize = 1ull << 30 };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                       .pNext = inst->vk.maint4 ? &p13 : NULL };
    uint32_t win_shift = WIN_SHIFT_MAX;
    if (!why) {
        vkGetPhysicalDeviceProperties2(inst->vk.phys, &p2);
        while (win_shift > 20 && (1ull << win_shift) > p13.maxBufferSize) win_shift--;
#ifdef GFXHOST_TESTING
        if (gfxhost__gmem_test_win_shift && gfxhost__gmem_test_win_shift < win_shift) win_shift = gfxhost__gmem_test_win_shift;
#endif
    }
    VkExternalMemoryHandleTypeFlags ext = why ? 0 : window_imports(inst);
    GfxhostGmemSparse *sp[GFXHOST_MAX_REGIONS] = { 0 };
    GfxhostGmemChunk *ch[GFXHOST_MAX_REGIONS] = { 0 };
    uint64_t chunk[GFXHOST_MAX_REGIONS] = { 0 }, total = 0;
    for (uint32_t i = 0; i < inst->region_count && !why; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (!g->inited || !(g->r->flags & GFXHOST_MEM_GPU)) continue;
        if (!(sp[i] = windows_make(inst, g, win_shift, ext, &why))) break;
        total += g->len;
        chunk[i] = chunk_of(inst, sp[i]->align, win_shift);
        ch[i] = gfxhost__calloc(NULL, (size_t)((g->len + chunk[i] - 1) / chunk[i]), sizeof *ch[i]);
        if (!ch[i]) why = "out of host memory";
    }
    if (!why && total > p2.properties.limits.sparseAddressSpaceSize)
        why = "the GPU regions exceed sparseAddressSpaceSize";
    GfxhostGmemSparseQ *q = &inst->gm_sq;
    if (!why) {
        VkSemaphoreTypeCreateInfo ti = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
        VkSemaphoreCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti };
        if (vkCreateSemaphore(inst->vk.dev, &si, NULL, &q->sem) != VK_SUCCESS) q->sem = VK_NULL_HANDLE, why = "no timeline semaphore";
    }
    if (why) {
        for (uint32_t i = 0; i < GFXHOST_MAX_REGIONS; i++) windows_drop(inst, sp[i]), gfxhost__free(sp[i]), gfxhost__free(ch[i]);
        gfxhost__log(inst, GFXHOST_LOG_WARN, "GFXHOST_GUEST_LAYOUT=sparse%s, but %s: the chunk table",
                     src == GFXHOST_SETTING_FROM_POLICY ? " (device policy)" : "", why);
        return;
    }
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (!sp[i]) continue;
        gfxhost__free(g->chunks);   // (the table's: nothing registered or mapped yet)
        g->sp = sp[i], g->chunks = ch[i], g->chunk = chunk[i], g->layout = &gfxhost__gmem_sparse_layout;
        g->nchunks = (uint32_t)((g->len + g->chunk - 1) / g->chunk);
        gfxhost__log(inst, GFXHOST_LOG_INFO, "guest region %u: sparse layout, %u window%s of %llu MB, %llu MB chunks "
                     "(sparse block %llu KB)%s%s", g->r->id, sp[i]->nwin, sp[i]->nwin == 1 ? "" : "s",
                     (unsigned long long)((1ull << win_shift) >> 20), (unsigned long long)(g->chunk >> 20),
                     (unsigned long long)(sp[i]->align >> 10),
                     ext & VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT ? ", takes dma-bufs" : "",
                     ext & VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT ? ", takes host allocations" : "");
    }
    pthread_mutex_init(&q->mu, NULL);
    q->q = inst->vk.sparse_queue, q->shared = q->q == inst->vk.queue, q->on = 1;
    inst->gm_layout = GFXHOST__GL_SPARSE;
    gfxhost__log(inst, GFXHOST_LOG_INFO, "guest memory: the sparse layout (GFXHOST_GUEST_LAYOUT), binds on %s, unbound "
                 "ranges read %s", q->shared ? "the main queue" : "a separate queue family",
                 inst->vk.sparse_strict ? "0" : "undefined data");
}

// ---- reads and teardown
int gfxhost__gmem_sparse_bases(GfxhostInstance *inst, uint32_t id, uint32_t *out) {
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (inst->regions[i].id != id || !g->sp) continue;
        memset(out, 0, 4 * GFXHOST__SPARSE_WINDOWS * sizeof *out);
        for (uint32_t k = 0; k < g->sp->nwin; k++)
            out[4 * k] = (uint32_t)g->sp->win[k].addr, out[4 * k + 1] = (uint32_t)(g->sp->win[k].addr >> 32);
        out[2] = g->sp->win_shift - 2;
        return (int)g->sp->nwin;
    }
    return -1;
}

int gfxhost__gmem_layout_stats(GfxhostInstance *inst, uint32_t id, GfxhostGmemLayoutStats *out) {
    memset(out, 0, sizeof *out);
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (inst->regions[i].id != id || !g->inited) continue;
        pthread_mutex_lock(&g->mu);
        out->layout = g->sp ? GFXHOST__GL_SPARSE : GFXHOST__GL_CHUNKS, out->chunk_bytes = g->chunk;
        if (g->sp) {
            out->binds = g->sp->binds, out->unbinds = g->sp->unbinds, out->unbound_refs = g->sp->unbound_refs;
            out->bound_bytes = g->sp->bound_bytes, out->bound_peak = g->sp->bound_peak;
        }
        pthread_mutex_unlock(&g->mu);
        if (inst->gm_sq.on) {
            pthread_mutex_lock(&inst->gm_sq.mu);
            out->batches = inst->gm_sq.batches, out->waits = inst->gm_sq.waits;
            pthread_mutex_unlock(&inst->gm_sq.mu);
        }
        return 0;
    }
    return -1;
}

void gfxhost__gmem_sparse_fini(GfxhostInstance *inst) {
    GfxhostGmemSparseQ *q = &inst->gm_sq;
    if (!q->on) return;
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (!g->sp) continue;
        gfxhost__log(inst, GFXHOST_LOG_INFO, "guest region %u (sparse, %llu MB chunks): %llu binds, %llu unbinds, %llu MB "
                     "bound at most, %llu MB at the end, %llu unbound references; %llu batches, %llu submits waited",
                     g->r->id, (unsigned long long)(g->chunk >> 20), (unsigned long long)g->sp->binds,
                     (unsigned long long)g->sp->unbinds, (unsigned long long)(g->sp->bound_peak >> 20),
                     (unsigned long long)(g->sp->bound_bytes >> 20), (unsigned long long)g->sp->unbound_refs,
                     (unsigned long long)q->batches, (unsigned long long)q->waits);
        windows_drop(inst, g->sp);   // (the device is idle: vk_down waited)
        memset(g->sp->win, 0, sizeof g->sp->win), g->sp->nwin = 0;
    }
    for (uint32_t i = 0; i < q->nfree; i++) vkFreeMemory(inst->vk.dev, q->frees[i].mem, NULL);
    q->nfree = 0, q->nops = 0;
    if (q->sem) vkDestroySemaphore(inst->vk.dev, q->sem, NULL);
    q->sem = VK_NULL_HANDLE;
}
