// gfx-host: library-owned guest memory on POSIX (CONTRACTS §1.3): the region calls, the
// CPU-side backing, write tracking per host page, gfxhost_handle_fault (lane H) and the os_write pairs. The GPU side
// of a region sits behind GfxhostChunkLayout (gmem.h); this file has the chunk table, gmem_sparse.c the sparse layout.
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
#  include <linux/fs.h>
#  include <linux/userfaultfd.h>
#  include <sys/syscall.h>
#  if defined(PAGEMAP_SCAN) && defined(UFFD_FEATURE_WP_ASYNC) && defined(UFFD_USER_MODE_ONLY) && defined(SYS_userfaultfd)
#    define HAVE_UFFD_WP 1
#  endif
#endif

#include "api.h"

#define CHUNK_MAX (64ull << 20) // the chunk table's chunk (64-256 MB); a smaller region is one chunk

// ---- the chunk table: one GPU object per chunk, addressed as (chunk, offset) through the shader chunk table
static int backing(GfxhostInstance *inst, GfxhostGmem *g);
static uint64_t tbl_chunk_bytes(const GfxhostGmem *g) { return g->len < CHUNK_MAX ? g->len : CHUNK_MAX; }
static int tbl_pool_add(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len) {
    (void)inst;
    for (uint64_t c = off / g->chunk; c <= (off + len - 1) / g->chunk; c++) g->chunks[c].pools++;
    return 0;
}
static void tbl_pool_remove(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len) {
    for (uint64_t c = off / g->chunk; c <= (off + len - 1) / g->chunk; c++) {
        GfxhostGmemChunk *k = &g->chunks[c];
        if (k->pools && !--k->pools && k->backed) gfxhost__gmem_gpu_unback(inst, g, (uint32_t)c, 0), k->backed = 0;
    }
}
static int tbl_touch(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len) {
    int n = 0;
    backing(inst, g);
    for (uint64_t c = off / g->chunk; c <= (off + len - 1) / g->chunk; c++) {
        GfxhostGmemChunk *k = &g->chunks[c];
        if (k->pools && !k->backed && gfxhost__gmem_gpu_back(inst, g, (uint32_t)c) == 0) k->backed = 1, n++;   // (D44)
    }
    return n;
}
static int tbl_locate(const GfxhostGmem *g, uint64_t off, uint64_t len, uint32_t *chunk, uint64_t *chunk_off) {
    uint64_t c = off / g->chunk;
    if (!len || (off + len - 1) / g->chunk != c) return -1;
    *chunk = (uint32_t)c, *chunk_off = off - c * g->chunk;
    return 0;
}
static const GfxhostChunkLayout g_table = { "chunks", tbl_chunk_bytes, tbl_pool_add, tbl_pool_remove, tbl_touch, tbl_locate };

// ---- per region
static int os_prot(uint32_t p) { return (p & GFXHOST__PG_R ? PROT_READ : 0) | (p & GFXHOST__PG_W ? PROT_WRITE : 0); }
// the protection a page is mapped with: the guest's, without write while tracked and not DIRTY
static uint32_t eff(const GfxhostGmem *g, uint8_t b) {
    if (!(b & GFXHOST__PG_COMMIT)) return 0;
    uint32_t p = b & 3u;
    if (g->track == GFXHOST__TR_MPROTECT && (p & GFXHOST__PG_W) && GFXHOST__PG_ST(b) != GFXHOST__PG_DIRTY) p &= ~GFXHOST__PG_W;
    return p;
}

// ---- userfaultfd write-protect tracking (D43): UFFD_FEATURE_WP_ASYNC lets the kernel resolve a write to a
// write-protected page by itself (no fault reaches anyone); PAGEMAP_SCAN reads which pages were written and
// write-protects them again in one call. Needs Linux 6.7+, userfaultfd for user-mode faults (UFFD_USER_MODE_ONLY:
// allowed with vm.unprivileged_userfaultfd = 0) and the backing's support (shmem: WP_HUGETLBFS_SHMEM, anonymous:
// WP_UNPOPULATED). Checked at run time on a scratch mapping of the same kind; anything missing: mprotect.
#ifdef HAVE_UFFD_WP
static int uffd_open(void) {
    int u = (int)syscall(SYS_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
    if (u < 0) return -1;
    struct uffdio_api api = { .api = UFFD_API,
                              .features = UFFD_FEATURE_WP_ASYNC | UFFD_FEATURE_WP_UNPOPULATED | UFFD_FEATURE_WP_HUGETLBFS_SHMEM };
    if (ioctl(u, UFFDIO_API, &api) != 0) return close(u), -1;
    return u;
}
static int uffd_wp(int u, void *a, uint64_t n, int reg) {
    if (reg) {
        struct uffdio_register r = { .range = { (uintptr_t)a, n }, .mode = UFFDIO_REGISTER_MODE_WP };
        if (ioctl(u, UFFDIO_REGISTER, &r) != 0) return -1;
    }
    struct uffdio_writeprotect w = { .range = { (uintptr_t)a, n }, .mode = UFFDIO_WRITEPROTECT_MODE_WP };
    return ioctl(u, UFFDIO_WRITEPROTECT, &w) == 0 ? 0 : -1;
}
// written pages of [a, a + n), write-protected again; fn(ctx, first, end) per run; -1: the scan failed
static int uffd_scan(int pm, uint8_t *a, uint64_t n, void (*fn)(void *, uint8_t *, uint8_t *), void *ctx) {
    struct page_region v[64];
    uint64_t at = (uintptr_t)a, end = (uintptr_t)a + n;
    while (at < end) {
        struct pm_scan_arg s = { .size = sizeof s, .flags = PM_SCAN_WP_MATCHING, .start = at, .end = end,
                                 .vec = (uintptr_t)v, .vec_len = 64, .category_mask = PAGE_IS_WRITTEN,
                                 .return_mask = PAGE_IS_WRITTEN };
        long k = ioctl(pm, PAGEMAP_SCAN, &s);
        if (k < 0) return -1;
        for (long i = 0; i < k; i++) fn(ctx, (uint8_t *)(uintptr_t)v[i].start, (uint8_t *)(uintptr_t)v[i].end);
        if (k < 64 || s.walk_end <= at) break;
        at = s.walk_end;
    }
    return 0;
}
static void probe_hit(void *ctx, uint8_t *lo, uint8_t *hi) { ((uint8_t **)ctx)[0] = lo, ((uint8_t **)ctx)[1] = hi; }
// the run-time check: one write to page 1 of a fresh 4-page mapping of the kind is seen, once
static int uffd_works(int shm) {
    const size_t n = 4 * 4096;
    int fd = -1, ok = 0, u = -1, pm = -1;
    uint8_t *m = MAP_FAILED;
    if (shm) {
        fd = memfd_create("gfxhost-uffd-check", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, (off_t)n) != 0) goto out;
        m = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    } else {
        m = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    }
    if (m == MAP_FAILED || (u = uffd_open()) < 0 || (pm = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC)) < 0) goto out;
    if (uffd_wp(u, m, n, 1) != 0) goto out;
    ((volatile uint8_t *)m)[4096 + 5] = 1;
    uint8_t *hit[2] = { NULL, NULL };
    if (uffd_scan(pm, m, n, probe_hit, hit) != 0 || hit[0] != m + 4096 || hit[1] != m + 8192) goto out;
    hit[0] = hit[1] = NULL;
    ok = uffd_scan(pm, m, n, probe_hit, hit) == 0 && hit[0] == NULL;   // protected again by the first scan
