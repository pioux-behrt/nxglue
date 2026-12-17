// gfx-host: the GPU side of library-owned guest memory ("Backings", "Cache maintenance";
// D44, D45). One VkDeviceMemory and one VkBuffer per backed chunk of the chunk table (GfxhostChunkLayout, gmem.h):
//   udmabuf  the memfd's pages as a dma-buf (UDMABUF_CREATE over the chunk), imported (VK_EXT_external_memory_dma_buf)
//   import   the anonymous pages imported as a host pointer (VK_EXT_external_memory_host); the chunk is committed whole
//   placed   Vulkan memory mapped at the chunk's guest address (VK_EXT_map_memory_placed), the pages copied in once
//   shadow   a host-visible buffer; dirty pages copied in at for_gpu, GPU writes copied back at from_gpu
// A chunk whose zero-copy path fails falls back to shadow. The calls for the core (M1b) are at the end.
// In the sparse layout (D50, gmem_sparse.c) the same four kinds make memory only, which the layout binds into the
// region's sparse window; the CPU side (copies, cache maintenance, placed maps) is the same.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __linux__
#  include <linux/udmabuf.h>
#endif

#include "api.h"

static const VkBufferUsageFlags USAGE = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

int gfxhost__gmem_pinned(const GfxhostGmem *g, uint64_t page) {
    const GfxhostGmemChunk *k = &g->chunks[(page << g->hshift) / g->chunk];
    return k->backed && k->gpu && k->gpu->kind != GFXHOST__GK_SHADOW;
}

void gfxhost__gmem_cpu_cache(void *p, uint64_t n, int invalidate) {
#if defined(__aarch64__)
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t line = (uintptr_t)4u << ((ctr >> 16) & 15u), a = (uintptr_t)p & ~(line - 1), e = (uintptr_t)p + n;
    if (invalidate)
        for (; a < e; a += line) __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    else
        for (; a < e; a += line) __asm__ volatile("dc cvac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)p, (void)n, (void)invalidate;   // (x86: device DMA snoops the CPU caches)
#endif
}
// (D45) a zero-copy chunk whose CPU mapping isn't a Vulkan mapping (udmabuf, import) is cleaned and invalidated with
// CPU cache operations except where DMA is coherent by architecture (x86); the udmabuf_coherency probe (§3.2 draft)
// may narrow this later. Vulkan mappings (placed, shadow) follow the memory type's HOST_COHERENT bit.
static uint32_t maint_of(uint32_t kind, VkMemoryPropertyFlags f) {
    if (kind == GFXHOST__GK_UDMABUF || kind == GFXHOST__GK_IMPORT) {
#if defined(__x86_64__) || defined(__i386__)
        return GFXHOST__CM_NONE;
#else
        return GFXHOST__CM_CPU;
#endif
    }
    return (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ? GFXHOST__CM_NONE : GFXHOST__CM_VK;
}

// the memory type among bits with need: cached, coherent and device-local preferred; AMD's uncached types avoided
static int pick_type(GfxhostInstance *inst, uint32_t bits, VkMemoryPropertyFlags need, VkMemoryPropertyFlags *flags) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(inst->vk.phys, &mp);
    int best = -1, bs = -1000;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if (!(bits & (1u << i)) || (f & need) != need) continue;
        int s = (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? 4 : 0) + (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? 2 : 0) +
                (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? 1 : 0) -
                (f & (VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD) ? 8 : 0);
        if (s > bs) bs = s, best = (int)i;
    }
    if (best >= 0) *flags = mp.memoryTypes[best].propertyFlags;
    return best;
}

