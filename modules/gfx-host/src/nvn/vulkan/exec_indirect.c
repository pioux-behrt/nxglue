// gfx-host Vulkan executor: indirect draws and dispatches, buffer clears.
// Split out of exec.c (research/optimization-study-20261125.md row S2); shared state in exec_int.h.
#include "exec_int.h"

// ================================================================== indirect draws and dispatches, buffer clears
// NVN's DrawArraysIndirect / DrawElementsIndirect / MultiDraw*IndirectCount / DispatchComputeIndirect take their counts
// from a guest buffer that the GPU may have written (GPU-driven culling: a dispatch writes instance counts, ClearBuffer
// resets them). The records are the NVN layouts, which are Vulkan's: {count, instances, first, first instance} and
// {count, instances, first index, base vertex, first instance}, {x, y, z}. Which path a call takes depends on where
// the GPU's current copy of those bytes is (ind_src):
//  - copies (gmir_on: the default, whole heap off): a dispatch's stores stay in its slot (gmir_direct) until they are
//    written back at a fence wait. If a slot covers the args, it is the GPU's own copy, so the GPU path reads it from
//    the slot. With no slot, no GPU work wrote them since the last write-back, and draws see guest memory as of their
//    recording: the CPU path reads the args now, with no wait;
//  - in place (the heap or an imported pool, no copies): stores land in guest memory in GPU order, so the GPU path reads
//    them from that buffer. A call that takes the CPU path waits for the GPU first (renderer_flush).
// GPU path, as Ryujinx (MIT) does it in DrawManager.DrawIndirect and MacroHLE: vkCmdDraw[Indexed]Indirect or
// vkCmdDispatchIndirect on that buffer. The index buffer is bound from its address with a reach of max(the CPU's view
// of first + count, 64 Ki) indices, at most 64 Mi, cut at the end of the pool region. Vertex streams are bound as the
// game bound them, or with that reach where the copy needs a size. For a dispatch, the GPU also copies the group counts
// into the dispatch's own driver constants (c0[0x200]), where translated shaders read them. A draw needs a native
// topology, 16/32-bit indices and drawIndirectFirstInstance (the args may give a first instance); otherwise it takes
// the CPU path.
// CPU path: the args are read on the CPU and the call runs as a direct draw or dispatch. An instance count or group
// count of 0 draws or dispatches nothing.
// MultiDraw*IndirectCount always takes the CPU path, count included (drawIndirectCount is not requested from the
// device).
// ClearBuffer: if a slot covers the range, vkCmdFillBuffer into the slot (the next storing dispatch's read-back carries
// the cleared words to guest memory, as it does that dispatch's stores). If the range is in place, vkCmdFillBuffer
// there. Otherwise renderer_flush, then a CPU fill.
// NXGLUE_DEBUG_FEATURE=indirect=0: the CPU path for all of them (with a wait where the GPU may have written the args).
// Stats: a "[vk] indirect" line in each stats window that had any.
enum { IND_GPU, IND_CPU, IND_CS_GPU, IND_CS_CPU, IND_CLR_GPU, IND_CLR_CPU, IND_WAITS, IND_N };
static uint64_t ind_n[IND_N];
static uint32_t ind_said;
static void ind_count(int k) {  // (each path's first use is logged once: tests/capture/indirect.sh reads the lines)
    static const char *const what[IND_N] = {"draw on the GPU", "draw read on the CPU", "dispatch on the GPU", "dispatch read on the CPU",
                                            "buffer clear on the GPU", "buffer clear on the CPU", "wait for the GPU"};
    if (!ind_n[k]++ && !(ind_said & 1u << k)) ind_said |= 1u << k, LOG("[vk] indirect: first %s\n", what[k]);
}
void ind_stats(void) {
    uint64_t t = 0;
    for (int i = 0; i < IND_N; i++) t += ind_n[i];
    if (!t) return;
    LOG("[vk] indirect: draws gpu %llu cpu %llu, dispatches gpu %llu cpu %llu, buffer clears gpu %llu cpu %llu, waits %llu\n",
        (unsigned long long)ind_n[IND_GPU], (unsigned long long)ind_n[IND_CPU], (unsigned long long)ind_n[IND_CS_GPU],
        (unsigned long long)ind_n[IND_CS_CPU], (unsigned long long)ind_n[IND_CLR_GPU], (unsigned long long)ind_n[IND_CLR_CPU],
        (unsigned long long)ind_n[IND_WAITS]);
    memset(ind_n, 0, sizeof ind_n);
}
static bool ind_gpu_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:indirect"); on = !e || atoi(e) != 0; }
    return on;
}
static bool ind_first_instance(void) {  // (vk_setup.c enables drawIndirectFirstInstance where the device has it)
    static int has = -1;
    if (has < 0) {
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(g_vk.phys, &f);
        has = f.drawIndirectFirstInstance != 0;
        if (!has) LOG("[vk] no drawIndirectFirstInstance: indirect draws read their counts on the CPU\n");
    }
    return has;
}
// 1: the GPU's current copy of [addr, addr + size) is *buf + *off; 0: guest memory is current for what is recorded now;
// -1: the GPU may have written it in place (the CPU waits before it reads)
static int ind_src(uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {
    if (gmir_on()) return gmir_direct(addr, size, buf, off) ? 1 : 0;
    if (region_direct(addr, size, buf, off)) return 1;
    if (gmem_buf && !gc_shift && addr >= HEAP_BASE && addr + size <= HEAP_BASE + gmem_size) {
        heap_clean(addr, size);
        *buf = gmem_buf, *off = addr - HEAP_BASE;
        return 1;
    }
    return -1;
}
static void ind_wait(int where) {
    if (where == 0) return;
    wait_why = "indirect counts";
    renderer_flush();  // (also writes back what dispatches stored: gmir_writeback)
    ind_count(IND_WAITS);
}
uint64_t ind_index_reach(uint64_t iaddr, uint32_t isz, uint32_t hint) {
    uint64_t n = hint < IND_REACH_MIN ? IND_REACH_MIN : hint > 0x4000000u ? 0x4000000u : hint;
    uint64_t size = n * isz;
    GfxhostRegion rg;
    if (gfxhost__region_at(iaddr, &rg) && rg.hi > iaddr && size > rg.hi - iaddr) size = (rg.hi - iaddr) / isz * isz;
    if (iaddr >= HEAP_BASE && iaddr - HEAP_BASE < HEAP_MAX && size > HEAP_MAX - (iaddr - HEAP_BASE))
        size = (HEAP_MAX - (iaddr - HEAP_BASE)) / isz * isz;
    return size ? size : isz;
}
// One draw from its record a (CPU path): a direct draw's record, as cmdbuf.c makes them
static void ind_draw_cpu(uint32_t mode, bool indexed, uint32_t itype, uint64_t iaddr, const uint32_t *a) {
    if (!a[0] || !a[1]) return;  // (no vertices or no instances: culled)
    CmdRec d = {.op = indexed ? CMD_DRAW_ELEMENTS : CMD_DRAW_ARRAYS, .size = sizeof d};
    d.x[0] = mode;
    if (indexed) {
        uint32_t isz = itype == 0 ? 1 : itype == 1 ? 2 : 4;
        d.x[1] = itype, d.x[2] = a[0], d.x[3] = iaddr + (uint64_t)a[2] * isz, d.x[4] = (uint64_t)(int64_t)(int32_t)a[3];
        d.x[5] = a[4], d.x[6] = a[1];
    } else {
        d.x[1] = a[2], d.x[2] = a[0], d.x[3] = a[3], d.x[4] = a[1];
    }
    exec_draw(&d, indexed);
    ind_count(IND_CPU);
}
// r: the indirect record (mode first; elements: index type, index buffer); ia: the args; pa: the count buffer (0: one
// draw); most: the most draws; stride: between args (0: packed)
void ind_draw(CmdRec *r, bool indexed, uint64_t ia, uint64_t pa, uint32_t most, uint32_t stride) {
    uint32_t mode = (uint32_t)r->x[0], itype = indexed ? (uint32_t)r->x[1] : 0;
    uint64_t iaddr = indexed ? r->x[2] : 0;
    uint32_t words = indexed ? 5 : 4;
    if (!stride) stride = words * 4;
    if (!ia) return;
    VkBuffer b;
    VkDeviceSize o;
    if (pa) {  // (MultiDraw*IndirectCount: the CPU path; the count and the args may both be the GPU's)
        int w = ind_src(pa, 4, &b, &o);
        if (w == 0 && most) w = ind_src(ia, (uint64_t)(most - 1) * stride + words * 4, &b, &o);
        ind_wait(w);
        uint32_t n = *(const uint32_t *)(uintptr_t)pa;
        if (n > most) n = most;
        for (uint32_t i = 0; i < n; i++)
            ind_draw_cpu(mode, indexed, itype, iaddr, (const uint32_t *)(uintptr_t)(ia + (uint64_t)i * stride));
        return;
    }
    int w = ind_src(ia, words * 4, &b, &o);
    VkPrimitiveTopology topo;
    uint8_t cls;
    uint32_t isz = itype == 1 ? 2 : 4;
    bool gpu = w == 1 && ind_gpu_on() && (o & 3) == 0 && exec_topology(mode, &topo, &cls) && ind_first_instance() &&
               (!indexed || (itype != 0 && iaddr % isz == 0));
    if (gpu) {
        const uint32_t *cpu = (const uint32_t *)(uintptr_t)ia;  // (the CPU's view of the args: only a reach hint here)
        CmdRec d = {.op = indexed ? CMD_DRAW_ELEMENTS : CMD_DRAW_ARRAYS, .size = sizeof d};
        d.x[0] = mode;  // (count: the reach, not a small number - draw_'s full-screen-quad checks read it)
        if (indexed) d.x[1] = itype, d.x[2] = IND_REACH_MIN, d.x[3] = iaddr, d.x[6] = 1;
        else d.x[2] = IND_REACH_MIN, d.x[4] = 1;
        g_ind = (IndSrc){true, b, o, cpu[0] + (indexed ? cpu[2] : 0)};
        exec_draw(&d, indexed);
        g_ind.on = false;
        ind_count(IND_GPU);
        return;
    }
    ind_wait(w);
    ind_draw_cpu(mode, indexed, itype, iaddr, (const uint32_t *)(uintptr_t)ia);
}
void ind_dispatch(uint64_t ia) {
    if (!ia) return;
    VkBuffer b;
    VkDeviceSize o;
    int w = ind_src(ia, 12, &b, &o);
    if (w == 1 && ind_gpu_on() && (o & 3) == 0) {
        g_ind_cs = (IndSrc){true, b, o, 0};
        dispatch_compute(1, 1, 1);  // (1x1x1: not the grid; ind_dispatch's buffer gives it on the GPU)
        g_ind_cs.on = false;
        ind_count(IND_CS_GPU);
        return;
    }
    ind_wait(w);
    const uint32_t *g = (const uint32_t *)(uintptr_t)ia;
    ind_count(IND_CS_CPU);
    dispatch_compute(g[0], g[1], g[2]);
}
void ind_clear(uint64_t addr, uint64_t size, uint32_t value) {
    if (!addr || !size) return;
    VkBuffer b;
    VkDeviceSize o;
    if (ind_gpu_on() && (addr & 3) == 0 && (size & 3) == 0 && ind_src(addr, size, &b, &o) == 1 && (o & 3) == 0) {
        vk_end_pass();
        VkCommandBuffer cb = vk_cmd();
        BAR_FULL(cb, B_D7);
        rec_CmdFillBuffer(cb, b, o, size, value);
        BAR_FULL(cb, B_D7);
        if (!gmir_on() && addr >= HEAP_BASE && addr - HEAP_BASE < HEAP_MAX) vc_mark_gpu(addr - HEAP_BASE, addr - HEAP_BASE + size);
        orw_note(addr, addr + size);
        ind_count(IND_CLR_GPU);
        return;
    }
    wait_why = "buffer clear";
    renderer_flush();  // (earlier draws may read the range in place; a slot's stores are written back first)
    ind_count(IND_WAITS);
    uint8_t *p = (uint8_t *)(uintptr_t)addr;
    for (uint64_t i = 0; i < size; i += 4) memcpy(p + i, &value, size - i < 4 ? size - i : 4);
    ind_count(IND_CLR_CPU);
}