out:
    if (m != MAP_FAILED) munmap(m, n);
    if (u >= 0) close(u);
    if (pm >= 0) close(pm);
    if (fd >= 0) close(fd);
    return ok;
}
static int uffd_available(int shm) {   // once per process and kind: 1 yes, 2 no
    static _Atomic int known[2];
    int k = atomic_load(&known[shm]);
    if (!k) atomic_store(&known[shm], k = uffd_works(shm) ? 1 : 2);
    return k == 1;
}
#else
static int uffd_available(int shm) { (void)shm; return 0; }
#endif

// (D43) userfaultfd can't take this mapping (a driver mapping, an exhausted limit): the region goes back to mprotect
// tracking. Every writable committed page counts as written once (it is mapped writable now); the next take
// protects it. Under g->mu.
static void uffd_fallback(GfxhostInstance *inst, GfxhostGmem *g, const char *why) {
    if (g->track != GFXHOST__TR_UFFD) return;
    g->track = GFXHOST__TR_MPROTECT;
    close(g->uffd), g->uffd = -1;
    for (uint64_t p = 0; p < g->npg; p++) {
        uint8_t b = atomic_load(&g->pg[p]);
        if ((b & GFXHOST__PG_COMMIT) && (b & GFXHOST__PG_W)) atomic_store(&g->pg[p], GFXHOST__PG_WITH(b, GFXHOST__PG_DIRTY));
    }
    gfxhost__log(inst, GFXHOST_LOG_WARN, "guest region %u: userfaultfd tracking stopped (%s): mprotect from here on",
                 g->r->id, why);
}
// write-protect a fresh mapping [a, a + n) of a TR_UFFD region (registering it: a new mapping isn't); under g->mu
static void uffd_track(GfxhostInstance *inst, GfxhostGmem *g, void *a, uint64_t n) {
#ifdef HAVE_UFFD_WP
    if (g->track == GFXHOST__TR_UFFD && uffd_wp(g->uffd, a, n, 1) != 0) uffd_fallback(inst, g, strerror(errno));
#else
    (void)inst, (void)g, (void)a, (void)n;
#endif
}

GfxhostResult gfxhost__gmem_init(GfxhostInstance *inst) {
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        const GfxhostGuestRegion *r = &inst->regions[i];
        g->r = r, g->base = r->host_base, g->len = r->reserved_len, g->fd = -1, g->uffd = -1, g->pagemap = -1;
        g->udmabuf_dev = -1;
        long hp = sysconf(_SC_PAGESIZE);
        g->hpage = hp > 0 ? (uint64_t)hp : 4096u;
        g->hshift = (uint32_t)__builtin_ctzll(g->hpage);
        g->tracked = (r->flags & GFXHOST_MEM_GPU) && !(r->flags & GFXHOST_MEM_PORT_BACKED);
        if (r->flags & GFXHOST_MEM_PORT_BACKED) continue;   // (the port's pages: no state here)
        g->npg = g->len >> g->hshift;
        g->layout = &g_table;
        g->chunk = g->layout->chunk_bytes(g);
        g->nchunks = (uint32_t)((g->len + g->chunk - 1) / g->chunk);
        g->pg = gfxhost__calloc(&inst->fs, (size_t)g->npg, 1);
        g->chunks = gfxhost__calloc(&inst->fs, g->nchunks, sizeof *g->chunks);
        if (!g->pg || !g->chunks) return GFXHOST_E_NO_MEMORY;
        if (g->tracked && !(g->heat = gfxhost__calloc(&inst->fs, (size_t)g->npg, 1))) return GFXHOST_E_NO_MEMORY;
        if (g->tracked && !(g->scratch = gfxhost__calloc(&inst->fs, (size_t)(g->npg + 63) / 64, 8))) return GFXHOST_E_NO_MEMORY;
        pthread_mutex_init(&g->mu, NULL);
        g->inited = 1;
    }
    pthread_mutex_init(&inst->gm_alias_mu, NULL);
    inst->gm_alias_inited = 1;
    return GFXHOST_OK;
}