// a buffer of size bytes over new or imported memory (imp: the import struct, ht its handle type; 0: none)
static int make(GfxhostInstance *inst, GfxhostGmemGpu *o, uint64_t size, VkExternalMemoryHandleTypeFlagBits ht,
                void *imp, uint32_t bits, VkMemoryPropertyFlags need, int dedicated, VkMemoryPropertyFlags *flags) {
    VkDevice dev = inst->vk.dev;
    if (o->sparse_bits) {   // (D50) memory only, of a type the window takes, addressable (the window has device addresses)
        int t = pick_type(inst, bits & o->sparse_bits, need, flags);
        VkMemoryAllocateFlagsInfo fl = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = imp,
                                         .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
        VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &fl,
                                    .allocationSize = imp ? size : o->bind, .memoryTypeIndex = (uint32_t)t };
        o->buf = VK_NULL_HANDLE;
        if (t < 0 || vkAllocateMemory(dev, &ai, NULL, &o->mem) != VK_SUCCESS) return o->mem = VK_NULL_HANDLE, -1;
        o->size = size;
        return 0;
    }
    VkExternalMemoryBufferCreateInfo eb = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = ht };
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = ht ? &eb : NULL, .size = size,
                              .usage = USAGE, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    if (vkCreateBuffer(dev, &bi, NULL, &o->buf) != VK_SUCCESS) return o->buf = VK_NULL_HANDLE, -1;
    VkMemoryRequirements rq;
    vkGetBufferMemoryRequirements(dev, o->buf, &rq);
    int t = pick_type(inst, bits & rq.memoryTypeBits, need, flags);
    VkMemoryDedicatedAllocateInfo dd = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = imp, .buffer = o->buf };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = dedicated ? (void *)&dd : imp,
                                .allocationSize = imp ? size : rq.size, .memoryTypeIndex = (uint32_t)t };
    if (t < 0 || rq.size > size + (imp ? 0 : rq.size) || vkAllocateMemory(dev, &ai, NULL, &o->mem) != VK_SUCCESS) {
        vkDestroyBuffer(dev, o->buf, NULL);
        o->buf = VK_NULL_HANDLE, o->mem = VK_NULL_HANDLE;
        return -1;
    }
    if (vkBindBufferMemory(dev, o->buf, o->mem, 0) != VK_SUCCESS) {
        vkDestroyBuffer(dev, o->buf, NULL), vkFreeMemory(dev, o->mem, NULL);
        o->buf = VK_NULL_HANDLE, o->mem = VK_NULL_HANDLE;
        return -1;
    }
    o->size = size;
    return 0;
}
static void drop(GfxhostInstance *inst, GfxhostGmemGpu *o) {
    if (o->buf) vkDestroyBuffer(inst->vk.dev, o->buf, NULL);
    if (o->mem) vkFreeMemory(inst->vk.dev, o->mem, NULL);
    o->buf = VK_NULL_HANDLE, o->mem = VK_NULL_HANDLE;
}

static int back_udmabuf(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, GfxhostGmemGpu *o, const char **why) {
#ifdef __linux__
    struct udmabuf_create uc = { .memfd = (uint32_t)g->fd, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = (uint64_t)c * g->chunk, .size = o->size };
    int dfd = ioctl(g->udmabuf_dev, UDMABUF_CREATE, &uc);
    if (dfd < 0) return *why = "UDMABUF_CREATE failed (the module's size_limit_mb?)", -1;
    PFN_vkGetMemoryFdPropertiesKHR fdp = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(inst->vk.dev, "vkGetMemoryFdPropertiesKHR");
    VkMemoryFdPropertiesKHR fp = { .sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
    if (!fdp || fdp(inst->vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dfd, &fp) != VK_SUCCESS || !fp.memoryTypeBits)
        return close(dfd), *why = "vkGetMemoryFdPropertiesKHR refused the dma-buf", -1;
    VkImportMemoryFdInfoKHR imp = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
                                    .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = dfd };
    VkMemoryPropertyFlags f = 0;
    if (make(inst, o, o->size, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, &imp, fp.memoryTypeBits, 0, 1, &f) != 0)
        return close(dfd), *why = "the dma-buf import failed", -1;   // (the fd is the driver's only on success)
    o->maint = maint_of(GFXHOST__GK_UDMABUF, f);
    if (o->maint == GFXHOST__CM_CPU) {   // (D45) lines the kernel left dirty (zeroing the pages) cleaned once, through a
        void *t = mmap(NULL, (size_t)o->size, PROT_READ, MAP_SHARED, g->fd, (off_t)uc.offset);   // view of the file
        if (t != MAP_FAILED) gfxhost__gmem_cpu_cache(t, o->size, 0), munmap(t, (size_t)o->size);   // (uncommitted
    }                                                                                              //  pages included)
    return 0;
#else
    (void)inst, (void)g, (void)c, (void)o;
    return *why = "no udmabuf on this OS", -1;
#endif
}

