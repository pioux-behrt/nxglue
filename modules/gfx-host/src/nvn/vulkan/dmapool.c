// dma-heap pool backing, the Vulkan side (Stage 7; CPU side:
// ../dmah.c). GFXHOST_POOL_DMAHEAP=1 (a port profile value; default 0): the CPU_CACHED memory pools (RGN_HOST_COPY:
// on Arm the copy path, exec.c region_direct) are moved at nvnMemoryPoolInitialize onto /dev/dma_heap/system
// buffers mapped at their own guest address, and the GPU reads them in place through one dma-buf import per pool:
// vertex / index data (exec.c guest_direct_) and uniform buffers (NXGLUE_DEBUG_TUNE=pool_dmaheap_ubo, default 1 with the key).
// GFXHOST_POOL_DMAHEAP=2: the CPU_UNCACHED (host import) and CPU_NO_ACCESS (device) pools too - on libmali those are
// host-pointer imports already (vertex / index in place), but their uniform buffers are copied every submission.
// GFXHOST_POOL_DMAHEAP_SHADER=1 (a port profile value; default 0; with GFXHOST_POOL_DMAHEAP): CPU_CACHED shader-code pools
// too. By its flags such a pool is read by the CPU only (no GPU copy at all), but a game may keep vertex / index data in
// one (one game: its 810 MB 0x64 pool) - the profile form of the data-use classes (exec.c pool classes, which mirror
// such pools by tracked pages without this). Read in place, the pool's guest writes are untracked: set it only for a
// game that does not rewrite those pools while GPU work reads them (a NXGLUE_DEBUG_TEST=pool_dmaheap_verify soak: 0 changed in
// flight).
// GFXHOST_POOL_DMAHEAP=3, the census (the default on Arm's driver through the device-policy row; v0.2.3):
// as 1, but a moved pool is read in place only once the census marks it heavy - at least GFXHOST_POOL_DMAHEAP_HEAVY_MB
// (default 32) MB a second of vertex / index data bound from it - and never once a uniform buffer is bound from it
// (that pool goes back to the copy path for good). Until then its binds are copied as on any CPU_CACHED pool (the copy
// path has no write tracking there on libmali: region mirrors are off where the pools are imported). Uniform buffers
// are always copied in this mode. Also a device fact: MemTotal at least 6144 MB (the 4 GB boards were never measured
// with the pools on dma-bufs). Measured 11-17/18 (Rock 5B libmali): one
// 299 MB pool 42.5 -> 60 fps, a game's render thread -2.2 to -2.8 ms; six games neutral; the pools of one game
// that binds uniform buffers from them changed in flight (its profile keeps 0). Heavy pools are read in place also
// under the in-place guard (exec.c ipg_dmap_ok): no tracking protects a dma-buf mapping, the census and the
// verify evidence stand in for it (NXGLUE_DEBUG_TEST=pool_dmaheap_verify shows a port's in-flight changes).
// Detected facts, all needed: the system heap opens, the device has VK_KHR_external_memory_fd +
// VK_EXT_external_memory_dma_buf (g_vk.dmabuf), the driver takes the fd (vkGetMemoryFdPropertiesKHR and the import).
// The first failed import turns the feature off for the rest of the run (pools made later are left alone).
//
// Coherency: the mapping is cached and not coherent with the GPU (Rock 5B libmali, Dragon Q6A Turnip, probe 11-16). The GPU
// never writes these buffers (vertex / index / uniform / transfer-source use only): whatever the GPU produces for
// guest memory reaches it through CPU copies (gmir write-back, readbacks), so only cleaning is needed, never an
// invalidate. Every page a binding reads in place is marked; at each submission (vk_dmap_submit, before the
// commands are queued) the marked pages are cleaned (dc cvac), so CPU writes up to that point - the game's and this
// library's own replay writes - are in memory before the GPU runs. NXGLUE_DEBUG_TUNE=pool_dmaheap_clean=ioctl: the whole buffer
// through DMA_BUF_IOCTL_SYNC instead (slower; a fallback), =off: no cleaning (negative control, tests only).
//
// Write tracking: the port's page tracking is never asked about these ranges (vk_dmap_overlaps: exec.c pages_written
// answers "unknown" there), so nothing mprotects the dma-buf mapping on our behalf; the range is opened first
// (os_write_begin) and given back with the host's reset_guest, which re-registers it with the port's tracking.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vk.h"
#include "memtrace.h"
#include "../dmah.h"
#include "../regions.h"