// destroy (or a failed create): every range the library mapped is inaccessible address space again
void gfxhost__gmem_fini(GfxhostInstance *inst) {
    uint32_t na = atomic_load(&inst->gm_nalias);
    for (uint32_t k = 0; k < na; k++) {
        GfxhostGmemAlias *a = &inst->gm_alias[k];
        if (atomic_load(&a->live))
            mmap(a->host, (size_t)a->len, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        atomic_store(&a->live, 0);
    }
    for (uint32_t i = 0; i < GFXHOST_MAX_REGIONS; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        for (uint32_t c = 0; g->chunks && c < g->nchunks; c++) gfxhost__free(g->chunks[c].gpu);   // (FAST: no Vulkan calls)
        if (g->touched) mmap(g->base, (size_t)g->len, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (g->backing == GFXHOST__BK_MEMFD) close(g->fd);
        if (g->inited && g->udmabuf_dev >= 0) close(g->udmabuf_dev);
        gfxhost__free(g->scratch);
        if (g->inited && g->uffd >= 0) close(g->uffd);
        if (g->inited && g->pagemap >= 0) close(g->pagemap);
        gfxhost__free((void *)g->pg);
        gfxhost__free(g->heat);
        gfxhost__free(g->chunks);
        gfxhost__free(g->sp);   // (D50: its Vulkan objects went with the device, gfxhost__gmem_sparse_fini)
        if (g->inited) pthread_mutex_destroy(&g->mu);
        memset(g, 0, sizeof *g);
        g->fd = -1, g->uffd = -1, g->pagemap = -1, g->udmabuf_dev = -1;
    }
    if (inst->gm_alias_inited) pthread_mutex_destroy(&inst->gm_alias_mu);
    inst->gm_alias_inited = 0;
    GfxhostGmemSparseQ *q = &inst->gm_sq;   // (D51: its Vulkan objects went with the device, gfxhost__gmem_sparse_fini)
    gfxhost__free(q->ops), gfxhost__free(q->frees);
    if (q->on) pthread_mutex_destroy(&q->mu);
    memset(q, 0, sizeof *q);
}

// What this process can back guest memory with. Today only memfd, tried at the first commit; the startup probes
// (draft: placed_map, dmabuf_map, udmabuf_coherency) will fill the rest, and choose_backing reads them.
typedef struct GfxhostGmemCaps {
    int memfd;                           // memfd_create + ftruncate worked
    int uffd_wp;                         // (D43) userfaultfd async write-protect + PAGEMAP_SCAN work on that backing
    // (D44) the device's: a device at all; dma-buf import with /dev/udmabuf open; host-pointer import; placed maps;
    // an integrated GPU (shared memory)
    int device, udmabuf, import, placed, integrated;
} GfxhostGmemCaps;
// (D43) a tracked region's tracking, from the caps and GFXHOST_GUEST_TRACKING (auto | uffd | mprotect)
static uint32_t choose_tracking(GfxhostInstance *inst, const GfxhostGmemCaps *caps, const GfxhostGuestRegion *r) {
    const char *k = gfxhost__setting_lookup(inst, "GFXHOST_GUEST_TRACKING", NULL);
    if (k && !strcmp(k, "mprotect")) return GFXHOST__TR_MPROTECT;
    if (k && strcmp(k, "uffd") && strcmp(k, "auto"))
        gfxhost__log(inst, GFXHOST_LOG_WARN, "GFXHOST_GUEST_TRACKING=%s is not auto, uffd or mprotect: auto", k);
    if (caps->uffd_wp) return GFXHOST__TR_UFFD;
    if (k && !strcmp(k, "uffd"))
        gfxhost__log(inst, GFXHOST_LOG_WARN, "guest region %u: GFXHOST_GUEST_TRACKING=uffd, but userfaultfd write-protect "
                     "doesn't work here: mprotect", r->id);
    return GFXHOST__TR_MPROTECT;
}
// The one place a region's backing is chosen (from a feature or a probe, never a version): the GPU
// side for GFXHOST_MEM_GPU regions, in 's order of preference on Linux (udmabuf, host import, placed, shadow;
// a discrete GPU keeps CPU_HOT regions in system memory: import or shadow), or GFXHOST_GUEST_MEMORY's choice where
// the device has it; and the CPU side it needs: memfd (shared pages: aliases; udmabuf sits on it) where it works,
// anonymous memory for import and placed (no aliases). The startup probes (§3.2 draft) will add their answers to caps.
static const char *const g_gk_names[] = { "none", "shadow", "udmabuf", "import", "placed" };
static uint32_t choose_backing(GfxhostInstance *inst, const GfxhostGmemCaps *caps, const GfxhostGuestRegion *r, uint32_t *gkind) {
    *gkind = GFXHOST__GK_NONE;
    if ((r->flags & GFXHOST_MEM_GPU) && caps->device) {
        const int have[5] = { 0, 1, caps->udmabuf && caps->memfd, caps->import, caps->placed };
        uint32_t want = 0;
        const char *k = gfxhost__setting_lookup(inst, "GFXHOST_GUEST_MEMORY", NULL);
        for (uint32_t i = 1; k && strcmp(k, "auto") && i < 5; i++)
            if (!strcmp(k, g_gk_names[i])) want = i;
        if (k && strcmp(k, "auto") && !want)
            gfxhost__log(inst, GFXHOST_LOG_WARN, "GFXHOST_GUEST_MEMORY=%s is not auto, udmabuf, placed, import or shadow: auto", k);
        else if (want && !have[want])
            gfxhost__log(inst, GFXHOST_LOG_WARN, "guest region %u: GFXHOST_GUEST_MEMORY=%s, but the device or kernel lacks it: "
                         "auto", r->id, k), want = 0;
        if (!want) {
            // (D46) placed only when asked for: tracking and guest protections split the driver's mapping, and GEM
            // fault handlers that count from vm_start (drm_gem_shmem: panthor, panfrost; msm) then map the wrong
            // pages; TTM (amdgpu) is fine. A placed_split probe (draft) could admit it per driver.
            static const uint32_t order[] = { GFXHOST__GK_UDMABUF, GFXHOST__GK_IMPORT };
            static const uint32_t hot_discrete[] = { GFXHOST__GK_IMPORT };
            int discrete_hot = !caps->integrated && (r->flags & GFXHOST_MEM_CPU_HOT);
            const uint32_t *o = discrete_hot ? hot_discrete : order;
            uint32_t n = discrete_hot ? 1u : 2u;
            for (uint32_t i = 0; i < n && !want; i++)
                if (have[o[i]]) want = o[i];
            if (!want) want = GFXHOST__GK_SHADOW;
        }
        *gkind = want;
    }
    if (*gkind == GFXHOST__GK_IMPORT || *gkind == GFXHOST__GK_PLACED) return GFXHOST__BK_ANON;
    return caps->memfd ? GFXHOST__BK_MEMFD : GFXHOST__BK_ANON;
}
static int backing(GfxhostInstance *inst, GfxhostGmem *g) {
    if (g->backing) return 0;
    GfxhostGmemCaps caps = { 0 };
    int fd = -1;
#ifdef __linux__
    fd = memfd_create("gfxhost-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd >= 0 && ftruncate(fd, (off_t)g->len) != 0) close(fd), fd = -1;
    if (fd >= 0) fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);   // (udmabuf needs it; the file never shrinks anyway)
    caps.memfd = fd >= 0;
    caps.device = inst->vk.dev != VK_NULL_HANDLE;
    caps.import = caps.device && inst->vk.host_import;
    caps.placed = caps.device && inst->vk.map_placed;
    caps.integrated = inst->dev.integrated || inst->device_class == GFXHOST__DEV_SOFTWARE;
    if (caps.device && inst->vk.dmabuf && (g->r->flags & GFXHOST_MEM_GPU)) {
        g->udmabuf_dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
        caps.udmabuf = g->udmabuf_dev >= 0;
    }
#endif
    g->backing = choose_backing(inst, &caps, g->r, &g->gkind);
    if (g->gkind != GFXHOST__GK_UDMABUF && g->udmabuf_dev >= 0) close(g->udmabuf_dev), g->udmabuf_dev = -1;
    if (g->backing == GFXHOST__BK_MEMFD) g->fd = fd;
    else if (fd >= 0) close(fd);
    if (g->tracked) {
        caps.uffd_wp = uffd_available(g->backing == GFXHOST__BK_MEMFD);
        g->track = choose_tracking(inst, &caps, g->r);
#ifdef HAVE_UFFD_WP
        if (g->track == GFXHOST__TR_UFFD) {
            g->uffd = uffd_open();
            g->pagemap = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
            if (g->uffd < 0 || g->pagemap < 0) {
                if (g->inited && g->uffd >= 0) close(g->uffd);
                if (g->inited && g->pagemap >= 0) close(g->pagemap);
                g->uffd = g->pagemap = -1, g->track = GFXHOST__TR_MPROTECT;
            }
        }
#endif
    }
    gfxhost__log(inst, GFXHOST_LOG_DEBUG, "guest region %u: %s backing, GPU side %s, %s", g->r->id,
                 g->backing == GFXHOST__BK_MEMFD ? "memfd" : "anonymous", g_gk_names[g->gkind],
                 g->track == GFXHOST__TR_UFFD ? "userfaultfd tracking" : g->track ? "mprotect tracking" : "untracked");
    return 0;
}

int gfxhost__gmem_backing(GfxhostInstance *inst, GfxhostGmem *g) { return backing(inst, g); }

static uint8_t settled(GfxhostGmem *g, uint64_t p);
static void apply(GfxhostInstance *inst, GfxhostGmem *g, uint64_t p0, uint64_t p1);
#ifdef HAVE_UFFD_WP
static void scan_hit(void *ctx, uint8_t *lo, uint8_t *hi);
static void scan_drop(void *ctx, uint8_t *lo, uint8_t *hi) { (void)ctx, (void)lo, (void)hi; }
typedef struct ScanCtx { GfxhostGmem *g; uint8_t *map; uint64_t src_off; } ScanCtx;
#endif
void gfxhost__gmem_own(GfxhostGmem *g, uint64_t p0, uint64_t p1, uint8_t *saved) {
#ifdef HAVE_UFFD_WP
    if (g->track == GFXHOST__TR_UFFD) {   // the guest's writes so far become DIRTY states first (kept by release)
        ScanCtx c = { g, g->base, 0 };
        uffd_scan(g->pagemap, g->base + (p0 << g->hshift), (p1 - p0) << g->hshift, scan_hit, &c);
    }
#endif
    for (uint64_t p = p0; p < p1; p++) {
        uint8_t b = settled(g, p);
        if (!(b & GFXHOST__PG_COMMIT)) { saved[p - p0] = b; continue; }
        while (!atomic_compare_exchange_weak(&g->pg[p], &b, GFXHOST__PG_WITH(b, GFXHOST__PG_TAKING))) b = settled(g, p);
        saved[p - p0] = b;
    }
    for (uint64_t s = p0; s < p1;) {
        if (!(saved[s - p0] & GFXHOST__PG_COMMIT)) { s++; continue; }
        uint64_t q = s + 1;
        while (q < p1 && (saved[q - p0] & GFXHOST__PG_COMMIT)) q++;
        mprotect(g->base + (s << g->hshift), (size_t)((q - s) << g->hshift), PROT_READ | PROT_WRITE);
        s = q;
    }
}
void gfxhost__gmem_release(GfxhostInstance *inst, GfxhostGmem *g, uint64_t p0, uint64_t p1, const uint8_t *saved, int dirty) {
    for (uint64_t p = p0; p < p1; p++) {
        uint8_t b = saved[p - p0];
        if (dirty && g->tracked && (b & GFXHOST__PG_COMMIT) && (b & GFXHOST__PG_W)) b = GFXHOST__PG_WITH(b, GFXHOST__PG_DIRTY);
        atomic_store(&g->pg[p], b);
    }
#ifdef HAVE_UFFD_WP
    if (g->track == GFXHOST__TR_UFFD && !dirty)   // the library's own writes while it owned the pages: not the guest's
        uffd_scan(g->pagemap, g->base + (p0 << g->hshift), (p1 - p0) << g->hshift, scan_drop, NULL);
#endif
    apply(inst, g, p0, p1);
}
void gfxhost__gmem_retrack(GfxhostInstance *inst, GfxhostGmem *g, void *a, uint64_t n) { uffd_track(inst, g, a, n); }
void gfxhost__gmem_untrack(GfxhostInstance *inst, GfxhostGmem *g, const char *why) { uffd_fallback(inst, g, why); }

// mprotect pages [p, p + n) of g and every live alias over them (async-signal-safe: syscalls and atomics only)
static void prot_pages(GfxhostInstance *inst, GfxhostGmem *g, uint64_t p, uint64_t n, uint32_t prot) {
    uint64_t off = p << g->hshift, len = n << g->hshift;
    mprotect(g->base + off, (size_t)len, os_prot(prot));
    uint32_t na = atomic_load_explicit(&inst->gm_nalias, memory_order_acquire);
    uint32_t gi = (uint32_t)(g - inst->gmem);
    for (uint32_t k = 0; k < na; k++) {
        GfxhostGmemAlias *a = &inst->gm_alias[k];
        if (!atomic_load_explicit(&a->live, memory_order_acquire) || a->src != gi) continue;
        uint64_t lo = off > a->src_off ? off : a->src_off, hi = off + len < a->src_off + a->len ? off + len : a->src_off + a->len;
        if (lo < hi) mprotect(a->host + (lo - a->src_off), (size_t)(hi - lo), os_prot(prot));
    }
}
// apply the effective protection to pages [p0, p1) in runs of equal protection
static void apply(GfxhostInstance *inst, GfxhostGmem *g, uint64_t p0, uint64_t p1) {
    uint64_t s = p0;
    while (s < p1) {
        uint32_t e = eff(g, atomic_load(&g->pg[s]));
        uint64_t q = s + 1;
        while (q < p1 && eff(g, atomic_load(&g->pg[q])) == e) q++;
        prot_pages(inst, g, s, q - s, e);
        s = q;
    }
}
// wait out a page's owner (a fault or a take on another thread: a few syscalls), return its settled byte
static uint8_t settled(GfxhostGmem *g, uint64_t p) {
    for (;;) {
        uint8_t b = atomic_load(&g->pg[p]);
        uint32_t st = GFXHOST__PG_ST(b);
        if (st != GFXHOST__PG_OPENING && st != GFXHOST__PG_TAKING) return b;
        sched_yield();
    }
}
// CLEAN -> OPENING -> (writable) -> DIRTY: the fault path and os_write_begin. 1 when the page is (or becomes)
// writable for the guest, 0 when it isn't the library's to open
static uint32_t open_page(GfxhostInstance *inst, GfxhostGmem *g, uint64_t p) {
    for (;;) {
        uint8_t b = atomic_load_explicit(&g->pg[p], memory_order_acquire);
        if (!(b & GFXHOST__PG_COMMIT) || !(b & GFXHOST__PG_W)) return 0;
        uint32_t st = GFXHOST__PG_ST(b);
        if (st != GFXHOST__PG_CLEAN) return 1;   // DIRTY: writable; OPENING / TAKING: its owner settles it, retry
        if (!atomic_compare_exchange_weak(&g->pg[p], &b, GFXHOST__PG_WITH(b, GFXHOST__PG_OPENING))) continue;
        prot_pages(inst, g, p, 1, b & 3u);
        atomic_store_explicit(&g->pg[p], GFXHOST__PG_WITH(b, GFXHOST__PG_DIRTY), memory_order_release);
        return 1;
    }
}

// the region and its page for a host address: a region's own range, or an alias of one (lock-free)
static GfxhostGmem *find(GfxhostInstance *inst, const uint8_t *a, uint64_t *page) {
    // aliases first: an alias lies inside its MAPPED region's range, and the page is the source's
    uint32_t na = atomic_load_explicit(&inst->gm_nalias, memory_order_acquire);
    for (uint32_t k = 0; k < na; k++) {
        GfxhostGmemAlias *x = &inst->gm_alias[k];
        if (!atomic_load_explicit(&x->live, memory_order_acquire) || a < x->host || a >= x->host + x->len) continue;
        GfxhostGmem *g = &inst->gmem[x->src];
        return *page = (x->src_off + (uint64_t)(a - x->host)) >> g->hshift, g;
    }
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (g->inited && a >= g->base && a < g->base + g->len) return *page = (uint64_t)(a - g->base) >> g->hshift, g;
    }
    return NULL;
}

// ---- the calls (CONTRACTS §1.3)
static GfxhostGmem *region(GfxhostInstance *inst, const char *call, uint32_t id, GfxhostResult *res) {
    if (!gfxhost__is_live(inst)) return *res = gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL or not live"), NULL;
    for (uint32_t i = 0; i < inst->region_count; i++)
        if (inst->regions[i].id == id) {
            if (!inst->gmem[i].inited)
                return *res = gfxhost__fail(GFXHOST_E_INVALID, call, "region %u is GFXHOST_MEM_PORT_BACKED: its pages are "
                                            "the port's", id), NULL;
            return &inst->gmem[i];
        }
    return *res = gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "no guest region %u", id), NULL;
}
static int range_bad(GfxhostGmem *g, const char *call, uint64_t off, uint64_t len, GfxhostResult *res) {
    uint64_t pg = g->r->page;
    if (!len) return *res = gfxhost__fail(GFXHOST_E_INVALID, call, "len 0"), 1;
    if (off % pg || len % pg)
        return *res = gfxhost__fail(GFXHOST_E_INVALID, call, "off %#llx / len %#llx not a multiple of the page %#llx",
                                    (unsigned long long)off, (unsigned long long)len, (unsigned long long)pg), 1;
    if (off > g->len || len > g->len - off)
        return *res = gfxhost__fail(GFXHOST_E_INVALID, call, "off %#llx + len %#llx past the region's %#llx bytes",
                                    (unsigned long long)off, (unsigned long long)len, (unsigned long long)g->len), 1;
    return 0;
}
static int prot_bad(const char *call, uint32_t prot, GfxhostResult *res) {
    if (prot == GFXHOST_PROT_NONE || prot == GFXHOST_PROT_READ || prot == (GFXHOST_PROT_READ | GFXHOST_PROT_WRITE)) return 0;
    return *res = gfxhost__fail(GFXHOST_E_INVALID, call, "prot %#x: NONE, READ or READ | WRITE only", prot), 1;
}
// the host pages a guest range covers (rounded out to the host page: "16 KB host pages")
static void pages_of(const GfxhostGmem *g, uint64_t off, uint64_t len, uint64_t *p0, uint64_t *p1) {
    *p0 = off >> g->hshift, *p1 = (off + len + g->hpage - 1) >> g->hshift;
}

