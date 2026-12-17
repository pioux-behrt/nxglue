// gfx-host Vulkan executor: guest memory on the GPU (heap imports, chunks, copies, mirrors, vertex cache, overlap verify, in-place guard).
// Split out of exec.c (research/optimization-study-20261125.md row S1); shared state in exec_int.h.
#include "exec_int.h"
#include "cbstat.h"
#include "../limit_stats.h"

static uint32_t gmem_chunk_shift(void);
static VkDescriptorSetLayout gmem_chunk_layout(void);
static bool heap_whole_userptr(void);

// Global memory (shader LDG/STG, maxwell_gmem_base = HEAP_BASE): the guest heap imported as a GPU buffer
// (VK_EXT_external_memory_host), zero-copy like metal.m's g_guest_buffer, so compute results land in guest
// memory. The import pins its pages, so it covers only the heap the game set up (SetHeapSize), made on first use.
// NXGLUE_DEBUG_FEATURE=-gmem: no import, reads return zero.
VkBuffer gmem_buf;
VkDeviceMemory gmem_mem;
uint64_t gmem_size;

// Host memory [host, host + size) as a buffer (VK_EXT_external_memory_host; page-aligned). The allocation's result:
// out of memory tells whole_import_probe_oom to go lazy.
static uint32_t host_import_last_type;  // (the memory type the last host_import_ptr took: region_direct)
static VkResult host_import_ptr(void *host, uint64_t size, VkBuffer *out_buf, VkDeviceMemory *out_mem, bool bda) {
    PFN_vkGetMemoryHostPointerPropertiesEXT props =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryHostPointerPropertiesEXT");
    VkMemoryHostPointerPropertiesEXT mp = VKI(MemoryHostPointerPropertiesEXT);
    if (!props || props(g_vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, host, &mp) != VK_SUCCESS || !mp.memoryTypeBits)
        return VK_ERROR_INITIALIZATION_FAILED;
    VkImportMemoryHostPointerInfoEXT imp = VKI(ImportMemoryHostPointerInfoEXT,
                                            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = host);
    VkMemoryAllocateFlagsInfo fl = VKI(MemoryAllocateFlagsInfo, .pNext = &imp, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT);
    VkMemoryAllocateInfo ai = VKI(MemoryAllocateInfo, .pNext = bda ? (void *)&fl : (void *)&imp, .allocationSize = size,
                               .memoryTypeIndex = (uint32_t)__builtin_ctz(mp.memoryTypeBits));
    VkDeviceMemory mem;
    VkResult r = vkAllocateMemory(g_vk.dev, &ai, NULL, &mem);
    if (r != VK_SUCCESS) return r;
    gfxhost__memtrace_note("host import", size, (int)ai.memoryTypeIndex);
    heap_note_type(ai.memoryTypeIndex);
    host_import_last_type = ai.memoryTypeIndex;
    VkExternalMemoryBufferCreateInfo eb = VKI(ExternalMemoryBufferCreateInfo,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT);
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .pNext = &eb, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                      (bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0));
    VkBuffer buf;
    r = vkCreateBuffer(g_vk.dev, &bi, NULL, &buf);
    if (r != VK_SUCCESS) { vkFreeMemory(g_vk.dev, mem, NULL); return r; }
    r = vkBindBufferMemory(g_vk.dev, buf, mem, 0);
    if (r != VK_SUCCESS) { vkDestroyBuffer(g_vk.dev, buf, NULL); vkFreeMemory(g_vk.dev, mem, NULL); return r; }
    *out_buf = buf;
    *out_mem = mem;
    return VK_SUCCESS;
}
// Heap bytes [off, off + size) as a buffer (a page-aligned range of the mapped heap).
static bool host_import(uint64_t off, uint64_t size, VkBuffer *out_buf, VkDeviceMemory *out_mem, bool bda) {
    // (soft page write tracking: the kernel driver pins the pages for writing, which fails on a page the tracking
    // protected read-only - Mali's kbase refused the whole import, at random when a query re-protected pages meanwhile.
    // Queries hold off while the import pins: gfxhost__os_write_begin / _end.)
    gfxhost__os_write_begin(HEAP_BASE + off, size);
    bool ok = host_import_ptr((void *)(uintptr_t)(HEAP_BASE + off), size, out_buf, out_mem, bda) == VK_SUCCESS;
    gfxhost__os_write_end();
    if (!ok) LOG("[vk] host import of %llu MB at heap +%llu MB refused\n", (unsigned long long)(size >> 20), (unsigned long long)(off >> 20));
    return ok;
}

// One import of the whole heap, tried once at the start where it should fit but not by much (device.c
// whole_import_fits: g_vk.heap_probe): HEAP_MAX of scratch host memory imported and used by one submission, then
// freed. True: it ran out of memory (the import or the submission: issue #205's driver took the import and failed
// the first submission), and the heap is imported in lazy chunks instead - decided here, at device creation (vk_exec_init),
// before any shader is translated or the game starts. Costs: the import pins HEAP_MAX of RAM for a moment (well under a
// second). Any other failure: logged, and the heap is imported as one buffer as before.
// NXGLUE_DEBUG_TEST=sim_heap_oom=1: the probe runs, then reports out of memory (tests the fallback on any GPU).
static bool whole_import_probe_oom(void) {
    const uint64_t size = HEAP_MAX, align = 64 << 10;  // (minImportedHostPointerAlignment: 4 KB here, 64 KB at most)
    const char *sim = gfxhost__getenv("NXGLUE_DEBUG_TEST:sim_heap_oom");
    rec_drain();  // (the queue below is the recorder's: idle and empty while this runs)
    uint64_t t0 = gfxhost__now_ns();
    VkResult r = VK_ERROR_OUT_OF_HOST_MEMORY;
    const char *step = "host memory";
    void *raw = malloc(size + align);
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    int ncb = 0;  // (the counter: buffers the pool holds)
    VkFence fence = VK_NULL_HANDLE;
    if (raw) {
        step = "import";
        r = host_import_ptr((void *)(((uintptr_t)raw + align - 1) & ~(uintptr_t)(align - 1)), size, &buf, &mem, false);
    }
    if (r == VK_SUCCESS) {  // a submission that uses it: where the driver makes it resident
        step = "submission";
        VkCommandPoolCreateInfo pi = VKI(CommandPoolCreateInfo, .queueFamilyIndex = g_vk.qfam);
        VkFenceCreateInfo fi = VKI(FenceCreateInfo);
        VkCommandBuffer cb = VK_NULL_HANDLE;
        r = vkCreateCommandPool(g_vk.dev, &pi, NULL, &pool);
        if (r == VK_SUCCESS) gfxhost__cbstat_add(GFXHOST__CBS_POOLS, 1);
        if (r == VK_SUCCESS) r = vkCreateFence(g_vk.dev, &fi, NULL, &fence);
        if (r == VK_SUCCESS) {
            VkCommandBufferAllocateInfo ci = VKI(CommandBufferAllocateInfo, .commandPool = pool,
                                              .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1);
            r = vkAllocateCommandBuffers(g_vk.dev, &ci, &cb);
            if (r == VK_SUCCESS) ncb = 1, gfxhost__cbstat_add(GFXHOST__CBS_CBS, 1);
        }
        if (r == VK_SUCCESS) {
            VkCommandBufferBeginInfo bi = VKI(CommandBufferBeginInfo,
                                           .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
            vkBeginCommandBuffer(cb, &bi);
            vkCmdFillBuffer(cb, buf, 0, 256, 0);         // (zeros into zeroed memory: the start and the end of it)
            vkCmdFillBuffer(cb, buf, size - 256, 256, 0);
            r = vkEndCommandBuffer(cb);
        }
        if (r == VK_SUCCESS) {
            VkCommandBufferSubmitInfo cbs = VKI(CommandBufferSubmitInfo, .commandBuffer = cb);
            VkSubmitInfo2 si = VKI(SubmitInfo2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &cbs);
            r = gfxhost__vk_submit2(&si, fence);
            if (r == VK_SUCCESS) r = vkWaitForFences(g_vk.dev, 1, &fence, VK_TRUE, 10000000000ull);
        }
    }
    if (r == VK_ERROR_DEVICE_LOST && !gfxhost__core_queue_submit2) vk_devlost_dump();
    if (fence) vkDestroyFence(g_vk.dev, fence, NULL);
    if (pool) {
        vkDestroyCommandPool(g_vk.dev, pool, NULL);  // (frees its buffer)
        gfxhost__cbstat_add(GFXHOST__CBS_POOLS, -1);
        gfxhost__cbstat_add(GFXHOST__CBS_CBS, -ncb);
    }
    if (buf) vkDestroyBuffer(g_vk.dev, buf, NULL);
    if (mem) vkFreeMemory(g_vk.dev, mem, NULL);
    free(raw);
    bool oom = r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY;
    if (r == VK_SUCCESS && sim && atoi(sim)) { oom = true; r = VK_ERROR_OUT_OF_DEVICE_MEMORY; step = "simulated (NXGLUE_DEBUG_TEST=sim_heap_oom)"; }
    unsigned ms = (unsigned)((gfxhost__now_ns() - t0) / 1000000);
    if (oom)
        LOG("[vk] guest heap: one import of %llu MB ran out of memory (%s, error %d, %u ms): falling back to chunks "
            "imported as the game binds them\n", (unsigned long long)(size >> 20), step, r, ms);
    else if (r != VK_SUCCESS)
        LOG("[vk] guest heap: one import of %llu MB failed to test (%s, error %d, %u ms): one buffer as before\n",
            (unsigned long long)(size >> 20), step, r, ms);
    else
        LOG("[vk] guest heap: one import of %llu MB works here (%u ms)\n", (unsigned long long)(size >> 20), ms);
    return oom;
}

static bool gmem_import(uint64_t size) {
    VkBuffer buf;
    VkDeviceMemory mem;
    if (!host_import(0, size, &buf, &mem, false)) return false;
    if (gmem_buf) vk_defer_buffer(gmem_buf, gmem_mem);  // the heap grew: the pending submission may still use the old import
    gmem_buf = buf;
    gmem_mem = mem;
    gmem_size = size;
    LOG("[vk] guest heap imported for shader global memory: %llu MB\n", (unsigned long long)(size >> 20));
    return true;
}

// Linux, AMD (RADV): the import above is a userptr buffer, and amdgpu checks every page of a userptr buffer again on
// each submission - 3.2 GB of heap, ~45 ms of driver time a frame on a ROG Ally X, Steam Deck, Radeon laptops (issues
// #40, #51). Here the heap is instead allocated by the driver (cached system memory, exported as a dma-buf) and that
// memory is mapped at HEAP_BASE before the game starts, so the GPU sees an ordinary buffer. Called from boot (main.c)
// on the main thread before any guest thread exists; a reboot frees it with gmem_buf (vk_exec_reset) and the guest
// window's reset unmaps it, so the next boot gets fresh zeroed memory. Costs: the whole HEAP_MAX is committed once the
// GPU first uses it, and Linux write tracking can't watch this mapping (the heap is then re-checked like on Beta 4).
// Nothing writes the heap before boot (the start screen doesn't use guest memory): the mapping replaces it unseen.
// The mapping: where the driver has VK_EXT_map_memory_placed (RADV, Mesa 24.1+), it maps the memory at HEAP_BASE
// itself, through its own DRM file as for any vkMapMemory. Else the memory is exported as a dma-buf and that is
// mmapped there - which some systems refuse (issue #92: RX 6800 XT, Mesa 25.0.7, "Permission denied"), and then
// the whole heap was a userptr import again.
// Default on for RADV and Mesa's PanVK (issue #483); NXGLUE_DEBUG_FEATURE=heap_dmabuf=0 off, =1 on any Linux driver with dma-buf
// export or placed maps. NXGLUE_DEBUG_FEATURE=-gmem: off.
// NXGLUE_DEBUG_TEST=heap_placed=0: the dma-buf mapping even where placed maps exist (tests).
#ifdef __linux__
bool gmem_dmabuf;  // the heap is the driver's memory mapped at HEAP_BASE
bool gmem_placed;  // ... by the driver (vkMapMemory2KHR, placed): unmapped through it at a reboot
static uint32_t gmem_dmabuf_type;  // (its memory type)

// The driver maps `mem` (HEAP_MAX, one allocation) at HEAP_BASE. NULL, or why not; HEAP_BASE is ordinary guest
// memory again after a failure.
static const char *heap_map_placed(VkDeviceMemory mem) {
#ifndef VK_EXT_map_memory_placed
    (void)mem;
    return "built without VK_EXT_map_memory_placed";  // (g_vk.map_placed is never set then)
#else
    PFN_vkMapMemory2KHR map2 = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(g_vk.dev, "vkMapMemory2KHR");
    PFN_vkUnmapMemory2KHR unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(g_vk.dev, "vkUnmapMemory2KHR");
    if (!map2 || !unmap2) return "no vkMapMemory2KHR";
    // First mapped anywhere, to know the driver can map it at all: a placed map replaces what's at HEAP_BASE before
    // the driver's own mmap can fail
    VkMemoryMapInfoKHR mi = VKI(MemoryMapInfoKHR, .memory = mem, .offset = 0, .size = VK_WHOLE_SIZE);
    VkMemoryUnmapInfoKHR ui = VKI(MemoryUnmapInfoKHR, .memory = mem);
    void *p = NULL;
    if (map2(g_vk.dev, &mi, &p) != VK_SUCCESS || !p) return "the driver can't map it";
    unmap2(g_vk.dev, &ui);
    VkMemoryMapPlacedInfoEXT pl = VKI(MemoryMapPlacedInfoEXT, .pPlacedAddress = (void *)(uintptr_t)HEAP_BASE);
    mi.flags = VK_MEMORY_MAP_PLACED_BIT_EXT;
    mi.pNext = &pl;
    p = NULL;
    VkResult r = map2(g_vk.dev, &mi, &p);
    if (r == VK_SUCCESS && p == (void *)(uintptr_t)HEAP_BASE) return NULL;
    if (r == VK_SUCCESS) unmap2(g_vk.dev, &ui);
    // (the old mapping may be gone: plain zeroed memory again, registered for write tracking like a reboot's)
    if (!gfxhost__reset_guest(HEAP_BASE, HEAP_BASE + HEAP_MAX)) FATAL("cannot restore the guest heap mapping\n");
    return "the driver's placed mapping failed";
#endif
}

// The driver memory heap at a reboot (vk_exec_reset, GPU idle, guest threads stopped): the driver's mapping is left
// as a reserved range (or unmapped), then HEAP_BASE gets fresh zeroed guest memory at once, so no hole is left in the
// guest window until the window's reset.
void heap_unmap_placed(void) {
    if (!gmem_placed) return;
    PFN_vkUnmapMemory2KHR unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(g_vk.dev, "vkUnmapMemory2KHR");
    VkMemoryUnmapInfoKHR ui = VKI(MemoryUnmapInfoKHR, .memory = gmem_mem,
                               .flags = 0);
#ifdef VK_EXT_map_memory_placed
    if (g_vk.unmap_reserve) ui.flags = VK_MEMORY_UNMAP_RESERVE_BIT_EXT;
#endif
    if (unmap2) unmap2(g_vk.dev, &ui);
    gmem_placed = false;
}

// Whether the heap is to be the driver's memory (gmir_on asks this before the heap is set up: no copies then)
static bool heap_dmabuf_wanted(void) {
    if (!g_vk.dev || !(g_vk.dmabuf || g_vk.map_placed) || !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:gmem", 1) || !gfxhost__whole_heap()) return false;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:heap_dmabuf");
    return e ? atoi(e) != 0 : g_vk.heap_dmabuf_default;
}
static bool guest_heap_dmabuf_try(void) {
    if (gmem_buf || !heap_dmabuf_wanted()) return false;
    const uint64_t size = HEAP_MAX;
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                       VK_MEMORY_PROPERTY_HOST_CACHED_BIT;  // (cached: the game's CPU work runs in it)
    int type = -1, largest_type = -1;
    uint64_t largest = 0;  // (the largest heap with a cached host-visible type, for the log when none is big enough)
    for (uint32_t i = 0; i < mp.memoryTypeCount && type < 0; i++) {
        if ((mp.memoryTypes[i].propertyFlags & want) != want) continue;
        uint64_t hs = mp.memoryHeaps[mp.memoryTypes[i].heapIndex].size;
        if (hs >= size) type = (int)i;
        else if (hs > largest) largest = hs, largest_type = (int)i;
    }
    // A heap's size is how the driver splits what the kernel lets the GPU map (RADV on an APU: part of GTT is reported
    // as device-local), not a limit of one allocation: the largest cached heap is tried anyway (a ROG Ally: 3305 MB for
    // 3328; a Steam Deck: 3072), and a refused allocation falls back below as before.
    if (type < 0 && largest_type >= 0) {
        LOG("[vk] heap as driver memory: the cached system memory heap (%llu MB) is smaller than the guest heap (%llu MB); "
            "trying it anyway\n", (unsigned long long)(largest >> 20), (unsigned long long)(size >> 20));
        type = largest_type;
    }
    // No cached coherent type (Mesa's PanVK on Mali: type 2 is HOST_VISIBLE | HOST_CACHED, not coherent): a cached one
    // that isn't. heap_note_type then turns on the CPU cache maintenance (DC CVAC / CIVAC around the GPU's use, as for
    // Arm's driver's host-pointer import). Cached matters: the game's CPU work runs in this memory, and its exclusive
    // loads / stores (locks, atomics) fault on uncached memory (#483, the uncached heap: SIGBUS on the first ldaxr).
    if (type < 0 && !largest) {
        const VkMemoryPropertyFlags want_nc = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        for (uint32_t i = 0; i < mp.memoryTypeCount && type < 0; i++) {
            if ((mp.memoryTypes[i].propertyFlags & want_nc) != want_nc) continue;
            uint64_t hs = mp.memoryHeaps[mp.memoryTypes[i].heapIndex].size;
            if (hs >= size) type = (int)i;
        }
        if (type >= 0) LOG("[vk] heap as driver memory: memory type %d, cached but not coherent (CPU cache maintenance)\n", type);
    }
    if (type < 0) {
        if (largest)  // (Steam Deck: a 3072 MB system heap)
            LOG("[vk] heap as driver memory: the driver's cached system memory heap (%llu MB) is smaller than the guest heap "
                "(%llu MB)\n", (unsigned long long)(largest >> 20), (unsigned long long)(size >> 20));
        else LOG("[vk] heap as driver memory: no cached host-visible memory type\n");
        return false;
    }
    VkExternalMemoryBufferCreateInfo eb = VKI(ExternalMemoryBufferCreateInfo,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .pNext = &eb, .size = size,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    const char *pe = gfxhost__getenv("NXGLUE_DEBUG_TEST:heap_placed");
    bool placed = g_vk.map_placed && (!pe || atoi(pe));
    if (!placed && !g_vk.dmabuf) { LOG("[vk] heap as driver memory: no way to map it here\n"); return false; }
    bi.pNext = placed ? NULL : &eb;  // (an exportable buffer only for the dma-buf mapping)
    VkBuffer buf;
    if (vkCreateBuffer(g_vk.dev, &bi, NULL, &buf) != VK_SUCCESS) { LOG("[vk] heap as driver memory: buffer failed\n"); return false; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_vk.dev, buf, &req);
    if (!(req.memoryTypeBits & (1u << type))) {
        LOG("[vk] heap as driver memory: memory type %d not allowed for the buffer\n", type);
        vkDestroyBuffer(g_vk.dev, buf, NULL);
        return false;
    }
    if (req.size != size) {  // (the mapping must cover exactly the heap: guest memory follows it)
        LOG("[vk] heap as driver memory: the allocation would be %llu bytes, not %llu\n", (unsigned long long)req.size,
            (unsigned long long)size);
        vkDestroyBuffer(g_vk.dev, buf, NULL);
        return false;
    }
    VkMemoryDedicatedAllocateInfo ded = VKI(MemoryDedicatedAllocateInfo, .buffer = buf);
    VkExportMemoryAllocateInfo ex = VKI(ExportMemoryAllocateInfo, .pNext = &ded,
                                     .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);
    VkMemoryAllocateInfo ai = VKI(MemoryAllocateInfo, .pNext = placed ? (void *)&ded : (void *)&ex,
                               .allocationSize = req.size, .memoryTypeIndex = (uint32_t)type);
    VkDeviceMemory mem;
    VkResult r = vkAllocateMemory(g_vk.dev, &ai, NULL, &mem);
    if (r != VK_SUCCESS) { LOG("[vk] heap as driver memory: allocation failed (%d)\n", r); vkDestroyBuffer(g_vk.dev, buf, NULL); return false; }
    gfxhost__memtrace_note("driver heap", req.size, type);
    heap_note_type((uint32_t)type);
    gmem_dmabuf_type = (uint32_t)type;
    const char *why = NULL;
    if (placed) {
        why = vkBindBufferMemory(g_vk.dev, buf, mem, 0) != VK_SUCCESS ? "binding failed" : heap_map_placed(mem);
        if (why) {
            LOG("[vk] heap as driver memory: placed mapping at %llx failed (%s): the heap is shared as before\n",
                (unsigned long long)HEAP_BASE, why);
            vkDestroyBuffer(g_vk.dev, buf, NULL);
            vkFreeMemory(g_vk.dev, mem, NULL);
            return false;
        }
        gmem_placed = true;
        goto mapped;
    }
    PFN_vkGetMemoryFdKHR get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryFdKHR");
    VkMemoryGetFdInfoKHR fi = VKI(MemoryGetFdInfoKHR, .memory = mem,
                               .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);
    int fd = -1;
    if (!get_fd || get_fd(g_vk.dev, &fi, &fd) != VK_SUCCESS || fd < 0) why = "no dma-buf for it";
    // First mapped anywhere, to know the driver lets it be mapped at all: MAP_FIXED unmaps what's at HEAP_BASE before
    // the driver is asked, so a refusal there would leave the heap unmapped (review of 2c27f3d)
    if (!why) {
        void *probe = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (probe == MAP_FAILED) why = strerror(errno);
        else munmap(probe, size);
        if (probe == MAP_FAILED) LOG("[vk] heap as driver memory: the dma-buf can't be mapped (%s)\n", why);
    }
    if (!why && mmap((void *)(uintptr_t)HEAP_BASE, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) !=
                    (void *)(uintptr_t)HEAP_BASE) {
        why = strerror(errno);
        // (the old mapping is gone: plain zeroed memory again, registered for write tracking like a reboot's)
        if (!gfxhost__reset_guest(HEAP_BASE, HEAP_BASE + size)) FATAL("cannot restore the guest heap mapping\n");
    }
    if (fd >= 0) close(fd);  // (the mapping keeps the dma-buf)
    VkResult br = why ? VK_SUCCESS : vkBindBufferMemory(g_vk.dev, buf, mem, 0);
    if (!why && br != VK_SUCCESS) {
        why = "binding failed";
        if (!gfxhost__reset_guest(HEAP_BASE, HEAP_BASE + size)) FATAL("cannot restore the guest heap mapping\n");
    }
    if (why) {
        LOG("[vk] heap as driver memory: mapping at %llx failed (%s): the heap is shared as before\n",
            (unsigned long long)HEAP_BASE, why);
        vkDestroyBuffer(g_vk.dev, buf, NULL);
        vkFreeMemory(g_vk.dev, mem, NULL);
        return false;
    }
mapped:;
    // the game expects a zeroed heap; the kernel hands out zeroed pages, but 8 spread pages are checked to be sure
    static const uint8_t zero_page[4096];
    for (int i = 0; i < 8; i++)
        if (memcmp((const void *)(uintptr_t)(HEAP_BASE + size / 8 * i), zero_page, sizeof zero_page)) {
            LOG("[vk] heap as driver memory: not zeroed, clearing it\n");
            memset((void *)(uintptr_t)HEAP_BASE, 0, size);
            break;
        }
    gmem_buf = buf;
    gmem_mem = mem;
    gmem_size = size;
    gmem_dmabuf = true;
    LOG("[vk] guest heap as driver memory (%s, memory type %d): %llu MB at %llx - all of it is held in system memory "
        "once the GPU first uses it\n", gmem_placed ? "placed map" : "dma-buf", type, (unsigned long long)(size >> 20), (unsigned long long)HEAP_BASE);
    return true;
}
#endif

// The guest heap's GPU memory on Linux: the driver's own (above) where it can be, else host-pointer imports - the
// whole heap (gmem_import) or 16 MB chunks as draws first bind them (gc_lazy: RADV without the dma-buf heap, Steam
// Deck; GPUs whose storage buffers can't span the heap). On Mesa's drivers every such import is a userptr buffer, and
// page write tracking (platform/linux.c: userfaultfd write protection, PAGEMAP_SCAN) changes the protection of pages
// inside them: each tracking query over vertex or texture memory is an MMU-notifier invalidation of the imports it
// overlaps, so the kernel driver waits for the GPU to finish with them and checks their pages again at the next
// submission (amdgpu; the CPU and GPU stop overlapping - Steam Deck, issue #181: 30 fps on Beta 4, 20 with tracking
// over the whole-heap import). Chunks only make the re-check smaller, not the wait. So with any userptr import,
// tracking is off, as on Beta 4 (the vertex cache and the texture checks go without it). NVIDIA's own driver pins
// the pages instead and keeps it. Decided here, at boot, before any query protected a page.
bool gmem_userptr;  // the heap is imported by host pointer: userptr (vertex cache default, vcache_lookup)
bool heap_is_userptr(void) { return gmem_userptr; }  // (the storage write watch: off over a userptr import)
const char *heap_tracking_reason(void) {  // (overlap_on: why there is no page write tracking here)
    if (gmem_userptr) return "the guest heap is a userptr import, which the OS can't track";
#ifdef __linux__
    if (gmem_dmabuf) return "the guest heap is driver memory (dma-buf), which the OS can't track";
    return "no userfaultfd write tracking or PAGEMAP_SCAN (Linux 6.7+)";
#else
    return "the guest window has no write watch";
#endif
}

#ifdef __linux__
// The heap as the driver's memory (NXGLUE_DEBUG_FEATURE=heap_dmabuf), tried once per boot. gmir_on tries it when it decides
// (the copies are skipped only if the heap really is driver memory); a first failure keeps the copies and isn't
// retried. A later boot (title screen) must make it again: shaders were set up without copies by then.
static bool heap_dmabuf_failed, gmir_driver_heap;
static bool guest_heap_dmabuf(void) {
    if (gmem_buf || heap_dmabuf_failed || !heap_dmabuf_wanted()) return false;
    if (guest_heap_dmabuf_try()) return true;
    if (gmir_driver_heap) FATAL("the guest heap was the driver's memory and can't be made so again (see the log above)\n");
    heap_dmabuf_failed = true;
    return false;
}
#endif

void backend_guest_heap_prepare(void) {
    gmem_userptr = false;
#ifdef __linux__
    guest_heap_dmabuf();
#endif
    if (!g_vk.dev) return;
    gmem_chunk_shift();  // (the chunk / lazy decision, before the first draw binds anything)
#ifdef __linux__
    // driver memory: write tracking can't watch that mapping (its queries over the heap would fail; PAGEMAP_SCAN
    // refuses a range without userfaultfd write protection), so it's off there too
    if (gmem_dmabuf) {
        gfxhost__write_tracking_off("the guest heap is driver memory");
        // Soft tracking protects single pages: mprotect splits the mapping, and a split drops a huge page entry of a
        // driver mapping, which then faults in again through the driver's handler - which on Linux 5.12+ GEM shmem
        // drivers (drm_gem_shmem_fault: Panthor / PanVK) maps it from the wrong place in the buffer, counting the page
        // from the split part's start: the game's data moved. So the heap never goes through that path: no huge pages,
        // and every page mapped now, while nothing has touched it yet; mprotect then only changes the entries'
        // permissions (and nothing here drops heap page entries later). About 2.5 s and 6.5 MB of page tables for
        // 3.3 GB. NXGLUE_DEBUG_FEATURE=heap_prefault=0: not done.
        const char *st = gfxhost__getenv("NXGLUE_WRITE_TRACKING"), *pf = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:heap_prefault");
        if (!(st && (!strcmp(st, "off") || !strcmp(st, "kernel"))) && !(pf && !atoi(pf))) {
            uint64_t t0 = gfxhost__now_ns();
            int r = madvise((void *)(uintptr_t)HEAP_BASE, HEAP_MAX, MADV_NOHUGEPAGE);
            // Mapped without leaving the data in the CPU's caches: a line read now would stay stale once the GPU writes
            // there (the memory is not coherent, and only the ranges known to be the GPU's are invalidated later).
            // MADV_POPULATE_READ maps without reading; where the driver mapping refuses it (VM_PFNMAP), each page is
            // touched and its line cleaned and invalidated at once.
#ifndef MADV_POPULATE_READ
#define MADV_POPULATE_READ 22
#endif
            bool populated = !r && madvise((void *)(uintptr_t)HEAP_BASE, HEAP_MAX, MADV_POPULATE_READ) == 0;
            if (!r && !populated) {
                volatile const uint8_t *h = (volatile const uint8_t *)(uintptr_t)HEAP_BASE;
                for (uint64_t o = 0; o < HEAP_MAX; o += 4096) { (void)h[o]; gfxhost__cache_op(HEAP_BASE + o, 64, true); }
            }
            LOG("[vk] heap as driver memory: every page mapped for soft tracking (%s), no huge pages%s (%llu ms)\n",
                populated ? "MADV_POPULATE_READ" : "touched, its cache line cleaned and invalidated",
                r ? " - madvise failed: soft tracking off" : "", (unsigned long long)((gfxhost__now_ns() - t0) / 1000000));
            if (r) { gmem_mprotect_broken = true; return; }
        }
        gfxhost__soft_write_tracking(HEAP_BASE, HEAP_BASE + HEAP_MAX);  // (no userptr: a protection change is the CPU's alone)
        return;
    }
    if (!g_vk.host_import || !gfxhost__whole_heap() || !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:gmem", 1) || g_vk.dq.host_import_heap_off) return;
    gmem_userptr = true;
    gfxhost__write_tracking_off(gc_lazy ? "the guest heap is imported in userptr chunks" : "the guest heap is a userptr import");
    // ARM's Mali driver (kbase) pins an imported host allocation's pages and maps them in the GPU's own MMU: no MMU
    // notifier, nothing checks the CPU's page table again at a submission, so changing the CPU's protection of the
    // pages costs the GPU nothing (unlike amdgpu's userptr above). There the soft tracking (mprotect + SIGSEGV, as over
    // the dma-buf heap) gives the storage write watch, and with it the GPU overlap, also on kernels without
    // userfaultfd / PAGEMAP_SCAN (Rockchip's 6.1). Private anonymous pages keep their physical page across the
    // protect / fault / unprotect cycle (an exclusive anonymous page is reused, not copied), so the GPU keeps reading
    // what the CPU wrote. NXGLUE_WRITE_TRACKING=soft: the same over any userptr import (tests); =kernel / =off: none.
    const char *st = gfxhost__getenv("NXGLUE_WRITE_TRACKING");
    bool soft = st && !strcmp(st, "soft") ? true : st && (!strcmp(st, "off") || !strcmp(st, "kernel")) ? false : g_vk.dq.soft_write_tracking_default;
    if (soft) gfxhost__soft_write_tracking(HEAP_BASE, HEAP_BASE + HEAP_MAX);
#endif
}

uint64_t gmem_tried;  // heap size the import was last attempted for (gmem_info imports / re-imports)

VkDescriptorBufferInfo gmem_info(void) {
    static int off = -1;
    if (off < 0) off = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:gmem", 1) || !g_vk.host_import || !gfxhost__whole_heap() || gc_lazy;  // (lazy: chunks instead)
    uint64_t want = gmem_heap_size();
    if (!off && want > gmem_size && !gmem_import(want)) {
        LOG("[vk] guest heap import failed (%llu MB): shader global memory reads return zero\n", (unsigned long long)(want >> 20));
        off = 1;
    }
    if (gmem_buf) return (VkDescriptorBufferInfo){gmem_buf, 0, gmem_size};
    static uint32_t zero[1024];
    VkSpan s = vk_transient_copy(zero, sizeof zero, 256);
    return (VkDescriptorBufferInfo){s.buf, s.off, sizeof zero};
}

// ---- the guest heap for shaders in chunks (shader.h maxwell_gmem_chunk_shift)
// Chunks for two reasons:
// - a GPU whose storage buffers can't span HEAP_MAX (maxStorageBufferRange: 1 GB on Intel): binding one range past
//   that limit is out of spec, and the UHD 630's driver then read garbage beyond 1 GB: dark lighting, black objects
//   (issue #8). Lazy chunks as below (device.c lazy_heap_predicted); where they aren't possible (or with
//   NXGLUE_DEBUG_FEATURE=gmem_lazy=0), windows of the one imported heap, one binding each;
// - lazy import (gmem_lazy): on Linux/AMD the import is a userptr buffer and amdgpu checks every page of such a buffer
//   again on each submission - 3.2 GB of heap, ~45 ms of driver time a frame (issues #40, #51). The dma-buf heap
//   (guest_heap_dmabuf) avoids that, but needs a cached host-visible memory type that can hold HEAP_MAX, and APUs
//   have none (Steam Deck: a 3072 MB system heap; Ryzen 3200G: 3172 MB, so the 3220 MB import is also over its GTT
//   budget: issues #40, #92). The GPU itself reads only a little of the heap in place: 73 MB over a four-area tour
//   (vertex and index data 67 MB, storage buffers 9 MB), 15-28 MB a frame, scattered over the whole 3.25 GB (measured
//   on the Metal backend, which binds the same ranges). So each 16 MB chunk is imported on its own when a draw or
//   dispatch first binds a range in it (23 chunks, 368 MB, over that tour), and only the imported chunks exist for the
//   driver to check: a fraction of the pages, under the GTT budget, and still the game's own memory (nothing to copy
//   back). Vertex and index data bind their chunk directly; shaders (LDG/STG) take the chunk's device address and
//   size from a table (GChunks, rewritten when a chunk is imported) and go through a buffer reference after a bounds
//   check: a chunk not imported has size 0, the access reads 0 / drops the store, and the shader counts it in GMiss
//   with the lowest word index hit: such a chunk (a pointer the game keeps in a uniform buffer, which no bind told us
//   about) is imported for the next frame, and the count is in the stats (after a chunk's first use it should stay 0).
//   Buffer device addresses are enabled only where this mode will be used (device.c lazy_heap_predicted): on RADV
//   they put every allocation on the driver's global BO list.
//   Default on RADV when the dma-buf heap doesn't apply, wherever one storage buffer can't span the heap and where the
//   system memory heap (or its budget) can't hold one import of it (8 GB laptops: issue #205), and where one import
//   was tried at the start and ran out of memory (whole_import_probe_oom; NXGLUE_DEBUG_TEST=sim_heap_oom=1 simulates it);
//   NXGLUE_DEBUG_FEATURE=gmem_lazy=1 anywhere (tests), =0 off.
// NXGLUE_DEBUG_TUNE=gmem_chunk_mb=<n> forces chunks of n MB (a power of two, 1 GB at most), =0 one buffer.
__typeof__(gc) gc;
int gc_n;             // chunks over HEAP_MAX
uint32_t gc_shift;    // 0: one buffer
bool gc_lazy;         // imports per chunk (else windows of gmem_buf)
static VkBuffer gc_dummy, gc_miss_buf;
static VmaAllocation gc_dummy_mem, gc_miss_mem;
uint32_t *gc_miss;    // GMiss, host-visible: per chunk, accesses that found no chunk, then the lowest word index
VkDescriptorSetLayout gc_layout;
static VkDescriptorSet gc_set;
static uint64_t gc_set_seq;
uint32_t gc_gen, gc_set_gen;  // (gen: bumped when a chunk is imported; the set is rebuilt per submission and gen)
int gc_scanned;                // chunks imported for a pointer found in a uniform buffer
static uint8_t gc_remembered[GC_MAX]; // chunks shaders reached without a bind (a miss, a pointer): imported again after a reboot
                                      // and, through cache/gmem_chunks.txt, at the next start (a machine misses a chunk once)
static bool gc_file_loaded;
uint64_t gc_remembered_heap;   // the heap size the remembered chunks were imported at this boot (0: not yet)

// cache/gmem_chunks.txt: one heap byte offset (hex) per line of a chunk shaders reached without a bind. Offsets, not
// chunk numbers: the chunk size depends on the GPU. Loaded once, into gc_remembered; written whenever one is added.
static void gc_remembered_load(void) {
    if (gc_file_loaded) return;
    gc_file_loaded = true;
    FILE *f = fopen("cache/gmem_chunks.txt", "r");
    if (!f) return;
    char line[64];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long off = strtoull(line, NULL, 16);
        int k = (int)(off >> gc_shift);
        if (k >= 0 && k < gc_n && !gc_remembered[k]) { gc_remembered[k] = 1; n++; }
    }
    fclose(f);
    if (n) LOG("[vk] guest heap: %d chunks shaders reached without a bind last time (cache/gmem_chunks.txt): imported at the start\n", n);
}
static void gc_remembered_save(void) {
    mkdir("cache", 0755);
    FILE *f = fopen("cache/gmem_chunks.txt.tmp", "w");
    if (!f) return;
    for (int k = 0; k < gc_n; k++)
        if (gc_remembered[k]) fprintf(f, "%llx\n", (unsigned long long)((uint64_t)k << gc_shift));
    fclose(f);
    remove("cache/gmem_chunks.txt");
    rename("cache/gmem_chunks.txt.tmp", "cache/gmem_chunks.txt");
}
static void gc_remember(int k) {
    if (gc_remembered[k]) return;
    gc_remembered[k] = 1;
    gc_remembered_save();
}
int gc_imported;
uint64_t gc_imported_bytes, stat_gc_misses;

static bool gmem_lazy(void) {
    static int lazy = -1;
    if (lazy >= 0) return lazy;
    lazy = g_vk.lazy_heap && gfxhost__whole_heap();
    if (!lazy && gfxhost__whole_heap() && g_vk.heap_probe && gfxhost__env_on("NXGLUE_DEBUG_FEATURE:gmem", 1)) lazy = whole_import_probe_oom();
    if (lazy && (!g_vk.host_import || !g_vk.bda || !g_vk.ssbo_chunks)) {
        LOG("[vk] lazy heap import: not possible here (%s)\n", !g_vk.host_import ? "no host memory import" : !g_vk.bda ? "no buffer device addresses" : "no stores from fragment / vertex shaders");
        lazy = 0;
    }
    return lazy;
}

// Decided once (pthread_once): the render thread's draws, the translation and pipeline workers and the boot
// (backend_guest_heap_prepare) all ask, and a second caller must not see a half-made decision (shift is 0 until the
// fit loop below ends - a shader translated then would use one buffer while draws bind chunks).
int gc_shift_decided = -1;
void gmem_chunk_decide(void);
pthread_once_t gc_decide_once = PTHREAD_ONCE_INIT;
static void gss_decide(bool mirror);
void gmem_chunk_decide(void) {
    if (gmir_on()) {  // (copies: no heap binding at all, every stage goes through the table)
        gc_lazy = false, gc_shift = 0, gc_n = 0;
        maxwell_gmem_lazy = maxwell_gmem_fs_miss = false;
        maxwell_gmem_mirror = true;
        gss_decide(true);
        gc_shift_decided = 0;
        return;
    }
    int shift;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:gmem_chunk_mb");
    uint64_t lim = g_vk.props.limits.maxStorageBufferRange;
    gc_lazy = gmem_lazy();
    shift = 0;
    if (e) { uint64_t b = strtoull(e, NULL, 10) << 20; if (b) shift = 63 - __builtin_clzll(b); }
    else if (gc_lazy) shift = 24;
    else if (HEAP_MAX > lim && lim) shift = 63 - __builtin_clzll(lim);
    if (shift > 30) shift = 30;  // (1 GB at most: NVIDIA computes a block's length in signed 32 bits, a 2 GB range reads as negative)
    // The table holds GC_MAX chunks at most, and a stage's storage buffers (the windows, gfast, binding 17) its limit
    // (Intel: 200): a chunk size that doesn't fit grows until it does (4 MB asked for -> 16 MB). One buffer only where
    // one buffer is within maxStorageBufferRange.
    int asked = shift, n = 0;
    uint32_t per_stage = g_vk.props.limits.maxPerStageDescriptorStorageBuffers, per_set = g_vk.props.limits.maxDescriptorSetStorageBuffers;
    if (shift && gc_lazy && !g_vk.ssbo_chunks) {
        LOG("[vk] guest heap chunks: not possible here (no stores from fragment / vertex shaders): one buffer\n");
        shift = 0;
    }
    while (shift) {
        n = (int)((HEAP_MAX + (1ull << shift) - 1) >> shift);
        bool fits = n <= GC_MAX && (gc_lazy || ((uint32_t)n + 8 <= per_stage && (uint32_t)n + 1 <= per_set));
        if (fits) break;
        if ((1ull << shift) >= HEAP_MAX) { shift = 0; break; }  // (not even one chunk fits: one buffer)
        shift++;
    }
    if (shift != asked && asked)
        LOG("[vk] guest heap chunks of %llu MB don't fit here (%d chunks at most, %u storage buffers a stage, %u a set): %s\n",
            (unsigned long long)(1ull << asked) >> 20, GC_MAX, per_stage, per_set, shift ? "larger chunks" : "one buffer");
    if (!shift && HEAP_MAX > lim && lim) LOG("[vk] warning: one storage buffer over the heap exceeds this GPU's %llu MB range\n", (unsigned long long)lim >> 20);
    if (!shift) gc_lazy = false;
    gc_shift = (uint32_t)shift;
    gc_n = shift ? n : 0;
    maxwell_gmem_lazy = gc_lazy;
    maxwell_gmem_fs_miss = gc_lazy && gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_fs_miss") && atoi(gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_fs_miss")) != 0;
    if (maxwell_gmem_fs_miss) LOG("[vk] lazy chunks: every fragment shader counts misses, no early tests (NXGLUE_DEBUG_FEATURE=gmem_fs_miss)\n");
    if (shift) LOG("[vk] guest heap bound to shaders in %llu MB %s (storage buffers up to %llu MB here)\n",
                   (unsigned long long)(1ull << shift) >> 20, gc_lazy ? "chunks, imported as the game binds them" : "windows", (unsigned long long)lim >> 20);
    if (!shift) gss_decide(false);
    gc_shift_decided = shift;
}