// the chunk committed whole ("Commit rounding": the import needs every page accessible), owned, imported
static int back_import(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, GfxhostGmemGpu *o, const char **why) {
    uint64_t p0 = ((uint64_t)c * g->chunk) >> g->hshift, p1 = p0 + (o->size >> g->hshift);
    uint8_t *base = g->base + (p0 << g->hshift);
    uint8_t *saved = malloc((size_t)(p1 - p0));
    if (!saved) return *why = "out of host memory", -1;
    uint64_t rounded = 0;
    for (uint64_t s = p0; s < p1;) {   // uncommitted runs: fresh zero pages, committed read/write
        if (atomic_load(&g->pg[s]) & GFXHOST__PG_COMMIT) { s++; continue; }
        uint64_t q = s + 1;
        while (q < p1 && !(atomic_load(&g->pg[q]) & GFXHOST__PG_COMMIT)) q++;
        void *a = g->base + (s << g->hshift);
        if (mmap(a, (size_t)((q - s) << g->hshift), PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED)
            return free(saved), *why = "out of memory rounding the commit", -1;
        gfxhost__gmem_retrack(inst, g, a, (q - s) << g->hshift);
        for (uint64_t p = s; p < q; p++) atomic_store(&g->pg[p], (uint8_t)(GFXHOST__PG_COMMIT | GFXHOST__PG_R | GFXHOST__PG_W));
        g->touched = 1, rounded += q - s, s = q;
    }
    if (rounded)
        gfxhost__log(inst, GFXHOST_LOG_DEBUG, "guest region %u chunk %u: %llu pages committed to the chunk for host import",
                     g->r->id, c, (unsigned long long)rounded);
    gfxhost__gmem_own(g, p0, p1, saved);
    PFN_vkGetMemoryHostPointerPropertiesEXT hpp =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(inst->vk.dev, "vkGetMemoryHostPointerPropertiesEXT");
    VkMemoryHostPointerPropertiesEXT hp = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
    int r = -1;
    VkMemoryPropertyFlags f = 0;
    if (!hpp || hpp(inst->vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, base, &hp) != VK_SUCCESS || !hp.memoryTypeBits) {
        *why = "vkGetMemoryHostPointerPropertiesEXT refused the range";
    } else {
        VkImportMemoryHostPointerInfoEXT imp = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                                 .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                 .pHostPointer = base };
        r = make(inst, o, o->size, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, &imp, hp.memoryTypeBits, 0, 0, &f);
        if (r) *why = "the host-pointer import failed";
        else if (maint_of(GFXHOST__GK_IMPORT, f) == GFXHOST__CM_CPU) gfxhost__gmem_cpu_cache(base, o->size, 0);   // (D45, as
    }                                                                                                              //  udmabuf)
    gfxhost__gmem_release(inst, g, p0, p1, saved, 1);
    free(saved);
    if (!r) o->maint = maint_of(GFXHOST__GK_IMPORT, f);
    return r;
}