GfxhostResult gfxhost_guest_commit(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint32_t prot) {
    static const char *call = "gfxhost_guest_commit";
    GFXHOST__LANE(call, GFXHOST__ON_P);
    GfxhostResult res = GFXHOST_OK;
    GfxhostGmem *g = region(inst, call, id, &res);
    if (!g || range_bad(g, call, off, len, &res) || prot_bad(call, prot, &res)) return res;
    uint64_t p0, p1;
    pages_of(g, off, len, &p0, &p1);
    pthread_mutex_lock(&g->mu);
    backing(inst, g);
    uint64_t s = p0;
    while (s < p1) {   // runs of pages not yet committed: mapped fresh (read 0); committed ones keep their contents
        int fresh = !(atomic_load(&g->pg[s]) & GFXHOST__PG_COMMIT);
        uint64_t q = s + 1;
        while (q < p1 && ((atomic_load(&g->pg[q]) & GFXHOST__PG_COMMIT) == 0) == fresh) q++;
        uint64_t ce = ((s << g->hshift) / g->chunk + 1) * g->chunk >> g->hshift;   // (D44: runs end at chunk ends)
        if (q > ce) q = ce;
        if (fresh && gfxhost__gmem_pinned(g, s)) {   // the chunk's pages are GPU memory: zeroed at decommit, kept
            uint8_t b = (uint8_t)(GFXHOST__PG_COMMIT | prot);
            for (uint64_t p = s; p < q; p++) atomic_store(&g->pg[p], b);
            apply(inst, g, s, q);
        } else if (fresh) {
            uint8_t b = (uint8_t)(GFXHOST__PG_COMMIT | prot);   // (CLEAN: zero pages need no upload)
            void *want = g->base + (s << g->hshift);
            size_t n = (size_t)((q - s) << g->hshift);
            void *m = g->backing == GFXHOST__BK_MEMFD
                          ? mmap(want, n, os_prot(eff(g, b)), MAP_FIXED | MAP_SHARED, g->fd, (off_t)(s << g->hshift))
                          : mmap(want, n, os_prot(eff(g, b)), MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (m == MAP_FAILED) {
                int e = errno;
                pthread_mutex_unlock(&g->mu);
                return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "region %u: mmap %#llx bytes at +%#llx: %s", id,
                                     (unsigned long long)n, (unsigned long long)(s << g->hshift), strerror(e));
            }
            g->touched = 1;
            for (uint64_t p = s; p < q; p++) atomic_store(&g->pg[p], b);
            uffd_track(inst, g, want, n);
        } else {
            for (uint64_t p = s; p < q; p++) {
                uint8_t b = settled(g, p);
                while (!atomic_compare_exchange_weak(&g->pg[p], &b, (uint8_t)((b & ~3u) | prot))) b = settled(g, p);
            }
            apply(inst, g, s, q);
        }
        s = q;
    }
    pthread_mutex_unlock(&g->mu);
    return gfxhost__ok(GFXHOST_OK);
}