// NXGLUE_DEBUG_FEATURE=gmem_ssbo=1 / =0 (gss_prepare): vertex / fragment loads traced to a storage slot read it as their own
// buffer. Default: on with the copies' table (no heap import: Turnip, PanVK without the driver-memory heap), where
// it replaces the table lookup (gfind) and a shader of such loads alone takes no heap; off where the heap is one
// buffer (an import, the driver-memory heap: no copies to save). Never with heap chunks.
static void gss_decide(bool mirror) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_ssbo");
    maxwell_gmem_ssbo = e ? atoi(e) != 0 : mirror;
    if (maxwell_gmem_ssbo) LOG("[vk] storage buffers the shaders' loads trace to: bound as their own (%s)\n",
                               mirror ? "copies of their ranges" : "ranges of the heap");
}

// The heap mapped so far, as the imports see it (SetHeapSize; pages beyond it don't exist yet).
uint64_t gmem_heap_size(void) {
    uint64_t want = (gfxhost__heap_size() + 0xFFFF) & ~0xFFFFull;
    uint64_t ring = snap_ring_end();  // (overlap: the storage copies' ring right after the heap is the GPU's too)
    if (ring > want) want = ring;
    return want > HEAP_MAX ? HEAP_MAX : want;
}

static bool host_import(uint64_t off, uint64_t size, VkBuffer *buf, VkDeviceMemory *mem, bool bda);

// Lazy mode: chunk k imported (again, if the heap grew into it since). False: not mapped yet / the import failed.
static bool gc_import(int k) {
    uint64_t off = (uint64_t)k << gc_shift, heap = gmem_heap_size();
    if (k < 0 || k >= gc_n || off >= heap) return false;
    uint64_t size = heap - off < (1ull << gc_shift) ? heap - off : 1ull << gc_shift;
    if (gc[k].buf && gc[k].size >= size) return true;
    VkBuffer buf;
    VkDeviceMemory mem;
    if (!host_import(off, size, &buf, &mem, true)) {
        static int warned;
        if (warned++ < 8) LOG("[vk] guest heap chunk %d (%llu MB at +%llu MB): import failed\n", k, (unsigned long long)size >> 20, (unsigned long long)off >> 20);
        return false;
    }
    if (gc[k].buf) {  // (the heap grew into the chunk: the pending submission may still use the old import)
        vk_defer_buffer(gc[k].buf, gc[k].mem);
        gc_imported_bytes -= gc[k].size;
    } else {
        gc_imported++;
    }
    VkBufferDeviceAddressInfo ai = VKI(BufferDeviceAddressInfo, .buffer = buf);
    gc[k].buf = buf; gc[k].mem = mem; gc[k].size = size;
    gc[k].addr = g_vk.fn.GetBufferDeviceAddress(g_vk.dev, &ai);
    gc_imported_bytes += size;
    gc_gen++;
    return true;
}

// (snap_on, lazy chunks) The chunk holding the end of the game's heap may have been imported before the ring was
// decided, short of it: imported again over the ring (gc_import replaces it; the old import goes once its submissions
// are done). snap_state is set before this runs, so gmem_heap_size's answer includes the ring here.
void snap_ring_import_tail(void) {
    if (!gc_lazy || !gc_shift) return;
    for (int k = (int)(snap_base >> gc_shift); k <= (int)((snap_base + SNAP_RING - 1) >> gc_shift) && k < gc_n; k++)
        if (gc[k].buf && gc[k].size < gmem_heap_size() - ((uint64_t)k << gc_shift)) gc_import(k);
}

// Pointers the game keeps in its uniform buffers (the lighting pass's light list, the grass's instance tables): the
// chunk a shader reaches that way has no storage buffer bound over it, so it is imported from the uniform buffer's
// contents - which the per-draw copy reads anyway - before the draw. Without this the first frame in such a chunk
// read 0 (chunk 47 at +752 MB at every scene entry, chunk 50 at the first grass cut: 576 misses over a tour). An
// 8-byte-aligned word pair that happens to look like a heap address imports a chunk for nothing: bounded, and logged.
#define GC_SCAN_MAX 48
static int gc_scan_warned;
void gc_scan_pointers(const uint32_t *w, uint64_t bytes) {
    uint64_t heap = gmem_heap_size();
    prof_scan_calls++;
    prof_scan_bytes += bytes;
    for (uint64_t i = 0; i + 1 < bytes / 4; i += 2) {
        uint64_t v = (uint64_t)w[i] | (uint64_t)w[i + 1] << 32;
        if (v < HEAP_BASE || v - HEAP_BASE >= heap) continue;
        int k = (int)((v - HEAP_BASE) >> gc_shift);
        if (k >= gc_n || gc[k].buf) continue;
        if (gc_scanned >= GC_SCAN_MAX) {
            if (!gc_scan_warned++) LOG("[vk] guest heap: %d chunks imported for pointers in uniform buffers: no more\n", gc_scanned);
            return;
        }
        if (gc_import(k)) {
            gc_scanned++;
            gc_remember(k);
            LOG("[vk] guest heap chunk %d (+%llu MB): a pointer in a uniform buffer (%llx): imported\n", k,
                (unsigned long long)((uint64_t)k << gc_shift) >> 20, (unsigned long long)v);
        }
    }
}

// Whether a pointer scan can still import anything: some chunk of the heap mapped so far isn't imported (and the
// scan's import limit isn't used up). Once every chunk is in, the scans are skipped (guest_copy_ex).
bool gc_scan_needed(void) {
    static uint64_t c_heap;
    static uint32_t c_gen;
    static int c_scanned = -1, c_warned;
    static bool c_need = true;
    uint64_t heap = gmem_heap_size();
    if (heap != c_heap || gc_gen != c_gen || gc_scanned != c_scanned || gc_scan_warned != c_warned) {
        c_heap = heap; c_gen = gc_gen; c_scanned = gc_scanned; c_warned = gc_scan_warned;
        c_need = false;
        if (gc_scanned < GC_SCAN_MAX || !gc_scan_warned) {
            int n = (int)((heap + (1ull << gc_shift) - 1) >> gc_shift);
            if (n > gc_n) n = gc_n;
            for (int k = 0; k < n && !c_need; k++) c_need = !gc[k].buf;
        }
    }
    return c_need;
}

// A heap range a draw or dispatch binds: its chunks get imported (lazy mode), and the chunk after it as well - the
// game's storage buffers are bound with sizes the shaders read past (the lighting pass's tile list: the misses sat
// 1-9 MB into the chunk after the bound range), and a size of 0 means "the rest of the buffer".
static void gc_touch(uint64_t off, uint64_t size) {
    if (!gc_lazy || off >= HEAP_MAX) return;
    int k0 = (int)(off >> gc_shift), k1 = (int)((off + (size ? size : 1) - 1) >> gc_shift) + 1;
    if (k1 >= gc_n) k1 = gc_n - 1;
    for (int k = k0; k <= k1; k++) if (!gc[k].buf) gc_import(k);
}

// The chunk set's layout: lazy mode the table (GChunks), GMiss and the draw's chunks (GDir<k>); windows one storage
// binding each (shader.h).
// (once: pipeline layouts are made on the build workers, sets on the render thread)
pthread_once_t gc_layout_once = PTHREAD_ONCE_INIT;
void gmem_chunk_layout_make(void);
void gmem_chunk_layout_make(void) {
    gmem_chunk_shift();  // (gc_lazy / gc_n decided)
    VkShaderStageFlags st_ = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    static VkDescriptorSetLayoutBinding lb[GC_MAX];
    uint32_t nb = 0;
    if (gc_lazy) {
        lb[nb++] = (VkDescriptorSetLayoutBinding){GMEM_CHUNK_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, st_, NULL};
        lb[nb++] = (VkDescriptorSetLayoutBinding){GMEM_MISS_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, st_, NULL};
        for (int k = 0; k < GMEM_DIRECT_MAX; k++)
            lb[nb++] = (VkDescriptorSetLayoutBinding){GMEM_DIRECT_BINDING + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, st_, NULL};
    } else {
        for (int k = 0; k < gc_n; k++) lb[nb++] = (VkDescriptorSetLayoutBinding){GMEM_CHUNK_BINDING + k, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, st_, NULL};
    }
    VkDescriptorSetLayoutCreateInfo ci = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = nb, .pBindings = lb);
    VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &gc_layout));
}

// The chunk set for the pending submission: the table of imported chunks, GMiss and the draw's chunks dk[k] (-1: none)
// as GDir<k> (lazy), or the windows. Lazy sets are kept per submission and chunk generation, keyed by dk: a frame has a
// handful of storage buffer chunk combinations, so a draw binds a set it already has (no allocation, no update).
#define GC_SET_CACHE 32
static uint64_t gc_direct_bytes(int k) {  // (GDir<k>'s range: the chunk, within the storage buffer range limit)
    uint64_t lim = g_vk.props.limits.maxStorageBufferRange;
    return lim && gc[k].size > lim ? lim & ~3ull : gc[k].size;
}
static VkDescriptorSet gmem_chunk_set(const int dk[GMEM_DIRECT_MAX]) {
    if (!gc_dummy) {
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = 4096,
                                 .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO, .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &gc_dummy, &gc_dummy_mem, &info));
        memset(info.pMappedData, 0, 4096);
        bi.size = sizeof(uint32_t) * 2 * GC_MAX;  // n[GC_MAX] accesses, w[GC_MAX] lowest word index hit
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        ai.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &gc_miss_buf, &gc_miss_mem, &info));
        gc_miss = info.pMappedData;
        memset(gc_miss, 0, sizeof(uint32_t) * GC_MAX);
        memset(gc_miss + GC_MAX, 0xFF, sizeof(uint32_t) * GC_MAX);
    }
    uint64_t seq = vk_pending_seq();
    // A boot, or a reboot: the chunks shaders reached without a bind last time (this process, or cache/gmem_chunks.txt),
    // before they miss again. Once a boot per heap size (a chunk beyond the heap mapped so far comes when it grows) -
    // not "while nothing is imported": copies and storage buffers import chunks before the first set is built.
    if (gc_lazy && gc_remembered_heap != gmem_heap_size()) {
        gc_remembered_heap = gmem_heap_size();
        gc_remembered_load();
        for (int k = 0; k < gc_n; k++) if (gc_remembered[k] && !gc[k].buf) gc_import(k);
    }
    static struct { VkDescriptorSet set; int dk[GMEM_DIRECT_MAX]; } cache[GC_SET_CACHE];
    static int ncache, next;
    static VkSpan tab_span;  // (the table for this submission and generation, shared by its sets)
    // (windows: also when the heap was imported again since - guest_direct / gfast_prepare re-import as it grows
    // mid-submission, and a set still on the old import read zeros past its end for the rest of the submission)
    static VkBuffer gc_set_heap;
    if (gc_set_seq != seq || gc_set_gen != gc_gen || (!gc_lazy && gc_set_heap != gmem_buf)) { ncache = 0; next = 0; gc_set = VK_NULL_HANDLE; }
    if (!gc_lazy) {
        if (gc_set) return gc_set;
    } else {
        for (int j = 0; j < ncache; j++)
            if (!memcmp(cache[j].dk, dk, sizeof cache[j].dk)) return cache[j].set;
    }
    static VkDescriptorBufferInfo bi[GC_MAX + 2 + GMEM_DIRECT_MAX];
    static VkWriteDescriptorSet w[GC_MAX + 2 + GMEM_DIRECT_MAX];
    VkDescriptorSet set = vk_alloc_set(gmem_chunk_layout());
    uint32_t nw = 0;
    if (gc_lazy) {  // GChunks: uvec4 per chunk = device address lo, hi, words (0: not imported), 0
        if (!ncache) {
            static uint32_t tab[GC_MAX * 4];
            for (int k = 0; k < gc_n; k++) {
                tab[k * 4 + 0] = (uint32_t)gc[k].addr; tab[k * 4 + 1] = (uint32_t)(gc[k].addr >> 32);
                tab[k * 4 + 2] = gc[k].buf ? (uint32_t)(gc[k].size >> 2) : 0; tab[k * 4 + 3] = 0;
            }
            tab_span = vk_transient_copy(tab, sizeof tab, 256);
        }
        bi[0] = (VkDescriptorBufferInfo){tab_span.buf, tab_span.off, sizeof(uint32_t) * GC_MAX * 4};
        bi[1] = (VkDescriptorBufferInfo){gc_miss_buf, 0, sizeof(uint32_t) * 2 * GC_MAX};
        w[nw++] = VKI(WriteDescriptorSet, .dstSet = set, .dstBinding = GMEM_CHUNK_BINDING,
                                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi[0]);
        w[nw++] = VKI(WriteDescriptorSet, .dstSet = set, .dstBinding = GMEM_MISS_BINDING,
                                         .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[1]);
        for (int j = 0; j < GMEM_DIRECT_MAX; j++) {  // (GDir<j>: the chunk's own import, whole; unused: the zero buffer)
            int k = dk[j];
            bi[2 + j] = k >= 0 && k < gc_n && gc[k].buf ? (VkDescriptorBufferInfo){gc[k].buf, 0, gc_direct_bytes(k)}
                                                       : (VkDescriptorBufferInfo){gc_dummy, 0, 4096};
            w[nw++] = VKI(WriteDescriptorSet, .dstSet = set, .dstBinding = GMEM_DIRECT_BINDING + j,
                                             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[2 + j]);
        }
        if (ncache == GC_SET_CACHE) gfxhost__lim_count(GFXHOST_LIM_GC_SET);  // (a cached set replaced: rebuilt when it comes back)
        int slot = ncache < GC_SET_CACHE ? ncache++ : (next++ % GC_SET_CACHE);
        cache[slot].set = set;
        memcpy(cache[slot].dk, dk, sizeof cache[slot].dk);
    } else {  // windows of the one import; one past it is the dummy (reads 0, as the zero buffer before the import)
        VkDescriptorBufferInfo all = gmem_info();
        for (int k = 0; k < gc_n; k++) {
            uint64_t off = (uint64_t)k << gc_shift;
            if (all.buffer == gmem_buf && gmem_buf && off < gmem_size)
                bi[k] = (VkDescriptorBufferInfo){gmem_buf, off, gmem_size - off < (1ull << gc_shift) ? gmem_size - off : 1ull << gc_shift};
            else bi[k] = (VkDescriptorBufferInfo){gc_dummy, 0, 4096};
            w[nw++] = VKI(WriteDescriptorSet, .dstSet = set, .dstBinding = GMEM_CHUNK_BINDING + k,
                                             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[k]);
        }
    }
    rec_UpdateDescriptorSets(nw, w);
    gc_set = set; gc_set_seq = seq; gc_set_gen = gc_gen; gc_set_heap = gmem_buf;
    return set;
}

// Lazy mode, a draw: the imported chunks under its vertex / fragment storage buffers, in slot order (shader.h
// GMEM_DIRECT_MAX): gd[] for the shaders' GDirect push constants (the range each GDir<k> covers), dk[] the chunks for
// the set's GDir<k> bindings. A range over two chunks gives both. Accesses there are storage buffer loads, not the table.
// NXGLUE_DEBUG_FEATURE=gmem_direct=0: none (every access through the table, as before; no shader change).
static void gmem_direct_pick(uint32_t stages, uint32_t gd[GMEM_DIRECT_MAX * 4], int dk[GMEM_DIRECT_MAX]) {
    static int on = -1;
    if (on < 0) {
        on = !gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_direct") || atoi(gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_direct")) != 0;
        if (!on) LOG("[vk] lazy chunks: storage buffer chunks through the table too (NXGLUE_DEBUG_FEATURE=gmem_direct=0)\n");
    }
    memset(gd, 0, sizeof(uint32_t) * GMEM_DIRECT_MAX * 4);
    for (int j = 0; j < GMEM_DIRECT_MAX; j++) dk[j] = -1;
    int n = 0;
    for (int stage = 0; on && stage < 2; stage++) {
        if (!(stages & (1u << stage))) continue;
        for (int i = 0; i < 16 && n < GMEM_DIRECT_MAX; i++) {
            uint64_t a = sbufs(stage)[i].addr, sz = sbufs(stage)[i].size;  // (overlap: a snapshotted range's copy)
            if (a < HEAP_BASE || a - HEAP_BASE >= HEAP_MAX) continue;
            uint64_t off = a - HEAP_BASE;
            int k0 = (int)(off >> gc_shift), k1 = (int)((off + (sz ? sz : 1) - 1) >> gc_shift);
            for (int k = k0; k <= k1 && k < gc_n && n < GMEM_DIRECT_MAX; k++) {
                if (!gc[k].buf) continue;
                int j = 0;
                while (j < n && dk[j] != k) j++;
                if (j < n) continue;
                dk[n] = k;
                gd[n * 4 + 0] = (uint32_t)(((uint64_t)k << gc_shift) >> 2);
                gd[n * 4 + 1] = (uint32_t)(gc_direct_bytes(k) >> 2);
                gd[n * 4 + 2] = (uint32_t)gc[k].addr;
                gd[n * 4 + 3] = (uint32_t)(gc[k].addr >> 32);
                n++;
            }
        }
    }
}

// Binds the chunk set for a draw / dispatch whose shaders (stages: a mask of 1 << stage) use global memory: their storage
// buffers' chunks first.
void gmem_chunk_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t set_index, uint32_t stages) {
    static int log_sb = -1;  // NXGLUE_DEBUG_LOG=log_gmem_sbuf=1: each distinct storage buffer bound to a gmem shader, once
    if (log_sb < 0) log_sb = gfxhost__env_on("NXGLUE_DEBUG_LOG:log_gmem_sbuf", 0);
    for (int stage = 0; stage < 6; stage++) {
        if (!(stages & (1u << stage))) continue;
        for (int i = 0; i < 16; i++) {
            uint64_t a = sbufs(stage)[i].addr, sz = sbufs(stage)[i].size;  // (overlap: a snapshotted range's copy - its chunk)
            if (a < HEAP_BASE || a - HEAP_BASE >= HEAP_MAX) continue;
            if (log_sb) {
                static uint64_t seen[64]; static int nseen;
                uint64_t key = a ^ (sz << 40) ^ ((uint64_t)(stage * 16 + i) << 56);
                int j = 0; while (j < nseen && seen[j] != key) j++;
                if (j == nseen && nseen < 64) { seen[nseen++] = key; LOG("[vk] gmem sbuf stage %d slot %d: %llx + %llx (chunk %d)\n", stage, i, (unsigned long long)a, (unsigned long long)sz, (int)((a - HEAP_BASE) >> gc_shift)); }
            }
            gc_touch(a - HEAP_BASE, sz);
        }
    }
    uint32_t gd[GMEM_DIRECT_MAX * 4];
    int dk[GMEM_DIRECT_MAX] = {-1, -1, -1, -1};
    bool direct = gc_lazy && bp == VK_PIPELINE_BIND_POINT_GRAPHICS;
    if (direct) gmem_direct_pick(stages, gd, dk);
    VkDescriptorSet set = gmem_chunk_set(dk);
    rec_CmdBindDescriptorSets(cb, bp, layout, set_index, 1, &set, 0, NULL);
    if (direct) rec_CmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof gd, gd);
}