static PFN_vkMapMemory2KHR map2(GfxhostInstance *inst) {
    PFN_vkMapMemory2KHR f = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(inst->vk.dev, "vkMapMemory2KHR");
    return f ? f : (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(inst->vk.dev, "vkMapMemory2");
}
static PFN_vkUnmapMemory2KHR unmap2(GfxhostInstance *inst) {
    PFN_vkUnmapMemory2KHR f = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(inst->vk.dev, "vkUnmapMemory2KHR");
    return f ? f : (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(inst->vk.dev, "vkUnmapMemory2");
}
// the placed map gone: [a, a + n) stays reserved (memoryUnmapReserve) or is reserved again at once
static void placed_unmap(GfxhostInstance *inst, GfxhostGmemGpu *o) {
    PFN_vkUnmapMemory2KHR um = unmap2(inst);
    VkMemoryUnmapInfoKHR ui = { .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, .memory = o->mem,
                                .flags = inst->vk.unmap_reserve ? VK_MEMORY_UNMAP_RESERVE_BIT_EXT : 0 };
    if (um) um(inst->vk.dev, &ui);
    else vkUnmapMemory(inst->vk.dev, o->mem);
    if (!inst->vk.unmap_reserve) mmap(o->map, (size_t)o->size, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
}

// (D46) Does a placed map keep its pages when a protection change splits it? Kernels whose GEM fault handler counts
// from the VMA's vm_start (drm_gem_shmem: panthor, panfrost) map the split part's pages from the object's start
// once its PTEs go (a 2 MB mapping split loses them at once); msm the same after eviction. Checked once per device the
// way back_placed works: 2 MB at a 2 MB-aligned address, contents written through an ordinary map, placed, faulted
// in, the first page protected and opened again, the second page read. Not a startup probe: only a region that asks
// for placed (GFXHOST_GUEST_MEMORY=placed) runs it. 1 keeps pages, 0 loses them or can't place.
static VkDevice g_split_dev;
static int g_split_ok;
int gfxhost__gmem_placed_split_ok(GfxhostInstance *inst) {
    if (g_split_dev == inst->vk.dev) return g_split_ok;
    const uint64_t sz = 2ull << 20, pg = (uint64_t)sysconf(_SC_PAGESIZE);
    PFN_vkMapMemory2KHR mm = map2(inst);
    GfxhostGmemGpu o = { 0 };
    VkMemoryPropertyFlags f = 0;
    int ok = 0;
    uint8_t *res = mmap(NULL, (size_t)(2 * sz), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mm && res != MAP_FAILED && make(inst, &o, sz, 0, NULL, ~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0, &f) == 0) {
        uint8_t *at = (uint8_t *)(((uintptr_t)res + sz - 1) & ~(uintptr_t)(sz - 1)), *tmp = NULL;
        if (vkMapMemory(inst->vk.dev, o.mem, 0, VK_WHOLE_SIZE, 0, (void **)&tmp) == VK_SUCCESS) {
            for (uint64_t p = 0; p < sz; p += pg) tmp[p] = (uint8_t)(0x40 + p / pg);
            VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = o.mem, .size = VK_WHOLE_SIZE };
            if (!(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) vkFlushMappedMemoryRanges(inst->vk.dev, 1, &mr);
            vkUnmapMemory(inst->vk.dev, o.mem);
            VkMemoryMapPlacedInfoEXT pl = { .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = at };
            VkMemoryMapInfoKHR mi = { .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pl, .flags = VK_MEMORY_MAP_PLACED_BIT_EXT,
                                      .memory = o.mem, .size = VK_WHOLE_SIZE };
            void *got = NULL;
            if (mm(inst->vk.dev, &mi, &got) == VK_SUCCESS) {
                if (got == at) {
                    volatile uint8_t *v = at;
                    for (uint64_t p = 0; p < sz; p += pg) (void)v[p];   // (as back_placed: faulted in first)
                    mprotect(at, (size_t)pg, PROT_NONE), mprotect(at, (size_t)pg, PROT_READ | PROT_WRITE);
                    ok = v[0] == 0x40 && v[pg] == 0x41 && v[sz - pg] == (uint8_t)(0x40 + (sz - pg) / pg);
                }
                o.map = got;
                placed_unmap(inst, &o);
            }
        }
        drop(inst, &o);
    }
    if (res != MAP_FAILED) munmap(res, (size_t)(2 * sz));
    g_split_dev = inst->vk.dev, g_split_ok = ok;
    gfxhost__log(inst, ok ? GFXHOST_LOG_DEBUG : GFXHOST_LOG_WARN, "placed maps %s when a protection change splits them%s",
                 ok ? "keep their pages" : "lose pages", ok ? "" : ": placed chunks are shadowed (D46)");
    return ok;
}

// Vulkan memory, the chunk's pages copied in (the CPU wrote them first), then mapped over them at the guest address
static int back_placed(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, GfxhostGmemGpu *o, const char **why) {
    uint64_t p0 = ((uint64_t)c * g->chunk) >> g->hshift, p1 = p0 + (o->size >> g->hshift);
    uint8_t *base = g->base + (p0 << g->hshift);
    PFN_vkMapMemory2KHR mm = map2(inst);
    if (!mm) return *why = "no vkMapMemory2", -1;
    if (!gfxhost__gmem_placed_split_ok(inst)) return *why = "placed maps lose pages when split (D46)", -1;
    VkMemoryPropertyFlags f = 0;
    if (make(inst, o, o->size, 0, NULL, ~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0, &f) != 0)
        return *why = "no host-visible memory for the chunk", -1;
    uint8_t *saved = malloc((size_t)(p1 - p0)), *tmp = NULL;
    if (!saved || vkMapMemory(inst->vk.dev, o->mem, 0, VK_WHOLE_SIZE, 0, (void **)&tmp) != VK_SUCCESS) {
        free(saved), drop(inst, o);
        return *why = "out of memory", -1;
    }
    gfxhost__gmem_untrack(inst, g, "a placed map is the driver's mapping");
    gfxhost__gmem_own(g, p0, p1, saved);
    for (uint64_t p = p0; p < p1; p++) {
        uint64_t at = (p - p0) << g->hshift;
        if (saved[p - p0] & GFXHOST__PG_COMMIT) memcpy(tmp + at, base + at, (size_t)g->hpage);
        else memset(tmp + at, 0, (size_t)g->hpage);
    }
    if (!(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
        VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = o->mem, .size = VK_WHOLE_SIZE };
        vkFlushMappedMemoryRanges(inst->vk.dev, 1, &mr);
    }
    vkUnmapMemory(inst->vk.dev, o->mem);
    VkMemoryMapPlacedInfoEXT pl = { .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = base };
    VkMemoryMapInfoKHR mi = { .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pl, .flags = VK_MEMORY_MAP_PLACED_BIT_EXT,
                              .memory = o->mem, .offset = 0, .size = VK_WHOLE_SIZE };
    void *at = NULL;
    VkResult vr = mm(inst->vk.dev, &mi, &at);
    int r = vr == VK_SUCCESS && at == base ? 0 : -1;
    if (r) {   // (a failed placed map leaves the old pages where they were)
        if (vr == VK_SUCCESS) placed_unmap(inst, &(GfxhostGmemGpu){ .mem = o->mem, .map = base, .size = o->size });
        *why = "vkMapMemory2 with VK_MEMORY_MAP_PLACED_BIT_EXT failed";
    } else {   // (D46) every page faulted in before a protection change splits the mapping: a GEM fault handler
        g->touched = 1, o->map = base;   //  that counts from the split part's vm_start would map the wrong page
        for (uint64_t p = p0; p < p1; p++) (void)*(volatile uint8_t *)(base + ((p - p0) << g->hshift));
    }
    gfxhost__gmem_release(inst, g, p0, p1, saved, 1);
    free(saved);
    if (r) drop(inst, o);
    else o->maint = maint_of(GFXHOST__GK_PLACED, f);
    return r;
}

// a host-visible copy of the chunk's committed pages
static int back_shadow(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, GfxhostGmemGpu *o) {
    VkMemoryPropertyFlags f = 0;
    if (make(inst, o, o->size, 0, NULL, ~0u, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0, &f) != 0) return -1;
    if (vkMapMemory(inst->vk.dev, o->mem, 0, VK_WHOLE_SIZE, 0, (void **)&o->map) != VK_SUCCESS) return drop(inst, o), -1;
    uint64_t p0 = ((uint64_t)c * g->chunk) >> g->hshift, p1 = p0 + (o->size >> g->hshift);
    for (uint64_t p = p0; p < p1; p++) {
        uint8_t b = atomic_load(&g->pg[p]);
        uint64_t at = (p - p0) << g->hshift;
        if ((b & GFXHOST__PG_COMMIT) && (b & GFXHOST__PG_R)) memcpy(o->map + at, g->base + (p << g->hshift), (size_t)g->hpage);
        else memset(o->map + at, 0, (size_t)g->hpage);
    }
    o->maint = maint_of(GFXHOST__GK_SHADOW, f);
    if (o->maint == GFXHOST__CM_VK) {
        VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = o->mem, .size = VK_WHOLE_SIZE };
        vkFlushMappedMemoryRanges(inst->vk.dev, 1, &mr);
    }
    return 0;
}

// (D50) what keeps a zero-copy kind out of a sparse window: a bind is whole sparse blocks (only the shadow's own memory
// can be rounded up past the region's end), and imported memory binds only where the window was made for its type
static const char *sparse_refuses(const GfxhostGmem *g, const GfxhostGmemGpu *o) {
    if (o->bind != o->size) return "the region's last chunk isn't a whole sparse block";
    if (o->kind == GFXHOST__GK_UDMABUF && !(g->sp->ext & VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT))
        return "the sparse window can't take a dma-buf";
    if (o->kind == GFXHOST__GK_IMPORT && !(g->sp->ext & VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT))
        return "the sparse window can't take a host allocation";
    return NULL;
}

int gfxhost__gmem_gpu_back(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c) {
    if (!inst->vk.dev || !g->gkind) return -1;
    GfxhostGmemGpu *o = gfxhost__calloc(NULL, 1, sizeof *o);
    if (!o) return -1;
    uint64_t off = (uint64_t)c * g->chunk;
    o->size = g->len - off < g->chunk ? g->len - off : g->chunk;
    o->kind = g->gkind;
    if (g->sp) o->sparse_bits = g->sp->mem_bits, o->bind = (o->size + g->sp->align - 1) & ~(g->sp->align - 1);
    const char *why = g->sp && o->kind != GFXHOST__GK_SHADOW ? sparse_refuses(g, o) : NULL;
    int r = why                            ? -1
          : o->kind == GFXHOST__GK_UDMABUF ? back_udmabuf(inst, g, c, o, &why)
          : o->kind == GFXHOST__GK_IMPORT  ? back_import(inst, g, c, o, &why)
          : o->kind == GFXHOST__GK_PLACED  ? back_placed(inst, g, c, o, &why)
                                           : back_shadow(inst, g, c, o);
    if (r && o->kind != GFXHOST__GK_SHADOW) {
        if (!g->fallbacks++)
            gfxhost__log(inst, GFXHOST_LOG_WARN, "guest region %u chunk %u: %s: shadowed (logged once per region)", g->r->id, c, why);
        o->kind = GFXHOST__GK_SHADOW;
        r = back_shadow(inst, g, c, o);
    }
    if (r) return gfxhost__free(o), -1;
    g->chunks[c].gpu = o;
    return 0;
}

void gfxhost__gmem_gpu_unback(GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, int teardown) {
    GfxhostGmemGpu *o = g->chunks[c].gpu;
    if (!o) return;
    if (o->kind == GFXHOST__GK_PLACED && !teardown) {   // the contents go back to anonymous pages at the same address
        uint64_t p0 = ((uint64_t)c * g->chunk) >> g->hshift, p1 = p0 + (o->size >> g->hshift);
        uint8_t *saved = malloc((size_t)(p1 - p0));
        uint8_t *tmp = mmap(NULL, (size_t)o->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (saved && tmp != MAP_FAILED) {
            gfxhost__gmem_own(g, p0, p1, saved);
            for (uint64_t p = p0; p < p1; p++)
                if (saved[p - p0] & GFXHOST__PG_COMMIT)
                    memcpy(tmp + ((p - p0) << g->hshift), o->map + ((p - p0) << g->hshift), (size_t)g->hpage);
            placed_unmap(inst, o);
            mremap(tmp, (size_t)o->size, (size_t)o->size, MREMAP_MAYMOVE | MREMAP_FIXED, o->map);
            gfxhost__gmem_release(inst, g, p0, p1, saved, 1);
        } else {   // (no memory for the copy: the contents are lost; the pages read 0 and stay accessible as committed)
            if (tmp != MAP_FAILED) munmap(tmp, (size_t)o->size);
            placed_unmap(inst, o);
            gfxhost__log(inst, GFXHOST_LOG_ERROR, "guest region %u chunk %u: no memory to keep the placed chunk's contents",
                         g->r->id, c);
        }
        free(saved);
    } else if (o->kind == GFXHOST__GK_PLACED) {
        placed_unmap(inst, o);
    }
    if (o->sparse_bits && !teardown && o->mem) {   // (D50) still bound: the queue unbinds it, then frees the memory
        gfxhost__gmem_sparse_unbind(inst, g, c, o->mem);
        o->mem = VK_NULL_HANDLE;
    }
    drop(inst, o);
    gfxhost__free(o);
    g->chunks[c].gpu = NULL;
}

void gfxhost__gmem_gpu_fini(GfxhostInstance *inst) {
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (!g->inited) continue;
        pthread_mutex_lock(&g->mu);
        for (uint32_t c = 0; c < g->nchunks; c++)
            if (g->chunks[c].gpu) gfxhost__gmem_gpu_unback(inst, g, c, 1), g->chunks[c].backed = 0;
        pthread_mutex_unlock(&g->mu);
    }
    gfxhost__gmem_sparse_fini(inst);   // (D50: the windows, the semaphore, memory waiting for its unbind)
}

// ---- for the core (M1b) and the hw tests
static GfxhostGmem *by_id(GfxhostInstance *inst, uint32_t id) {
    for (uint32_t i = 0; i < inst->region_count; i++)
        if (inst->regions[i].id == id && inst->gmem[i].inited) return &inst->gmem[i];
    return NULL;
}
// (D45) a flush or invalidate of [moff, moff + n) of the chunk's memory. Never VK_WHOLE_SIZE on a placed chunk: the
// driver walks the range with cache operations by address, which fault on its PROT_NONE pages (uncommitted, guest
// protected; PanVK). Page-aligned ranges are nonCoherentAtomSize multiples.
static void vk_run(GfxhostInstance *inst, GfxhostGmemGpu *o, uint64_t moff, uint64_t n, int invalidate) {
    VkMappedMemoryRange mr = { .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = o->mem, .offset = moff, .size = n };
    if (invalidate) vkInvalidateMappedMemoryRanges(inst->vk.dev, 1, &mr);
    else vkFlushMappedMemoryRanges(inst->vk.dev, 1, &mr);
}
// a page the CPU may touch through a placed map: committed and readable (a shadow chunk's own map always is)
static int vk_ok(const GfxhostGmem *g, const GfxhostGmemGpu *o, uint64_t p) {
    uint8_t b = atomic_load(&g->pg[p]);
    return o->kind == GFXHOST__GK_SHADOW || ((b & GFXHOST__PG_COMMIT) && (b & GFXHOST__PG_R));
}
// the pending run of pages for one vk_run: chunk c, memory offsets [s, e)
typedef struct VkRun { GfxhostGmemGpu *o; uint64_t s, e; } VkRun;
static void run_add(GfxhostInstance *inst, VkRun *r, GfxhostGmemGpu *o, uint64_t moff, uint64_t n, int invalidate) {
    if (r->o == o && r->e == moff) { r->e += n; return; }
    if (r->o) vk_run(inst, r->o, r->s, r->e - r->s, invalidate);
    r->o = o, r->s = moff, r->e = moff + n;
}
static void run_end(GfxhostInstance *inst, VkRun *r, int invalidate) {
    if (r->o) vk_run(inst, r->o, r->s, r->e - r->s, invalidate);
    r->o = NULL;
}

void gfxhost__gmem_gpu_wrote(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t n) {
    uint32_t c = (uint32_t)(off / g->chunk);
    GfxhostGmemGpu *o = g->chunks[c].backed ? g->chunks[c].gpu : NULL;
    if (!o) return;
    if (o->kind == GFXHOST__GK_SHADOW) memset(o->map + (off - (uint64_t)c * g->chunk), 0, (size_t)n);
    else if (o->maint == GFXHOST__CM_CPU) gfxhost__gmem_cpu_cache(g->base + off, n, 0);
    if (o->maint == GFXHOST__CM_VK) vk_run(inst, o, off - (uint64_t)c * g->chunk, n, 0);
}

// Before GPU use, at NVN's sync points: the pages written since the last call (as gfxhost__gmem_take reports them,
// into bits when given) reach the GPU: copied into shadow chunks, cleaned out of the CPU caches where the chunk needs
// it (D45). Returns the pages reported, -1 for an unknown or untracked region.
int64_t gfxhost__gmem_for_gpu(GfxhostInstance *inst, uint32_t id, uint64_t *bits, uint64_t nbits) {
    GfxhostGmem *g = by_id(inst, id);
    if (!g || !g->tracked) return -1;
    int64_t n = gfxhost__gmem_take(inst, id, g->scratch, g->npg);
    if (n <= 0) {
        if (bits) memset(bits, 0, (size_t)((nbits + 63) / 64) * 8);
        return n;
    }
    pthread_mutex_lock(&g->mu);
    if (g->sp) gfxhost__gmem_sparse_back_touched(inst, g);   // (D50: pool chunks the CPU touched get bound now)
    VkRun run = { 0 };
    for (uint64_t w = 0; w < (g->npg + 63) / 64; w++)
        for (uint64_t m = g->scratch[w]; m; m &= m - 1) {
            uint64_t p = w * 64 + (uint64_t)__builtin_ctzll(m), off = p << g->hshift;
            uint32_t c = (uint32_t)(off / g->chunk);
            GfxhostGmemGpu *o = g->chunks[c].backed ? g->chunks[c].gpu : NULL;
            if (!o) continue;
            if (o->kind == GFXHOST__GK_SHADOW) memcpy(o->map + (off - (uint64_t)c * g->chunk), g->base + off, (size_t)g->hpage);
            else if (o->maint == GFXHOST__CM_CPU) gfxhost__gmem_cpu_cache(g->base + off, g->hpage, 0);
            if (o->maint == GFXHOST__CM_VK && vk_ok(g, o, p)) run_add(inst, &run, o, off - (uint64_t)c * g->chunk, g->hpage, 0);
        }   // (flushed after the copies: one call per run of written pages)
    run_end(inst, &run, 0);
    pthread_mutex_unlock(&g->mu);
    if (bits) {
        memset(bits, 0, (size_t)((nbits + 63) / 64) * 8);
        for (uint64_t w = 0; w < (nbits + 63) / 64 && w < (g->npg + 63) / 64; w++) bits[w] = g->scratch[w];
        if (nbits % 64 && (nbits + 63) / 64 <= (g->npg + 63) / 64) bits[(nbits - 1) / 64] &= (1ull << (nbits % 64)) - 1;
    }
    return n;
}

// After the GPU wrote [guest, guest + len) and its fence signalled, before the CPU reads it: shadow chunks copy the
// range back into the guest's pages (not counted as written), zero-copy chunks invalidate it in the CPU caches (D45).
// 0, or -1 when the range isn't in one region.
int gfxhost__gmem_from_gpu(GfxhostInstance *inst, uint64_t guest, uint64_t len) {
    GfxhostGmem *g = NULL;
    uint64_t off = 0;
    for (uint32_t i = 0; i < inst->region_count && !g; i++) {
        const GfxhostGuestRegion *r = &inst->regions[i];
        if (inst->gmem[i].inited && len && guest >= r->guest_base && guest - r->guest_base <= r->reserved_len - len)
            g = &inst->gmem[i], off = guest - r->guest_base;
    }
    if (!g) return -1;
    pthread_mutex_lock(&g->mu);
    uint64_t p0 = off >> g->hshift, p1 = (off + len + g->hpage - 1) >> g->hshift;
    for (uint64_t s = p0; s < p1;) {
        uint32_t c = (uint32_t)((s << g->hshift) / g->chunk);
        uint64_t q = (((uint64_t)c + 1) * g->chunk) >> g->hshift;
        if (q > p1) q = p1;
        GfxhostGmemGpu *o = g->chunks[c].backed ? g->chunks[c].gpu : NULL;
        if (o && o->maint == GFXHOST__CM_VK) {
            VkRun run = { 0 };
            for (uint64_t p = s; p < q; p++)
                if (vk_ok(g, o, p)) run_add(inst, &run, o, (p << g->hshift) - (uint64_t)c * g->chunk, g->hpage, 1);
            run_end(inst, &run, 1);
        }
        if (o && o->kind == GFXHOST__GK_SHADOW) {   // the pages owned while written, their states and protections kept
            uint8_t *saved = malloc((size_t)(q - s));
            if (saved) {
                gfxhost__gmem_own(g, s, q, saved);
                for (uint64_t p = s; p < q; p++)
                    if (saved[p - s] & GFXHOST__PG_COMMIT)
                        memcpy(g->base + (p << g->hshift), o->map + ((p << g->hshift) - (uint64_t)c * g->chunk), (size_t)g->hpage);
                gfxhost__gmem_release(inst, g, s, q, saved, 0);
                free(saved);
            }
        } else if (o && o->maint == GFXHOST__CM_CPU) {
            for (uint64_t p = s; p < q; p++) {   // (committed, readable pages only: a cache operation needs access)
                uint8_t b = atomic_load(&g->pg[p]);
                if ((b & GFXHOST__PG_COMMIT) && (b & GFXHOST__PG_R)) gfxhost__gmem_cpu_cache(g->base + (p << g->hshift), g->hpage, 1);
            }
        }
        s = q;
    }
    pthread_mutex_unlock(&g->mu);
    return 0;
}

// The GPU buffer and offset for [guest, guest + len): the chunk gets its GPU memory now if a pool covers it. 0, or -1
// (not in a region, straddles chunks: shadowed by the caller, or no pool covers it). In the sparse layout (D50) the
// buffer is the region's window over the range, the chunks a pool covers there are bound (in the next batch: the
// submit that uses the buffer waits for it, lost.c), and kind is the first chunk's
int gfxhost__gmem_buffer(GfxhostInstance *inst, uint64_t guest, uint64_t len, VkBuffer *buf, uint64_t *buf_off, uint32_t *kind) {
    GfxhostGmem *g = NULL;
    uint64_t off = 0;
    for (uint32_t i = 0; i < inst->region_count && !g; i++) {
        const GfxhostGuestRegion *r = &inst->regions[i];
        if (inst->gmem[i].inited && len && guest >= r->guest_base && guest - r->guest_base <= r->reserved_len - len)
            g = &inst->gmem[i], off = guest - r->guest_base;
    }
    if (!g) return -1;
    pthread_mutex_lock(&g->mu);
    uint32_t c = 0;
    uint64_t co = 0;
    int r = g->layout->locate(g, off, len, &c, &co);
    if (!r && c == UINT32_MAX && g->sp) {
        g->layout->touch(inst, g, off, len);
        for (uint64_t k = off / g->chunk; k <= (off + len - 1) / g->chunk && !r; k++)
            if (!g->chunks[k].backed || !g->chunks[k].gpu) r = -1;
        if (!r) {
            *buf = g->sp->win[off >> g->sp->win_shift].buf, *buf_off = co;
            if (kind) *kind = g->chunks[off / g->chunk].gpu->kind;
        }
        pthread_mutex_unlock(&g->mu);
        return r;
    }
    if (!r && c != UINT32_MAX && !g->chunks[c].backed) g->layout->touch(inst, g, off, len);
    if (!r && c != UINT32_MAX && g->chunks[c].backed && g->chunks[c].gpu) {
        *buf = g->chunks[c].gpu->buf, *buf_off = co;
        if (kind) *kind = g->chunks[c].gpu->kind;
    } else {
        r = -1;
    }
    pthread_mutex_unlock(&g->mu);
    return r;
}