GfxhostResult gfxhost_guest_decommit(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len) {
    static const char *call = "gfxhost_guest_decommit";
    GFXHOST__LANE(call, GFXHOST__ON_P);
    GfxhostResult res = GFXHOST_OK;
    GfxhostGmem *g = region(inst, call, id, &res);
    if (!g || range_bad(g, call, off, len, &res)) return res;
    uint64_t p0, p1;
    pages_of(g, off, len, &p0, &p1);
    pthread_mutex_lock(&g->mu);
    int any = 0;
    for (uint64_t p = p0; p < p1; p++) {   // the state first: a fault from here on isn't the library's
        uint8_t b = settled(g, p);
        if (!(b & GFXHOST__PG_COMMIT)) continue;
        while (!atomic_compare_exchange_weak(&g->pg[p], &b, 0)) b = settled(g, p);
        any = 1;
        if (g->heat && g->heat[p] & GFXHOST__HOT) g->hot--;
        if (g->heat) g->heat[p] = 0;
    }
    for (uint64_t s = p0; any && s < p1;) {   // per chunk (D44)
        uint64_t q = ((s << g->hshift) / g->chunk + 1) * g->chunk >> g->hshift;
        if (q > p1) q = p1;
        uint8_t *a = g->base + (s << g->hshift);
        size_t n = (size_t)((q - s) << g->hshift);
        GfxhostGmemGpu *o = g->chunks[(s << g->hshift) / g->chunk].backed ? g->chunks[(s << g->hshift) / g->chunk].gpu : NULL;
        if (o && o->kind == GFXHOST__GK_SHADOW)   // (D44) the shadow copy reads 0 too: a fresh commit is clean
            gfxhost__gmem_gpu_wrote(inst, g, s << g->hshift, n);
        if (gfxhost__gmem_pinned(g, s)) {   // GPU memory: the pages stay; their contents go
            mprotect(a, n, PROT_READ | PROT_WRITE);
            memset(a, 0, n);
            gfxhost__gmem_gpu_wrote(inst, g, s << g->hshift, n);   // (D45: a fresh commit is clean, so the GPU
            prot_pages(inst, g, s, q - s, 0);                       //  must see the zeros now)
        } else if (g->backing == GFXHOST__BK_MEMFD) {   // inaccessible, and the pages given back (the file never shrinks)
            prot_pages(inst, g, s, q - s, 0);
#ifdef __linux__
            fallocate(g->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)(s << g->hshift), (off_t)n);
#endif
        } else {
            mmap(a, n, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        }
        s = q;
    }
    pthread_mutex_unlock(&g->mu);
    return gfxhost__ok(GFXHOST_OK);
}