// Once a frame (the present's submission): a chunk shaders missed is imported for the next frame; the lowest address
// that missed is logged (a pointer the game keeps in a uniform buffer, which no bind told us about).
void gc_frame(void) {
    if (!gc_shift || !gc_miss || !gc_lazy) return;
    for (int k = 0; k < gc_n; k++) {
        uint32_t m = gc_miss[k], w = gc_miss[GC_MAX + k];
        if (!m) continue;
        gc_miss[k] = 0;
        gc_miss[GC_MAX + k] = 0xFFFFFFFFu;
        stat_gc_misses += m;
        static int nlog;
        if (nlog++ < 40) LOG("[vk] guest heap chunk %d (+%llu MB): %u shader accesses before its import, lowest %llx: imported for the next frame\n", k,
                             (unsigned long long)((uint64_t)k << gc_shift) >> 20, m, (unsigned long long)HEAP_BASE + ((uint64_t)w << 2));
        gc_touch((uint64_t)k << gc_shift, 1);
        gc_remember(k);
    }
}

// In lazy mode the heap-side offsets of a copy are in chunks: one vkCmdCopyBuffer per chunk piece. other = the GPU side.
static void gmem_copy(VkCommandBuffer cb, VkBuffer other, const VkBufferCopy *cp, int n, bool to_heap) {
    if (!to_heap && heap_noncoherent())  // (the GPU's copies out of the heap - the vertex cache, gfast - read memory)
        for (int i = 0; i < n; i++) heap_clean(HEAP_BASE + cp[i].srcOffset, cp[i].size);
    if (!gc_lazy) {
        if (to_heap) rec_CmdCopyBuffer(cb, other, gmem_buf, (uint32_t)n, cp);
        else rec_CmdCopyBuffer(cb, gmem_buf, other, (uint32_t)n, cp);
        return;
    }
    for (int i = 0; i < n; i++) {
        uint64_t h = to_heap ? cp[i].dstOffset : cp[i].srcOffset, o = to_heap ? cp[i].srcOffset : cp[i].dstOffset, left = cp[i].size;
        while (left) {
            int k = (int)(h >> gc_shift);
            uint64_t in = h - ((uint64_t)k << gc_shift), piece = (1ull << gc_shift) - in < left ? (1ull << gc_shift) - in : left;
            if (k < gc_n && (gc[k].buf || gc_import(k)) && in + piece <= gc[k].size) {
                VkBufferCopy c = to_heap ? (VkBufferCopy){o, in, piece} : (VkBufferCopy){in, o, piece};
                if (to_heap) rec_CmdCopyBuffer(cb, other, gc[k].buf, 1, &c);
                else rec_CmdCopyBuffer(cb, gc[k].buf, other, 1, &c);
            }
            h += piece; o += piece; left -= piece;
        }
    }
}

// The heap is there for the GPU over this range (one import, or lazy chunks: imported on demand).
static bool gmem_covers(uint64_t off, uint64_t size) {
    if (gc_lazy) {
        if (off + size > gmem_heap_size()) return false;
        gc_touch(off, size);
        for (int k = (int)(off >> gc_shift); k <= (int)((off + size - 1) >> gc_shift); k++) if (!gc[k].buf) return false;
        return true;
    }
    return gmem_buf && off + size <= gmem_size;
}


// Compute dispatches that use global memory: the imported heap is host memory across PCIe on a discrete GPU, and a
// shader storing to it in a loop crawls (the little chain chomps in Madam MeowMeow's house: ~8 ms a frame on a GTX 1660
// Super and on an RTX 3080 Ti alike, which the game then waits for on its fence - 49-53 fps there on the 1660). Before
// such a dispatch its bound storage buffers (sorted, merged) are copied into a device-local buffer, the address table
// (binding GMAP_BUFFER_INDEX) tells the shader (translate.c, GLSL compute) where each range sits, loads and stores
// inside them use that copy, and a shader that stores gets the ranges copied back to the heap right after it (the
// game alternates its buffer sets per frame: the CPU isn't writing them meanwhile). Accesses outside the table use
// the heap as before. NXGLUE_DEBUG_FEATURE=gmem_fast=0: no copy (empty table: everything goes to the heap, the old behaviour).
#define GFAST_SIZE (32ull << 20)
static VkBuffer gfast_buf;
static VmaAllocation gfast_mem;
uint32_t gmap_tab[(GMAP_MAX + 1) * 4];  // this dispatch's table (stage_set copies it into binding 20)
static VkBufferCopy gfast_cp[GMAP_MAX];       // its copies heap -> gfast_buf (reversed after a storing dispatch)
static int gfast_n;
static uint16_t gfast_slots[GMAP_MAX];        // the storage slots each table range holds
static VkBufferCopy gfast_back[GMAP_MAX];     // each range's exact bytes, gfast_buf -> heap (the copy back)
static uint32_t gfast_stamp;                  // this dispatch's stamp (gmap[GMAP_MAX].y: translate.c gfindw)

// The GPU's report of the table ranges each storing dispatch stored into (#355): the stamps gfindw leaves at
// GFAST_FLAG_WORD are copied after the dispatch into a host-visible ring, read once the submission is done
// (gfast_flags_poll) and noted per program and slot (csw_note: snap_storage's classes; gfast_finish's copy back).
#define GFR_N 4096  // (reports in flight: hundreds of dispatches a frame, two frames)
static VkBuffer gfr_buf;
static VmaAllocation gfr_mem;
static uint32_t *gfr_ptr;
static struct { uint64_t seq, code; uint32_t stamp; uint16_t slots[GMAP_MAX]; uint8_t n; bool busy; } gfr[GFR_N];
static int gfr_next, gfr_tail;  // (allocated in submission order: read from the tail while done)
static void gfast_flags_poll(void) {
    if (!gfr_ptr) return;
    VkDone d = vk_done_begin();
    bool inv = false;
    for (; gfr[gfr_tail].busy && vk_done(&d, gfr[gfr_tail].seq); gfr_tail = (gfr_tail + 1) % GFR_N) {
        int r = gfr_tail;
        if (!inv) { vmaInvalidateAllocation(g_vk.vma, gfr_mem, 0, VK_WHOLE_SIZE); inv = true; }
        uint16_t covered = 0, written = 0;
        for (int i = 0; i < gfr[r].n; i++) {
            covered |= gfr[r].slots[i];
            if (gfr_ptr[r * GMAP_MAX + i] == gfr[r].stamp) written |= gfr[r].slots[i];
        }
        csw_note(gfr[r].code, covered, written);
        gfr[r].busy = false;
    }
}

VkDescriptorBufferInfo gfast_info(void) {
    if (!gfast_buf) {
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = GFAST_SIZE,
                                 .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &gfast_buf, &gfast_mem, NULL));
    }
    return (VkDescriptorBufferInfo){gfast_buf, 0, GFAST_SIZE};
}

// ---- gmap_build (tools/test_vulkan_overlap.py extracts this block)
// The fast-copy table of a dispatch's storage slots: off[i] / size[i] the heap offset and size of slot i (size 0: not
// in the table). Each entry is one slot's range, 256-aligned for the loads (lo..hi) - overlapping ranges share one
// entry - with the slots it holds (bit i = storage slot i, the bit gfast_flags reports) and the exact bound bytes
// (xlo..xhi: what gets copied back, and where a store counts as the slot's - gmap[i].w, translate.c gfindw: the
// bytes before xlo in the low 8 bits, the words up to xhi above). Only overlaps merge: the report is per slot, and
// the copy back must not cover the memory between buffers, which the CPU may be writing meanwhile (one frame ahead
// with the overlap; gaps of up to 4 KB merged were copied back over its stores, #355). Fills tab[] (count / stamp
// left to the caller); returns the entries, -1 when they don't fit (GMAP_MAX, `room` bytes of gfast).
typedef struct { uint64_t lo, hi, xlo, xhi, off; uint16_t slots; } GmapEnt;
static int gmap_build(const uint64_t *off, const uint64_t *size, uint64_t top, uint64_t room, GmapEnt *r, uint32_t *tab, uint64_t *used) {
    int n = 0;
    for (int i = 0; i < 16; i++) {
        if (!size[i]) continue;
        uint64_t lo = off[i] & ~255ull, hi = (off[i] + size[i] + 255) & ~255ull, xhi = off[i] + size[i];
        if (hi > top) hi = top;
        if (xhi > top) xhi = top;
        int k = n++;
        while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }  // (insertion sort by start)
        r[k] = (GmapEnt){lo, hi, off[i], xhi, 0, (uint16_t)(1u << i)};
    }
    int m = 0;
    for (int i = 0; i < n; i++) {
        if (m && r[i].lo < r[m - 1].hi) {
            if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi;
            if (r[i].xlo < r[m - 1].xlo) r[m - 1].xlo = r[i].xlo;
            if (r[i].xhi > r[m - 1].xhi) r[m - 1].xhi = r[i].xhi;
            r[m - 1].slots |= r[i].slots;
        } else r[m++] = r[i];
    }
    if (m > GMAP_MAX) return -1;
    uint64_t o = 0;
    for (int i = 0; i < m; i++) {
        uint64_t len = r[i].hi - r[i].lo;
        if (o + len > room) return -1;
        r[i].off = o;
        tab[i * 4 + 0] = (uint32_t)r[i].lo;
        tab[i * 4 + 1] = (uint32_t)len;
        tab[i * 4 + 2] = (uint32_t)(o >> 2);
        tab[i * 4 + 3] = (uint32_t)(r[i].xlo - r[i].lo) | (uint32_t)((r[i].xhi - r[i].lo + 3) >> 2) << 8;
        o += (len + 255) & ~255ull;
    }
    *used = o;
    return m;
}
// ---- end gmap_build

void gfast_prepare(VkCommandBuffer cb) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_fast"); on = !e || atoi(e) != 0; }
    memset(gmap_tab, 0, sizeof gmap_tab);
    gfast_n = 0;
    if (!gc_lazy) gmem_info();  // (the heap import, made on first use)
    gfast_info();
    if (!on || (!gmem_buf && !gc_lazy)) return;
    gfast_flags_poll();
    uint64_t sa[16], ss[16], top = gc_lazy ? gmem_heap_size() : gmem_size;
    for (int i = 0; i < 16; i++) {  // heap offsets of the bound storage buffers (overlap: a snapshotted range's copy)
        uint64_t a = sbufs(5)[i].addr, sz = sbufs(5)[i].size;
        bool use = a && sz && a >= HEAP_BASE && gmem_covers(a - HEAP_BASE, sz);
        sa[i] = use ? a - HEAP_BASE : 0, ss[i] = use ? sz : 0;
    }
    GmapEnt r[16];
    uint64_t off = 0;
    int m = gmap_build(sa, ss, top, (uint64_t)GFAST_FLAG_WORD * 4, r, gmap_tab, &off);
    if (m < 0) { memset(gmap_tab, 0, sizeof gmap_tab); return; }  // (too much: the heap as before; the flags sit above)
    VkBufferCopy cp[16];
    for (int i = 0; i < m; i++) {
        cp[i] = (VkBufferCopy){r[i].lo, r[i].off, r[i].hi - r[i].lo};
        gfast_back[i] = (VkBufferCopy){r[i].off + (r[i].xlo - r[i].lo), r[i].xlo, r[i].xhi - r[i].xlo};
        gfast_slots[i] = r[i].slots;
    }
    if (!m) return;
    if (!++gfast_stamp) gfast_stamp = 1;
    gmap_tab[GMAP_MAX * 4 + 1] = gfast_stamp;
    if (gfxhost__getenv("NXGLUE_DEBUG_LOG:log_gfast")) {  // (debug) =<shader code address hex>: that shader's first tables
        static int nlog;
        if (st.program->stages[5].code_addr == strtoull(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_gfast"), NULL, 16) && nlog++ < 40) {
            LOG("[gfast] cs %llx: %d ranges, %llu KB:", (unsigned long long)st.program->stages[5].code_addr, m, (unsigned long long)(off >> 10));
            for (int i = 0; i < m; i++) LOG(" %llx+%llx", (unsigned long long)(r[i].lo + HEAP_BASE), (unsigned long long)(r[i].hi - r[i].lo));
            LOG("\n");
        }
    }
    gmem_copy(cb, gfast_buf, cp, m, false);
    BAR_FULLM(cb, B_D6, "lib: gmem fast prepare");
    gmap_tab[GMAP_MAX * 4] = (uint32_t)m;
    memcpy(gfast_cp, cp, (size_t)m * sizeof cp[0]);
    gfast_n = m;
}

// After a storing dispatch: its ranges back to the heap (before anything else reads them: draws, the CPU after the fence).
// The stamps go to the report ring first, then each range's bound bytes back to the heap.
void gfast_finish(VkCommandBuffer cb) {
    if (!gfast_n) return;
    BAR_FULLM(cb, B_D6, "lib: gmem fast finish");
    uint64_t code = st.program->stages[5].code_addr;
    if (!gfr_buf) {
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = GFR_N * GMAP_MAX * 4, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &gfr_buf, &gfr_mem, &info) == VK_SUCCESS) gfr_ptr = info.pMappedData;
    }
    int rr = gfr_next;
    if (gfr_ptr && code && !gfr[rr].busy) {  // (the ring full of pending reports: none from this dispatch)
        gfr_next = (gfr_next + 1) % GFR_N;
        VkBufferCopy fc = {(uint64_t)GFAST_FLAG_WORD * 4, (uint64_t)rr * GMAP_MAX * 4, (uint64_t)gfast_n * 4};
        rec_CmdCopyBuffer(cb, gfast_buf, gfr_buf, 1, &fc);
        gfr[rr].seq = vk_pending_seq(), gfr[rr].code = code, gfr[rr].stamp = gfast_stamp, gfr[rr].n = (uint8_t)gfast_n, gfr[rr].busy = true;
        memcpy(gfr[rr].slots, gfast_slots, sizeof gfast_slots);
    }
    gmem_copy(cb, gfast_buf, gfast_back, gfast_n, true);  // (every range: a slot written only now and then is never skipped)
    BAR_FULLM(cb, B_D6, "lib: gmem fast copy");
    gfast_n = 0;
}

// ---- shader global memory as copies (no heap import: panvk on an Orange Pi 5, Honeykrisp on Apple M1 - issue #483)
// Without VK_EXT_external_memory_host the GPU can't see the guest heap, and driver memory can't stand in for it there
// (panvk: no cached coherent type, and the game's exclusive loads fault on uncached memory; Honeykrisp: the heap lost
// the game's writes). So every stage reaches its storage buffers through the address table (translate.c
// maxwell_gmem_mirror), which points into one host-visible buffer:
//  - ranges only read: copied from guest memory when the draw or dispatch is recorded, once per submission (a ring,
//    reused once the submissions that read it are done);
//  - ranges a compute dispatch stores to: a slot, the GPU's own copy, which later draws, dispatches and vertex fetches
//    use. The CPU writes such buffers too (the game resets a list the GPU fills), so the two are merged by word: what
//    the CPU changed since the last merge goes into the slot in GPU order before its next use, and after each storing
//    dispatch the slot is copied to a readback area; once that submission is done, the words the GPU changed go to
//    guest memory (gmir_writeback: at the game's fence waits).
// A compute dispatch's uniform buffers are in its table too (read only): the light culling reads its parameters
// through pointers the driver constants hand it. Anything outside the table reads 0 and drops its stores.
// NXGLUE_DEBUG_FEATURE=gmem_mirror=0: off (reads return zero, as before); NXGLUE_DEBUG_TEST=no_host_import=1 (device.c) tests it on any GPU.
// GFXHOST_GMEM_MIRROR_MB (default 96): the buffer's size. [0, GMIR_RING), two thirds of it: the read-only copies (a
// range over a quarter of that never fits there: it reads zero); the rest: the slots of storing dispatches (a slot
// needs its copy plus 1-4 readbacks). One game stores to a 17 MB and a 6 MB range next to its 10 MB light lists:
// at 96 MB those stores were lost and the 17 MB range's readers read zero.
uint64_t gmir_size(void) {
    static uint64_t size;
    if (!size) {
        const char *e = gfxhost__getenv("GFXHOST_GMEM_MIRROR_MB");
        long mb = e ? atol(e) : 96;
        size = (uint64_t)(mb < 96 ? 96 : mb > 2048 ? 2048 : mb) << 20;
    }
    return size;
}
#define GMIR_RING ((gmir_size() / 3 * 2) & ~0xFFFFull)
#define GMIR_SLOTS 128
#define GMIR_RB 4                // readbacks of a slot in flight (at most: a big range gets fewer, down to 1, so its
                                 // copy plus readbacks fit the slot area - gmir_slot_place)
#define GMIR_FIFO 4096
typedef struct {
    uint64_t lo, hi, off;              // guest range (word-aligned) and its copy's offset in gmir_buf
    uint64_t gpu_seq, last_use;        // last submission that stored to it / used it
    uint64_t checked_seq;              // submission whose CPU changes went in (gmir_cpu_changes: once each)
    uint8_t *base;                     // guest memory as of the last merge
    uint64_t rb_off[GMIR_RB], rb_seq[GMIR_RB];  // readback areas: the slot after a storing dispatch, until merged
    uint8_t *rb_base[GMIR_RB];         // ... and the base each started from
    uint8_t *rb_cpu[GMIR_RB];          // (NXGLUE_DEBUG_FEATURE=overlap_safety=724) ... and a bit per word whose CPU change went into the
                                       // slot after that readback (gmir_cpu_run)
    int nrb;                           // readback areas this slot has (GMIR_RB, fewer for a big range)
    bool used;
} GmirSlot;
VkBuffer gmir_buf;
static VmaAllocation gmir_mem;
static uint8_t *gmir_ptr;
pthread_mutex_t gmir_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint64_t lo, hi, seq; } gmir_fifo[GMIR_FIFO];  // ring allocations in order
static int gmir_fh, gmir_ft;
static uint64_t gmir_head;
static GmirSlot gmir_slot[GMIR_SLOTS];
// Each slot's guest range again, packed (16 bytes a slot, the whole table in 2 KB): the lookups made for every bound
// vertex / index stream (gmir_direct) and dispatch range (gmir_place_locked) scan this instead of the 192-byte slots,
// whose scan touched three cache lines a slot and cost 4-17 % of the translator thread (lib-pgo profiles 12-02).
// hi 0: no slot (a hit is still checked against the slot itself). Written where a slot is made (gmir_place_locked)
// and dropped (gmir_slot_drop), gmir_lock held.
static struct { uint64_t lo, hi; } gmir_rng[GMIR_SLOTS];
static GmirSlot *gmir_stored[16];  // the slots the dispatch being recorded stores to (gmir_after_dispatch)
static int gmir_nstored;
static struct { uint64_t lo, hi, seq, off; } gmir_memo[64];  // this submission's read-only copies
static int gmir_memo_at;

bool gmir_on(void) {
    static int on = -1;
    if (on < 0) {
        if (!g_vk.dev) return false;  // (not decided before the device)
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_mirror");
        on = (!g_vk.host_import || !gfxhost__whole_heap()) && gfxhost__env_on("NXGLUE_DEBUG_FEATURE:gmem", 1) && (!e || atoi(e) != 0);
#ifdef __linux__
        // The heap as the driver's memory: shaders read it directly, no copies - decided on the heap itself, made now
        // (else right after this, in backend_guest_heap_prepare, still before any game thread). If it fails, copies.
        if (on && heap_dmabuf_wanted()) {
            guest_heap_dmabuf();
            if (gmem_dmabuf) {
                on = 0, gmir_driver_heap = true;
                LOG("[vk] shader global memory: the heap as driver memory, no copies\n");
                return on;
            }
            LOG("[vk] shader global memory: the heap couldn't be driver memory (see above), copies instead\n");
        }
#endif
        if (on) LOG("[vk] shader global memory: copies of the bound buffers (no host memory import here)\n");
        else if (!g_vk.host_import) LOG("[vk] shader global memory: no host memory import and no copies: reads return zero\n");
    }
    return on;
}