#ifdef __linux__
#define DPOOLS 512
typedef struct {
    uint64_t lo, hi;      // page-aligned guest range
    int fd;
    VkBuffer buf;
    VkDeviceMemory mem;
    uint64_t *pend;       // pages to clean at the next submission (1 bit each)
    uint32_t np;
    bool live, any;
    uint64_t dead_seq;    // retired: freed once this submission is done
    uint64_t cen_bytes;   // (census) vertex / index bytes bound from it since the last look
    bool heavy, ubo_seen; // (census) read in place / a uniform buffer was bound from it: copied for good
} DPool;
static DPool dp[DPOOLS];
static int n_dp, dp_last = -1;
static pthread_mutex_t dp_lock = PTHREAD_MUTEX_INITIALIZER;
static int dp_state = -1;  // -1 undecided, 0 off, 1 on
static int dp_clean_mode;  // 0 lines, 1 ioctl, 2 off (negative control)
static uint64_t dp_budget, dp_bytes, dp_min = 64 << 10;
static bool dp_ubo;
static int dp_classes;     // 1: CPU_CACHED pools; 2: also CPU_UNCACHED (host import) and CPU_NO_ACCESS (device) pools
static bool dp_census;     // GFXHOST_POOL_DMAHEAP=3: a pool is read in place only once heavy, never after a uniform buffer
static uint64_t dp_heavy_bps, cen_t0, cen_heavy, cen_heavy_bytes, cen_ubo, cen_log;  // (bytes a second; counts)
static int dp_shader = -1; // GFXHOST_POOL_DMAHEAP_SHADER: CPU_CACHED shader-code pools too
static bool dp_shader_on(void) {
    if (dp_shader < 0) { const char *e = gfxhost__getenv("GFXHOST_POOL_DMAHEAP_SHADER"); dp_shader = e && atoi(e) != 0; }
    return dp_shader;
}
static uint32_t dp_type;   // (the first import's memory type: logged)
static PFN_vkGetMemoryFdPropertiesKHR fd_props;
// stats (per period, reset by vk_dmap_stats) and since start
static uint64_t st_vtx, st_ubo, st_clean_bytes, st_clean_ns, st_subs, st_inline_flush;
static uint64_t tot_pools, tot_small, tot_budget, tot_fail, tot_retired, tot_nodev;

// NXGLUE_DEBUG_TEST=pool_dmaheap_verify=1 (diagnostics): every range read in place is hashed at bind (where the copy path takes
// its copy), again at the submission (bind-to-submit change: the copy path and this one would read different bytes),
// and at each later submission while the GPU may still read it (in-flight change: a CPU write the game's fences
// should have kept out; the GPU may read either). Counts in the stats line, the first ranges logged.
#define VR_MAX (1u << 18)
typedef struct { uint64_t addr, size, h, seq; } VRange;
static VRange *vr_cur, *vr_fly;
static uint32_t n_cur, n_fly;
static int dp_verify;
static uint64_t vs_ranges, vs_bytes, vs_bind_sub, vs_flight, vs_drop, vs_ns, vs_log;
static uint64_t vr_hash(uint64_t a, uint64_t n) {
    const uint8_t *p = (const uint8_t *)(uintptr_t)a;
    uint64_t h = 0xcbf29ce484222325ull, w;
    for (; n >= 8; n -= 8, p += 8) { memcpy(&w, p, 8); h = (h ^ w) * 0x100000001b3ull; h ^= h >> 29; }
    for (; n; n--, p++) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}
static uint64_t vr_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void vr_note(const char *what, const VRange *r, uint64_t done) {
    if (vs_log++ < 16) LOG("[vk] dma-heap verify: %s %llx + %llu (submission %llu, done %llu)\n", what, (unsigned long long)r->addr, (unsigned long long)r->size,
                         (unsigned long long)r->seq, (unsigned long long)done);
}