GfxhostResult gfxhost_guest_protect(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint32_t prot) {
    static const char *call = "gfxhost_guest_protect";
    GFXHOST__LANE(call, GFXHOST__ON_P);
    GfxhostResult res = GFXHOST_OK;
    GfxhostGmem *g = region(inst, call, id, &res);
    if (!g || range_bad(g, call, off, len, &res) || prot_bad(call, prot, &res)) return res;
    uint64_t p0, p1;
    pages_of(g, off, len, &p0, &p1);
    pthread_mutex_lock(&g->mu);
    for (uint64_t p = p0; p < p1; p++)
        if (!(atomic_load(&g->pg[p]) & GFXHOST__PG_COMMIT)) {
            pthread_mutex_unlock(&g->mu);
            return gfxhost__fail(GFXHOST_E_INVALID, call, "region %u: page +%#llx isn't committed", id,
                                 (unsigned long long)(p << g->hshift));
        }
    for (uint64_t p = p0; p < p1; p++) {   // the guest's protection; tracking is kept on top (eff)
        uint8_t b = settled(g, p);
        while (!atomic_compare_exchange_weak(&g->pg[p], &b, (uint8_t)((b & ~3u) | prot))) b = settled(g, p);
    }
    apply(inst, g, p0, p1);
    pthread_mutex_unlock(&g->mu);
    return gfxhost__ok(GFXHOST_OK);
}

GfxhostResult gfxhost_guest_alias(GfxhostInstance *inst, uint32_t id, uint64_t off, uint64_t len, uint64_t alias_guest_addr) {
    static const char *call = "gfxhost_guest_alias";
    GFXHOST__LANE(call, GFXHOST__ON_P);
    GfxhostResult res = GFXHOST_OK;
    GfxhostGmem *g = region(inst, call, id, &res);
    if (!g || range_bad(g, call, off, len, &res)) return res;
    GfxhostGmem *d = NULL;   // the MAPPED region the alias lies in
    for (uint32_t i = 0; i < inst->region_count; i++) {
        const GfxhostGuestRegion *r = &inst->regions[i];
        if (alias_guest_addr >= r->guest_base && alias_guest_addr - r->guest_base < r->reserved_len) d = &inst->gmem[i];
    }
    if (!d || d->r->kind != GFXHOST_MEM_MAPPED || !d->inited || alias_guest_addr % g->r->page ||
        len > d->len - (alias_guest_addr - d->r->guest_base))
        return gfxhost__fail(GFXHOST_E_INVALID, call, "alias %#llx + %#llx isn't inside a GFXHOST_MEM_MAPPED region, page-aligned",
                             (unsigned long long)alias_guest_addr, (unsigned long long)len);
    uint64_t doff = alias_guest_addr - d->r->guest_base;
    if (doff % g->hpage || off % g->hpage || len % g->hpage)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "alias: off, len and the alias must be host-page aligned (%#llx)",
                             (unsigned long long)g->hpage);
    pthread_mutex_lock(&inst->gm_alias_mu);
    pthread_mutex_lock(&g->mu);
    uint64_t p0, p1;
    pages_of(g, off, len, &p0, &p1);
    const char *why = NULL;
    for (uint64_t p = p0; p < p1 && !why; p++)
        if (!(atomic_load(&g->pg[p]) & GFXHOST__PG_COMMIT)) why = "the range isn't committed";
    uint64_t dp0, dp1;
    pages_of(d, doff, len, &dp0, &dp1);
    for (uint64_t p = dp0; p < dp1 && !why; p++)
        if (atomic_load(&d->pg[p]) & GFXHOST__PG_COMMIT) why = "the alias overlaps committed pages of its region";
    uint8_t *host = d->base + doff;
    uint32_t na = atomic_load(&inst->gm_nalias);
    for (uint32_t k = 0; k < na && !why; k++) {
        const GfxhostGmemAlias *x = &inst->gm_alias[k];
        if (atomic_load(&x->live) && host < x->host + x->len && x->host < host + len) why = "the alias overlaps another alias";
    }
    if (!why && g->backing != GFXHOST__BK_MEMFD) res = GFXHOST_E_UNSUPPORTED;
    if (!why && !res && na == GFXHOST__MAX_ALIASES) res = GFXHOST_E_LIMIT;
    if (why || res) {
        pthread_mutex_unlock(&g->mu);
        pthread_mutex_unlock(&inst->gm_alias_mu);
        if (res == GFXHOST_E_UNSUPPORTED) return gfxhost__fail(res, call, "region %u: its backing can't alias", id);
        if (res) return gfxhost__fail(res, call, "%u aliases (limit %u)", na, GFXHOST__MAX_ALIASES);
        return gfxhost__fail(GFXHOST_E_INVALID, call, "alias %#llx: %s", (unsigned long long)alias_guest_addr, why);
    }
    // the same file pages at the alias, page by page with the source's protection
    int ok = 1;
    for (uint64_t p = p0; p < p1 && ok; p++) {
        void *m = mmap(host + ((p - p0) << g->hshift), (size_t)g->hpage, os_prot(eff(g, atomic_load(&g->pg[p]))),
                       MAP_FIXED | MAP_SHARED, g->fd, (off_t)(p << g->hshift));
        ok = m != MAP_FAILED;
    }
    if (!ok) {
        int e = errno;
        mmap(host, (size_t)len, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        pthread_mutex_unlock(&g->mu);
        pthread_mutex_unlock(&inst->gm_alias_mu);
        return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "alias mmap: %s", strerror(e));
    }
    uffd_track(inst, g, host, len);   // (D43: the alias's own page tables are scanned too)
    GfxhostGmemAlias *x = &inst->gm_alias[na];
    x->src = (uint32_t)(g - inst->gmem), x->dst = (uint32_t)(d - inst->gmem), x->src_off = off, x->len = len, x->host = host;
    atomic_store_explicit(&x->live, 1, memory_order_release);
    atomic_store_explicit(&inst->gm_nalias, na + 1, memory_order_release);
    apply(inst, g, p0, p1);   // (a fault that settled while we mapped: the alias gets the page's current protection)
    pthread_mutex_unlock(&g->mu);
    pthread_mutex_unlock(&inst->gm_alias_mu);
    return gfxhost__ok(GFXHOST_OK);
}