void gmir_init(void) {
    if (gmir_buf) return;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = GMIR_SIZE,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                      VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    VmaAllocationInfo info;
    VK_CHECK(vmaCreateBuffer(g_vk.vma, &bi, &ai, &gmir_buf, &gmir_mem, &info));
    gmir_ptr = info.pMappedData;
    gfxhost__ring_cap(GFXHOST_RING_GMIR, GMIR_FIFO - 1);
    VkMemoryPropertyFlags fl;
    vmaGetMemoryTypeProperties(g_vk.vma, info.memoryType, &fl);
    LOG("[vk] shader global memory copies: %llu MB, memory type %u (%s%s)\n", (unsigned long long)(GMIR_SIZE >> 20), info.memoryType,
        fl & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local, " : "", fl & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "cached" : "uncached");
}

// size bytes of the read-only ring for the pending submission (waits for older submissions still reading that part);
// ~0: no room (too big, or this submission's own copies fill it)
static uint64_t gmir_ring_alloc(uint64_t size) {
    size = (size + 255) & ~255ull;
    if (size > GMIR_RING / 4) { gfxhost__ring_nofit(GFXHOST_RING_GMIR); return ~0ull; }
    uint64_t pending = vk_pending_seq(), wait = 0;
    VkDone d = vk_done_begin();
    while (gmir_ft != gmir_fh && vk_done(&d, gmir_fifo[gmir_ft].seq)) gmir_ft = (gmir_ft + 1) % GMIR_FIFO;
    if ((gmir_fh + 1) % GMIR_FIFO == gmir_ft) { gfxhost__ring_nofit(GFXHOST_RING_GMIR); return ~0ull; }
    if (gmir_head + size > GMIR_RING) gmir_head = 0;
    uint64_t lo = gmir_head, hi = lo + size;
    for (int i = gmir_ft; i != gmir_fh; i = (i + 1) % GMIR_FIFO) {
        if (gmir_fifo[i].hi <= lo || hi <= gmir_fifo[i].lo || vk_done(&d, gmir_fifo[i].seq)) continue;
        if (gmir_fifo[i].seq >= pending) { gfxhost__ring_nofit(GFXHOST_RING_GMIR); return ~0ull; }
        if (gmir_fifo[i].seq > wait) wait = gmir_fifo[i].seq;
    }
    if (wait) {
        wait_why = "gmem copies ring";
        uint64_t w0 = gfxhost__now_ns();
        vk_wait_seq(wait);
        gfxhost__ring_full(GFXHOST_RING_GMIR, gfxhost__now_ns() - w0);
    }
    gmir_fifo[gmir_fh].lo = lo, gmir_fifo[gmir_fh].hi = hi, gmir_fifo[gmir_fh].seq = pending;
    gmir_fh = (gmir_fh + 1) % GMIR_FIFO;
    gmir_head = hi;
    gfxhost__ring_use(GFXHOST_RING_GMIR, (uint64_t)((gmir_fh - gmir_ft + GMIR_FIFO) % GMIR_FIFO));  // (entries in flight)
    return lo;
}

static uint64_t gmir_stride(const GmirSlot *m) { return (m->hi - m->lo + 255) & ~255ull; }
static uint64_t gmir_slot_end(const GmirSlot *m) { return m->off + (uint64_t)(m->nrb + 1) * gmir_stride(m); }

// ---- gmir_merge_words (tests/core/test_vulkan_overlap_safety.py)
// One readback of n words merged into guest memory. gpu: the readback; was: the base it started from (the slot when its
// dispatch began); base: the slot's words in GPU order as far as this side knows; newer: the bases of this slot's later
// readbacks (they started from an older base). st: [0] GPU words written to guest memory, [1] GPU words dropped because
// the CPU wrote the word and its write is not in the slot yet, [2] ... because the CPU's write followed in the slot.
// flags & OVS_MERGE off (v0.2.1, the overlap off): every word the GPU changed goes to guest memory - right while the
// game waits for each fence before it writes again. On (the overlap: the game is told a fence is done one submission
// early and writes the next frame's words before this lands), a three-way merge where the CPU wins, as if its write came
// after the GPU's (it did, in the game's order): a GPU word goes to guest memory only if the CPU hasn't written it since
//  - base != was: a later gmir_cpu_changes put the CPU's word into the slot (after this dispatch in GPU order), or
//  - guest != base: not in the slot yet; base takes the GPU's word, so the next gmir_cpu_changes copies the CPU's over it
// and the store is a compare-and-swap against base: the game's threads run during a merge, and a CPU store landing
// between a plain compare and the store would be lost. mark (OVS_MARKS, else NULL): a bit per word the CPU's change went
// into the slot after this readback, instead of base != was: also a word changed and changed back (0 -> 7 -> 0).
// (A CPU write of the very value the word had can't be told from no write.) GMIR_RACE_HOOK: a test's CPU store there.
#ifndef GMIR_RACE_HOOK
#define GMIR_RACE_HOOK(w) ((void)0)
#endif
static void gmir_merge_words(unsigned flags, uint64_t n, const uint32_t *gpu, const uint32_t *was, const uint8_t *mark,
                             uint32_t *guest, uint32_t *base, uint32_t *const *newer, int nn, uint64_t st[3]) {
    for (uint64_t w = 0; w < n; w++) {
        uint32_t g = gpu[w], b = was[w];
        if (g == b) continue;
        if (!(flags & OVS_MERGE)) {  // (the GPU's word wins)
            guest[w] = base[w] = g;
            for (int j = 0; j < nn; j++) newer[j][w] = g;
            st[0]++;
            continue;
        }
        if (mark) {
            if (mark[w >> 3] >> (w & 7) & 1) { st[2]++; continue; }  // (the CPU's word followed in the slot)
            for (int j = 0; j < nn; j++) newer[j][w] = g;
        } else {
            for (int j = 0; j < nn; j++) if (newer[j][w] == b) newer[j][w] = g;  // (no CPU change went in between)
            if (base[w] != b) { st[2]++; continue; }  // (the CPU's word followed in the slot)
        }
        uint32_t expect = base[w];
        GMIR_RACE_HOOK(w);
        bool kept = !__atomic_compare_exchange_n(&guest[w], &expect, g, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        base[w] = g;
        st[kept ? 1 : 0]++;
    }
}
// ---- end gmir_merge_words
static uint64_t gms_rb, gms_words, gms_cpu_pending, gms_cpu_after;  // (gmir_lock; ovs_stats) per stats period

// The readbacks whose submission is done, oldest first per slot: the words the GPU changed, into guest memory (gmir_lock)
static void gmir_merge_locked(void) {
    VkDone d = vk_done_begin();
    unsigned flags = ovs_flags();
    for (int i = 0; i < GMIR_SLOTS; i++) {
        GmirSlot *m = &gmir_slot[i];
        if (!m->used) continue;
        for (;;) {
            int k = -1;
            for (int j = 0; j < GMIR_RB; j++)
                if (m->rb_seq[j] && (k < 0 || m->rb_seq[j] < m->rb_seq[k]) && vk_done(&d, m->rb_seq[j])) k = j;
            if (k < 0) break;
            uint64_t n = (m->hi - m->lo) / 4;
            vmaInvalidateAllocation(g_vk.vma, gmir_mem, m->rb_off[k], n * 4);
            const uint32_t *gpu = (const uint32_t *)(gmir_ptr + m->rb_off[k]), *was = (const uint32_t *)m->rb_base[k];
            uint32_t *guest = (uint32_t *)(uintptr_t)m->lo, *base = (uint32_t *)m->base;
            // the newer readbacks started from an older base: what this one brings in is theirs too, or they'd take
            // these words for GPU changes again and undo what the CPU wrote in between
            uint32_t *newer[GMIR_RB];
            int nn = 0;
            for (int j = 0; j < GMIR_RB; j++)
                if (j != k && m->rb_seq[j] > m->rb_seq[k]) newer[nn++] = (uint32_t *)m->rb_base[j];
            uint64_t st[3] = {0, 0, 0};
            gmir_merge_words(flags, n, gpu, was, (flags & OVS_MARKS) ? m->rb_cpu[k] : NULL, guest, base, newer, nn, st);
            gms_words += st[0], gms_cpu_pending += st[1], gms_cpu_after += st[2], gms_rb++;
            m->rb_seq[k] = 0;
        }
    }
}

void gmir_writeback(void) {
    xfb_writeback();  // (transform feedback captures: the same moments)
    if (!gmir_buf) return;
    pthread_mutex_lock(&gmir_lock);
    gmir_merge_locked();
    pthread_mutex_unlock(&gmir_lock);
}

static bool gmir_slot_idle(const GmirSlot *m, uint64_t done) {
    bool busy = m->last_use > done;
    for (int j = 0; j < GMIR_RB; j++) busy |= m->rb_seq[j] != 0;
    return m->used && !busy;
}
static void gmir_slot_drop(GmirSlot *m) {
    gmir_rng[m - gmir_slot].lo = gmir_rng[m - gmir_slot].hi = 0;
    free(m->base);
    for (int j = 0; j < GMIR_RB; j++) free(m->rb_base[j]), free(m->rb_cpu[j]);
    memset(m, 0, sizeof *m);
}
// Idle slots unused since before submission `before` go; none of those and lru: the least recently used idle one
static bool gmir_slot_reclaim(uint64_t before, bool lru) {
    uint64_t done = vk_completed_seq();
    GmirSlot *oldest = NULL;
    bool any = false;
    for (int i = 0; i < GMIR_SLOTS; i++) {
        GmirSlot *m = &gmir_slot[i];
        if (!gmir_slot_idle(m, done)) continue;
        if (m->last_use < before) gmir_slot_drop(m), any = true;
        else if (!oldest || m->last_use < oldest->last_use) oldest = m;
    }
    if (!any && lru && oldest) gmir_slot_drop(oldest), any = true;
    return any;
}
// Room for a slot of size bytes and its readbacks after the ring: first fit
static uint64_t gmir_slot_place(uint64_t size, int nrb) {
    size = (uint64_t)(nrb + 1) * ((size + 255) & ~255ull);
    for (uint64_t at = GMIR_RING; at + size <= GMIR_SIZE;) {
        bool clash = false;
        for (int i = 0; i < GMIR_SLOTS && !clash; i++) {
            GmirSlot *m = &gmir_slot[i];
            if (m->used && m->off < at + size && at < gmir_slot_end(m)) at = gmir_slot_end(m), clash = true;
        }
        if (!clash) return at;
    }
    return ~0ull;
}

// ---- gmir_cpu_runs (tests/core/test_vulkan_copy_sync.py)
// The runs of words where guest differs from base, each passed to emit(w, count) and then made the new base. Small gaps
// (under 16 words) between two runs join into one when !exact: fewer copies. exact: no gap is joined - the slot holds
// the GPU's stores in those words, which neither guest nor base has. Returns whether there was a run.
typedef void (*gmir_emit_fn)(void *ctx, uint64_t w, uint64_t count);
static bool gmir_cpu_runs(const uint32_t *guest, uint32_t *base, uint64_t n, bool exact, gmir_emit_fn emit, void *ctx) {
    bool any = false;
    for (uint64_t w = 0; w < n;) {
        if (guest[w] == base[w]) { w++; continue; }
        uint64_t e = w;
        while (e < n && (guest[e] != base[e] || (!exact && e + 16 < n && memcmp(guest + e, base + e, 64)))) e++;  // (small gaps join)
        emit(ctx, w, e - w);
        memcpy(base + w, guest + w, (e - w) * 4);
        any = true;
        w = e;
    }
    return any;
}
// ---- end gmir_cpu_runs
typedef struct { GmirSlot *m; VkCommandBuffer cb; uint8_t *mark[GMIR_RB]; int nm; } GmirRunCtx;
static void gmir_cpu_run(void *ctx, uint64_t w, uint64_t count) {
    GmirRunCtx *cx = ctx;
    for (int j = 0; j < cx->nm; j++)  // (OVS_MARKS: these words come after the readbacks in flight, in GPU order)
        for (uint64_t x = w; x < w + count; x++) cx->mark[j][x >> 3] |= (uint8_t)(1u << (x & 7));
    VkSpan sp = vk_transient_copy((const uint32_t *)(uintptr_t)cx->m->lo + w, count * 4, 16);
    VkBufferCopy c = {sp.off, cx->m->off + w * 4, count * 4};
    rec_CmdCopyBuffer(cx->cb, sp.buf, gmir_buf, 1, &c);
    stat_upload_bytes += count * 4;
}

// What the CPU changed in a slot's range since the last merge, into the slot, recorded on cb; once a submission
// (the draws of a list see guest memory as of their recording, like every other copy) (gmir_lock)
static void gmir_cpu_changes(GmirSlot *m, VkCommandBuffer cb) {
    uint64_t n = (m->hi - m->lo) / 4, pending = vk_pending_seq();
    if (m->checked_seq == pending) return;
    m->checked_seq = pending;
    const uint32_t *guest = (const uint32_t *)(uintptr_t)m->lo;
    uint32_t *base = (uint32_t *)m->base;
    if (!memcmp(guest, base, n * 4)) return;
    // Readbacks still to be merged: the slot holds GPU stores that base (and guest) do not have yet, so a gap joined
    // between two changed runs would put guest's stale words over them (LASRecomp #724): only the changed words go then.
    bool exact = false;
    for (int j = 0; j < GMIR_RB; j++) exact |= m->rb_seq[j] != 0;
    GmirRunCtx cx = {m, cb, {0}, 0};
    // (OVS_MARKS) the readbacks in flight from earlier submissions: the words copied in now follow them in GPU order
    // (this submission's own dispatches come after this: once a submission, before them)
    if (ovs_flags() & OVS_MARKS)
        for (int j = 0; j < GMIR_RB; j++)
            if (m->rb_seq[j] && m->rb_seq[j] < pending && m->rb_cpu[j]) cx.mark[cx.nm++] = m->rb_cpu[j];
    if (gmir_cpu_runs(guest, base, n, exact, gmir_cpu_run, &cx)) BAR_FULL(cb, B_D6);
}

// Where guest range [lo, hi) (word-aligned) sits in gmir_buf for the draw or dispatch being recorded (gmir_lock held):
// the GPU's own copy where a storing dispatch made one, else this submission's read-only copy (made now); ~0 when it
// doesn't fit. store && !ro: a dispatch that stores there (a slot of its own; gmir_stored). cb as gmir_table's.
uint64_t gmir_place_locked(int stage, uint64_t lo, uint64_t hi, bool store, bool ro, VkCommandBuffer cb, uint64_t pending) {
    uint64_t off = ~0ull;
    GmirSlot *slot = NULL;
    for (int k = 0; k < GMIR_SLOTS && !slot; k++)
        if (gmir_rng[k].hi && gmir_rng[k].lo <= lo && hi <= gmir_rng[k].hi && gmir_slot[k].used && gmir_slot[k].lo <= lo &&
            hi <= gmir_slot[k].hi) slot = &gmir_slot[k];
    if (!slot && store && !ro) {  // a new GPU copy, starting from the CPU's
        // (slots unused for ~600 submissions make room first - a level's buffers, gone; full: the least recently
        // used idle one goes - some dispatches store to small buffers at a new address each frame)
        if (pending > 600) gmir_slot_reclaim(pending - 600, false);
        // (a range too big for GMIR_RB readbacks - one game's 10 MB light lists: (4 + 1) x 10 MB > the 32 MB slot
        // area, so every store was lost and the lists' readers looped to their guard - takes fewer, down to one: a
        // storing dispatch then waits for the previous readback's submission when it is still in flight)
        int k = 0, nrb = GMIR_RB;
        uint64_t at = ~0ull;
        for (int tries = 0; tries < 8; tries++) {
            for (k = 0; k < GMIR_SLOTS && gmir_slot[k].used; k++) {}
            if (k < GMIR_SLOTS)
                for (nrb = GMIR_RB; nrb >= 1 && (at = gmir_slot_place(hi - lo, nrb)) == ~0ull; nrb--) {
                    if (nrb == GMIR_RB && (uint64_t)(GMIR_RB + 1) * ((hi - lo + 255) & ~255ull) <= GMIR_SIZE - GMIR_RING &&
                        tries < 7) break;  // (would fit once idle slots go: reclaim before cutting its readbacks)
                }
            if (at != ~0ull) break;
            if (!gmir_slot_reclaim(0, true)) {
                if (k < GMIR_SLOTS)  // (nothing left to reclaim: fewer readbacks after all)
                    for (nrb = GMIR_RB; nrb >= 1 && (at = gmir_slot_place(hi - lo, nrb)) == ~0ull; nrb--) {}
                break;
            }
        }
        if (at != ~0ull) {
            slot = &gmir_slot[k];
            *slot = (GmirSlot){.lo = lo, .hi = hi, .off = at, .used = true, .base = malloc(hi - lo), .nrb = nrb};
            gmir_rng[k].lo = lo, gmir_rng[k].hi = hi;
            bool marks = (ovs_flags() & OVS_MARKS) != 0;
            if (nrb < GMIR_RB) {
                static int nlog;
                if (nlog++ < 20) LOG("[vk] gmem copies: slot for %llx+%llx with %d readback area%s (of %d)\n", (unsigned long long)lo,
                                     (unsigned long long)(hi - lo), nrb, nrb == 1 ? "" : "s", GMIR_RB);
            }
            for (int j = 0; j < nrb; j++) {
                slot->rb_off[j] = at + (uint64_t)(j + 1) * gmir_stride(slot), slot->rb_base[j] = malloc(hi - lo);
                if (marks) slot->rb_cpu[j] = calloc((hi - lo) / 32 + 1, 1);
            }
            memcpy(slot->base, (const void *)(uintptr_t)lo, hi - lo);
            memcpy(gmir_ptr + at, slot->base, hi - lo);
            vmaFlushAllocation(g_vk.vma, gmir_mem, at, hi - lo);
            slot->checked_seq = pending;
            stat_upload_bytes += hi - lo;
        } else {
            static int nlog;
            if (nlog++ < 20) LOG("[vk] gmem copies: no slot for %llx+%llx: its stores are lost\n", (unsigned long long)lo,
                                 (unsigned long long)(hi - lo));
        }
    }
    if (slot) {
        if (cb) gmir_cpu_changes(slot, cb);
        else if (slot->gpu_seq < pending) gmir_cpu_changes(slot, vk_upload_cmd());
        off = slot->off + (lo - slot->lo);
        slot->last_use = pending;
        if (store && !ro && gmir_nstored < 16) gmir_stored[gmir_nstored++] = slot;
    } else {
        for (int k = 0; k < 64 && off == ~0ull; k++)  // (the same range again in this submission: its copy)
            if (gmir_memo[k].seq == pending && gmir_memo[k].lo == lo && gmir_memo[k].hi == hi) off = gmir_memo[k].off;
        if (off == ~0ull) {
            off = gmir_ring_alloc(hi - lo);
            if (off == ~0ull) {  // (limit_stats.h: a full FIFO is told apart from the other reasons here, not in the allocator)
                if ((gmir_fh + 1) % GMIR_FIFO == gmir_ft) gfxhost__lim_hit(GFXHOST_LIM_GMIR_FIFO, "gmem copies FIFO (GMIR_FIFO 4096): a range reads zero and its GPU stores are lost");
                else gfxhost__lim_count(GFXHOST_LIM_GMIR_NOFIT);
                static int nlog;
                if (nlog++ < 20) LOG("[vk] gmem copies: stage %d range %llx+%llx doesn't fit: reads zero\n", stage,
                                     (unsigned long long)lo, (unsigned long long)(hi - lo));
                return ~0ull;
            }
            memcpy(gmir_ptr + off, (const void *)(uintptr_t)lo, hi - lo);
            vmaFlushAllocation(g_vk.vma, gmir_mem, off, hi - lo);
            stat_upload_bytes += hi - lo;
            gmir_memo[gmir_memo_at].lo = lo, gmir_memo[gmir_memo_at].hi = hi, gmir_memo[gmir_memo_at].seq = pending;
            gmir_memo[gmir_memo_at].off = off;
            gmir_memo_at = (gmir_memo_at + 1) % 64;
        }
    }
    return off;
}

// NXGLUE_DEBUG_FEATURE=gmem_ssbo_outside (default on; =0 off): ranges outside the heap go in the table too (gmir_table)
#define GMIR_OUTSIDE_MAX (1u << 20)  // (the largest range outside the heap that gmir_table copies)
static bool gmir_outside_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:gmem_ssbo_outside");
        on = !e || atoi(e) != 0;
    }
    return on;
}

// The address table of a stage's storage buffers (gmap_tab's layout) for the draw or dispatch being recorded. store: a
// dispatch that stores (its slots go to gmir_stored). cb: where CPU changes to slots can be recorded now (outside a
// render pass), or NULL (a draw: the submission's upload buffer, while no dispatch of this submission stored there).
void gmir_table(int stage, bool store, VkCommandBuffer cb, uint32_t *tab) {
    gmir_init();
    memset(tab, 0, sizeof(uint32_t) * (GMAP_MAX + 1) * 4);
    if (store) gmir_nstored = 0;
    struct { uint64_t lo, hi; bool ro; } r[34];
    int n = 0, m = 0;
    for (int pass = 0; pass < 2; pass++) {  // (with the uniform buffers; too many ranges: the storage buffers alone)
        n = 0;
        for (int i = 0; i < (stage == 5 && !pass ? 34 : 16); i++) {
            bool ubo = i >= 16;
            Range b = ubo ? st.ubuf[5][i - 16] : sbufs(stage)[i];
            if (!b.addr || !b.size) continue;
            if (b.addr < HEAP_BASE || b.addr + b.size > HEAP_BASE + HEAP_MAX) {
                // memory the port maps outside the heap (one game maps its GPU memory with MapPhysicalMemory in the
                // alias region): copied and stored back like a heap range - the table's offsets are 64-bit (.w the
                // high word, translate.c gfind) - as a storage slot outside the heap is (exec_bind.c gss_prepare,
                // NXGLUE_DEBUG_FEATURE=gmem_ssbo_outside: =0, reads zero as before). The game bound it, so it is mapped.
                static int nlog;
                // (a range over GMIR_OUTSIDE_MAX stays out, as before: one game binds two 16 MB ranges there to a storing
                //  dispatch every frame; no slot fits them (stores lost anyway) and their whole-range ring copies cost
                //  32 MB of memcpy per frame on the submitting thread, +2.8 ms/frame - research/gmem-alias-split-20261202.md)
                if (gmir_outside_on() && b.size > GMIR_OUTSIDE_MAX) {
                    static int nbig;
                    if (!ubo && nbig++ < 4)
                        LOG("[vk] gmem copies: stage %d buffer %d %llx+%llx outside the heap, over %u KB: reads zero\n", stage, i,
                            (unsigned long long)b.addr, (unsigned long long)b.size, GMIR_OUTSIDE_MAX >> 10);
                    continue;
                }
                if (!gmir_outside_on()) {
                    if (!ubo && nlog++ < 20)
                        LOG("[vk] gmem copies: stage %d buffer %d %llx+%llx outside the heap: reads zero\n", stage, i,
                            (unsigned long long)b.addr, (unsigned long long)b.size);
                    continue;
                }
                if (!nlog++)
                    LOG("[vk] gmem copies: stage %d %s %d %llx+%llx outside the heap: copied (NXGLUE_DEBUG_FEATURE=gmem_ssbo_outside)\n", stage,
                        ubo ? "uniform buffer" : "buffer", ubo ? i - 16 : i, (unsigned long long)b.addr, (unsigned long long)b.size);
            }
            uint64_t lo = b.addr & ~3ull, hi = (b.addr + b.size + 3) & ~3ull;
            int k = n++;
            while (k > 0 && r[k - 1].lo > lo) { r[k] = r[k - 1]; k--; }  // (insertion sort by start)
            r[k].lo = lo, r[k].hi = hi, r[k].ro = ubo;
        }
        m = 0;
        for (int i = 0; i < n; i++) {
            if (m && r[i].lo < r[m - 1].hi) { if (r[i].hi > r[m - 1].hi) r[m - 1].hi = r[i].hi; r[m - 1].ro &= r[i].ro; }
            else r[m++] = r[i];
        }
        if (m <= GMAP_MAX) break;
    }
    if (m > GMAP_MAX) m = GMAP_MAX;
    uint64_t pending = vk_pending_seq();
    pthread_mutex_lock(&gmir_lock);
    int out = 0;
    for (int i = 0; i < m; i++) {
        uint64_t lo = r[i].lo, hi = r[i].hi, off = ~0ull;
        off = gmir_place_locked(stage, lo, hi, store, r[i].ro, cb, pending);
        if (off == ~0ull) continue;
        tab[out * 4 + 0] = (uint32_t)(lo - HEAP_BASE);
        tab[out * 4 + 1] = (uint32_t)(hi - lo);
        tab[out * 4 + 2] = (uint32_t)(off >> 2);
        tab[out * 4 + 3] = (uint32_t)((lo - HEAP_BASE) >> 32);  // (0 inside the heap; a range outside: its high word)
        out++;
    }
    pthread_mutex_unlock(&gmir_lock);
    tab[GMAP_MAX * 4] = (uint32_t)out;
}

// After a storing dispatch: its slots copied to readback areas (merged into guest memory once done)
void gmir_after_dispatch(VkCommandBuffer cb) {
    if (!gmir_nstored) return;
    uint64_t pending = vk_pending_seq();
    BAR_FULLM(cb, B_D6, "lib: gmem mirror after dispatch");
    pthread_mutex_lock(&gmir_lock);
    for (int i = 0; i < gmir_nstored; i++) {
        GmirSlot *m = gmir_stored[i];
        bool dup = false;
        for (int j = 0; j < i; j++) dup |= gmir_stored[j] == m;
        if (dup || !m->used) continue;
        int k = -1;
        for (int j = 0; j < m->nrb; j++) if (m->rb_seq[j] == pending) k = j;  // (again this submission: the same area)
        while (k < 0) {
            for (int j = 0; j < m->nrb && k < 0; j++) if (!m->rb_seq[j]) k = j;
            if (k >= 0) break;
            uint64_t oldest = ~0ull;  // (all in flight: the oldest must be done and merged first)
            for (int j = 0; j < m->nrb; j++) if (m->rb_seq[j] < oldest) oldest = m->rb_seq[j];
            if (oldest >= pending) break;
            pthread_mutex_unlock(&gmir_lock);
            wait_why = "gmem copies readback";
            vk_wait_seq(oldest);
            pthread_mutex_lock(&gmir_lock);
            gmir_merge_locked();
        }
        if (k < 0) continue;
        if (m->rb_seq[k] != pending) {
            memcpy(m->rb_base[k], m->base, m->hi - m->lo);
            if (m->rb_cpu[k]) memset(m->rb_cpu[k], 0, (m->hi - m->lo) / 32 + 1);
        }
        VkBufferCopy c = {m->off, m->rb_off[k], m->hi - m->lo};
        rec_CmdCopyBuffer(cb, gmir_buf, gmir_buf, 1, &c);
        m->rb_seq[k] = pending;
        m->gpu_seq = pending;
    }
    gmir_nstored = 0;
    pthread_mutex_unlock(&gmir_lock);
    BAR_FULLM(cb, B_D6, "lib: gmem mirror after dispatch (end)");
}

uint64_t prof_gmir_lookups, prof_gmir_skips;  // (NXGLUE_DEBUG_LOG=prof, gmir_lock) gmir_direct calls, slots passed over on the packed range alone
// (guest_direct) vertex / index data a slot holds: the GPU's copy (the game fills some vertex buffers by compute)
bool gmir_direct(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (!gmir_buf) return false;
    bool hit = false;
    uint64_t skips = 0;
    pthread_mutex_lock(&gmir_lock);
    for (int k = 0; k < GMIR_SLOTS && !hit; k++) {
        if (!gmir_rng[k].hi || addr < gmir_rng[k].lo || addr + size > gmir_rng[k].hi) { skips++; continue; }   // (packed: see gmir_rng)
        GmirSlot *m = &gmir_slot[k];
        if (!m->used || addr < m->lo || addr + size > m->hi) continue;
        uint64_t pending = vk_pending_seq();
        if (m->gpu_seq < pending) gmir_cpu_changes(m, vk_upload_cmd());  // (what the CPU wrote there too)
        m->last_use = pending;
        *buf = gmir_buf, *off = m->off + (addr - m->lo);
        hit = true;
    }
    prof_gmir_lookups++, prof_gmir_skips += skips;
    pthread_mutex_unlock(&gmir_lock);
    return hit;
}

// A reboot (GPU idle): the guest memory behind every slot is replaced
void gmir_reset(void) {
    pthread_mutex_lock(&gmir_lock);
    for (int i = 0; i < GMIR_SLOTS; i++) if (gmir_slot[i].used) gmir_slot_drop(&gmir_slot[i]);
    gmir_fh = gmir_ft = 0;
    gmir_head = 0;
    memset(gmir_memo, 0, sizeof gmir_memo);
    gmir_nstored = 0;
    pthread_mutex_unlock(&gmir_lock);
}

// ---- vertex / index cache
// Reading vertex / index data in place from the imported heap crosses PCIe for every vertex fetched on a discrete GPU
// (outdoors at 3x internal resolution on an RTX 3080 Ti: ~0.7-1.9 ms of GPU a frame; more on PCIe 3.0), and copying it
// per draw instead moves about as much onto the CPU. So each range bound for drawing gets a device-local copy, refreshed
// only where the CPU wrote since (the OS's page write tracking, gfxhost__written_pages, asked at submission: vc_flush): one
// sequential GPU copy of the written pages in the submission's upload buffer (which completes before its draws) instead
// of fetches across the bus. Overlapping ranges are separate entries; the per-page generation keeps them all current.
// Pages the GPU writes itself (a compute dispatch's copy-back, gfast_finish) are never cached: draws over them read the
// heap in place as before, and so does everything when the OS gives no write tracking. NXGLUE_DEBUG_FEATURE=vcache=0: off.
// NXGLUE_DEBUG_TUNE=vcache_mb (default 768): the device-local bytes kept; the least recently used go first.
// NXGLUE_DEBUG_TUNE=vcache_max_range_mb (default 64): larger bound ranges are read in place. NXGLUE_DEBUG_FEATURE=device_budgets=1: both
// defaults from the device's memory budget (mem_budgets below).
static uint64_t vc_budget = 768ull << 20, vc_max_range = 64ull << 20;
// NXGLUE_DEBUG_TUNE=vcache_entries (default 8192, a power of two, 1024 to 65536; open addressing, 16 probes): the entries; a range
// whose probes find no free or droppable entry is copied again. NXGLUE_DEBUG_TUNE=vcache_dead (default 1024, 64 to 65536): dropped
// buffers waiting for the GPU to finish with them; full, a drop waits for the GPU (a stall). Allocated once, when the
// cache turns on (no allocation on the draw path). NXGLUE_DEBUG_FEATURE=device_budgets=1: entries from the budget (one per 64 KB of
// it, 8192 to 65536), dead buffers 1/8 of the entries (1024 up).
uint32_t vc_cap = 8192;
static uint32_t vc_dead_cap = 1024;

// ---- fixed limits: counters and one rate-limited log line each (fixed-limits census 11-27), so a slow path a limit
// sends work to shows in the logs. Counted since start; "[vk] limits since start:" each stats window they change.
static uint64_t lim_mir_budget, lim_mir_evicted, lim_mir_table, lim_over_win, lim_over_copied, lim_vc_evicted,
    lim_vc_refused, lim_vc_range, lim_vc_range_bytes, lim_vc_probe, lim_vc_probe_drop, lim_vc_dead_waits, lim_vc_dead_wait_ns;
static bool lim_log(uint64_t n) { return n && !(n & (n - 1)); }  // (the 1st, 2nd, 4th, 8th ... hit)

// Memory budgets (NXGLUE_DEBUG_FEATURE=device_budgets, read once): 0 (default) the fixed numbers (region mirrors 96 MB, vertex
// cache 768 MB, its ranges up to 64 MB); =1 derived from the driver's budget of the largest device-local heap
// (VK_EXT_memory_budget through VMA; without it VMA's estimate): region mirrors 1/48 of it (96 to 512 MB; their CPU
// shadows take as much host memory again), the vertex cache 1/8 (256 to 2048 MB), its ranges 1/8 of that (32 to
// 256 MB). The explicit settings win over both. The other mode's numbers are logged too, for comparison.
static int bud_dev = -1;
static uint64_t bud_mir = 96ull << 20;
static uint64_t bud_clamp(uint64_t v, uint64_t lo, uint64_t hi) { v &= ~((1ull << 20) - 1); return v < lo ? lo : v > hi ? hi : v; }
static void mem_budgets(void) {
    if (bud_dev >= 0) return;
    const char *d = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:device_budgets");
    bud_dev = d && atoi(d) != 0;
    uint64_t heap = 0;
    uint32_t hi = 0;
    if (g_vk.vma) {
        const VkPhysicalDeviceMemoryProperties *mp;
        vmaGetMemoryProperties(g_vk.vma, &mp);
        VmaBudget b[VK_MAX_MEMORY_HEAPS];
        vmaGetHeapBudgets(g_vk.vma, b);
        for (uint32_t i = 0; i < mp->memoryHeapCount; i++)
            if ((mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && b[i].budget > heap) heap = b[i].budget, hi = i;
    }
    const uint64_t MB = 1ull << 20;
    uint64_t dm = heap ? bud_clamp(heap / 48, 96 * MB, 512 * MB) : 96 * MB, dv = heap ? bud_clamp(heap / 8, 256 * MB, 2048 * MB) : 768 * MB,
             dr = heap ? bud_clamp(dv / 8, 32 * MB, 256 * MB) : 64 * MB;
    uint64_t fm = bud_mir, fv = vc_budget, fr = vc_max_range;
    if (bud_dev) bud_mir = dm, vc_budget = dv, vc_max_range = dr;
    const char *v = gfxhost__getenv("NXGLUE_DEBUG_TUNE:vcache_mb"), *r = gfxhost__getenv("NXGLUE_DEBUG_TUNE:vcache_max_range_mb");
    if (v && atoi(v) > 0) vc_budget = (uint64_t)atoi(v) * MB;
    if (r && atoi(r) > 0) vc_max_range = (uint64_t)atoi(r) * MB;
    uint32_t de = 8192;  // (device: one entry per 64 KB of the budget)
    while (de < 65536 && (uint64_t)de * 65536 < vc_budget) de <<= 1;
    uint32_t fe = vc_cap, fd = vc_dead_cap, dd = de / 8 < 1024 ? 1024 : de / 8;
    if (bud_dev) vc_cap = de, vc_dead_cap = dd;
    const char *n = gfxhost__getenv("NXGLUE_DEBUG_TUNE:vcache_entries"), *k = gfxhost__getenv("NXGLUE_DEBUG_TUNE:vcache_dead");
    if (n && atoi(n) > 0) {
        uint32_t c = 1024;
        while (c < 65536 && c < (uint32_t)atoi(n)) c <<= 1;  // (a power of two: the hash masks it)
        vc_cap = c;
    }
    if (k && atoi(k) > 0) vc_dead_cap = atoi(k) < 64 ? 64 : atoi(k) > 65536 ? 65536 : (uint32_t)atoi(k);
    LOG("[vk] memory budgets: %s (device-local heap %u, budget %llu MB): region mirrors %llu MB, vertex cache %llu MB, ranges up to %llu MB "
        "(explicit settings win); %s: %llu / %llu / %llu MB\n", bud_dev ? "derived from the device" : "fixed", hi,
        (unsigned long long)(heap / MB), (unsigned long long)(bud_mir / MB), (unsigned long long)(vc_budget / MB),
        (unsigned long long)(vc_max_range / MB), bud_dev ? "fixed would be" : "derived (NXGLUE_DEBUG_FEATURE=device_budgets=1) would be",
        (unsigned long long)((bud_dev ? fm : dm) / MB), (unsigned long long)((bud_dev ? fv : dv) / MB), (unsigned long long)((bud_dev ? fr : dr) / MB));
    LOG("[vk] memory budgets: vertex cache tables %u entries, %u dead buffers; %s: %u / %u\n", vc_cap, vc_dead_cap,
        bud_dev ? "fixed would be" : "derived would be", bud_dev ? fe : de, bud_dev ? fd : dd);
}
VcEnt *vc_tab;  // (vc_cap entries)
static uint32_t *vc_pend;  // entries the pending submission draws from (vc_flush brings them up to date)
int vc_npend;
// The page tables are the change oracle's (chg.h): per heap page the generation of its last CPU write seen (stamped
// by the tracking queries and by the library's certain marks, vk_chg_mark) and whether the GPU writes it.
ChgTab chg;
uint32_t vc_epoch = 1;  // (epoch: bumped when pages turn GPU-written: entries check again)
uint64_t vc_bytes;
static struct VcDead { VkBuffer b; VmaAllocation m; uint64_t seq; } *vc_dead;  // (vc_dead_cap entries)
static int vc_ndead;
static int vc_on = -1;
// (profiler: draws served / read in place, bytes refreshed, write tracking queries, written pages seen, query time)
uint64_t prof_vc_hits, prof_vc_bypass, prof_vc_copied, prof_vc_queries, prof_vc_scan_pages, prof_vc_scan_ns;

void vc_free_dead(bool all) {
    VkDone d = vk_done_begin();
    int k = 0;
    for (int i = 0; i < vc_ndead; i++) {
        if (!all && !vk_done(&d, vc_dead[i].seq)) { vc_dead[k++] = vc_dead[i]; continue; }
        vmaDestroyBuffer(g_vk.vma, vc_dead[i].b, vc_dead[i].m);
    }
    vc_ndead = k;
}

static bool vc_drop(VcEnt *e) {  // (freed once the submissions that may read it are done)
    if (vc_ndead == (int)vc_dead_cap) {  // (full: wait for the GPU - a stall, counted)
        uint64_t t0 = gfxhost__now_ns();
        vk_wait_seq(vk_pending_seq() - 1);
        vc_free_dead(false);
        lim_vc_dead_wait_ns += gfxhost__now_ns() - t0;
        if (lim_log(++lim_vc_dead_waits))
            LOG("[vk] limits: vertex cache: %u dropped buffers waiting (NXGLUE_DEBUG_TUNE=vcache_dead), waited for the GPU (%llu waits, %.1f ms so far)\n",
                vc_dead_cap, (unsigned long long)lim_vc_dead_waits, lim_vc_dead_wait_ns / 1e6);
    }
    if (vc_ndead == (int)vc_dead_cap) return false;  // (all read by the pending submission: keep it)
    vc_dead[vc_ndead].b = e->buf; vc_dead[vc_ndead].m = e->mem; vc_dead[vc_ndead++].seq = e->used_seq;
    vc_bytes -= e->hi - e->lo;
    memset(e, 0, sizeof *e);
    return true;
}

// The page tables (vc_page_gen / vc_page_gpu) exist whenever the OS gives write tracking: the vertex cache and the
// texture upload checks (vk_pages_changed) share them. Each write tracking query resets the OS bits, so every query
// stamps the pages it saw written with a new generation, and each user compares against the generation it last saw.
// The first query may start the port's tracking (a port can start it lazily, at its first written_pages call; a soft
// mprotect fallback then protects every page a query covers). So only a consumer that needs it starts it (pt_init
// with its name: the vertex cache, the storage write watch and the GPU overlap, the region mirrors); the texture
// upload checks only use tracking someone else started (pt_init(NULL); NXGLUE_DEBUG_FEATURE=tex_watch=1: they may start it too).
// Measured on libmali with the pools imported: the texture checks were the only consumer and started soft tracking
// for a ~1% CPU saving (sample hashes); nothing on that path needs it.
int pt_state = -1;  // 1: tracking, 0: none
static const char *pt_who;  // (the consumer that started it: tex_track_borrowed)
bool pt_init(const char *who) {
    if (pt_state >= 0) return pt_state;
    if (!who) return false;  // (not started yet, and this consumer doesn't start it)
    uint64_t pg = VC_PAGE, one;
    int n = gfxhost__written_pages(TRACK_PROBE_PAGE, VC_PAGE, &one, 1, &pg);  // (is there write tracking?)
    int st = n >= 0 && pg == VC_PAGE && pt_tables();
    __atomic_store_n(&pt_state, st, __ATOMIC_RELEASE);  // (vk_chg_mark reads it on the game's threads)
    if (!pt_state) { LOG("[vk] no page write tracking (%d, page %llu; asked for %s)\n", n, (unsigned long long)pg, who); return false; }
    chg_stamp(&chg, (TRACK_PROBE_PAGE - HEAP_BASE) / VC_PAGE, chg_next(&chg));  // (the probe took that page's tracking)
    pt_who = who;
    LOG("[vk] page write tracking: started for %s\n", who);
    return true;
}

// The change oracle's feeders besides the tracking queries (upload change-detection spec §2.1-2.2, Stage 1).
// F1, certain marks: guest memory the CPU wrote just now - the game's FlushMappedRange calls and WriteTexels
// (backend_pool_written, any thread) and the library's own writes into guest memory (buffer-to-buffer copies, texture
// readbacks: render thread). A mark only ever makes pages dirty; no consumer takes a page as clean for want of one.
// Before the tracking starts there are no tables and nothing to keep: a first look counts a page as written anyway.
static uint64_t chg_trust_looks;  // (stats: tracking queries answered from the marks alone, NXGLUE_DEBUG_TEST=pool_flush_trust)
// Guest memory outside the heap (wt-untracked, 12-05): a game that maps its GPU memory with MapPhysicalMemory has its pools
// in the alias region, below the heap (one game: every device pool, ~89 % of its texture checks on the boards). The port
// declares the region its write tracking covers outside the heap (GFXHOST_MEM_WRITES_TRACKED with a track page:
// gfxhost__wtrack; the core port: the whole guest window, which sys-host plat tracks as one reserved mapping), and those
// pages are asked of it by that region's id and base like heap pages. Their own table (chg_o, indexed from the region's
// start) shares the heap table's generation counter (chg.cur: chg.h chg_win_range), so a consumer's record compares the
// same way in either table.
// GFXHOST_TRACK_OUTSIDE (default 1, owner 12-05 wt-outside-default; 0 = off): 1 = on where the port declares such a region (else
// off, logged); 2 = on + verify (every skip it gives is checked with a full hash; a miss is logged, counted and the
// texture uploaded as before: never a stale texture).
ChgTab chg_o;
static uint64_t chg_o_lo;
int out_trk = -1;
uint64_t out_trk_misses, out_trk_verified;
bool out_track_on(void) {
    if (__builtin_expect(out_trk >= 0, 1)) return out_trk > 0;
    const char *e = gfxhost__getenv("GFXHOST_TRACK_OUTSIDE");
    int v = e ? atoi(e) : 1;
    const GfxhostGuestRegion *w = &gfxhost__wtrack;
    if (v && (w->track_page != VC_PAGE || w->guest_base & (VC_PAGE - 1) || w->reserved_len < VC_PAGE)) {
        LOG("[vk] write tracking outside the heap: off (GFXHOST_TRACK_OUTSIDE=%d, the port declares no write-tracked region"
            " with %llu-byte pages outside the heap)\n", v, (unsigned long long)VC_PAGE);
        v = 0;
    } else if (v) {
        chg_o_lo = w->guest_base;
        chg_o.npages = w->reserved_len / VC_PAGE;
        chg_o.gen = calloc(chg_o.npages, sizeof *chg_o.gen);  // (untouched parts cost nothing)
        chg_o.gpu = calloc(chg_o.npages, 1);
        if (!chg_o.gen || !chg_o.gpu) v = 0;
        LOG("[vk] write tracking outside the heap: %s (region %u %llx-%llx, GFXHOST_TRACK_OUTSIDE=%d)\n",
            v ? (v == 2 ? "on, verify" : "on") : "off (no table)", w->id, (unsigned long long)chg_o_lo,
            (unsigned long long)(chg_o_lo + chg_o.npages * VC_PAGE), v);
    }
    __atomic_store_n(&out_trk, v, __ATOMIC_RELEASE);
    return v > 0;
}
// [addr, addr + size) wholly outside the heap and inside the tracked region: its offset in chg_o, else false
static bool out_range(uint64_t addr, uint64_t size, uint64_t *off) {
    return out_track_on() && chg_win_range(chg_o_lo, chg_o.npages, HEAP_BASE, HEAP_BASE + HEAP_MAX, addr, size, off);
}
// GPU writes the library makes into memory outside the heap (storing shaders, indirect fills): unknown for the checks
void vk_out_mark_gpu(uint64_t addr, uint64_t size) {
    uint64_t off, p0, p1;
    if (!size || !out_range(addr, size, &off)) return;
    chg_clip(&chg_o, off, size, &p0, &p1);
    for (uint64_t p = p0; p < p1; p++) chg_o.gpu[p] = 1;
}
void vk_chg_mark(uint64_t addr, uint64_t size) {
    if (__atomic_load_n(&pt_state, __ATOMIC_ACQUIRE) != 1 || !size) return;
    uint64_t off;
    if (addr >= HEAP_BASE && addr - HEAP_BASE < HEAP_MAX) { chg_mark(&chg, addr - HEAP_BASE, size); return; }
    if (__atomic_load_n(&out_trk, __ATOMIC_ACQUIRE) > 0 && out_range(addr, size, &off)) {  // (shared counter: chg_next(&chg))
        uint64_t p0, p1;
        chg_clip(&chg_o, off, size, &p0, &p1);
        uint32_t g = chg_next(&chg);
        for (uint64_t p = p0; p < p1; p++) chg_stamp(&chg_o, p, g);
    }
}
// NXGLUE_DEBUG_TEST=pool_flush_trust=1 (a port profile flag; default 0): in the game's CPU_CACHED pools (regions.c host + copy) the
// marks are the only feeder - a range wholly inside one is never asked of the port's tracking (so never armed by it): a
// first look counts its pages written, after that only a flush call or a library write makes them dirty. Unsafe for a
// game that writes such a pool without flushing it (three games make no flush calls at
// all): a port sets it only after a verify soak (NXGLUE_DEBUG_TEST=region_mirror_verify) shows no misses.
static bool flush_trust(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:pool_flush_trust");
        on = e && atoi(e) != 0;
        if (on) LOG("[vk] pool flush trust: CPU_CACHED pools change only at the game's flush calls (NXGLUE_DEBUG_TEST=pool_flush_trust=1)\n");
    }
    return on;
}
// The port's tracking query (gfxhost__written_pages), or the marks alone for a flush-trusted range (0 pages reported:
// the marks are already in the table)
static int trk_written(uint64_t a, uint64_t n, uint64_t *pages, int max, uint64_t *pg) {
    GfxhostRegion r;
    if (flush_trust() && gfxhost__region_at(a, &r) && r.live && r.backing == RGN_HOST_COPY && a + n <= r.hi) {
        chg_first_look(&chg, a - HEAP_BASE, n, chg_next(&chg));
        chg_trust_looks++;
        *pg = VC_PAGE;
        return 0;
    }
    return gfxhost__written_pages(a, n, pages, max, pg);
}
void chg_stats(void) {  // (renderer_stats: one line per window when a feeder besides the tracking was busy)
    static uint64_t m0, p0, t0;
    uint64_t m = __atomic_load_n(&chg.marks, __ATOMIC_RELAXED), p = __atomic_load_n(&chg.mark_pages, __ATOMIC_RELAXED);
    if (m == m0 && chg_trust_looks == t0) return;
    LOG("[vk] change oracle: %llu marks (%llu pages), %llu flush-trusted looks\n", (unsigned long long)(m - m0),
        (unsigned long long)(p - p0), (unsigned long long)(chg_trust_looks - t0));
    m0 = m, p0 = p, t0 = chg_trust_looks;
}