static uint64_t mem_total_mb(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    unsigned long long kb = 0;
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) if (sscanf(line, "MemTotal: %llu kB", &kb) == 1) break;
        fclose(f);
    }
    return kb >> 10;
}

static void dp_decide(void) {  // (dp_lock held)
    if (dp_state >= 0) return;
    const char *e = gfxhost__getenv("GFXHOST_POOL_DMAHEAP"), *from = "GFXHOST_POOL_DMAHEAP";
    dp_state = 0;
    if (!(e && *e)) {  // (no user or profile value: the device-policy row - Arm's driver 3, the census; else 0)
        if (!g_vk.dev) { dp_state = -1; tot_nodev++; return; }  // (asked again at the next pool, once the device exists)
        e = vk_device_policy("GFXHOST_POOL_DMAHEAP", &from);
    }
    if (!e || atoi(e) <= 0) return;  // (off: no line)
    if (!g_vk.dev) { dp_state = -1; tot_nodev++; return; }  // (asked again at the next pool, once the device exists)
    const char *why = NULL;
    uint64_t ram = atoi(e) == 3 ? mem_total_mb() : 0;
    if (atoi(e) == 3 && ram < 6144) why = "the census needs MemTotal of 6144 MB or more";
    else if (gfxhost__whole_heap()) why = "the whole-heap paths are on";
    else if (vk_ovs_no_inplace()) why = "the overlap safety reads no pool in place (NXGLUE_DEBUG_FEATURE=overlap_safety)";
    else if (!gfxhost__dmah_available()) why = "no /dev/dma_heap/system";
    else if (!g_vk.dmabuf) why = "no VK_EXT_external_memory_dma_buf + VK_KHR_external_memory_fd";
    else if (!(fd_props = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryFdPropertiesKHR")))
        why = "no vkGetMemoryFdPropertiesKHR";
    if (why) {
        if (ram) LOG("[vk] dma-heap pools: off (%s; MemTotal %llu MB; %s)\n", why, (unsigned long long)ram, from);
        else LOG("[vk] dma-heap pools: off (%s)\n", why);
        return;
    }
    const char *mb = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_dmaheap_mb"), *u = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_dmaheap_ubo"),
               *c = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pool_dmaheap_clean");
    dp_census = atoi(e) == 3;
    dp_classes = atoi(e) == 2 ? 2 : 1;
    dp_budget = (uint64_t)(mb && atoi(mb) > 0 ? atoi(mb) : 1024) << 20;
    dp_ubo = !dp_census && (!u || atoi(u) != 0);  // (the census never reads a uniform buffer in place)
    if (dp_census) {
        const char *h = gfxhost__getenv("GFXHOST_POOL_DMAHEAP_HEAVY_MB");
        dp_heavy_bps = (uint64_t)(h && atoi(h) > 0 ? atoi(h) : 32) << 20;
    }
    dp_clean_mode = c && !strcmp(c, "ioctl") ? 1 : c && !strcmp(c, "off") ? 2 : 0;
    const char *v = gfxhost__getenv("NXGLUE_DEBUG_TEST:pool_dmaheap_verify");
    if (v && atoi(v) > 0 && (vr_cur = malloc(VR_MAX * sizeof *vr_cur)) && (vr_fly = malloc(VR_MAX * sizeof *vr_fly))) dp_verify = atoi(v);  // (=<n>: every n-th submission)
    if (dp_verify) LOG("[vk] dma-heap pools: verify on, every %d. submission (ranges hashed at bind, submission and while in flight)\n", dp_verify);
    dp_state = 1;
    if (dp_census)
        LOG("[vk] dma-heap pools: census (%s=%s, MemTotal %llu MB): a moved pool is read in place once %llu MB a second of "
            "vertex / index data are bound from it, never once a uniform buffer is; until then copied\n", from, e,
            (unsigned long long)ram, (unsigned long long)(dp_heavy_bps >> 20));
    if (dp_shader_on()) LOG("[vk] dma-heap pools: CPU_CACHED shader-code pools too (GFXHOST_POOL_DMAHEAP_SHADER=1: their guest writes are not tracked)\n");
    LOG("[vk] dma-heap pools: on - %s pools from %llu KB up moved onto the system heap, read in place "
        "(vertex / index%s), budget %llu MB, cleaning %s\n", dp_classes == 2 ? "CPU_CACHED, CPU_UNCACHED and CPU_NO_ACCESS" : "CPU_CACHED", (unsigned long long)(dp_min >> 10), dp_ubo ? ", uniform buffers" : "",
        (unsigned long long)(dp_budget >> 20), dp_clean_mode == 1 ? "whole buffers (DMA_BUF_IOCTL_SYNC)" : dp_clean_mode == 2 ? "OFF (negative control)" : "bound pages (dc cvac)");
}

static bool dp_import(int fd, uint64_t size, VkBuffer *buf, VkDeviceMemory *mem, const char **why) {
    VkExternalMemoryBufferCreateInfo eb = VKI(ExternalMemoryBufferCreateInfo,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .pNext = &eb, .size = size,
                             .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    *buf = VK_NULL_HANDLE, *mem = VK_NULL_HANDLE;
    if (vkCreateBuffer(g_vk.dev, &bi, NULL, buf) != VK_SUCCESS) { *why = "vkCreateBuffer"; return false; }
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(g_vk.dev, *buf, &req);
    VkMemoryFdPropertiesKHR fp = VKI(MemoryFdPropertiesKHR);
    uint32_t bits = 0;
    if (fd_props(g_vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fp) == VK_SUCCESS) bits = fp.memoryTypeBits & req.memoryTypeBits;
    int fdi = -1;
    if (!bits) *why = "no memory type takes the fd";
    else if (req.size > size) *why = "the buffer needs more memory than the pool";
    else if ((fdi = dup(fd)) < 0) *why = "dup";
    else {
        uint32_t t = (uint32_t)__builtin_ctz(bits);
        VkMemoryDedicatedAllocateInfo ded = VKI(MemoryDedicatedAllocateInfo, .buffer = *buf);
        VkImportMemoryFdInfoKHR imp = VKI(ImportMemoryFdInfoKHR, .pNext = &ded,
                                       .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = fdi);
        VkMemoryAllocateInfo ai = VKI(MemoryAllocateInfo, .pNext = &imp, .allocationSize = size, .memoryTypeIndex = t);
        if (vkAllocateMemory(g_vk.dev, &ai, NULL, mem) != VK_SUCCESS) *why = "the import (vkAllocateMemory)";  // (fdi still ours)
        else {
            fdi = -1;  // (the driver owns it now)
            if (vkBindBufferMemory(g_vk.dev, *buf, *mem, 0) == VK_SUCCESS) { dp_type = t; return true; }
            *why = "vkBindBufferMemory";
        }
    }
    if (fdi >= 0) close(fdi);
    if (*mem) vkFreeMemory(g_vk.dev, *mem, NULL);
    vkDestroyBuffer(g_vk.dev, *buf, NULL);
    *buf = VK_NULL_HANDLE, *mem = VK_NULL_HANDLE;
    return false;
}

static void dp_free(DPool *p) {  // (its submissions are done)
    if (p->buf) vkDestroyBuffer(g_vk.dev, p->buf, NULL);
    if (p->mem) vkFreeMemory(g_vk.dev, p->mem, NULL);
    if (p->fd >= 0) close(p->fd);
    free(p->pend);
    memset(p, 0, sizeof *p);
    p->fd = -1;
}

static bool host_reset(uint64_t lo, uint64_t size) { return gfxhost__reset_guest(lo, lo + size); }

// nvnMemoryPoolInitialize (the game's thread): move a CPU_CACHED pool onto the system heap
void backend_pool_added(uint64_t lo, uint64_t size, uint32_t flags) {
    if (dp_state == 0) return;
    int bk = gfxhost__region_backing(flags);
    if (bk == RGN_SHADER_CODE) {  // (CPU_CACHED and GPU-visible only, by the profile value: then as a CPU_CACHED pool)
        if (!dp_shader_on() || (flags & 0x0f) != 0x04) return;  // (CPU_CACHED 4 alone; CPU_NO_ACCESS 1 / CPU_UNCACHED 2 / GPU_NO_ACCESS 8: left alone)
        bk = RGN_HOST_COPY;
    }
    if (bk == RGN_NO_GPU || (flags & 0x300)) return;  // (PHYSICAL / VIRTUAL: left alone)
    pthread_mutex_lock(&dp_lock);
    dp_decide();
    if (dp_state != 1 || (bk != RGN_HOST_COPY && dp_classes < 2)) { pthread_mutex_unlock(&dp_lock); return; }
    uint64_t plo = lo, phi = lo + size;
    const char *why = NULL;
    int slot = -1;
    if ((lo & 4095) || (size & 4095)) why = "not page-aligned";
    else if (size < dp_min) { why = "small"; tot_small++; }
    else if (dp_bytes + size > dp_budget) { why = "over the budget"; tot_budget++; }
    for (int i = 0; !why && i < n_dp; i++)
        if (dp[i].live && dp[i].lo < phi && plo < dp[i].hi) why = "overlaps a moved pool";
    for (int i = 0; !why && slot < 0 && i < DPOOLS; i++)
        if (i == n_dp || (!dp[i].live && !dp[i].buf && !dp[i].dead_seq)) slot = i;
    if (!why && slot < 0) why = "table full";
    if (why) {
        if (strcmp(why, "small") && strcmp(why, "over the budget")) tot_fail++;
        static int nlog;
        if (nlog++ < 12 && strcmp(why, "small")) LOG("[vk] dma-heap pools: pool %llx + %llu KB kept as it was (%s)\n", (unsigned long long)lo, (unsigned long long)(size >> 10), why);
        pthread_mutex_unlock(&dp_lock);
        return;
    }
    DPool n = {.lo = plo, .hi = phi, .fd = gfxhost__dmah_alloc(size), .np = (uint32_t)(size >> 12)};
    VkBuffer buf;
    VkDeviceMemory mem;
    if (n.fd < 0) why = "the heap allocation failed";
    else if (!dp_import(n.fd, size, &buf, &mem, &why)) {}
    else {
        n.buf = buf, n.mem = mem;
        n.pend = calloc((n.np + 63) / 64, 8);
        // (the port's tracking opens the range first: no page of it stays protected under the new mapping)
        gfxhost__os_write_begin(plo, size);
        bool ok = n.pend && gfxhost__dmah_place(n.fd, plo, size);
        gfxhost__os_write_end();
        if (!ok) why = "mapping it at the guest address failed";
    }
    if (why) {
        if (n.buf || n.mem || n.fd >= 0) dp_free(&n);
        tot_fail++;
        bool first = !tot_pools;
        LOG("[vk] dma-heap pools: pool %llx + %llu KB kept as it was (%s)%s\n", (unsigned long long)lo, (unsigned long long)(size >> 10), why,
            first ? ": dma-heap pools off for this run" : "");
        if (first) dp_state = 0;  // (the facts said yes but the driver refused: no more tries)
        pthread_mutex_unlock(&dp_lock);
        return;
    }
    n.live = true;
    dp[slot] = n;
    if (slot == n_dp) n_dp++;
    dp_bytes += size;
    tot_pools++;
    gfxhost__memtrace_note("dma-heap pool", size, (int)dp_type);
    if (tot_pools <= 8 || (tot_pools & 31) == 0)
        LOG("[vk] dma-heap pools: pool %llx + %llu KB moved (memory type %u): %llu pools, %.1f MB\n", (unsigned long long)lo,
            (unsigned long long)(size >> 10), dp_type, (unsigned long long)tot_pools, dp_bytes / 1048576.0);
    pthread_mutex_unlock(&dp_lock);
}

// nvnMemoryPoolFinalize (the game's thread): the range back to ordinary memory, contents kept; the import is freed
// once the submissions that may read it are done
void backend_pool_retired(uint64_t lo, uint64_t size) {
    if (dp_state != 1) return;
    pthread_mutex_lock(&dp_lock);
    for (int i = 0; i < n_dp; i++) {
        DPool *p = &dp[i];
        if (!p->live || p->lo != lo || p->hi != lo + size) continue;
        p->live = false;
        if (p->heavy) p->heavy = false, cen_heavy--, cen_heavy_bytes -= p->hi - p->lo;
        p->dead_seq = vk_pending_seq() + 1;  // (a binding being recorded right now goes into the pending one at most)
        if (dp_last == i) dp_last = -1;
        dp_bytes -= p->hi - p->lo;
        tot_retired++;
        if (!gfxhost__dmah_unplace(p->lo, p->hi - p->lo, host_reset))
            LOG("[vk] dma-heap pools: pool %llx + %llu KB: giving the range back failed\n", (unsigned long long)p->lo, (unsigned long long)((p->hi - p->lo) >> 10));
        break;
    }
    pthread_mutex_unlock(&dp_lock);
}

bool vk_dmap_on(void) { return dp_state == 1; }
bool vk_dmap_ubo(void) { return dp_state == 1 && dp_ubo; }
bool vk_dmap_census(void) { return dp_state == 1 && dp_census; }

static DPool *dp_find(uint64_t addr, uint64_t size) {  // (dp_lock held)
    if (dp_last >= 0 && dp[dp_last].live && addr >= dp[dp_last].lo && addr + size <= dp[dp_last].hi) return &dp[dp_last];
    for (int i = 0; i < n_dp; i++)
        if (dp[i].live && addr >= dp[i].lo && addr + size <= dp[i].hi) return &dp[dp_last = i];
    return NULL;
}

// [addr, addr + size) wholly inside a moved pool: its buffer and offset, the pages marked for cleaning (render thread)
bool vk_dmap_direct(uint64_t addr, uint64_t size, bool ubo, VkBuffer *buf, VkDeviceSize *off) {
    if (dp_state != 1 || !size) return false;
    pthread_mutex_lock(&dp_lock);
    DPool *p = dp_find(addr, size);
    if (p && dp_census && !p->heavy) {  // (not heavy yet, or a uniform buffer seen: copied; vertex / index bytes counted)
        if (!ubo && !p->ubo_seen) p->cen_bytes += size;
        p = NULL;
    }
    if (p) {
        *buf = p->buf, *off = addr - p->lo;
        uint32_t a = (uint32_t)((addr - p->lo) >> 12), b = (uint32_t)((addr + size - 1 - p->lo) >> 12);
        for (uint32_t k = a; k <= b; k++) p->pend[k >> 6] |= 1ull << (k & 63);
        p->any = true;
        if (ubo) st_ubo++; else st_vtx++;
        if (dp_verify && vk_pending_seq() % (uint64_t)dp_verify == 0) {
            if (n_cur && vr_cur[n_cur - 1].addr == addr && vr_cur[n_cur - 1].size == size) {}
            else if (n_cur < VR_MAX) { uint64_t t = vr_now(); vr_cur[n_cur++] = (VRange){addr, size, vr_hash(addr, size), 0}; vs_ns += vr_now() - t; }
            else vs_drop++;
        }
    }
    pthread_mutex_unlock(&dp_lock);
    return p != NULL;
}

// (census, render thread) a uniform buffer bound from [addr, addr + size): its pool is copied from now on
void vk_dmap_ubo_seen(uint64_t addr, uint64_t size) {
    if (dp_state != 1 || !dp_census || !size) return;
    pthread_mutex_lock(&dp_lock);
    DPool *p = dp_find(addr, size);
    if (p && !p->ubo_seen) {
        p->ubo_seen = true, cen_ubo++;
        if (p->heavy) p->heavy = false, cen_heavy--, cen_heavy_bytes -= p->hi - p->lo;
        if (cen_log++ < 16) LOG("[vk] dma-heap census: pool %llx + %llu KB: a uniform buffer bound from it, copied from now on\n",
                                (unsigned long long)p->lo, (unsigned long long)((p->hi - p->lo) >> 10));
    }
    pthread_mutex_unlock(&dp_lock);
}

// (census, dp_lock held, at a submission) about once a second: pools with enough vertex / index bytes turn heavy
static void cen_look(void) {
    uint64_t t = vr_now();
    if (!cen_t0) { cen_t0 = t; return; }
    uint64_t dt = t - cen_t0;
    if (dt < 1000000000ull) return;
    cen_t0 = t;
    for (int i = 0; i < n_dp; i++) {
        DPool *p = &dp[i];
        if (!p->live || p->heavy || p->ubo_seen) { p->cen_bytes = 0; continue; }
        uint64_t bps = (uint64_t)((double)p->cen_bytes * 1e9 / (double)dt);
        p->cen_bytes = 0;
        if (bps < dp_heavy_bps) continue;
        p->heavy = true, cen_heavy++, cen_heavy_bytes += p->hi - p->lo;
        if (cen_log++ < 16) LOG("[vk] dma-heap census: pool %llx + %llu KB heavy (%.1f MB/s of vertex / index data): read in place\n",
                                (unsigned long long)p->lo, (unsigned long long)((p->hi - p->lo) >> 10), bps / 1048576.0);
    }
}

// Any byte of [addr, addr + size) in a moved pool (the write tracking keeps out: exec.c pages_written)
bool vk_dmap_overlaps(uint64_t addr, uint64_t size) {
    if (dp_state != 1 || !size) return false;
    bool r = false;
    pthread_mutex_lock(&dp_lock);
    for (int i = 0; i < n_dp && !r; i++) r = dp[i].live && dp[i].lo < addr + size && addr < dp[i].hi;
    pthread_mutex_unlock(&dp_lock);
    return r;
}

void vk_dmap_inline_flush(void) { st_inline_flush++; }

// Before the pending submission is queued (render thread): the marked pages cleaned; retired pools freed once done
void vk_dmap_submit(void) {
    if (dp_state != 1) return;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    uint64_t done = 0, bytes = 0;
    bool done_read = false;
    pthread_mutex_lock(&dp_lock);
    if (dp_census) cen_look();
    for (int i = 0; i < n_dp; i++) {
        DPool *p = &dp[i];
        if (!p->live) {
            if (p->dead_seq) {
                if (!done_read) done = vk_completed_seq(), done_read = true;
                if (p->dead_seq <= done) dp_free(p);
            }
            continue;
        }
        if (!p->any) continue;
        p->any = false;
        if (dp_clean_mode == 1) {
            gfxhost__dmah_sync_whole(p->fd);
            bytes += p->hi - p->lo;
            memset(p->pend, 0, ((p->np + 63) / 64) * 8);
            continue;
        }
        for (uint32_t w = 0; w < (p->np + 63) / 64; w++) {
            uint64_t m = p->pend[w];
            if (!m) continue;
            p->pend[w] = 0;
            while (m) {  // (runs of set bits: one clean each)
                int s = __builtin_ctzll(m);
                uint64_t r = m >> s;
                int len = (~r == 0) ? 64 - s : __builtin_ctzll(~r);
                uint64_t a = p->lo + ((uint64_t)(w * 64 + s) << 12), n = (uint64_t)len << 12;
                if (dp_clean_mode == 0) gfxhost__dmah_clean(a, n);
                bytes += n;
                m = len + s >= 64 ? 0 : m & ~(((1ull << len) - 1) << s);
            }
        }
    }
    if (dp_verify) {
        uint64_t tv = vr_now(), seq = vk_pending_seq();
        if (!done_read) done = vk_completed_seq(), done_read = true;
        uint32_t k = 0;
        for (uint32_t i = 0; i < n_fly; i++) {  // (earlier submissions: still in flight, still the same bytes?)
            VRange *r = &vr_fly[i];
            if (r->seq <= done) continue;
            if (vr_hash(r->addr, r->size) != r->h) { vs_flight++; vr_note("changed in flight", r, done); continue; }
            vr_fly[k++] = *r;
        }
        n_fly = k;
        for (uint32_t i = 0; i < n_cur; i++) {  // (this submission: the same bytes as at bind?)
            VRange r = vr_cur[i];
            r.seq = seq;
            uint64_t h = vr_hash(r.addr, r.size);
            vs_ranges++, vs_bytes += r.size;
            if (h != r.h) { vs_bind_sub++; vr_note("changed between bind and submission", &r, done); r.h = h; }
            if (n_fly < VR_MAX) vr_fly[n_fly++] = r; else vs_drop++;
        }
        n_cur = 0;
        vs_ns += vr_now() - tv;
    }
    while (n_dp && !dp[n_dp - 1].live && !dp[n_dp - 1].buf && !dp[n_dp - 1].dead_seq) n_dp--;
    pthread_mutex_unlock(&dp_lock);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    st_clean_bytes += bytes, st_subs++;
    st_clean_ns += (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000000000ull + (uint64_t)t1.tv_nsec - (uint64_t)t0.tv_nsec;
}

// A reboot (GPU idle): every pool back to ordinary memory, every import freed
void vk_dmap_reset(void) {
    if (dp_state != 1) return;
    pthread_mutex_lock(&dp_lock);
    for (int i = 0; i < n_dp; i++) {
        if (dp[i].live) gfxhost__dmah_unplace(dp[i].lo, dp[i].hi - dp[i].lo, host_reset);
        if (dp[i].live || dp[i].buf || dp[i].dead_seq) dp_free(&dp[i]);
    }
    n_dp = 0, dp_last = -1, dp_bytes = 0, cen_heavy = cen_heavy_bytes = 0;
    pthread_mutex_unlock(&dp_lock);
}

void vk_dmap_stats(void) {
    if (dp_state != 1) return;
    int live = 0;
    for (int i = 0; i < n_dp; i++) live += dp[i].live;
    LOG("[vk] dma-heap pools: %d live, %.1f MB | in place: %llu vertex / index binds, %llu uniform buffers | cleaned %.1f MB "
        "in %llu submissions, %.3f ms | since start: %llu moved, %llu retired, %llu small, %llu over budget, %llu failed, "
        "%llu inline-update flushes, %llu pools before the device\n", live, dp_bytes / 1048576.0, (unsigned long long)st_vtx, (unsigned long long)st_ubo,
        st_clean_bytes / 1048576.0, (unsigned long long)st_subs, st_clean_ns / 1e6, (unsigned long long)tot_pools,
        (unsigned long long)tot_retired, (unsigned long long)tot_small, (unsigned long long)tot_budget, (unsigned long long)tot_fail,
        (unsigned long long)st_inline_flush, (unsigned long long)tot_nodev);
    if (dp_census)
        LOG("[vk] dma-heap census: %llu of %d live pools heavy (read in place, %.1f MB), %llu with uniform buffers (copied)\n",
            (unsigned long long)cen_heavy, live, cen_heavy_bytes / 1048576.0, (unsigned long long)cen_ubo);
    if (dp_verify)
        LOG("[vk] dma-heap verify: %llu ranges, %.1f MB hashed, %.3f ms | changed between bind and submission %llu, in flight %llu, "
            "not checked (table full) %llu (since start)\n", (unsigned long long)vs_ranges, vs_bytes / 1048576.0, vs_ns / 1e6,
            (unsigned long long)vs_bind_sub, (unsigned long long)vs_flight, (unsigned long long)vs_drop);
    vs_bytes = vs_ns = vs_ranges = 0;
    st_vtx = st_ubo = st_clean_bytes = st_clean_ns = st_subs = 0;
}

#else  // (Windows, macOS: compiled out)
void backend_pool_added(uint64_t lo, uint64_t size, uint32_t flags) { (void)lo, (void)size, (void)flags; }
void backend_pool_retired(uint64_t lo, uint64_t size) { (void)lo, (void)size; }
bool vk_dmap_on(void) { return false; }
bool vk_dmap_ubo(void) { return false; }
bool vk_dmap_census(void) { return false; }
void vk_dmap_ubo_seen(uint64_t addr, uint64_t size) { (void)addr, (void)size; }
bool vk_dmap_direct(uint64_t addr, uint64_t size, bool ubo, VkBuffer *buf, VkDeviceSize *off) { (void)addr, (void)size, (void)ubo, (void)buf, (void)off; return false; }
bool vk_dmap_overlaps(uint64_t addr, uint64_t size) { (void)addr, (void)size; return false; }
void vk_dmap_inline_flush(void) {}
void vk_dmap_submit(void) {}
void vk_dmap_reset(void) {}
void vk_dmap_stats(void) {}
#endif