GfxhostResult gfxhost_guest_zero(GfxhostInstance *inst, uint32_t id) {
    static const char *call = "gfxhost_guest_zero";
    GFXHOST__LANE(call, GFXHOST__ON_P);
    GfxhostResult res = GFXHOST_OK;
    GfxhostGmem *g = region(inst, call, id, &res);
    if (!g) return res;
    pthread_mutex_lock(&g->mu);
    uint64_t s = 0;
    while (s < g->npg) {   // committed runs read 0; commits and protections stay; tracked pages count as written
        if (!(atomic_load(&g->pg[s]) & GFXHOST__PG_COMMIT)) { s++; continue; }
        uint64_t q = s + 1, ce = ((s << g->hshift) / g->chunk + 1) * g->chunk >> g->hshift;
        while (q < g->npg && q < ce && (atomic_load(&g->pg[q]) & GFXHOST__PG_COMMIT)) q++;
        size_t n = (size_t)((q - s) << g->hshift);
        if (gfxhost__gmem_pinned(g, s)) {   // (D44) GPU memory: written zeros, protections put back
            mprotect(g->base + (s << g->hshift), n, PROT_READ | PROT_WRITE);
            memset(g->base + (s << g->hshift), 0, n);
            apply(inst, g, s, q);
        } else if (g->backing == GFXHOST__BK_MEMFD) {
#ifdef __linux__
            fallocate(g->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)(s << g->hshift), (off_t)n);
#endif
        } else {
            madvise(g->base + (s << g->hshift), n, MADV_DONTNEED);
        }
        if (g->tracked)
            for (uint64_t p = s; p < q; p++) open_page(inst, g, p);
        s = q;
    }
    pthread_mutex_unlock(&g->mu);
    return gfxhost__ok(GFXHOST_OK);
}

// Lane H on every OS: no lock, no allocation, no thread-local state, never touches the last error (CONTRACTS §1.3)
uint32_t gfxhost_handle_fault(GfxhostInstance *inst, void *addr, uint32_t is_write, uint32_t kind) {
    if (kind != GFXHOST_GUEST_FAULT_ACCESS && kind != GFXHOST_GUEST_FAULT_NO_BACKING) return 0;
    if (!inst || inst != gfxhost__live || kind != GFXHOST_GUEST_FAULT_ACCESS || !is_write) return 0;
    uint64_t p;
    GfxhostGmem *g = find(inst, addr, &p);
    if (!g || !g->tracked) return 0;   // (an untracked page faults only where the guest's protection forbids it)
    return open_page(inst, g, p);
}

// os_write pairs (§1.3): pairs are per thread, keyed by the instance's serial (0: none)
static _Thread_local uint64_t t_os_write_serial;
static _Thread_local uint8_t *t_os_write_p;
static _Thread_local uint64_t t_os_write_n;
static void os_range(GfxhostInstance *inst, uint8_t *a, uint64_t n, int begin) {
    if (!n) return;
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (!g->inited || !g->tracked || a + n <= g->base || a >= g->base + g->len) continue;
        uint8_t *lo = a > g->base ? a : g->base, *hi = a + n < g->base + g->len ? a + n : g->base + g->len;
        uint64_t p0 = (uint64_t)(lo - g->base) >> g->hshift, p1 = ((uint64_t)(hi - g->base) + g->hpage - 1) >> g->hshift;
        if (begin) atomic_fetch_add(&g->os_writes, 1);
        for (uint64_t p = p0; p < p1; p++) open_page(inst, g, p);   // writable (the kernel can't fault) and dirty
        if (!begin) atomic_fetch_sub(&g->os_writes, 1);
    }
}
void gfxhost_os_write_begin(GfxhostInstance *inst, void *p, uint64_t n) {
    GFXHOST__LANE_VOID("gfxhost_os_write_begin", GFXHOST__ON_P);
    if (!gfxhost__is_live(inst)) return;
    if (t_os_write_serial == inst->serial) {
        gfxhost__log(inst, GFXHOST_LOG_WARN, "gfxhost_os_write_begin: this thread's pair is already open (pairs don't nest)\n");
        return;
    }
    t_os_write_serial = inst->serial, t_os_write_p = p, t_os_write_n = n;
    os_range(inst, p, n, 1);
}
void gfxhost_os_write_end(GfxhostInstance *inst) {
    GFXHOST__LANE_VOID("gfxhost_os_write_end", GFXHOST__ON_P);
    if (!gfxhost__is_live(inst)) return;
    if (t_os_write_serial != inst->serial) {
        gfxhost__log(inst, GFXHOST_LOG_WARN, "gfxhost_os_write_end: no gfxhost_os_write_begin on this thread\n");
        return;
    }
    os_range(inst, t_os_write_p, t_os_write_n, 0);
    t_os_write_serial = 0, t_os_write_p = NULL, t_os_write_n = 0;
}

// ---- for the library (the upload path at NVN's sync points, M1b) and the white-box tests
// (D42) Is page p, written since the last take, protected again by this take? Hot pages stay writable: a page found
// written GFXHOST__HOT_AFTER takes in a row heats; a hot page cools (is protected again) after GFXHOST__HOT_HOLD
// takes. Under g->mu.
static int take_protects(GfxhostGmem *g, uint64_t p) {
    uint8_t h = g->heat[p];
    if (h & GFXHOST__HOT) {
        if ((uint32_t)(h & 0x7fu) + 1 < GFXHOST__HOT_HOLD) return g->heat[p] = (uint8_t)(h + 1), 0;
        g->heat[p] = 0, g->hot--, g->cooled++;
        return 1;
    }
    if ((uint32_t)h + 1 < GFXHOST__HOT_AFTER) return g->heat[p] = (uint8_t)(h + 1), 1;
    g->heat[p] = GFXHOST__HOT, g->hot++, g->heated++;
    return 0;
}
// The pages written since the last take, as bits (bit k: host page k of the region), cleared and write-protected
// again; pages under an open os_write pair are reported and stay writable (and DIRTY), and so do hot pages (D42).
// Returns the pages reported, or -1 for an unknown or untracked region.
#ifdef HAVE_UFFD_WP
static void scan_hit(void *ctx, uint8_t *lo, uint8_t *hi) {   // written pages: DIRTY (reported and cleaned below)
    ScanCtx *c = ctx;
    GfxhostGmem *g = c->g;
    for (uint64_t p = (c->src_off + (uint64_t)(lo - c->map)) >> g->hshift, e = (c->src_off + (uint64_t)(hi - c->map)) >> g->hshift;
         p < e && p < g->npg; p++) {
        uint8_t b = atomic_load(&g->pg[p]);
        if (b & GFXHOST__PG_COMMIT) atomic_store(&g->pg[p], GFXHOST__PG_WITH(b, GFXHOST__PG_DIRTY));
    }
}
// (D43) a take on a TR_UFFD region: the kernel's written pages (the region and its aliases), with the pages marked
// written by the library itself (zero, os_write), all reported and write-protected again. Under g->mu.
static int64_t take_uffd(GfxhostInstance *inst, GfxhostGmem *g, uint64_t *bits, uint64_t nbits) {
    ScanCtx c = { g, g->base, 0 };
    int bad = uffd_scan(g->pagemap, g->base, g->len, scan_hit, &c);
    uint32_t na = atomic_load(&inst->gm_nalias), gi = (uint32_t)(g - inst->gmem);
    for (uint32_t k = 0; k < na && !bad; k++) {
        GfxhostGmemAlias *a = &inst->gm_alias[k];
        if (!atomic_load(&a->live) || a->src != gi) continue;
        ScanCtx ca = { g, a->host, a->src_off };
        bad = uffd_scan(g->pagemap, a->host, a->len, scan_hit, &ca);
    }
    if (bad) {   // every writable committed page counts as written (DIRTY) and mprotect takes over below
        uffd_fallback(inst, g, "PAGEMAP_SCAN failed");
        return -2;
    }
    int64_t n = 0;
    for (uint64_t s = 0; s < g->npg;) {
        if (GFXHOST__PG_ST(atomic_load(&g->pg[s])) != GFXHOST__PG_DIRTY) { s++; continue; }
        uint64_t q = s;
        for (; q < g->npg; q++) {
            uint8_t b = atomic_load(&g->pg[q]);
            if (GFXHOST__PG_ST(b) != GFXHOST__PG_DIRTY) break;
            if (bits && q < nbits) bits[q / 64] |= 1ull << (q % 64);
            g->chunks[(q << g->hshift) / g->chunk].touched = 1;   // (D50: the sparse layout binds touched chunks)
            atomic_store(&g->pg[q], GFXHOST__PG_WITH(b, GFXHOST__PG_CLEAN));
            n++;
        }
        uint64_t off = s << g->hshift, len = (q - s) << g->hshift;
        uffd_wp(g->uffd, g->base + off, len, 0);   // (the scan's pages are protected already; zero's and os_write's not)
        for (uint32_t k = 0; k < na; k++) {
            GfxhostGmemAlias *a = &inst->gm_alias[k];
            if (!atomic_load(&a->live) || a->src != gi) continue;
            uint64_t lo = off > a->src_off ? off : a->src_off, hi = off + len < a->src_off + a->len ? off + len : a->src_off + a->len;
            if (lo < hi) uffd_wp(g->uffd, a->host + (lo - a->src_off), hi - lo, 0);
        }
        s = q;
    }
    return n;
}
#endif