// Texture upload checks (textures.c): may guest memory [addr, addr + size) have changed since generation `since`?
// 0: no CPU write since, 1: written, -1: unknown (no tracking, outside the heap, or pages the GPU writes).
// *now: the generation to pass next time.
// (gpu_unknown: pages the GPU writes answer -1 - the upload checks; the storage write watch asks about the CPU alone)
// (who: the consumer, NULL when it only uses tracking that is already on - pt_init)
// (vk_pages_why: why the last query answered what it did, for the texture checks' reason counters - the NXGLUE_DEBUG_LOG=prof
//  line's "tex why". 0 not written; unknown: 1 outside the heap / no tracking, 2 a dma-buf pool, 3 the port's query
//  failed, 4 a page the GPU writes; written: 5 a page wholly inside the range, 6 only a partial first / last page
//  (shared with memory beside it), 7 a page no query had looked at yet)
int vk_pages_why;
static int pages_written(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now, bool gpu_unknown, const char *who) {
    vk_pages_why = 1;
    ChgTab *T = &chg;
    uint64_t base = HEAP_BASE, ooff;
    if (!size) return -1;
    if (addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX) {
        if (!out_range(addr, size, &ooff)) return -1;  // (GFXHOST_TRACK_OUTSIDE: the window outside the heap)
        T = &chg_o, base = chg_o_lo;
    }
    if (!pt_init(who)) return -1;
    vk_pages_why = 2;
    if (vk_dmap_overlaps(addr, size)) return -1;  // (pools on dma-bufs: never armed by the port's tracking - unknown)
    uint64_t lo = (addr - base) & ~(VC_PAGE - 1), hi = (addr - base + size + VC_PAGE - 1) & ~(VC_PAGE - 1);
    static uint64_t pages[4096];
    uint64_t pg = VC_PAGE;
    uint32_t g = chg_next(&chg);  // (taken before the look: a mark made meanwhile is newer than what the caller records)
    // (outside the heap: asked of the port by the tracked region's own id and base)
    int n = T == &chg ? trk_written(base + lo, hi - lo, pages, 4096, &pg)
                      : gfxhost__written_pages_in(&gfxhost__wtrack, base + lo, hi - lo, pages, 4096, &pg);
    vk_pages_why = 3;
    if (n < 0 || pg != VC_PAGE) return -1;
    if (n >= 4096) for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) chg_stamp(T, p, g);
    else for (int k = 0; k < n; k++) chg_stamp(T, (pages[k] - base) / VC_PAGE, g);
    *now = g;
    int changed = 0, why = 0;
    uint64_t a0 = addr - base, a1 = a0 + size;  // (pages lo, hi - 1 are partial unless these are on a page edge)
    for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) {
        if (gpu_unknown && T->gpu[p]) { vk_pages_why = 4; return -1; }
        // (a page no query looked at yet counts as written at its first look: soft tracking reports a page it never
        //  protected as clean, and tracking may have started after the upload checks last hashed it)
        bool first = false;
        if (gpu_unknown && !chg_gen(T, p)) chg_stamp(T, p, g), first = true;
        if (chg_gen(T, p) > since) {
            changed = 1;
            bool part = (p == lo / VC_PAGE && (a0 & (VC_PAGE - 1))) || (p == hi / VC_PAGE - 1 && (a1 & (VC_PAGE - 1)));
            int w = first ? 7 : part ? 6 : 5;
            if (!why || w < why) why = w;  // (a whole page outranks a partial one, which outranks a first look)
        }
    }
    vk_pages_why = changed ? why : 0;
    return changed;
}
// May the texture upload checks start the port's page write tracking? 0: no checks against it (NXGLUE_DEBUG_FEATURE=tex_watch=0),
// 1: ride along only, 2: they may start it, 3: changing textures may start it. NXGLUE_DEBUG_FEATURE=tex_watch set decides either
// way (=1: start, every texture; =0: off). Unset (owner 12-06 wt-outside-default-fu1): 3 where GFXHOST_TRACK_OUTSIDE is
// on and the kernel gives the tracking (userfaultfd asynchronous write protection + PAGEMAP_SCAN: x86, the Dragon),
// so it runs where no other consumer starts it (RADV: the GPU overlap is off there); never over the soft mprotect
// fallback (kernels without it, the ROCKNIX boards: there the texture checks alone were ~1% CPU at best, see pt_init)
// or a userptr heap import. 3 asks only for dynamic textures (changed once: hashed in full at every check, the cost
// the tracking saves - one game: ~1.9 GB a window); a texture that never changed keeps the sampled hash, cheaper than
// a query on the thread that checks it (wtx-fix 12-07: one game with no dynamic textures paid ~23 us a query, +5.6 %
// recorder busy, for skips of sampled hashes), unless another consumer started the tracking (then as 1).
#ifdef __linux__
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <linux/userfaultfd.h>
// Does the kernel give what the port's kernel tracking needs (sys-host plat/linux.c wt_init: asynchronous userfaultfd
// write protection over private anonymous memory + PAGEMAP_SCAN, Linux 6.7+)? The same steps on a scratch page; the
// PAGEMAP_SCAN ABI is spelled out (older sysroot headers lack it), as there.
static bool kernel_write_tracking(void) {
#if defined(SYS_userfaultfd) && defined(UFFDIO_REGISTER_MODE_WP)
    struct { uint64_t start, end, categories; } v;
    struct { uint64_t size, flags, start, end, walk_end, vec, vec_len, max_pages;
             uint64_t category_inverted, category_mask, category_anyof_mask, return_mask; } sc;
    const unsigned long scan = _IOWR('f', 16, sc);
    const uint64_t pg = 4096;
    bool ok = false;
    int pm = -1, u = (int)syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | 1 /* UFFD_USER_MODE_ONLY */);
    void *m = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    struct uffdio_api api = { .api = UFFD_API, .features = (1ull << 15) | (1ull << 13) };  // (WP_ASYNC, WP_UNPOPULATED)
    struct uffdio_register r = { .range = { (uintptr_t)m, pg }, .mode = UFFDIO_REGISTER_MODE_WP };
    if (u >= 0 && m != MAP_FAILED && !ioctl(u, UFFDIO_API, &api) && !ioctl(u, UFFDIO_REGISTER, &r) &&
        (pm = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC)) >= 0) {
        sc = (__typeof__(sc)){ .size = sizeof sc, .flags = 2 /* PM_SCAN_CHECK_WPASYNC */, .start = (uintptr_t)m,
                               .end = (uintptr_t)m + pg, .vec = (uintptr_t)&v, .vec_len = 1,
                               .category_mask = 2, .return_mask = 2 };  // (PAGE_IS_WRITTEN)
        ok = ioctl(pm, scan, &sc) >= 0;
    }
    if (pm >= 0) close(pm);
    if (u >= 0) close(u);
    if (m != MAP_FAILED) munmap(m, pg);
    return ok;
#else
    return false;
#endif
}
#else
static bool kernel_write_tracking(void) { return false; }  // (Windows' write watch: not asked for here)
#endif
static const char *tex_start_who;
int tex_watch_mode(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_watch");
    if (e) {
        tex_start_who = "the texture upload checks (NXGLUE_DEBUG_FEATURE=tex_watch=1)";
        return atoi(e) != 0 ? 2 : 0;
    }
    const char *why = !out_track_on() ? "GFXHOST_TRACK_OUTSIDE off here"
                    : gmem_userptr ? "the guest heap is a userptr import"
                    : !kernel_write_tracking() ? "no kernel write tracking (userfaultfd asynchronous write protection"
                                                         " + PAGEMAP_SCAN); never the soft one"
                    : NULL;
    if (why) {
        LOG("[vk] texture checks: start no page write tracking (%s); they use it once another user starts it\n", why);
        return 1;
    }
    tex_start_who = "the texture upload checks (GFXHOST_TRACK_OUTSIDE, kernel write tracking)";
    LOG("[vk] texture checks: may start page write tracking for dynamic textures (GFXHOST_TRACK_OUTSIDE on, kernel write tracking)\n");
    return 3;
}
// Mode 3: is the tracking on, started by a consumer other than the texture checks? (the others then ride along, as 1)
bool tex_track_borrowed(void) {
    return __atomic_load_n(&pt_state, __ATOMIC_ACQUIRE) == 1 && pt_who != tex_start_who;
}
int vk_pages_changed(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now, bool start) {
    return pages_written(addr, size, since, now, true, start ? tex_start_who : NULL);
}
// The storage write watch (watch_check): CPU writes only; the GPU's own writes to the range (DMA) don't count
int pages_cpu_written(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now) {
    return pages_written(addr, size, since, now, false, "the storage write watch");
}
// Pages [addr, addr+size) stamped written after generation `since` by the looks so far (no OS query: the caller just
// looked at them). 1 yes, 0 no, -1 no tracking.
int pages_seen_written(uint64_t addr, uint64_t size, uint32_t since) {
    if (!size || addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX || !pt_init(NULL)) return -1;
    return chg_span(&chg, addr - HEAP_BASE, size, since, false);
}


// (non-coherent heap) the ranges a storing shader has bound: written back and invalidated when it is recorded and
// again once its submission is done (see heap_note_type)
#define GW_INV_MAX 8192
static struct { uint64_t lo, hi, seq; } gw_inv[GW_INV_MAX];
static int ngw_inv;
static pthread_mutex_t gw_inv_lock = PTHREAD_MUTEX_INITIALIZER;
static void gw_inval_add(uint64_t a, uint64_t sz) {
    gfxhost__cache_op(a, sz, true);
    pthread_mutex_lock(&gw_inv_lock);
    // (full - not seen in play: this range only gets the write-back above)
    if (ngw_inv < GW_INV_MAX) gw_inv[ngw_inv].lo = a, gw_inv[ngw_inv].hi = a + sz, gw_inv[ngw_inv].seq = vk_pending_seq(), ngw_inv++;
    else gfxhost__lim_hit(GFXHOST_LIM_GW_INV, "storing shader invalidates (GW_INV_MAX 8192): a range written back but not invalidated");
    pthread_mutex_unlock(&gw_inv_lock);
}
void gw_inval_done(uint64_t done) {
    if (!heap_noncoherent() || !ngw_inv) return;
    pthread_mutex_lock(&gw_inv_lock);
    int o = 0;
    for (int i = 0; i < ngw_inv; i++) {
        if (gw_inv[i].seq <= done) gfxhost__cache_op(gw_inv[i].lo, gw_inv[i].hi - gw_inv[i].lo, true);
        else gw_inv[o++] = gw_inv[i];
    }
    ngw_inv = o;
    pthread_mutex_unlock(&gw_inv_lock);
}
void gw_inval_finished(void) {  // (gw_inval_done with the timeline's value, asked only when a listed range is past the cache)
    if (!heap_noncoherent() || !ngw_inv) return;
    pthread_mutex_lock(&gw_inv_lock);
    VkDone d = vk_done_begin();
    int o = 0;
    for (int i = 0; i < ngw_inv; i++) {
        if (vk_done(&d, gw_inv[i].seq)) gfxhost__cache_op(gw_inv[i].lo, gw_inv[i].hi - gw_inv[i].lo, true);
        else gw_inv[o++] = gw_inv[i];
    }
    ngw_inv = o;
    pthread_mutex_unlock(&gw_inv_lock);
}

// A storing shader (stage 0 / 1 / 5) may write any of its bound storage buffers.
void vc_mark_sbufs(int stage) {
    sub_host_writes = true;   // (NXGLUE_DEBUG_FEATURE=compute_barrier: the CPU may read what it stores)
    for (int i = 0; i < 16; i++) {
        uint64_t a = sbufs(stage)[i].addr, sz = sbufs(stage)[i].size;  // (overlap: the copy, where the shader wrote)
        if (a >= HEAP_BASE && sz && a - HEAP_BASE < HEAP_MAX) vc_mark_gpu(a - HEAP_BASE, a - HEAP_BASE + sz);
        else if (a && sz && out_trk > 0) vk_out_mark_gpu(a, sz);  // (GFXHOST_TRACK_OUTSIDE)
        if (a >= HEAP_BASE && sz && a - HEAP_BASE < HEAP_MAX && heap_noncoherent()) gw_inval_add(a, sz);
        if (sz && st.sbuf[stage][i].addr) orw_note(st.sbuf[stage][i].addr, st.sbuf[stage][i].addr + st.sbuf[stage][i].size);  // (the guest's range)
    }
}

static bool vcache_lookup(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (vc_on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:vcache");
        vc_on = !e || atoi(e) != 0;
        // integrated GPU with a userptr heap (only with soft tracking over it: tracking is off there otherwise): the
        // heap already is the GPU's memory, no bus to save - the copies would only cost. NXGLUE_DEBUG_FEATURE=vcache=1: on.
        if (vc_on && !e && gmem_userptr && g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) {
            LOG("[vk] vertex cache off: integrated GPU\n");
            vc_on = 0;
        }
        if (vc_on && !pt_init("the vertex cache")) {
            LOG("[vk] vertex cache off: no page write tracking\n");
            vc_on = 0;
        }
        if (vc_on) {
            mem_budgets();
            vc_tab = calloc(vc_cap, sizeof *vc_tab), vc_pend = calloc(vc_cap, sizeof *vc_pend), vc_dead = calloc(vc_dead_cap, sizeof *vc_dead);
            if (!vc_tab || !vc_pend || !vc_dead) {
                LOG("[vk] vertex cache off: no memory for its tables\n");
                free(vc_tab), free(vc_pend), free(vc_dead);
                vc_tab = NULL, vc_pend = NULL, vc_dead = NULL, vc_on = 0;
            }
        }
    }
    if (!vc_on || (!gmem_buf && !gc_lazy)) return false;
    if (size > vc_max_range) {  // (read in place: on a discrete GPU across the bus at every draw)
        lim_vc_range_bytes += size;
        if (lim_log(++lim_vc_range))
            LOG("[vk] limits: vertex cache: a %llu KB range is over NXGLUE_DEBUG_TUNE=vcache_max_range_mb (%llu MB), read in place (%llu so far)\n",
                (unsigned long long)(size >> 10), (unsigned long long)(vc_max_range >> 20), (unsigned long long)lim_vc_range);
        return false;
    }
    uint64_t lo = (addr - HEAP_BASE) & ~(VC_PAGE - 1), hi = (addr - HEAP_BASE + size + VC_PAGE - 1) & ~(VC_PAGE - 1);
    if (!gmem_covers(lo, hi - lo)) return false;
    uint64_t pend = vk_pending_seq();
    uint64_t h = (lo * 0x9E3779B97F4A7C15ull) ^ (hi * 0xC2B2AE3D27D4EB4Full);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (vc_cap - 1), free_slot = ~0u, old_slot = ~0u;
    VcEnt *e = NULL;
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (vc_cap - 1)) {
        VcEnt *c = &vc_tab[slot];
        if (c->buf && c->lo == lo && c->hi == hi) { e = c; break; }
        if (!c->buf && free_slot == ~0u) free_slot = slot;
        if (c->buf && c->used_seq < pend && (old_slot == ~0u || c->used_seq < vc_tab[old_slot].used_seq)) old_slot = slot;
    }
    if (!e) {  // a new range: its own device-local buffer (gen 0: copied whole at the submission)
        if (vc_npend == (int)vc_cap) { lim_vc_probe++; return false; }
        if (vc_ndead) vc_free_dead(false);
        if (free_slot == ~0u) {  // (its 16 probes all taken: the oldest droppable one goes, or the range is copied again)
            if (old_slot == ~0u || !vc_drop(&vc_tab[old_slot])) {
                if (lim_log(++lim_vc_probe))
                    LOG("[vk] limits: vertex cache: no free entry in 16 probes (NXGLUE_DEBUG_TUNE=vcache_entries %u), a %llu KB range copied again (%llu so far)\n",
                        vc_cap, (unsigned long long)((hi - lo) >> 10), (unsigned long long)lim_vc_probe);
                return false;
            }
            lim_vc_probe_drop++;
            free_slot = old_slot;
        }
        while (vc_bytes + (hi - lo) > vc_budget) {  // over budget: the least recently used entry goes
            int lru = -1;
            for (uint32_t i = 0; i < vc_cap; i++)
                if (vc_tab[i].buf && vc_tab[i].used_seq < pend && (lru < 0 || vc_tab[i].used_seq < vc_tab[lru].used_seq)) lru = (int)i;
            if (lru < 0 || !vc_drop(&vc_tab[lru])) {
                if (lim_log(++lim_vc_refused))
                    LOG("[vk] limits: vertex cache full (%llu of %llu MB, all read by the pending submission): a %llu KB range read in place (%llu so far)\n",
                        (unsigned long long)(vc_bytes >> 20), (unsigned long long)(vc_budget >> 20), (unsigned long long)((hi - lo) >> 10),
                        (unsigned long long)lim_vc_refused);
                return false;
            }
            if (lim_log(++lim_vc_evicted))
                LOG("[vk] limits: vertex cache at NXGLUE_DEBUG_TUNE=vcache_mb (%llu MB): least recently used range dropped (%llu so far)\n",
                    (unsigned long long)(vc_budget >> 20), (unsigned long long)lim_vc_evicted);
        }
        e = &vc_tab[free_slot];
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = hi - lo,
                                 .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &e->buf, &e->mem, NULL) != VK_SUCCESS) { memset(e, 0, sizeof *e); return false; }
        e->lo = lo; e->hi = hi;
        vc_bytes += hi - lo;
    }
    if (e->epoch != vc_epoch) {  // (pages turned GPU-written since: is this range one of them?)
        e->gpu = false;
        for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE && !e->gpu; p++) e->gpu = vc_page_gpu[p];
        e->epoch = vc_epoch;
    }
    if (e->gpu) { prof_vc_bypass++; return false; }
    if (e->used_seq != pend) {  // first use in this submission: brought up to date by vc_flush before it runs
        e->used_seq = pend;
        vc_pend[vc_npend++] = (uint32_t)(e - vc_tab);
    }
    prof_vc_hits++;
    *buf = e->buf;
    *off = addr - HEAP_BASE - lo;
    return true;
}

static int vc_pend_cmp(const void *a, const void *b) {
    uint64_t x = vc_tab[*(const uint32_t *)a].lo, y = vc_tab[*(const uint32_t *)b].lo;
    return x < y ? -1 : x > y;
}

// At submission (vk_submit_extra, before the upload buffer closes): the pages the CPU wrote in the ranges this
// submission draws from - one write tracking query per run of nearby ranges (a query costs about as much as scanning
// ~64 pages: ranges closer than that share one) - and their copies into the cache, ahead of the draws.
void vc_flush(void) {
    if (!vc_npend) return;
    qsort(vc_pend, (size_t)vc_npend, sizeof vc_pend[0], vc_pend_cmp);
    uint32_t g = chg_next(&chg);
    static uint64_t pages[4096];
    uint64_t t0 = gfxhost__now_ns();
    for (int i = 0; i < vc_npend;) {
        uint64_t lo = vc_tab[vc_pend[i]].lo, hi = vc_tab[vc_pend[i]].hi;
        int j = i + 1;
        for (; j < vc_npend && vc_tab[vc_pend[j]].lo <= hi + 64 * VC_PAGE; j++)
            if (vc_tab[vc_pend[j]].hi > hi) hi = vc_tab[vc_pend[j]].hi;
        uint64_t pg = VC_PAGE;
        int n = trk_written(HEAP_BASE + lo, hi - lo, pages, 4096, &pg);
        prof_vc_queries++;
        if (n < 0 || n >= 4096) for (uint64_t p = lo / VC_PAGE; p < hi / VC_PAGE; p++) chg_stamp(&chg, p, g);  // (all)
        else for (int k = 0; k < n; k++) chg_stamp(&chg, (pages[k] - HEAP_BASE) / VC_PAGE, g);
        if (n > 0) prof_vc_scan_pages += (uint64_t)n;
        i = j;
    }
    prof_vc_scan_ns += gfxhost__now_ns() - t0;
    VkCommandBuffer cb = vk_upload_cmd();
    for (int i = 0; i < vc_npend; i++) {
        VcEnt *e = &vc_tab[vc_pend[i]];
        VkBufferCopy cp[64];
        int nc = 0;
        for (uint64_t p = e->lo / VC_PAGE; p < e->hi / VC_PAGE; p++) {
            if (e->gen && chg_gen(&chg, p) <= e->gen) continue;
            uint64_t o = p * VC_PAGE;
            if (nc && cp[nc - 1].srcOffset + cp[nc - 1].size == o) { cp[nc - 1].size += VC_PAGE; continue; }
            if (nc == 64) { nc = 1; cp[0] = (VkBufferCopy){e->lo, 0, e->hi - e->lo}; break; }  // (scattered: the whole range)
            cp[nc++] = (VkBufferCopy){o, o - e->lo, VC_PAGE};
        }
        if (nc) {
            gmem_copy(cb, e->buf, cp, nc, false);
            for (int k = 0; k < nc; k++) prof_vc_copied += cp[k].size;
        }
        e->gen = g;
    }
    vc_npend = 0;
}

// Vertex / index data from the imported guest heap (renderer.m bind_guest reads g_guest_buffer the same way): the
// device-local cache above, else read in place - no per-draw copy, no index scan for the copy size. The game fences its
// CPU writes as on the Switch. Falls back to copies outside the heap or without the import; NXGLUE_DEBUG_TEST=copy_vertices=1
// forces copies.