int64_t gfxhost__gmem_take(GfxhostInstance *inst, uint32_t id, uint64_t *bits, uint64_t nbits) {
    GfxhostGmem *g = NULL;
    for (uint32_t i = 0; i < inst->region_count; i++)
        if (inst->regions[i].id == id) g = &inst->gmem[i];
    if (!g || !g->inited || !g->tracked) return -1;
    if (bits) memset(bits, 0, (size_t)((nbits + 63) / 64) * 8);
    pthread_mutex_lock(&g->mu);
#ifdef HAVE_UFFD_WP
    if (g->track == GFXHOST__TR_UFFD) {
        int64_t un = take_uffd(inst, g, bits, nbits);
        if (un != -2) {
            pthread_mutex_unlock(&g->mu);
            return un;
        }
    }
#endif
    int keep = atomic_load(&g->os_writes) != 0;
    int64_t n = 0;
    uint64_t s = 0;
    while (s < g->npg) {
        uint64_t q = s;
        int hotq = 0;
        while (q < g->npg) {   // a run of DIRTY pages to protect, each made TAKING (ours)
            uint8_t b = atomic_load(&g->pg[q]);
            if (GFXHOST__PG_ST(b) != GFXHOST__PG_DIRTY) {
                if (!(g->heat[q] & GFXHOST__HOT)) g->heat[q] = 0;   // (a take that found it clean: the run ends)
                break;
            }
            if (bits && q < nbits) bits[q / 64] |= 1ull << (q % 64);
            g->chunks[(q << g->hshift) / g->chunk].touched = 1;   // (D50)
            n++;
            if (keep) { q++; continue; }
            if (!take_protects(g, q)) { hotq = 1; break; }   // hot: reported, left writable (DIRTY)
            if (!atomic_compare_exchange_strong(&g->pg[q], &b, GFXHOST__PG_WITH(b, GFXHOST__PG_TAKING))) {
                n--;   // (can't happen under mu: only CLEAN pages change without it; counted again on the retry)
                continue;
            }
            q++;
        }
        if (q > s && !keep) {   // write-protected while still TAKING (a write before this lands in this take), then CLEAN
            uint64_t a = s;
            while (a < q) {
                uint32_t e = atomic_load(&g->pg[a]) & 1u;   // (the guest's protection without write)
                uint64_t c = a + 1;
                while (c < q && (atomic_load(&g->pg[c]) & 1u) == e) c++;
                prot_pages(inst, g, a, c - a, e);
                a = c;
            }
            for (uint64_t p = s; p < q; p++) {   // (the guest's protection can't change meanwhile: g->mu)
                uint8_t b = atomic_load(&g->pg[p]);
                atomic_store(&g->pg[p], GFXHOST__PG_WITH(b, GFXHOST__PG_CLEAN));
            }
        }
        s = hotq ? q + 1 : q > s ? q : s + 1;
    }
    pthread_mutex_unlock(&g->mu);
    return n;
}

// (white-box, stats later) the region's tracking counters
int gfxhost__gmem_hot(GfxhostInstance *inst, uint32_t id, uint64_t *hot, uint64_t *heated, uint64_t *cooled) {
    for (uint32_t i = 0; i < inst->region_count; i++) {
        GfxhostGmem *g = &inst->gmem[i];
        if (inst->regions[i].id != id || !g->inited || !g->tracked) continue;
        pthread_mutex_lock(&g->mu);
        *hot = g->hot, *heated = g->heated, *cooled = g->cooled;
        pthread_mutex_unlock(&g->mu);
        return 0;
    }
    return -1;
}

// a registered NVN memory pool over guest memory (M1b's core calls these): the layout gives the chunks it covers GPU
// backing when they are touched, never at the guest commit
static GfxhostGmem *by_addr(GfxhostInstance *inst, uint64_t guest, uint64_t len, uint64_t *off) {
    for (uint32_t i = 0; i < inst->region_count; i++) {
        const GfxhostGuestRegion *r = &inst->regions[i];
        if (inst->gmem[i].inited && guest >= r->guest_base && len && guest - r->guest_base <= r->reserved_len - len)
            return *off = guest - r->guest_base, &inst->gmem[i];
    }
    return NULL;
}
int gfxhost__gmem_pool_add(GfxhostInstance *inst, uint64_t guest, uint64_t len) {
    if (len > GFXHOST_MAX_POOL_REGION_BYTES && !gfxhost__whole_heap_on(inst)) {   // (CONTRACTS §1.14 r15)
        gfxhost__log(inst, GFXHOST_LOG_ERROR, "memory pool at %#llx of %llu MB is over the %llu MB region limit: refused",
                     (unsigned long long)guest, (unsigned long long)(len >> 20), (unsigned long long)(GFXHOST_MAX_POOL_REGION_BYTES >> 20));
        return -1;
    }
    uint64_t off;
    GfxhostGmem *g = by_addr(inst, guest, len, &off);
    if (!g) return -1;
    pthread_mutex_lock(&g->mu);
    int r = g->layout->pool_add(inst, g, off, len);
    pthread_mutex_unlock(&g->mu);
    return r;
}
void gfxhost__gmem_pool_remove(GfxhostInstance *inst, uint64_t guest, uint64_t len) {
    uint64_t off;
    GfxhostGmem *g = by_addr(inst, guest, len, &off);
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    g->layout->pool_remove(inst, g, off, len);
    pthread_mutex_unlock(&g->mu);
}
int gfxhost__gmem_touch(GfxhostInstance *inst, uint64_t guest, uint64_t len) {
    uint64_t off;
    GfxhostGmem *g = by_addr(inst, guest, len, &off);
    if (!g) return -1;
    pthread_mutex_lock(&g->mu);
    int r = g->layout->touch(inst, g, off, len);
    pthread_mutex_unlock(&g->mu);
    return r;
}