// Pool regions, stage 2 (regions.c): without the whole heap, vertex and index data are read in place
// from the memory pool they live in. The pool's range alone is imported (VK_EXT_external_memory_host) the first time
// a binding falls in it, and kept until a reboot; heap memory outside the game's pools is never imported. Which pools,
// by the backing their flags call for:
// - host import (CPU_UNCACHED + GPU) and device (CPU_NO_ACCESS: written by the game's GPU copies, which this library
//   runs on the CPU into guest memory) - imported;
// - host + copy (CPU_CACHED) - imported only where the GPU snoops the CPU's caches (not Arm: there the copy path,
//   the pool copy cache's ground);
// - shader code, no GPU - never.
// NXGLUE_DEBUG_FEATURE=region_import=0: off (copies, as stage 1), =1: on any GPU with host import; default: the device-policy row
// (src/device/policy.c: on, but not on Mesa's PanVK), always only with VK_EXT_external_memory_host.
typedef struct { uint64_t lo, hi; VkBuffer buf; VkDeviceMemory mem; bool clean; } RegionImport;  // clean: region_clean_for
#define REGION_IMPORTS 1024
static RegionImport rimp[REGION_IMPORTS];
static int n_rimp, rimp_last;
// (NXGLUE_DEBUG_TUNE=region_window, MB) a pool bigger than the window is imported in window-aligned pieces around each binding, not
// whole: amdgpu checks every page of each host import a submission references, on every submission (2.6 ms CPU for one
// 300 MB pool on RADV, 10 us per MB; a plain allocation 0.03 ms; research radv-userptr-submit-20261125). Pieces may overlap (a
// binding across a window edge gets its own piece); rimp_bytes then counts the shared pages twice. 0: one import per pool.
static bool region_import_on(void);
static uint64_t region_window(void) {
    static int64_t w = -1;
    if (w < 0) {
        // (the size, MB: NXGLUE_DEBUG_TUNE=region_window = the port profile value [nvn] region_window_mb, or the environment; unset: 0.
        //  It acts only where the device fact region_window_mb_default is set (4 on RADV, whose kernel driver checks the
        //  pages); Arm's driver pins an import once, PanVK has none, the rest unmeasured: 0 there, whatever the value)
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:region_window"), *from = e ? "NXGLUE_DEBUG_TUNE:region_window" : "unset";
        long mb = e ? atol(e) : 0;
        if (mb > 0 && !g_vk.dq.region_window_mb_default) { mb = 0; from = "no window on this driver (device fact)"; }
        w = mb > 0 ? (int64_t)mb << 20 : 0;
        while (w & (w - 1)) w &= w - 1;  // (a power of two: the windows are aligned by mask)
        LOG("[vk] pool regions: %s%lld MB (%s)\n", w ? "pools over the window imported in pieces, window " : "one import per pool, window ",
            (long long)(w >> 20), from);
    }
    return (uint64_t)w;
}
static uint64_t rimp_bytes, rimp_fail;
// Host memory the driver sees through imports (pool regions, heap chunks, the whole heap): the memory tracer's
// growth stop counts these pages once (RSS), not again as the driver's GTT buffers.
uint64_t gfxhost__vk_host_imported_bytes(void) { return rimp_bytes + gc_imported_bytes + (gmem_buf ? gmem_size : 0); }
static bool region_import_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:region_import"), *from = "NXGLUE_DEBUG_FEATURE:region_import";
        const char *v = e ? e : vk_device_policy("NXGLUE_DEBUG_FEATURE:region_import", &from);
        on = g_vk.host_import && !gfxhost__whole_heap() && v && atoi(v) != 0;
        if (!gfxhost__whole_heap())
            LOG("[vk] pool regions: %s (%s)\n", on ? "vertex / index data read in place, one import per pool" : "vertex / index data copied",
                !g_vk.host_import ? "no host memory import here" : from);
    }
    return on;
}
// ---- overlap verify (diagnostics). NXGLUE_DEBUG_TEST=overlap_verify=<n>: in every n-th submission, each vertex / index range
// bound in place (pool region imports, the heap import) is hashed at the bind, again at the submission, and at each
// later submission while the GPU may still read it. A range whose bytes change while its submission is not complete
// (the timeline read again after the hash) is a CPU write the GPU can see half-done. Counted apart: writes after a
// SyncWait had returned for that submission or a later one (the game was told the fence is done: the overlap's
// hazard, or with the overlap off a game that does not wait for what it rewrites) and writes before any such wait
// (the game's own business: it never waited). First ranges logged with their pool backing. Render thread only.
// dma-heap pools (GFXHOST_POOL_DMAHEAP): their vertex / index ranges and, with NXGLUE_DEBUG_TUNE=pool_dmaheap_ubo, their uniform
// buffers read in place are sampled too (dm = 1, kind 2 = uniform) and counted again on their own line, because
// nothing write-protects a dma-buf mapping: the in-place guard cannot see them, only this sampler can.
// NXGLUE_DEBUG_TEST=overlap_verify_poke=<n> (negative control, tests only): every n-th sampled dma-heap range gets its first
// byte flipped right after the bind hash and restored once the submission hash is taken (ovv_submit runs before the
// dma-heap clean and the queue, so the GPU reads the restored byte): a deliberate write after bind that must show as
// "changed between bind and submission". Off (0) by default; the restore can undo a game write landing on that byte
// in between.
#define OVV_MAX (1u << 16)
typedef struct { uint64_t addr, size, h, seq, off, hnew, hprev; VkBuffer buf; uint32_t rb; uint8_t kind, changed, told_at, pol, dm, pk, pkb; } OvvRange;
static uint64_t ovv_d_ranges[2], ovv_d_bytes, ovv_d_told, ovv_d_untold, ovv_d_bind_sub, ovv_d_gstale, ovv_d_gnew[2], ovv_d_poked;  // (dma-heap pools; [0] vertex / index, [1] uniform)
static int ovv_poke = -1;
static uint64_t ovv_poke_k;
// NXGLUE_DEBUG_TEST=overlap_gpucheck=1 (with VERIFY): each sampled range is also copied by the GPU into a readback buffer at the
// start of its submission (upload buffer, after the full barrier: everything before it done) and at its end (main
// buffer, after all its draws). At completion the copies are hashed: start == submission hash and end == it: the GPU
// read the old bytes; start == it, end != it: the CPU write landed while the submission ran (draws may have read
// either); start != it: the GPU began after the write (all its draws read the new bytes). End == the CPU's bytes at
// completion: the GPU saw whole new data (not torn).
#define OVV_RB_CAP (32u << 20)
static int ovv_gpc = -1;
static VkBuffer ovv_rb; static VmaAllocation ovv_rbmem; static uint8_t *ovv_rbptr; static uint32_t ovv_rbtop;
static uint32_t ovv_k0, ovv_k1;  // (ovv_fly entries of the submission being queued: their end copies, ovv_record_end)
static uint64_t ovv_g_ok[2], ovv_g_mid[2], ovv_g_new[2], ovv_g_whole[2], ovv_g_drop, ovv_g_checked, ovv_glog;
static uint64_t ovv_tlog;
// (v2) what the GPU's start copy held: the submission's bytes, the range's previous distinct bytes (stale: CPU writes
// not yet in memory the GPU reads), the CPU's bytes at completion (newer), or none of them
static uint64_t ovv_x[2][3];  // (v3) CPU change seen in flight after the wait returned [0: no, 1: yes] x GPU [old, new at start, new mid]
static uint64_t ovv_c_ok, ovv_c_stale, ovv_c_newer, ovv_c_other, ovv_c_mid, ovv_c_endstale;
typedef struct { uint64_t addr, size, cur, old; } OvvLast;
static OvvLast ovv_last[1 << 15];
static OvvLast *ovv_last_at(uint64_t addr, uint64_t size) { return &ovv_last[((addr >> 4) ^ (addr >> 19) ^ size) & ((1 << 15) - 1)]; }
// ---- in-place pages (NXGLUE_DEBUG_TEST=overlap_verify_pages, with VERIFY; diagnostics: stage 0 of the in-place guard, research
// libmali-inplace-design-20261117 §3, §7 C1 / C2). Every vertex / index range read in place through a pool region
// import (all submissions, not only VERIFY's sampled ones) is counted page by page in a sparse table: pages read in
// place per frame, and per page the sampled ranges VERIFY saw rewritten after their fence wait returned (told) and
// those whose new bytes the GPU read (GPUCHECK). =2 adds the stage 1 decision model on the port's page write tracking:
// a page is looked at (taken: written since the last look? the take re-protects it) at each bind unless it is hot; a
// page seen written turns hot for N << exp frames (NXGLUE_DEBUG_TEST=overlap_verify_pages_n, default 120) and the model would
// copy every range touching it; at the end of a hot period the page is taken once (re-armed) and kept copied for 8
// more frames (probation), then looked at again: written -> hot with exp + 1 (at most 6), quiet -> in place, exp - 1
// after 8 quiet hot-lengths. Nothing is copied for real: the model's decision is only recorded with each sampled range,
// so the told changes split into "the model reads in place" (stage 1's residual) and "the model copies" (stage 1
// removes them). The takes are real: =2 is also check C1 (pages read in place by the GPU while write-protected).
// Without page write tracking =2 runs as =1 (one log line). Render thread only.
typedef struct {
    uint64_t pg;  // (guest page address; 0 empty)
    uint32_t binds, frames, last_frame, told, gnew, hot_until, gen, q2h, quiet_since, told_win;
    uint8_t state, exp;  // (state: 0 new, 1 quiet = in place, 2 hot, 3 probation)
} OvpPage;
#define OVP_CAP (1u << 17)
static int ovp_mode = -1, ovp_vlog = 24;
static uint32_t ovp_n = 120;
static OvpPage *ovp_tab;
static uint64_t ovp_used, ovp_full, ovp_told_pages, ovp_win;
static uint64_t ovp_w_pages, ovp_w_inb, ovp_w_cpb, ovp_w_maxpf, ovp_w_takes, ovp_w_take_ns, ovp_w_q2h, ovp_w_h2p, ovp_w_p2h, ovp_w_p2q,
                ovp_w_told_pages, ovp_w_gnew_pages, ovp_w_f0, ovp_w_curf, ovp_w_curn, ovp_hot_now;
static uint64_t ovp_told_pol[3], ovp_gnew_pol[3];  // (told changes / GPU new reads (told) by the model's decision: 0 in place, 1 copy, 2 no model)
static long ovp_flt0;
static long ovp_minflt(void) {
#if defined(__linux__)
    struct rusage ru;
    return getrusage(RUSAGE_SELF, &ru) == 0 ? ru.ru_minflt : 0;
#else
    return 0;
#endif
}
static OvpPage *ovp_at(uint64_t pg, bool add) {
    uint32_t i = (uint32_t)((pg >> 12) * 0x9E3779B1u) & (OVP_CAP - 1);
    for (uint32_t k = 0; k < 64; k++, i = (i + 1) & (OVP_CAP - 1)) {
        if (ovp_tab[i].pg == pg) return &ovp_tab[i];
        if (!ovp_tab[i].pg) {
            if (!add) return NULL;
            if (ovp_used >= OVP_CAP - OVP_CAP / 8) break;
            ovp_used++;
            ovp_tab[i] = (OvpPage){.pg = pg, .last_frame = UINT32_MAX};
            return &ovp_tab[i];
        }
    }
    if (add) ovp_full++;
    return NULL;
}
static void ovp_init(void) {  // (ovv_on, once)
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:overlap_verify_pages"), *l = gfxhost__getenv("NXGLUE_DEBUG_LOG:overlap_verify_log"),
               *n = gfxhost__getenv("NXGLUE_DEBUG_TEST:overlap_verify_pages_n");
    if (l && atoi(l) >= 0) ovp_vlog = atoi(l);
    if (n && atoi(n) > 0) ovp_n = (uint32_t)atoi(n);
    ovp_mode = e ? atoi(e) : 0;
    if (ovp_mode <= 0 || !(ovp_tab = calloc(OVP_CAP, sizeof *ovp_tab))) { ovp_mode = 0; return; }
    if (ovp_mode >= 2 && (ovs_flags(), ipg_mode > 0)) {
        LOG("[vk] in-place pages: the in-place guard is on, its decisions are the real ones: pages are counted only (=1)\n");
        ovp_mode = 1;
    }
    if (ovp_mode >= 2 && !pt_init("the in-place page model (NXGLUE_DEBUG_TEST=overlap_verify_pages=2)")) {
        LOG("[vk] in-place pages: no page write tracking: the decision model is off, pages are counted only (=1)\n");
        ovp_mode = 1;
    }
    ovp_flt0 = ovp_minflt();
    LOG("[vk] in-place pages: on (=%d%s, hot length %u frames, report lines %d)\n", ovp_mode,
        ovp_mode >= 2 ? ": stage 1 model on the port's page write tracking" : ": counts only", ovp_n, ovp_vlog);
}
// (region_direct read [addr, addr + size) in place) -> the model's decision: 0 in place, 1 copy, 2 no model
static uint8_t ovp_bind(uint64_t addr, uint64_t size) {
    extern uint64_t renderer_exec_frame(void);
    uint32_t f = (uint32_t)renderer_exec_frame();
    if (f != ovp_w_curf) {
        if (ovp_w_curn > ovp_w_maxpf) ovp_w_maxpf = ovp_w_curn;
        ovp_w_curf = f, ovp_w_curn = 0;
    }
    uint64_t lo = addr & ~4095ull, hi = (addr + size + 4095) & ~4095ull;
    bool look = false, hot = false;
    for (uint64_t p = lo; p < hi; p += 4096) {
        OvpPage *e = ovp_at(p, true);
        if (!e) continue;
        e->binds++;
        if (e->last_frame != f) e->last_frame = f, e->frames++, ovp_w_pages++, ovp_w_curn++;
        if (ovp_mode < 2) continue;
        if ((e->state == 2 || e->state == 3) && f < e->hot_until) hot = true;
        else look = true;
    }
    if (ovp_mode < 2) { ovp_w_inb += size; return ipg_mode > 0 ? 0 : 2; }  // (guard on: what reaches here is read in place)
    // (a range touching a page still hot is copied, without a look: its pages stay writable, no faults)
    if (look && !hot) {
        uint32_t g;
        uint64_t t = gfxhost__now_ns();
        int w = pages_written(lo, hi - lo, 0, &g, false, NULL);
        ovp_w_take_ns += gfxhost__now_ns() - t, ovp_w_takes++;
        for (uint64_t p = lo; p < hi && w >= 0; p += 4096) {
            OvpPage *e = ovp_at(p, false);
            if (!e) continue;
            bool wr = vc_page_gen[(p - HEAP_BASE) / VC_PAGE] > e->gen;
            e->gen = g;
            uint32_t len = ovp_n << e->exp;
            switch (e->state) {
            case 0: e->state = 1, e->quiet_since = f; break;  // (first look: armed now, in place at once)
            case 1:
                if (wr) { e->state = 2, e->hot_until = f + len, e->q2h++, ovp_w_q2h++, ovp_hot_now++, hot = true; break; }
                if (e->exp && f - e->quiet_since > 8 * len) e->exp--, e->quiet_since = f;
                break;
            case 2: e->state = 3, e->hot_until = f + 8, ovp_w_h2p++, hot = true; break;  // (hot ended: re-armed, probation)
            case 3:
                if (wr) { if (e->exp < 6) e->exp++; e->state = 2, e->hot_until = f + (ovp_n << e->exp), ovp_w_p2h++, hot = true; }
                else e->state = 1, e->quiet_since = f, ovp_w_p2q++, ovp_hot_now--;
                break;
            }
        }
    }
    if (hot) { ovp_w_cpb += size; return 1; }
    ovp_w_inb += size;
    return 0;
}
static void ovp_hit(const OvvRange *r, bool gpu_new) {  // (ovv_submit: a sampled range changed after its wait / the GPU read the new bytes)
    if (ovp_mode <= 0) return;
    for (uint64_t p = r->addr & ~4095ull; p < r->addr + r->size; p += 4096) {
        OvpPage *e = ovp_at(p, false);
        if (!e) continue;
        if (gpu_new) { if (!e->gnew++) ovp_w_gnew_pages++; continue; }
        if (!e->told++) ovp_told_pages++;
        if (e->told_win != (uint32_t)ovp_win + 1) e->told_win = (uint32_t)ovp_win + 1, ovp_w_told_pages++;
    }
}
static void ovp_stats(void) {
    if (ovp_mode <= 0) return;
    extern uint64_t renderer_exec_frame(void);
    uint64_t f = renderer_exec_frame(), nf = f > ovp_w_f0 ? f - ovp_w_f0 : 1;
    long flt = ovp_minflt();
    if (ovp_w_curn > ovp_w_maxpf) ovp_w_maxpf = ovp_w_curn;
    LOG("[vk] in-place pages: %.0f pages/frame read in place (max %llu), %.1f KB/frame in place, %.1f KB/frame the model copies, %llu frames | "
        "pages rewritten after the wait: %llu this window, %llu distinct so far; GPU read new bytes on %llu new pages | model: %llu takes %.3f ms, "
        "quiet->hot %llu, hot->probation %llu, probation->hot %llu, ->quiet %llu, hot now %llu | told changes by decision: in place %llu, copied %llu, "
        "no model %llu; GPU new (told) in place %llu, copied %llu, no model %llu | table %llu pages (%llu not kept) | process minor faults %ld\n",
        (double)ovp_w_pages / nf, (unsigned long long)ovp_w_maxpf, ovp_w_inb / 1024.0 / nf, ovp_w_cpb / 1024.0 / nf, (unsigned long long)nf,
        (unsigned long long)ovp_w_told_pages, (unsigned long long)ovp_told_pages, (unsigned long long)ovp_w_gnew_pages,
        (unsigned long long)ovp_w_takes, ovp_w_take_ns / 1e6, (unsigned long long)ovp_w_q2h, (unsigned long long)ovp_w_h2p,
        (unsigned long long)ovp_w_p2h, (unsigned long long)ovp_w_p2q, (unsigned long long)ovp_hot_now,
        (unsigned long long)ovp_told_pol[0], (unsigned long long)ovp_told_pol[1], (unsigned long long)ovp_told_pol[2],
        (unsigned long long)ovp_gnew_pol[0], (unsigned long long)ovp_gnew_pol[1], (unsigned long long)ovp_gnew_pol[2],
        (unsigned long long)ovp_used, (unsigned long long)ovp_full, flt - ovp_flt0);
    ovp_flt0 = flt;
    ovp_w_pages = ovp_w_inb = ovp_w_cpb = ovp_w_maxpf = ovp_w_takes = ovp_w_take_ns = ovp_w_q2h = ovp_w_h2p = ovp_w_p2h = ovp_w_p2q = 0;
    ovp_w_told_pages = ovp_w_gnew_pages = 0;
    memset(ovp_told_pol, 0, sizeof ovp_told_pol), memset(ovp_gnew_pol, 0, sizeof ovp_gnew_pol);
    ovp_w_f0 = f;
    if (++ovp_win % 15) return;  // (every 15th window: the pages most rewritten after the wait, so far)
    OvpPage *top[16] = {0};
    for (uint32_t i = 0; i < OVP_CAP; i++) {
        OvpPage *e = &ovp_tab[i];
        if (!e->pg || (!e->told && !e->q2h)) continue;
        for (int k = 0; k < 16; k++)
            if (!top[k] || e->told > top[k]->told || (e->told == top[k]->told && e->q2h > top[k]->q2h)) {
                memmove(&top[k + 1], &top[k], (15 - k) * sizeof *top);
                top[k] = e;
                break;
            }
    }
    uint64_t q2h_pages = 0, q2h_max = 0;
    for (uint32_t i = 0; i < OVP_CAP; i++) if (ovp_tab[i].pg && ovp_tab[i].q2h) { q2h_pages++; if (ovp_tab[i].q2h > q2h_max) q2h_max = ovp_tab[i].q2h; }
    LOG("[vk] in-place pages: so far %llu pages rewritten after the wait (sampled), %llu pages turned hot from quiet (most %llu times one page)\n",
        (unsigned long long)ovp_told_pages, (unsigned long long)q2h_pages, (unsigned long long)q2h_max);
    for (int k = 0; k < 16 && top[k]; k++) {
        OvpPage *e = top[k];
        GfxhostRegion g;
        bool in = gfxhost__region_at(e->pg, &g);
        LOG("[vk] in-place page %llx: told %u, GPU new %u, binds %u, frames %u, quiet->hot %u, state %s, exp %u; %s%s +%llu KB\n",
            (unsigned long long)e->pg, e->told, e->gnew, e->binds, e->frames, e->q2h,
            ovp_mode < 2 ? "-" : e->state == 1 ? "quiet" : e->state == 2 ? "hot" : e->state == 3 ? "probation" : "new", e->exp,
            in ? "pool backing " : "in no memory pool", in ? gfxhost__region_backing_name(g.backing) : "",
            in ? (unsigned long long)((e->pg - g.lo) >> 10) : 0ull);
    }
}
static bool ovv_gpc_on(void) {
    if (ovv_gpc < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:overlap_gpucheck");
        ovv_gpc = 0;
        if (e && atoi(e)) {
            VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = OVV_RB_CAP, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                          .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
            VmaAllocationInfo info;
            if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &ovv_rb, &ovv_rbmem, &info) == VK_SUCCESS) ovv_rbptr = info.pMappedData, ovv_gpc = 1;
            LOG("[vk] overlap verify: GPU check %s (readback copies at submission start and end)\n", ovv_gpc ? "on" : "FAILED");
        }
    }
    return ovv_gpc > 0;
}
static OvvRange *ovv_cur, *ovv_fly;
static uint32_t ovv_ncur, ovv_nfly;
static uint64_t ovv_ranges, ovv_bytes, ovv_bind_sub, ovv_told, ovv_untold, ovv_drop, ovv_ns, ovv_log;
static uint64_t ovv_hash(uint64_t a, uint64_t n) {
    const uint8_t *p = (const uint8_t *)(uintptr_t)a;
    uint64_t h = 0xcbf29ce484222325ull, w;
    for (; n >= 8; n -= 8, p += 8) { memcpy(&w, p, 8); h = (h ^ w) * 0x100000001b3ull; h ^= h >> 29; }
    for (; n; n--, p++) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}
static bool ovv_on(void) {
    if (ovv_n < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:overlap_verify");
        ovv_n = e && atoi(e) > 0 && (ovv_cur = malloc(OVV_MAX * sizeof *ovv_cur)) && (ovv_fly = malloc(OVV_MAX * sizeof *ovv_fly)) ? atoi(e) : 0;
        if (ovv_n) LOG("[vk] overlap verify: on, every %d. submission (ranges read in place hashed at bind, submission and while in flight)\n", ovv_n);
        if (ovv_n) ovp_init();
    }
    return ovv_n > 0;
}
void ovv_note(int kind, uint64_t addr, uint64_t size, VkBuffer buf, VkDeviceSize off, uint8_t pol, uint8_t dm) {  // (guest_direct_ / the dma-heap UBO path: this range is read in place)
    if (!ovv_on() || vk_pending_seq() % (uint64_t)ovv_n) return;
    for (uint32_t i = ovv_ncur > 8 ? ovv_ncur - 8 : 0; i < ovv_ncur; i++)
        if (ovv_cur[i].addr == addr && ovv_cur[i].size == size) return;
    if (ovv_ncur == OVV_MAX) { ovv_drop++; return; }
    uint64_t t = gfxhost__now_ns();
    OvvRange *r = &ovv_cur[ovv_ncur++];
    *r = (OvvRange){.addr = addr, .size = size, .h = ovv_hash(addr, size), .off = off, .buf = buf, .rb = UINT32_MAX, .kind = (uint8_t)kind, .pol = pol, .dm = dm};
    if (dm) {
        if (ovv_poke < 0) {
            const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:overlap_verify_poke");
            ovv_poke = e && atoi(e) > 0 ? atoi(e) : 0;
            if (ovv_poke) LOG("[vk] overlap verify: POKE on (negative control): every %d. sampled dma-heap range gets a byte flipped after its bind hash\n", ovv_poke);
        }
        if (ovv_poke && size && ++ovv_poke_k % (uint64_t)ovv_poke == 0) {
            volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)addr;
            r->pkb = *p, *p = (uint8_t)(r->pkb ^ 0x5a), r->pk = 1, ovv_d_poked++;
        }
    }
    ovv_ns += gfxhost__now_ns() - t;
}
static const char *ovv_kind_name(const OvvRange *r) { return r->kind == 2 ? "uniform" : r->kind ? "index" : "vertex"; }
static void ovv_report(const char *what, const OvvRange *r, uint64_t done, uint64_t told) {
    if (ovv_log++ >= (uint64_t)ovp_vlog) return;
    GfxhostRegion g;
    bool in = gfxhost__region_at(r->addr, &g);
    LOG("[vk] overlap verify: %s: %s data %llx + %llu, submission %llu, complete %llu, SyncWait returned for %llu; %s%s%s\n", what,
        ovv_kind_name(r), (unsigned long long)r->addr, (unsigned long long)r->size, (unsigned long long)r->seq,
        (unsigned long long)done, (unsigned long long)told, in ? "pool backing " : "in no memory pool",
        in ? gfxhost__region_backing_name(g.backing) : "", r->dm ? " (dma-heap pool)" : "");
}
void ovv_submit(void) {  // (vk_submit_extra: before the pending submission is queued)
    if (!ovv_on() || (!ovv_ncur && !ovv_nfly)) return;
    uint64_t t = gfxhost__now_ns(), seq = vk_pending_seq();
    uint32_t k = 0;
    uint64_t done0 = vk_completed_seq();
    bool rb_busy = false;
    for (uint32_t i = 0; i < ovv_nfly; i++) {  // (earlier submissions: still in flight, still the same bytes?)
        OvvRange *r = &ovv_fly[i];
        if (r->seq <= done0) {  // (complete: what did the GPU's copies see)
            if (r->rb != UINT32_MAX) {
                vmaInvalidateAllocation(g_vk.vma, ovv_rbmem, r->rb, 2 * ((r->size + 63) & ~63ull));
                uint64_t ha = ovv_hash((uint64_t)(uintptr_t)(ovv_rbptr + r->rb), r->size);
                uint64_t hb = ovv_hash((uint64_t)(uintptr_t)(ovv_rbptr + r->rb + ((r->size + 63) & ~63ull)), r->size);
                uint64_t told = atomic_load_explicit(&told_seq, memory_order_relaxed);
                int t = r->changed ? r->told_at : r->seq <= told;
                ovv_g_checked++;
                uint64_t hn0 = ovv_hash(r->addr, r->size);
                if (ha == r->h) ovv_c_ok++;
                else if (r->hprev && ha == r->hprev) ovv_c_stale++;
                else if (ha == hn0) ovv_c_newer++;
                else ovv_c_other++;
                if (hb != ha) ovv_c_mid++;
                ovv_x[r->changed && r->told_at][ha != r->h ? 1 : hb != r->h ? 2 : 0]++;
                if (hb != r->h && r->hprev && hb == r->hprev) ovv_c_endstale++;
                if (r->dm && ha != r->h && r->hprev && ha == r->hprev) ovv_d_gstale++;
                if (r->dm && (ha != r->h || hb != r->h) && t) ovv_d_gnew[ha != r->h ? 0 : 1]++;
                if (ha == r->h && hb == r->h) ovv_g_ok[t]++;
                else {
                    if (ha != r->h) ovv_g_new[t]++; else ovv_g_mid[t]++;
                    if (t) ovp_gnew_pol[r->pol]++, ovp_hit(r, true);
                    uint64_t hn = ovv_hash(r->addr, r->size);
                    if (hb == hn) ovv_g_whole[t]++;
                    if (ovv_glog++ < (uint64_t)ovp_vlog + 16 || (ovv_glog & 1023) == 0) {
                        GfxhostRegion g; bool in = gfxhost__region_at(r->addr, &g);
                        LOG("[vk] overlap verify: GPU bytes differ (start copy %s, end copy %s) (%s, %s): %s data %llx + %llu, submission %llu, SyncWait returned for %llu (now %llu)%s; end copy %s CPU bytes now; %s%s%s\n",
                            ha == r->h ? "= submission" : r->hprev && ha == r->hprev ? "= PREVIOUS bytes (stale)" : ha == hn0 ? "= CPU bytes now (newer)" : "= other",
                            hb == r->h ? "= submission" : r->hprev && hb == r->hprev ? "= PREVIOUS bytes (stale)" : hb == hn0 ? "= CPU bytes now (newer)" : "= other",
                            ha != r->h ? "from the start" : "mid-submission", t ? "after its fence wait returned" : "no fence wait yet",
                            ovv_kind_name(r), (unsigned long long)r->addr, (unsigned long long)r->size, (unsigned long long)r->seq,
                            (unsigned long long)(r->changed ? r->told_at : 0), (unsigned long long)told, r->changed ? " (CPU change seen in flight)" : "",
                            hb == hn ? "==" : "!=", in ? "pool backing " : "in no memory pool", in ? gfxhost__region_backing_name(g.backing) : "",
                            r->dm ? " (dma-heap pool)" : "");
                    }
                }
            }
            continue;
        }
        if (r->rb != UINT32_MAX) rb_busy = true;
        if (r->changed) { ovv_fly[k++] = *r; continue; }
        bool same = ovv_hash(r->addr, r->size) == r->h;
        uint64_t told = atomic_load_explicit(&told_seq, memory_order_relaxed), done = vk_completed_seq();  // (after the hash)
        if (!same && r->seq > done) {
            if (r->seq <= told) {
                ovv_told++, ovv_d_told += r->dm; ovv_report("CHANGED IN FLIGHT after its fence wait returned", r, done, told);
                ovp_told_pol[r->pol]++, ovp_hit(r, false);
                if (ovv_tlog++ < (uint64_t)ovp_vlog) LOG("[vk] overlap verify: told-change %llx + %llu submission %llu complete %llu told %llu pending %llu\n",
                    (unsigned long long)r->addr, (unsigned long long)r->size, (unsigned long long)r->seq, (unsigned long long)done,
                    (unsigned long long)told, (unsigned long long)seq);
            }
            else { ovv_untold++, ovv_d_untold += r->dm; ovv_report("changed in flight, no fence wait yet", r, done, told); }
            r->changed = 1; r->told_at = r->seq <= told;
        }
        if (r->seq > done || r->rb != UINT32_MAX) ovv_fly[k++] = *r;
    }
    ovv_nfly = k;
    for (uint32_t i = 0; i < ovv_ncur; i++) {  // (this submission: the same bytes as at the bind?)
        OvvRange r = ovv_cur[i];
        r.seq = seq;
        uint64_t h = ovv_hash(r.addr, r.size);
        ovv_ranges++, ovv_bytes += r.size;
        if (r.dm) ovv_d_ranges[r.kind == 2]++, ovv_d_bytes += r.size;
        if (h != r.h) { ovv_bind_sub++, ovv_d_bind_sub += r.dm; r.h = h; ovv_report("changed between bind and submission", &r, vk_completed_seq(), atomic_load_explicit(&told_seq, memory_order_relaxed)); }
        if (r.pk) { *(volatile uint8_t *)(uintptr_t)r.addr = r.pkb; r.pk = 0; r.h = h = ovv_hash(r.addr, r.size); }  // (POKE: undone before the queue)
        OvvLast *la = ovv_last_at(r.addr, r.size);
        if (la->addr != r.addr || la->size != r.size) *la = (OvvLast){r.addr, r.size, h, 0};
        else if (la->cur != h) la->old = la->cur, la->cur = h;
        r.hprev = la->old;
        if (ovv_nfly < OVV_MAX) ovv_fly[ovv_nfly++] = r; else ovv_drop++;
    }
    ovv_k0 = ovv_k1 = 0;
    if (ovv_ncur && ovv_gpc_on()) {  // (the start copies, in the upload buffer: after its full barrier)
        uint32_t k0 = ovv_nfly >= ovv_ncur ? ovv_nfly - ovv_ncur : 0;
        uint64_t need = 0;
        for (uint32_t i = k0; i < ovv_nfly; i++) need += 2 * ((ovv_fly[i].size + 63) & ~63ull);
        if (ovv_rbtop + need > OVV_RB_CAP && !rb_busy) ovv_rbtop = 0;
        if (need > OVV_RB_CAP || ovv_rbtop + need > OVV_RB_CAP) ovv_g_drop += ovv_nfly - k0;
        else {
            VkCommandBuffer up = vk_upload_cmd();
            for (uint32_t i = k0; i < ovv_nfly; i++) {
                OvvRange *r = &ovv_fly[i];
                r->rb = ovv_rbtop; ovv_rbtop += 2 * (uint32_t)((r->size + 63) & ~63ull);
                VkBufferCopy c = {.srcOffset = r->off, .dstOffset = r->rb, .size = r->size};
                rec_CmdCopyBuffer(up, r->buf, ovv_rb, 1, &c);
            }
            ovv_k0 = k0, ovv_k1 = ovv_nfly;
        }
    }
    ovv_ncur = 0;
    ovv_ns += gfxhost__now_ns() - t;
}
void ovv_record_end(VkCommandBuffer cb) {  // (vk_submit_extra: the main buffer, after all its draws)
    if (ovv_k1 <= ovv_k0) return;
    BAR_FULLM(cb, B_D6, "lib: overlap-verify end copies");
    for (uint32_t i = ovv_k0; i < ovv_k1 && i < ovv_nfly; i++) {
        OvvRange *r = &ovv_fly[i];
        if (r->rb == UINT32_MAX) continue;
        VkBufferCopy c = {.srcOffset = r->off, .dstOffset = r->rb + ((r->size + 63) & ~63ull), .size = r->size};
        rec_CmdCopyBuffer(cb, r->buf, ovv_rb, 1, &c);
    }
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                           .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                           .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
    stat_bar[B_D6]++; rec_CmdPipelineBarrier2(cb, &di);
    ovv_k0 = ovv_k1 = 0;
}
void ovv_stats(void) {
    if (!ovv_on()) return;
    ovp_stats();
    if (ovv_gpc > 0)
        LOG("[vk] overlap verify GPU: %llu ranges checked at completion | told (fence wait returned): old %llu, new from start %llu, new mid %llu, whole-new %llu | "
            "untold: old %llu, new from start %llu, new mid %llu, whole-new %llu | %llu not checked (readback full)\n",
            (unsigned long long)ovv_g_checked, (unsigned long long)ovv_g_ok[1], (unsigned long long)ovv_g_new[1], (unsigned long long)ovv_g_mid[1],
            (unsigned long long)ovv_g_whole[1], (unsigned long long)ovv_g_ok[0], (unsigned long long)ovv_g_new[0], (unsigned long long)ovv_g_mid[0],
            (unsigned long long)ovv_g_whole[0], (unsigned long long)ovv_g_drop);
    if (ovv_gpc > 0)
        LOG("[vk] overlap verify GPU2: start copy = submission %llu, = previous bytes (stale) %llu, = CPU bytes now (newer) %llu, other %llu | end != start %llu, end = previous bytes %llu\n",
            (unsigned long long)ovv_c_ok, (unsigned long long)ovv_c_stale, (unsigned long long)ovv_c_newer, (unsigned long long)ovv_c_other,
            (unsigned long long)ovv_c_mid, (unsigned long long)ovv_c_endstale);
    if (ovv_gpc > 0)
        LOG("[vk] overlap verify GPU3: CPU change seen after the wait returned: GPU read old %llu, new from start %llu, new mid %llu | other ranges: old %llu, new from start %llu, new mid %llu\n",
            (unsigned long long)ovv_x[1][0], (unsigned long long)ovv_x[1][1], (unsigned long long)ovv_x[1][2],
            (unsigned long long)ovv_x[0][0], (unsigned long long)ovv_x[0][1], (unsigned long long)ovv_x[0][2]);
    memset(ovv_x, 0, sizeof ovv_x);
    ovv_c_ok = ovv_c_stale = ovv_c_newer = ovv_c_other = ovv_c_mid = ovv_c_endstale = 0;
    ovv_g_checked = ovv_g_drop = 0;
    for (int t = 0; t < 2; t++) ovv_g_ok[t] = ovv_g_new[t] = ovv_g_mid[t] = ovv_g_whole[t] = 0;
    LOG("[vk] overlap verify: %llu ranges, %.1f MB hashed, %.3f ms | changed in flight: %llu after the fence wait returned, %llu with no fence "
        "wait yet; changed between bind and submission %llu; %llu not tracked (table full)\n", (unsigned long long)ovv_ranges, ovv_bytes / 1048576.0,
        ovv_ns / 1e6, (unsigned long long)ovv_told, (unsigned long long)ovv_untold, (unsigned long long)ovv_bind_sub, (unsigned long long)ovv_drop);
    ovv_ranges = ovv_bytes = ovv_ns = ovv_told = ovv_untold = ovv_bind_sub = ovv_drop = 0;
    if (vk_dmap_on() || ovv_d_ranges[0] || ovv_d_ranges[1])
        LOG("[vk] overlap verify dma-heap: %llu ranges (%llu vertex / index, %llu uniform), %.1f MB | changed in flight: %llu after the fence wait "
            "returned, %llu with no fence wait yet; changed between bind and submission %llu (%llu poked) | GPU (with GPUCHECK): start copy = "
            "previous bytes (stale) %llu; told: new from start %llu, new mid %llu\n", (unsigned long long)(ovv_d_ranges[0] + ovv_d_ranges[1]),
            (unsigned long long)ovv_d_ranges[0], (unsigned long long)ovv_d_ranges[1], ovv_d_bytes / 1048576.0, (unsigned long long)ovv_d_told,
            (unsigned long long)ovv_d_untold, (unsigned long long)ovv_d_bind_sub, (unsigned long long)ovv_d_poked,
            (unsigned long long)ovv_d_gstale, (unsigned long long)ovv_d_gnew[0], (unsigned long long)ovv_d_gnew[1]);
    ovv_d_ranges[0] = ovv_d_ranges[1] = ovv_d_bytes = ovv_d_told = ovv_d_untold = ovv_d_bind_sub = ovv_d_gstale = ovv_d_gnew[0] = ovv_d_gnew[1] = ovv_d_poked = 0;
}
// ---- end overlap verify
// The pool's import is read by the GPU in place, so on a memory type without HOST_COHERENT (Arm's driver on Mali: a
// host-pointer import is type 1, HOST_VISIBLE | HOST_CACHED only) the CPU's last writes may still sit in its caches
// and the GPU reads the range's previous bytes (one game on libmali: 3234 stale ranges in one run, 0 with the clean).
// Each range bound from such an import is cleaned (DC CVAC, to the point of
// coherency) when it is bound - the bytes this submission reads, nothing else - as heap_clean does for the heap
// imports. The clean works on the CPU's cache lines; nonCoherentAtomSize only applies to vkFlushMappedMemoryRanges
// (the same maintenance, but it needs a mapping of each import and a driver call per range).
// Coherent types (desktop GPUs, x86) and builds other than aarch64 Linux: nothing is done.
// NXGLUE_DEBUG_FEATURE=region_clean=0 / 1: off / on whatever the memory type.
static bool region_clean_for(uint32_t type) {
    static int env = -2, said = -1;
    if (env == -2) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:region_clean"); env = e ? atoi(e) != 0 : -1; }
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
    int nc = type < mp.memoryTypeCount && !(mp.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    int on = env >= 0 ? env : nc;
    if (on != said)
        LOG("[vk] pool regions: memory type %u, %s, %s%s\n", type, nc ? "not coherent" : "coherent",
            on ? "ranges read in place are cleaned from the CPU caches at bind" : "no cache clean",
            env >= 0 ? " (NXGLUE_DEBUG_FEATURE=region_clean)" : "");
    said = on;
    return on;
}
// ---- in-place guard (stage 1; research libmali-inplace-design-20261117 §3, §6). With the GPU overlap a SyncWait
// returns while its submission may still run, and a vertex / index range read in place from a pool region import is
// read by the GPU when it executes: a game that rewrites the range after that wait (legal on the console) is seen
// half-done (RK3588 libmali, stage 0: game A 2935, game B 43604, game C 3900 such rewrites in 5-10 min).
// Stage 1 reads a page in place only while the port's page write tracking holds it write-protected and unwritten
// since our last look; a page seen written is copied (the copy path, taken at bind) for a hold-off time and goes back
// in place when it stays quiet. Residual: one early read each time a quiet page turns hot (its write lands while a
// told submission still reads it; stage 0: 0 of 2935 game A, 6 of 43604 game B). Stage 2 (a write hold through a
// port-to-library call, HOST_ABI) is not built: no guest write waits here.
// Facts, never port names (ipg_init, once with the overlap safety flags):
//  - pool regions read in place (region imports on, the safety mask without OVS_NO_INPLACE), the GPU overlap on and
//    page write tracking with 4 KB pages: the guard is on;
//  - the same without page write tracking: nothing is read in place (OVS_NO_INPLACE: overlap safety 15);
//  - otherwise nothing changes (desktop drivers, Turnip, PanVK: their default mask already reads nothing in place).
// Also with the guard on, pools on dma-bufs (GFXHOST_POOL_DMAHEAP, default off) are not read in place under the
// overlap: no tracking can protect them (design §5).
// NXGLUE_DEBUG_FEATURE=inplace_guard=0: off (as before: in place, unguarded, also without tracking); =1: on wherever there is
// tracking (even with the overlap off). NXGLUE_DEBUG_TUNE=inplace_guard_frames=<n>: hot length (default 120 frames).
// NXGLUE_DEBUG_TEST=inplace_guard_test=1 (negative control): decide as usual but read every range in place.
// ---- in-place guard decision (tests/core/test_vulkan_inplace_guard.py)
// One range [lo, lo + len) over pages pg[0..np), bound in place by submission `seq` at frame f -> 0 in place, 1 copy.
// Page states: 0 new, 1 quiet (in place), 2 hot (copied for n << exp frames), 3 probation (copied 8 more frames, re-armed
// at its start). A page hot or in probation copies the whole range with no look (its pages stay writable: no faults).
// Otherwise the range is looked at once (take: written since the last look? the query re-protects what it reports),
// unless every page is quiet and was looked at in this submission already. Written -> hot; first look -> in place
// at once (the take has just armed it; bytes written before the bind are the data the draw wants). Hot ended ->
// looked at once with the answer discarded (re-armed), probation; probation ended -> written: hot with exp + 1 (at most
// 6: about 2 minutes at 60 fps), quiet: in place; exp - 1 after 8 quiet hot-lengths. A page the table could not hold
// (NULL) or no answer from the tracking -> copy.
typedef struct { uint64_t pg; uint32_t look_seq, gen, hot_until, quiet_since; uint8_t state, exp; } IpgPage;
typedef struct { uint64_t looks, q2h, h2p, p2h, p2q; int64_t hot_now; } IpgCount;
typedef int (*IpgTake)(void *ctx, uint64_t lo, uint64_t len, uint32_t *gen);  // (>= 0: answered; *gen: the look's generation)
typedef bool (*IpgWritten)(void *ctx, uint64_t pg, uint32_t since);            // (page written after generation `since`?)
static int ipg_decide(IpgPage *const *pg, int np, uint64_t lo, uint64_t len, uint32_t f, uint32_t seq, uint32_t n,
                      IpgCount *c, IpgTake take, IpgWritten written, void *ctx) {
    bool look = false, hot = false;
    for (int i = 0; i < np; i++) {
        const IpgPage *e = pg[i];
        if (!e) return 1;
        if ((e->state == 2 || e->state == 3) && f < e->hot_until) hot = true;
        else if (e->state != 1 || e->look_seq != seq) look = true;
    }
    if (hot) return 1;
    if (!look) return 0;
    uint32_t g = 0;
    c->looks++;
    if (take(ctx, lo, len, &g) < 0) return 1;
    for (int i = 0; i < np; i++) {
        IpgPage *e = pg[i];
        bool wr = written(ctx, e->pg, e->gen);
        e->gen = g, e->look_seq = seq;
        uint32_t hl = n << e->exp;
        switch (e->state) {
        case 0: e->state = 1, e->quiet_since = f; break;
        case 1:
            if (wr) { e->state = 2, e->hot_until = f + hl, c->q2h++, c->hot_now++, hot = true; break; }
            if (e->exp && f - e->quiet_since > 8 * hl) e->exp--, e->quiet_since = f;
            break;
        case 2: e->state = 3, e->hot_until = f + 8, c->h2p++, hot = true; break;
        case 3:
            if (wr) { if (e->exp < 6) e->exp++; e->state = 2, e->hot_until = f + (n << e->exp), c->p2h++, hot = true; }
            else e->state = 1, e->quiet_since = f, c->p2q++, c->hot_now--;
            break;
        }
    }
    return hot;
}
// ---- end in-place guard decision
#define IPG_CAP (1u << 17)
static IpgPage *ipg_tab;
static uint32_t ipg_n = 120, ipg_used, ipg_full_said;
static int ipg_test;
static IpgPage **ipg_pv;
static uint32_t ipg_pv_cap;
static IpgCount ipg_c;
static uint64_t ipg_w_in, ipg_w_inb, ipg_w_cp, ipg_w_cpb, ipg_w_ns, ipg_full;
static IpgPage *ipg_at(uint64_t pg) {
    uint32_t i = (uint32_t)((pg >> 12) * 0x9E3779B1u) & (IPG_CAP - 1);
    for (uint32_t k = 0; k < 64; k++, i = (i + 1) & (IPG_CAP - 1)) {
        if (ipg_tab[i].pg == pg) return &ipg_tab[i];
        if (!ipg_tab[i].pg) {
            if (ipg_used >= IPG_CAP - IPG_CAP / 8) break;
            ipg_used++;
            ipg_tab[i] = (IpgPage){.pg = pg};
            return &ipg_tab[i];
        }
    }
    ipg_full++;
    if (!ipg_full_said++) LOG("[vk] in-place guard: page table full (%u pages): further pages are copied\n", ipg_used);
    return NULL;
}
static int ipg_take(void *ctx, uint64_t lo, uint64_t len, uint32_t *gen) {
    (void)ctx;
    return pages_written(lo, len, 0, gen, false, NULL);
}
static bool ipg_written(void *ctx, uint64_t pg, uint32_t since) { (void)ctx; return vc_page_gen[(pg - HEAP_BASE) / VC_PAGE] > since; }
unsigned ipg_init(unsigned f, bool env_mask) {  // (ovs_flags, once: the overlap safety mask -> the mask to use)
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:inplace_guard"), *fr = gfxhost__getenv("NXGLUE_DEBUG_TUNE:inplace_guard_frames"),
               *t = gfxhost__getenv("NXGLUE_DEBUG_TEST:inplace_guard_test");
    int want = e && *e ? atoi(e) : -1;
    if (fr && atoi(fr) > 0) ipg_n = (uint32_t)atoi(fr);
    ipg_test = t && atoi(t) > 0;
    bool inplace = !(f & OVS_NO_INPLACE) && region_import_on();
    if (want == 0) {
        if (inplace) LOG("[vk] in-place guard: off (NXGLUE_DEBUG_FEATURE=inplace_guard=0): pool regions read in place, unguarded\n");
        return f;
    }
    if (!inplace) {
        if (want > 0) LOG("[vk] in-place guard: idle (nothing is read in place from pool regions here)\n");
        return f;
    }
    if (want < 0 && !overlap_on()) return f;  // (every SyncWait waits: in place is safe as it always was)
    if (!pt_init("the in-place guard")) {
        if (want < 0 && !env_mask) {
            LOG("[vk] in-place guard: no page write tracking here, so pool regions are not read in place (overlap safety %u; "
                "NXGLUE_DEBUG_FEATURE=inplace_guard=0: in place, unguarded)\n", f | OVS_NO_INPLACE);
            return f | OVS_NO_INPLACE;
        }
        LOG("[vk] in-place guard: not available (no page write tracking); NXGLUE_DEBUG_FEATURE=overlap_safety keeps pool regions in place, unguarded\n");
        return f;
    }
    if (!(ipg_tab = calloc(IPG_CAP, sizeof *ipg_tab))) {
        LOG("[vk] in-place guard: no memory for the page table, so pool regions are not read in place\n");
        return f | OVS_NO_INPLACE;
    }
    ipg_mode = 1;
    LOG("[vk] in-place guard: on (stage 1: pool pages read in place only while write-protected, written pages copied for %u frames"
        " and more; residual: one early read when a quiet page turns hot%s; NXGLUE_DEBUG_FEATURE=inplace_guard=0 turns it off)\n", ipg_n,
        ipg_test ? "; TEST: nothing copied (negative control)" : "");
    return f;
}
// (pools on dma-bufs: in place only unguarded - or the census's heavy pools, GFXHOST_POOL_DMAHEAP=3: dmapool.c)
bool ipg_dmap_ok(void) { return ipg_mode <= 0 || !overlap_on() || vk_dmap_census(); }
// (region_direct: [addr, addr + size) would be read in place) -> true: copy it instead
static bool ipg_copy(uint64_t addr, uint64_t size) {
    extern uint64_t renderer_exec_frame(void);
    uint64_t t0 = gfxhost__now_ns(), lo = addr & ~(VC_PAGE - 1), hi = (addr + size + VC_PAGE - 1) & ~(VC_PAGE - 1);
    uint32_t np = (uint32_t)((hi - lo) / VC_PAGE);
    if (np > ipg_pv_cap) {
        IpgPage **v = realloc(ipg_pv, (size_t)np * sizeof *v);
        if (!v) return true;
        ipg_pv = v, ipg_pv_cap = np;
    }
    for (uint32_t i = 0; i < np; i++) ipg_pv[i] = ipg_at(lo + (uint64_t)i * VC_PAGE);
    int cp = ipg_decide(ipg_pv, (int)np, lo, hi - lo, (uint32_t)renderer_exec_frame(), (uint32_t)vk_pending_seq(), ipg_n, &ipg_c,
                        ipg_take, ipg_written, NULL);
    if (cp) ipg_w_cp++, ipg_w_cpb += size; else ipg_w_in++, ipg_w_inb += size;
    ipg_w_ns += gfxhost__now_ns() - t0;
    return cp && !ipg_test;
}
static void ipg_stats(void) {  // (ovs_stats, per period)
    if (ipg_mode <= 0) return;
    LOG("[vk] in-place guard: %llu ranges in place (%.1f KB), %llu copied (%.1f KB)%s | %llu looks, %.3f ms | quiet->hot %llu, hot->probation %llu, "
        "probation->hot %llu, ->quiet %llu, hot pages %lld | table %u pages, %llu full\n", (unsigned long long)ipg_w_in, ipg_w_inb / 1024.0,
        (unsigned long long)ipg_w_cp, ipg_w_cpb / 1024.0, ipg_test ? " (TEST: read in place)" : "", (unsigned long long)ipg_c.looks, ipg_w_ns / 1e6,
        (unsigned long long)ipg_c.q2h, (unsigned long long)ipg_c.h2p, (unsigned long long)ipg_c.p2h, (unsigned long long)ipg_c.p2q,
        (long long)ipg_c.hot_now, ipg_used, (unsigned long long)ipg_full);
    int64_t hn = ipg_c.hot_now;
    memset(&ipg_c, 0, sizeof ipg_c), ipg_c.hot_now = hn;
    ipg_w_in = ipg_w_inb = ipg_w_cp = ipg_w_cpb = ipg_w_ns = ipg_full = 0;
}
static void ipg_reset(void) {  // (region_imports_reset: GPU idle, guest memory remapped)
    if (ipg_tab) memset(ipg_tab, 0, IPG_CAP * sizeof *ipg_tab), ipg_used = 0, ipg_c.hot_now = 0;
}
// ---- end in-place guard
static uint64_t ovs_inplace_declined;  // (ovs_stats) bindings of imported pools not read in place (OVS_NO_INPLACE)
bool region_direct(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (!size || !region_import_on()) return false;
    // (overlap safety) the game is told a fence is done while that submission's draws may still read the pool: in place,
    // they would see the next frame's writes. Region mirrors (staged in GPU order) or copies, taken now, instead.
    if (ovs_flags() & OVS_NO_INPLACE) { ovs_inplace_declined++; return false; }
    RegionImport *ri = NULL;
    if (rimp_last < n_rimp && addr >= rimp[rimp_last].lo && addr + size <= rimp[rimp_last].hi) ri = &rimp[rimp_last];
    for (int i = 0; !ri && i < n_rimp; i++)
        if (addr >= rimp[i].lo && addr + size <= rimp[i].hi) ri = &rimp[i], rimp_last = i;
    if (!ri) {
        GfxhostRegion r;
        if (!gfxhost__region_at(addr, &r) || addr + size > r.hi) return false;
        bool want = r.backing == RGN_HOST_IMPORT || r.backing == RGN_DEVICE || (r.backing == RGN_HOST_COPY && g_vk.dq.region_import_host_copy);
        if (!want) return false;
        if (n_rimp == REGION_IMPORTS) { gfxhost__lim_count(GFXHOST_LIM_RIMP); return false; }  // (table full: copied)
        uint64_t lo = r.lo & ~4095ull, hi = (r.hi + 4095) & ~4095ull, W = region_window();
        if (W && hi - lo > W) {  // (the window(s) around this binding, inside the pool)
            uint64_t wlo = addr & ~(W - 1), whi = (addr + size + W - 1) & ~(W - 1);
            if (wlo > lo) lo = wlo;
            if (whi < hi) hi = whi;
        }
        RegionImport n = {.lo = lo, .hi = hi};
        // (the driver pins the range, as in host_import: the port's write tracking holds off, and the port knows the
        //  range is GPU-visible from now on)
        gfxhost__os_write_begin(lo, hi - lo);
        VkResult ir = host_import_ptr((void *)(uintptr_t)lo, hi - lo, &n.buf, &n.mem, false);
        gfxhost__os_write_end();
        if (ir != VK_SUCCESS) {
            if (rimp_fail++ < 8) LOG("[vk] pool region %llx + %llu KB (%s): import failed, copied\n", (unsigned long long)r.lo,
                                     (unsigned long long)((r.hi - r.lo) >> 10), gfxhost__region_backing_name(r.backing));
            return false;
        }
        rimp_bytes += hi - lo;
        n.clean = region_clean_for(host_import_last_type);
        rimp[n_rimp] = n;
        ri = &rimp[rimp_last = n_rimp++];
        if (n_rimp <= 8 || (n_rimp & 63) == 0)
            LOG("[vk] pool region %llx + %llu KB (%s) imported: %d regions, %llu MB\n", (unsigned long long)r.lo,
                (unsigned long long)((r.hi - r.lo) >> 10), gfxhost__region_backing_name(r.backing), n_rimp,
                (unsigned long long)(rimp_bytes >> 20));
    }
    if (ipg_mode > 0 && ipg_copy(addr, size)) return false;  // (in-place guard: a page written lately: copied)
    if (ri->clean) gfxhost__cache_op(addr, size, false);
    *buf = ri->buf;
    *off = addr - ri->lo;
    return true;
}
void region_imports_reset(void) {  // (vk_exec_reset: GPU idle)
    ipg_reset();
    for (int i = 0; i < n_rimp; i++) { vkDestroyBuffer(g_vk.dev, rimp[i].buf, NULL); vkFreeMemory(g_vk.dev, rimp[i].mem, NULL); }
    n_rimp = rimp_last = 0, rimp_bytes = 0;
}

bool guest_direct(int kind, uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {  // kind: 0 vertex, 1 index (bind_note)
    static int copy = -1;
    if (copy < 0) copy = gfxhost__env_on("NXGLUE_DEBUG_TEST:copy_vertices", 0);
    if (copy || addr < HEAP_BASE) return false;
    bind_note(kind, addr, size);
    // (gmem copies) data a storing dispatch wrote is in its slot first: guest memory, the pool imports and dma-bufs get
    // it only at the writeback once that submission is done, after a draw queued behind it reads them (tests/capture/
    // overlap.sh --mirror: GPU-written indices drawn one frame late, then never). The region mirrors took the slot
    // already; the in-place reads below now do too.
    if (gmir_on() && gmir_direct(addr, size, buf, off)) return true;
    // (GFXHOST_POOL_DMAHEAP: a CPU_CACHED pool on a dma-buf, read in place; overlap safety as region_direct)
    if (vk_dmap_on() && !(ovs_flags() & OVS_NO_INPLACE) && ipg_dmap_ok() && vk_dmap_direct(addr, size, false, buf, off)) {
        if (ovv_n) ovv_note(kind, addr, size, *buf, *off, 2, 1);  // (NXGLUE_DEBUG_TEST=overlap_verify: sampled too; off: one compare)
        return true;
    }
    if (region_direct(addr, size, buf, off)) { if (ovv_n) ovv_note(kind, addr, size, *buf, *off, ovp_mode > 0 ? ovp_bind(addr, size) : 2, 0); return true; }
    if (gmir_on()) return false;  // (not held by a slot, above: copied)
    if (gc_lazy) {
        uint64_t o = addr - HEAP_BASE;
        if (!size || o + size > HEAP_MAX) return false;
        int k = (int)(o >> gc_shift);
        if ((int)((o + size - 1) >> gc_shift) != k || !gmem_covers(o, size)) return false;  // (crossing chunks: copied)
        if (vcache_lookup(addr, size, buf, off)) return true;
        heap_clean(addr, size);
        *buf = gc[k].buf;
        *off = o - ((uint64_t)k << gc_shift);
        if (ovv_n) ovv_note(kind, addr, size, *buf, *off, 2, 0);
        return true;
    }
    if (addr + size > HEAP_BASE + gmem_size && gfxhost__heap_size() != gmem_tried) { gmem_tried = gfxhost__heap_size(); gmem_info(); }
    if (!gmem_buf || addr + size > HEAP_BASE + gmem_size) return false;
    if (vcache_lookup(addr, size, buf, off)) return true;
    heap_clean(addr, size);  // (read in place)
    *buf = gmem_buf;
    *off = addr - HEAP_BASE;
    if (ovv_n) ovv_note(kind, addr, size, *buf, *off, 2, 0);
    return true;
}

// ---- region mirrors (copy paths: no host import of the pools). On by default where the port gives page write
// tracking (track mode); NXGLUE_DEBUG_FEATURE=region_mirror=0 turns them off, =1 also uses them without tracking (compare mode).
// With the pools imported in place (region_import_on) they are off by default: what is still copied there (libmali:
// the CPU-cached pools, ~6.5 MB per 2 s in one measured game) doesn't pay for starting the write tracking (the soft
// way on kernels without userfaultfd write-protect). =1 mirrors those copied regions too (the imported ones never
// reach mirror_bind).
// Measured on one game's copy path: the same static geometry was sent again in every submission (about 9 a frame),
// ~1 GB per 2 s copied, 93% of it unchanged since an earlier submission's copy, ~5 MB of unique pages bound. A mirror
// is a persistent GPU buffer per pool region (regions.c) that vertex / index data bind
// from, at the guest address's offset in the region. Each page of it is brought up to date at most once per
// submission, at the first binding that reads it (draws of one submission see guest memory as of their recording,
// as the shared copies do): the page is compared with a CPU shadow of what the mirror holds, and only pages that
// differ are sent - staged in the upload ring and copied in the submission's upload command buffer, which runs after
// every earlier submission (its opening barrier) and before this one's draws. So a mirror never holds stale data for
// a draw: the cost is the compare, not a copy.
// Modes (NXGLUE_DEBUG_TUNE=region_mirror_mode):
// - compare (with =1 and no write tracking): every page a submission reads is compared (exact by construction);
// - track (default when the port gives page write tracking, plat_written_pages): only pages written since the last
//   look are compared (each binding asks the tracking once per submission); pages the GPU writes are always compared.
// NXGLUE_DEBUG_TEST=region_mirror_verify=1: track mode compares N extra unflagged pages per submission as well (a miss is
//   logged and fixed), and every mode reads back idle mirror pages against the shadow (the GPU copies themselves).
// NXGLUE_DEBUG_TEST=region_mirror_test (negative controls, with VERIFY): =1 every 64th refreshed page skips its GPU copy
//   (the read-back must catch it); =2 (track mode) every 16th write-marked page is taken as clean (the sample must);
//   =3 (track mode) every 16th page sent is sent wrong (one byte flipped in shadow and mirror alike, as if the guest
//   rewrote it after the send without a write mark; the sample must catch it). =2 only fires when the game writes
//   tracked pages: a route that writes none (one game's pool-class windows, upload Stage 2 G3) shows 0 misses under
//   =2 by construction - the stats' "marked looks" count says whether there was anything to skip. =3 needs no writes.
// NXGLUE_DEBUG_TUNE=region_mirror_mb: budget for mirrors (default 96, or from the device with NXGLUE_DEBUG_FEATURE=device_budgets=1: mem_budgets;
// the shadows take as much host memory again). Past it, a region is copied for the rest of the run (default), or with
// NXGLUE_DEBUG_FEATURE=region_mirror_evict=1 the least recently used mirror the pending submission doesn't read makes room (as the
// pool-class windows do). NXGLUE_DEBUG_TUNE=region_mirror_slots (default 256, 64 to 16384): the table of mirrors and windows,
// allocated once when either first turns on; full, a region is copied.
// regions larger than NXGLUE_DEBUG_TUNE=region_mirror_max_mb (default 16) are mirrored in windows instead (the pool-class windows
// below: NXGLUE_DEBUG_TUNE=pool_classify_window_kb around the ranges bound, LRU within NXGLUE_DEBUG_TUNE=pool_classify_mb, track mode). One
// game's 299 MB CPU-cached pool was too large for a mirror and copied ~266 MB a frame on Turnip, unchanged (copy census
// 11-25). NXGLUE_DEBUG_TUNE=pool_classify=0, or no page write tracking: copied as before.
Mirror *mir;
int mir_cap, n_mir, mir_last = -1;
static int mir_evict = -1;
static bool mir_table(void) {  // (once: the table, from the setting)
    if (mir || mir_cap < 0) return mir != NULL;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:region_mirror_slots");
    int n = e && atoi(e) > 0 ? atoi(e) : 256;
    n = n < 64 ? 64 : n > 16384 ? 16384 : n;
    mir = calloc((size_t)n, sizeof *mir);
    if (!mir) { mir_cap = -1; LOG("[vk] region mirrors: no memory for a table of %d\n", n); return false; }
    mir_cap = n;
    const char *v = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:region_mirror_evict");
    mir_evict = v && atoi(v) != 0;
    return true;
}
static uint64_t mir_bytes;
__typeof__(mir_dead) mir_dead;
int n_mir_dead;
static uint64_t ms_binds, ms_bytes, ms_pages_chk, ms_pages_sent, ms_compare_bytes, ms_fallback, ms_verify_pages,
    ms_track_miss, ms_test_skips, ms_gpu_bad, ms_mark_looks;
static int mir_mode = -1;  // 0 off, 1 compare, 2 track
static int mir_verify, mir_test, mir_verify_n = 16;
static uint64_t mir_test_n, ms_verify_track;
static uint64_t mir_budget, mir_max;

// ---- data-use classes of shader-code pools (upload spec Stage 2, option (b)). By its flags a SHADER_CODE
// pool is read by the CPU only (regions.c), so vertex / index data in one took the plain copy at every submission:
// One game keeps its geometry in one 810 MB CPU_CACHED | SHADER_CODE pool (with dozens of CPU_NO_ACCESS shader pools
// nested inside) and copied 18-40 MB a frame of it, all unchanged (census 11-17). A shader-code pool the game binds as
// vertex / index data (a detected fact: the binding itself) is classed as data: its bindings come from mirror windows
// (the region mirrors above, always in track mode) - each page sent once, and again only when the port's page write
// tracking or a library write mark (the change oracle, chg) says the CPU wrote it, or when the GPU writes it.
// Pages are staged in GPU order like every mirror page (the submission's upload buffer): nothing is read in place, so
// a guest rewrite while earlier GPU work is in flight never reaches that work.
// Needs write tracking: without it (no tracking, or a range it can't answer) the pool keeps the plain copy / the
// compare. Tracking starts at the first such binding only: ports with no shader-code vertex data see no change.
// Windows: aligned NXGLUE_DEBUG_TUNE=pool_classify_window_kb (default 4096) around the ranges bound; a binding over a window edge
// gets a window spanning it (up to 4 windows' size, else copied). NXGLUE_DEBUG_TUNE=pool_classify_mb (default 128; the CPU
// shadows take as much host memory again): the least recently used window the pending submission doesn't read makes
// room. NXGLUE_DEBUG_TUNE=pool_classify=0: off (copied as before). Verify / negative controls: NXGLUE_DEBUG_TEST=region_mirror_verify / _TEST.
// (A port that knows its shader-code pools hold data may instead put the CPU_CACHED ones on dma-bufs read in place:
//  GFXHOST_POOL_DMAHEAP_SHADER, dmapool.c - its guest writes are then untracked.)
static int cls_state = -1;  // -1 undecided (no shader-code binding yet), 0 off, 1 on
uint64_t cls_win, cls_budget, cls_bytes, cls_rej_lo, cls_rej_hi;
static int cls_n;
static uint64_t cs_binds, cs_bytes, cs_fallback, cs_evicted, cs_windows;
static bool cls_on(void) {
    if (cls_state >= 0) return cls_state;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_classify");
    cls_state = 0;
    if (e && !atoi(e)) return false;
    if (gfxhost__whole_heap()) { LOG("[vk] pool classes: not used (whole-heap path)\n"); return false; }
    uint32_t g;
    if (!(pt_init("shader-code pools bound as data") && pages_cpu_written(TRACK_PROBE_PAGE, 4096, 0, &g) >= 0)) {
        LOG("[vk] pool classes: shader-code pools bound as vertex / index data stay copied (no page write tracking from the port)\n");
        return false;
    }
    const char *w = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_classify_window_kb"), *b = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_classify_mb");
    cls_win = (uint64_t)(w && atoi(w) >= 64 ? atoi(w) : 4096) << 10;
    while (cls_win & (cls_win - 1)) cls_win &= cls_win - 1;  // (a power of two)
    cls_budget = (uint64_t)(b && atoi(b) > 0 ? atoi(b) : 128) << 20;
    if (!mir_table()) return false;
    if (mir_mode <= 0) {  // (mirrors off: their verify / test switches serve the windows)
        const char *v = gfxhost__getenv("NXGLUE_DEBUG_TEST:region_mirror_verify"), *t = gfxhost__getenv("NXGLUE_DEBUG_TEST:region_mirror_test");
        mir_verify = v && atoi(v) > 0;
        if (mir_verify && atoi(v) > 1) mir_verify_n = atoi(v);
        mir_test = t ? atoi(t) : 0;
    }
    cls_state = 1;
    LOG("[vk] pool classes: on - shader-code pools bound as vertex / index data are mirrored in %llu KB windows (write-tracking), "
        "budget %llu MB%s%s\n", (unsigned long long)(cls_win >> 10), (unsigned long long)(cls_budget >> 20), mir_verify ? ", verify" : "",
        mir_test ? " (TEST: negative control on)" : "");
    return true;
}

static bool mirror_on(void) {
    if (mir_mode >= 0) return mir_mode > 0;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:region_mirror");
    mir_mode = 0;
    // (overlap safety: the imported pools aren't read in place, so their regions are mirrored too)
    if ((e && !atoi(e)) || gfxhost__whole_heap() || (!e && region_import_on() && !(ovs_flags() & OVS_NO_INPLACE))) {
        if (e && atoi(e)) LOG("[vk] region mirrors: not used (whole-heap path)\n");
        return false;
    }
    if (region_import_on() && (ovs_flags() & OVS_NO_INPLACE)) LOG("[vk] region mirrors: for every pool region (overlap safety: none read in place)\n");
    else if (region_import_on()) LOG("[vk] region mirrors: for the regions still copied (the others are imported in place)\n");
    const char *m = gfxhost__getenv("NXGLUE_DEBUG_TUNE:region_mirror_mode");
    uint32_t g;
    bool tracked = pt_init("region mirrors") && pages_cpu_written(TRACK_PROBE_PAGE, 4096, 0, &g) >= 0;
    if (!e && !tracked) {  // (default: only with write tracking; compare mode costs CPU on small boards)
        LOG("[vk] region mirrors: not used (no page write tracking from the port; NXGLUE_DEBUG_FEATURE=region_mirror=1 compares)\n");
        return false;
    }
    mir_mode = m && !strcmp(m, "compare") ? 1 : m && !strcmp(m, "track") ? (tracked ? 2 : 1) : tracked ? 2 : 1;
    const char *v = gfxhost__getenv("NXGLUE_DEBUG_TEST:region_mirror_verify"), *t = gfxhost__getenv("NXGLUE_DEBUG_TEST:region_mirror_test");
    mir_verify = v && atoi(v) > 0;
    if (mir_verify && atoi(v) > 1) mir_verify_n = atoi(v);
    mir_test = t ? atoi(t) : 0;
    const char *b = gfxhost__getenv("NXGLUE_DEBUG_TUNE:region_mirror_mb"), *x = gfxhost__getenv("NXGLUE_DEBUG_TUNE:region_mirror_max_mb");
    mem_budgets();
    mir_budget = b ? (uint64_t)atoi(b) << 20 : bud_mir;
    mir_max = (uint64_t)(x ? atoi(x) : 16) << 20;
    if (!mir_table()) { mir_mode = 0; return false; }
    LOG("[vk] region mirrors: on, %s mode%s%s, budget %llu MB%s, regions up to %llu MB, table %d\n", mir_mode == 2 ? "write-tracking" : "compare",
        mir_verify ? ", verify" : "", mir_test == 1 ? ", TEST 1 (skips GPU copies on purpose)" : mir_test == 2 ? ", TEST 2 (ignores write marks on purpose)" : mir_test == 3 ? ", TEST 3 (sends wrong pages on purpose)" : "", (unsigned long long)(mir_budget >> 20),
        mir_evict ? " (least recently used evicted)" : "", (unsigned long long)(mir_max >> 20), mir_cap);
    return true;
}

void mirror_free(Mirror *m, bool now) {
    if (m->buf) {
        if (now || n_mir_dead == 64) { if (!now) vk_wait_seq(vk_pending_seq() - 1); vmaDestroyBuffer(g_vk.vma, m->buf, m->mem); }
        else mir_dead[n_mir_dead].b = m->buf, mir_dead[n_mir_dead].m = m->mem, mir_dead[n_mir_dead++].seq = vk_pending_seq();
    }
    if (m->cls) cls_bytes -= (uint64_t)m->np * VC_PAGE, cls_n--;
    else mir_bytes -= (uint64_t)m->np * VC_PAGE;
    free(m->shadow); free(m->chk); free(m->fill); free(m->gen);
    memset(m, 0, sizeof *m);
}
static void mirror_free_dead(void) {
    VkDone d = vk_done_begin();
    int w = 0;
    for (int i = 0; i < n_mir_dead; i++)
        if (vk_done(&d, mir_dead[i].seq)) vmaDestroyBuffer(g_vk.vma, mir_dead[i].b, mir_dead[i].m);
        else mir_dead[w++] = mir_dead[i];
    n_mir_dead = w;
}

static Mirror *mirror_new(int freei, const GfxhostRegion *r, uint64_t lo, uint64_t hi, bool cls);
static Mirror *cls_get(const GfxhostRegion *r, uint64_t addr, uint64_t size);
// (mon: the region mirrors are on; else only shader-code pools bound as data - cls_get - are mirrored)
static Mirror *mirror_get(uint64_t addr, uint64_t size, bool mon) {
    GfxhostRegion r;
    if (mir_last >= 0 && mir[mir_last].buf && addr >= mir[mir_last].lo && addr + size <= mir[mir_last].hi) {
        // (still the region there? a pool made over the same storage is a new region: its own mirror)
        if (!gfxhost__region_at(addr, &r) || r.id == mir[mir_last].id) return &mir[mir_last];
    } else if (!gfxhost__region_at(addr, &r)) return NULL;
    if (addr + size > r.hi || r.backing == RGN_NO_GPU) return NULL;
    if (r.backing == RGN_SHADER_CODE) return cls_get(&r, addr, size);
    if (!mon) { cls_rej_lo = r.lo, cls_rej_hi = r.hi; return NULL; }  // (not a shader-code pool: the next bindings in it skip the lookup)
    int freei = -1;
    for (int i = 0; i < n_mir; i++) {
        if (!mir[i].buf) { if (freei < 0) freei = i; continue; }
        if (mir[i].cls) continue;  // (windows of a shader-code pool: a pool nested in it is not a replacement)
        if (mir[i].id == r.id) return &mir[mir_last = i];
        if (mir[i].lo < r.hi && r.lo < mir[i].hi) mirror_free(&mir[i], false);  // (a retired pool's: replaced)
        if (!mir[i].buf && freei < 0) freei = i;
    }
    uint64_t plo = r.lo & ~(VC_PAGE - 1), np = (r.hi - plo + VC_PAGE - 1) / VC_PAGE;
    if (np * VC_PAGE > mir_max) {  // (too large for one mirror: windows of it)
        Mirror *w = cls_get(&r, addr, size);
        if (w) lim_over_win++;
        else lim_over_copied++;
        if (lim_log(lim_over_win + lim_over_copied))
            LOG("[vk] limits: pool %llx + %llu KB is over NXGLUE_DEBUG_TUNE=region_mirror_max_mb (%llu MB): %llu binds from windows, %llu copied so far\n",
                (unsigned long long)r.lo, (unsigned long long)((r.hi - r.lo) >> 10), (unsigned long long)(mir_max >> 20),
                (unsigned long long)lim_over_win, (unsigned long long)lim_over_copied);
        return w;
    }
    uint64_t seq = vk_pending_seq();
    while (mir_bytes + np * VC_PAGE > mir_budget) {  // (over the budget: copied, or with NXGLUE_DEBUG_FEATURE=region_mirror_evict room made)
        int v = -1;
        if (mir_evict > 0 && np * VC_PAGE <= mir_budget)
            for (int i = 0; i < n_mir; i++)
                if (mir[i].buf && !mir[i].cls && mir[i].last_use < seq && (v < 0 || mir[i].last_use < mir[v].last_use)) v = i;
        if (v < 0) {
            if (lim_log(++lim_mir_budget))
                LOG("[vk] limits: region mirror budget full (%llu of %llu MB, NXGLUE_DEBUG_TUNE=region_mirror_mb): pool %llx + %llu KB copied (%llu so far)\n",
                    (unsigned long long)(mir_bytes >> 20), (unsigned long long)(mir_budget >> 20), (unsigned long long)r.lo,
                    (unsigned long long)((r.hi - r.lo) >> 10), (unsigned long long)lim_mir_budget);
            return NULL;
        }
        mirror_free(&mir[v], false);
        if (lim_log(++lim_mir_evicted))
            LOG("[vk] limits: region mirror budget full (%llu MB): least recently used mirror evicted (%llu so far)\n",
                (unsigned long long)(mir_budget >> 20), (unsigned long long)lim_mir_evicted);
        if (freei < 0 || v < freei) freei = v;
    }
    return mirror_new(freei, &r, r.lo, r.hi, false);
}

// A window [lo, hi) of a shader-code pool bound as data, or of a pool too large for one region mirror: an existing one
// holding the range, or a new one
static Mirror *cls_get(const GfxhostRegion *r, uint64_t addr, uint64_t size) {
    if ((r->flags & 0x8) || !cls_on()) return NULL;  // (GPU_NO_ACCESS: never GPU data)
    int freei = -1;
    for (int i = 0; i < n_mir; i++) {
        if (!mir[i].buf) { if (freei < 0) freei = i; continue; }
        if (mir[i].cls && mir[i].id == r->id && addr >= mir[i].lo && addr + size <= mir[i].hi) return &mir[mir_last = i];
    }
    uint64_t lo = addr & ~(cls_win - 1), hi = (addr + size + cls_win - 1) & ~(cls_win - 1);
    if (lo < r->lo) lo = r->lo;
    if (hi > r->hi) hi = r->hi;
    uint64_t np = (hi - (lo & ~(VC_PAGE - 1)) + VC_PAGE - 1) / VC_PAGE, seq = vk_pending_seq();
    if (np * VC_PAGE > 4 * cls_win) { cs_fallback++; return NULL; }
    while (cls_bytes + np * VC_PAGE > cls_budget) {  // (room: the least recently used window the pending submission doesn't read)
        int v = -1;
        for (int i = 0; i < n_mir; i++)
            if (mir[i].buf && mir[i].cls && mir[i].last_use < seq && (v < 0 || mir[i].last_use < mir[v].last_use)) v = i;
        if (v < 0) { cs_fallback++; return NULL; }
        mirror_free(&mir[v], false);
        cs_evicted++;
        if (freei < 0 || v < freei) freei = v;
    }
    Mirror *m = mirror_new(freei, r, lo, hi, true);
    if (!m) { cs_fallback++; return NULL; }
    if (cs_windows++ < 8 || (cs_windows & 63) == 0)
        LOG("[vk] pool windows: %s pool %llx + %llu KB (flags %#x) bound as data: window %llx + %llu KB (%d windows, %.1f MB)\n",
            r->backing == RGN_SHADER_CODE ? "shader-code" : "large", (unsigned long long)r->lo,
            (unsigned long long)((r->hi - r->lo) >> 10), r->flags, (unsigned long long)lo,
            (unsigned long long)((hi - lo) >> 10), cls_n, cls_bytes / 1048576.0);
    return m;
}

static Mirror *mirror_new(int freei, const GfxhostRegion *r, uint64_t lo, uint64_t hi, bool cls) {
    uint64_t plo = lo & ~(VC_PAGE - 1), np = (hi - plo + VC_PAGE - 1) / VC_PAGE;
    if (freei < 0) {
        if (n_mir >= mir_cap) {
            if (lim_log(++lim_mir_table))
                LOG("[vk] limits: mirror table full (%d, NXGLUE_DEBUG_TUNE=region_mirror_slots): pool %llx + %llu KB copied (%llu so far)\n", mir_cap,
                    (unsigned long long)r->lo, (unsigned long long)((r->hi - r->lo) >> 10), (unsigned long long)lim_mir_table);
            return NULL;
        }
        freei = n_mir++;
    }
    Mirror *m = &mir[freei];
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = np * VC_PAGE,
                             .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
                                  .flags = mir_verify ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT : 0};
    VmaAllocationInfo info;
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &m->buf, &m->mem, &info) != VK_SUCCESS) {
        static int nlog;
        if (nlog++ < 4) LOG("[vk] region mirror %llx + %llu KB: no memory, copied\n", (unsigned long long)lo, (unsigned long long)((hi - lo) >> 10));
        m->buf = VK_NULL_HANDLE;
        return NULL;
    }
    gfxhost__memtrace_note(cls ? "pool class window" : "region mirror", np * VC_PAGE, (int)info.memoryType);
    m->id = r->id, m->lo = lo, m->hi = hi, m->plo = plo, m->np = (uint32_t)np, m->map = info.pMappedData, m->cls = cls;
    m->shadow = malloc(np * VC_PAGE), m->chk = calloc(np, 8), m->fill = calloc(np, 8), m->gen = calloc(np, 4);
    m->last_use = vk_pending_seq();
    if (!m->shadow || !m->chk || !m->fill || !m->gen) {  // (out of host memory: dropped again, copied)
        vmaDestroyBuffer(g_vk.vma, m->buf, m->mem);
        free(m->shadow); free(m->chk); free(m->fill); free(m->gen);
        memset(m, 0, sizeof *m);
        return NULL;
    }
    if (cls) { cls_bytes += np * VC_PAGE, cls_n++; return &mir[mir_last = freei]; }
    mir_bytes += np * VC_PAGE;
    if (n_mir <= 16 || (n_mir & 15) == 0)
        LOG("[vk] region mirror %llx + %llu KB (%s): %d mirrors, %llu MB\n", (unsigned long long)r->lo,
            (unsigned long long)((r->hi - r->lo) >> 10), gfxhost__region_backing_name(r->backing), n_mir, (unsigned long long)(mir_bytes >> 20));
    return &mir[mir_last = freei];
}

// Pages [p0, p1] of m up to date for the pending submission; their changes recorded into its upload buffer
static void mirror_refresh(Mirror *m, uint32_t p0, uint32_t p1, uint64_t seq) {
    uint64_t run_lo = 0, run_n = 0;
    bool tracked = mir_mode == 2 || m->cls;
    uint32_t now = 0;  // (the look's generation: what each page looked at records - a mark made since is newer)
    // (the tracking can't answer for the range - outside the heap, a pool on a dma-buf: every page compared this time)
    if (tracked && pages_cpu_written(m->plo + (uint64_t)p0 * VC_PAGE, (uint64_t)(p1 - p0 + 1) * VC_PAGE, 0, &now) < 0) tracked = false;
    static uint32_t vrr;  // (verify: round robin over the unflagged pages)
    int vleft = mir_verify && tracked ? mir_verify_n : 0;
    for (uint32_t p = p0; p <= p1 + 1; p++) {
        bool send = false;
        if (p <= p1 && m->chk[p] != seq) {
            ms_pages_chk++;
            uint64_t ga = m->plo + (uint64_t)p * VC_PAGE, a = ga < m->lo ? m->lo : ga, b = ga + VC_PAGE > m->hi ? m->hi : ga + VC_PAGE;
            uint8_t *sh = m->shadow + (a - m->plo);
            const uint8_t *g = (const uint8_t *)(uintptr_t)a;
            bool look = !tracked || !m->chk[p];
            if (tracked && !look) {
                uint64_t hp = (ga - HEAP_BASE) / VC_PAGE;
                look = chg_gen(&chg, hp) > m->gen[p] || vc_page_gpu[hp];
                if (look) ms_mark_looks++;
                if (look && mir_test == 2 && (++mir_test_n & 15) == 0) look = false, ms_test_skips++;  // (negative control)
                if (!look && vleft > 0 && ((vrr++ & 7) == 0)) {  // (verify: a sample of the pages the tracking calls clean)
                    vleft--;
                    ms_verify_track++;
                    if (memcmp(sh, g, b - a)) {
                        ms_track_miss++;
                        static int nlog;
                        if (nlog++ < 20) LOG("[vk] region mirror VERIFY: page %llx changed without a write mark\n", (unsigned long long)ga);
                        look = true;
                    }
                }
            }
            if (tracked) m->gen[p] = now;
            else m->gen[p] = 0;  // (compared, not tracked: the next tracked look takes any mark as newer)
            if (look) {
                ms_compare_bytes += b - a;
                if (!m->chk[p] || memcmp(sh, g, b - a)) {
                    memcpy(sh, g, b - a);
                    send = true;
                    if (mir_test == 3 && tracked && (++mir_test_n & 15) == 0) sh[0] ^= 0xa5, ms_test_skips++;  // (negative control)
                }
            }
            m->chk[p] = seq;
        }
        if (send && mir_test == 1 && (++mir_test_n & 63) == 0) send = false, ms_test_skips++;  // (negative control)
        if (send) {
            if (!run_n) run_lo = p;
            run_n++;
            ms_pages_sent++;
            m->fill[p] = seq;
            continue;
        }
        if (!run_n) continue;
        // a run of pages to send: staged from the shadow (what the mirror is to hold), copied before this submission's draws
        VkSpan st = vk_transient_copy(m->shadow + run_lo * VC_PAGE, run_n * VC_PAGE, 16);
        VkBufferCopy rg = {st.off, run_lo * VC_PAGE, run_n * VC_PAGE};
        rec_CmdCopyBuffer(vk_upload_cmd(), st.buf, m->buf, 1, &rg);
        run_n = 0;
    }
}

// Vertex / index data [addr, addr + size) from its region's mirror; false: not mirrored (copied as before)
bool mirror_bind(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (!size || addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX) return false;
    bool mon = mirror_on();
    if (!mon && (cls_state == 0 || (addr >= cls_rej_lo && addr + size <= cls_rej_hi))) return false;  // (pool classes only)
    if (mon && gmir_on() && gmir_direct(addr, size, buf, off)) return true;  // (the GPU's own copy where a dispatch stored)
    if (n_mir_dead) mirror_free_dead();
    Mirror *m = mirror_get(addr, size, mon);
    if (!m) { if (mon) ms_fallback++; return false; }
    uint64_t seq = vk_pending_seq();
    uint32_t p0 = (uint32_t)((addr - m->plo) / VC_PAGE), p1 = (uint32_t)((addr + size - 1 - m->plo) / VC_PAGE);
    bool all = true;
    for (uint32_t p = p0; p <= p1 && all; p++) all = m->chk[p] == seq;
    if (!all) mirror_refresh(m, p0, p1, seq);
    m->last_use = seq;
    if (m->cls) cs_binds++, cs_bytes += size;
    else ms_binds++, ms_bytes += size;
    *buf = m->buf;
    *off = addr - m->plo;
    return true;
}

// Verify (every stats window): mirror pages the GPU is done writing, read back against the shadow
static void mirror_verify_gpu(void) {
    if (!mir_verify) return;
    uint64_t done = vk_completed_seq();
    int budget = 512;
    static int mi;
    static uint32_t pi;
    for (int k = 0; k < n_mir && budget > 0; k++, mi = (mi + 1) % (n_mir ? n_mir : 1), pi = 0) {
        Mirror *m = &mir[mi % n_mir];
        if (!m->buf || !m->map) continue;
        vmaInvalidateAllocation(g_vk.vma, m->mem, 0, VK_WHOLE_SIZE);
        for (; pi < m->np && budget > 0; pi++) {
            if (!m->chk[pi] || m->fill[pi] > done) continue;
            uint64_t ga = m->plo + (uint64_t)pi * VC_PAGE, a = ga < m->lo ? m->lo : ga, b = ga + VC_PAGE > m->hi ? m->hi : ga + VC_PAGE;
            budget--;
            ms_verify_pages++;
            if (memcmp(m->map + (a - m->plo), m->shadow + (a - m->plo), b - a)) {
                ms_gpu_bad++;
                static int nlog;
                if (nlog++ < 20) LOG("[vk] region mirror VERIFY: mirror page %llx differs from what was sent\n", (unsigned long long)ga);
            }
        }
        if (pi < m->np) break;
    }
}

// The limits' counters since start, one line in each stats window they change (fixed-limits census 11-27)
static void limits_stats(void) {
    if (mir_mode <= 0 && cls_state != 1 && vc_on != 1) return;
    static uint64_t last;
    uint64_t sum = lim_mir_budget + lim_mir_evicted + lim_mir_table + lim_over_win + lim_over_copied + lim_vc_evicted + lim_vc_refused +
                   lim_vc_range + lim_vc_probe + lim_vc_probe_drop + lim_vc_dead_waits + (mir_bytes >> 20) + (vc_bytes >> 20) + (uint64_t)n_mir + 1;
    if (sum == last) return;
    last = sum;
    LOG("[vk] limits since start: region mirrors %llu/%llu MB: %llu copied at the budget, %llu evicted | mirror table %d/%d: %llu copied | "
        "pools over %llu MB: %llu binds from windows, %llu copied | vertex cache %llu/%llu MB: %llu evicted, %llu read in place (full) | "
        "vertex ranges over %llu MB: %llu read in place (%.1f MB) | vertex entries %u: %llu copied again (probes), %llu dropped for a slot | "
        "vertex dead buffers %u: %llu GPU waits (%.1f ms)\n",
        (unsigned long long)(mir_bytes >> 20), (unsigned long long)(mir_budget >> 20), (unsigned long long)lim_mir_budget,
        (unsigned long long)lim_mir_evicted, n_mir, mir_cap, (unsigned long long)lim_mir_table, (unsigned long long)(mir_max >> 20),
        (unsigned long long)lim_over_win, (unsigned long long)lim_over_copied, (unsigned long long)(vc_bytes >> 20),
        (unsigned long long)(vc_budget >> 20), (unsigned long long)lim_vc_evicted, (unsigned long long)lim_vc_refused,
        (unsigned long long)(vc_max_range >> 20), (unsigned long long)lim_vc_range, lim_vc_range_bytes / 1048576.0, vc_cap,
        (unsigned long long)lim_vc_probe, (unsigned long long)lim_vc_probe_drop, vc_dead_cap, (unsigned long long)lim_vc_dead_waits,
        lim_vc_dead_wait_ns / 1e6);
}

void mirror_stats(void) {
    limits_stats();
    if (mir_mode <= 0 && cls_state != 1) return;
    mirror_verify_gpu();
    char ttail[96] = "";
    if (mir_test) snprintf(ttail, sizeof ttail, " (TEST %d: negative control on, %llu faults made)", mir_test, (unsigned long long)ms_test_skips);
    if (cls_state == 1) {
        char tail[448] = "";
        if (mir_mode <= 0) {  // (the page counters are the windows' alone)
            snprintf(tail, sizeof tail, " | pages: %llu looked at, %llu sent (%.1f MB), compared %.1f MB | verify since start: %llu clean pages compared, "
                     "%llu tracking misses (%llu marked looks); %llu window pages read back, %llu GPU mismatches%s", (unsigned long long)ms_pages_chk,
                     (unsigned long long)ms_pages_sent, ms_pages_sent * 4096 / 1048576.0, ms_compare_bytes / 1048576.0,
                     (unsigned long long)ms_verify_track, (unsigned long long)ms_track_miss, (unsigned long long)ms_mark_looks,
                     (unsigned long long)ms_verify_pages, (unsigned long long)ms_gpu_bad, ttail);
            ms_pages_chk = ms_pages_sent = ms_compare_bytes = 0;
        }
        LOG("[vk] pool classes: %d windows, %.1f MB | %llu binds (%.1f MB) from windows, %llu copied (too wide / no room), %llu evicted%s\n",
            cls_n, cls_bytes / 1048576.0, (unsigned long long)cs_binds, cs_bytes / 1048576.0, (unsigned long long)cs_fallback,
            (unsigned long long)cs_evicted, tail);
        cs_binds = cs_bytes = cs_fallback = cs_evicted = 0;
        if (mir_mode <= 0) return;
    }
    LOG("[vk] region mirrors: %d, %.1f MB | %llu binds (%.1f MB) from mirrors, %llu not mirrored | pages: %llu looked at, "
        "%llu sent (%.1f MB), compared %.1f MB | verify since start: %llu clean pages compared, %llu tracking misses (%llu marked looks); %llu mirror pages read back, %llu GPU mismatches%s\n",
        n_mir, mir_bytes / 1048576.0, (unsigned long long)ms_binds, ms_bytes / 1048576.0, (unsigned long long)ms_fallback,
        (unsigned long long)ms_pages_chk, (unsigned long long)ms_pages_sent, ms_pages_sent * 4096 / 1048576.0,
        ms_compare_bytes / 1048576.0, (unsigned long long)ms_verify_track, (unsigned long long)ms_track_miss,
        (unsigned long long)ms_mark_looks, (unsigned long long)ms_verify_pages, (unsigned long long)ms_gpu_bad, ttail);
    ms_binds = ms_bytes = ms_pages_chk = ms_pages_sent = ms_compare_bytes = ms_fallback = 0;
}

void ovs_stats(void) {  // (overlap safety: the merge's conflicts and the pool bindings not read in place, per period)
    if (!ovs_flags()) return;
    pthread_mutex_lock(&gmir_lock);
    uint64_t rb = gms_rb, words = gms_words, pend = gms_cpu_pending, after = gms_cpu_after;
    gms_rb = gms_words = gms_cpu_pending = gms_cpu_after = 0;
    pthread_mutex_unlock(&gmir_lock);
    LOG("[vk] overlap safety: %llu readbacks merged, %llu GPU words written back, CPU writes kept over the GPU's: %llu "
        "pending + %llu in the slot; %llu pool bindings not read in place\n", (unsigned long long)rb, (unsigned long long)words,
        (unsigned long long)pend, (unsigned long long)after, (unsigned long long)ovs_inplace_declined);
    ovs_inplace_declined = 0;
    ipg_stats();
}

