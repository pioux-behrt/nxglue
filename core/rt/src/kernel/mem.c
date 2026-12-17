// The guest memory map: region list (QueryMemory), heap, alias and physical maps, TLS slots, the HLE heap.
// SPDX-License-Identifier: MIT
#include "internal.h"

typedef struct { uint64_t addr, size; uint32_t type, perm; } Region;
#define MAX_REGIONS 4096
static Region regions[MAX_REGIONS];
static int nregions;
static uint64_t heap_size;
pthread_mutex_t nxrt_memlock = PTHREAD_MUTEX_INITIALIZER;
#define MLOCK() pthread_mutex_lock(&nxrt_memlock)
#define MUNLOCK() pthread_mutex_unlock(&nxrt_memlock)

// TLS: one 0x200 slot per guest thread; the slots of reaped threads are used again (a long session with short-lived
// threads would walk through the region otherwise).
static uint64_t tls_next;          // offset of the first never-used slot
static uint64_t *tls_free;
static int tls_nfree, tls_cap;
static uint64_t tls_live;
static uint64_t hle_used;

uint64_t nxrt_heap_size(void) { return __atomic_load_n(&heap_size, __ATOMIC_RELAXED); }
uint64_t nxrt_mem_regions(void) { MLOCK(); uint64_t n = (uint64_t)nregions; MUNLOCK(); return n; }
uint64_t nxrt_mem_tls_live(void) { return __atomic_load_n(&tls_live, __ATOMIC_RELAXED); }
uint64_t nxrt_mem_hle_bytes(void) { return __atomic_load_n(&hle_used, __ATOMIC_RELAXED); }

static void add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    if (nregions == MAX_REGIONS) { MUNLOCK(); FATAL("too many memory regions\n"); }
    int i = nregions++;
    while (i > 0 && regions[i - 1].addr > addr) { regions[i] = regions[i - 1]; i--; }
    regions[i] = (Region){addr, size, type, perm};
}

static void rm(uint64_t addr) {
    for (int i = 0; i < nregions; i++)
        if (regions[i].addr == addr) {
            memmove(&regions[i], &regions[i + 1], (size_t)(nregions - i - 1) * sizeof(Region));
            nregions--;
            return;
        }
}

void nxrt_region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) { MLOCK(); add(addr, size, type, perm); MUNLOCK(); }
void nxrt_region_remove(uint64_t addr) { MLOCK(); rm(addr); MUNLOCK(); }

bool nxrt_region_of(uint64_t addr, uint32_t type, uint64_t *base, uint64_t *size) {
    bool hit = false;
    MLOCK();
    for (int i = 0; i < nregions && !hit; i++)
        if (regions[i].type == type && addr - regions[i].addr < regions[i].size) { *base = regions[i].addr; *size = regions[i].size; hit = true; }
    MUNLOCK();
    return hit;
}

int nxrt_data_regions(uint64_t *addr, uint64_t *size, int max) {
    int n = 0;
    MLOCK();
    for (int i = 0; i < nregions && n < max; i++)
        if ((regions[i].perm & 2) && regions[i].type != 0xB && regions[i].type != 0xC) {
            addr[n] = regions[i].addr; size[n] = regions[i].size; n++;
        }
    MUNLOCK();
    return n;
}

void nxrt_query_memory(uint64_t addr, uint64_t out) {
    uint64_t prev_end = 0;
    uint64_t info[5] = {0};  // addr, size, type|attr<<32, perm|ipc<<32, device|pad<<32
    MLOCK();
    int i;
    for (i = 0; i < nregions; i++) {
        Region *r = &regions[i];
        if (addr >= r->addr && addr < r->addr + r->size) {
            info[0] = r->addr; info[1] = r->size; info[2] = r->type; info[3] = r->perm;
            break;
        }
        if (addr < r->addr) { info[0] = prev_end; info[1] = r->addr - prev_end; break; }
        prev_end = r->addr + r->size;
    }
    if (i == nregions) { info[0] = prev_end; info[1] = (1ull << LAY.addr_bits) - prev_end; }
    MUNLOCK();
    memcpy(nxrt_g2h(out), info, 0x28);
}

uint32_t nxrt_set_heap_size(uint64_t size) {
    if (size > LAY.heap_max) return NXRT_R_OUT_OF_RESOURCE;
    MLOCK();
    __atomic_store_n(&heap_size, size, __ATOMIC_RELAXED);
    rm(LAY.heap_base);
    if (size) add(LAY.heap_base, size, 5, 3);
    MUNLOCK();
    return NXRT_R_OK;
}

// Accepted always, as before. The value is recorded (QueryMemory then answers it) when the range is one whole
// region; a part of a region is counted and left alone: the list is never split, so the guest sees the regions it
// saw before the library. Host page protections are never changed.
uint32_t nxrt_set_memory_permission(uint64_t addr, uint64_t size, uint32_t perm) {
    bool hit = false;
    MLOCK();
    for (int i = 0; i < nregions && !hit; i++)
        if (regions[i].addr == addr && regions[i].size == size) { regions[i].perm = perm; hit = true; }
    MUNLOCK();
    if (!hit) COUNT(n_perm_ignored);
    return NXRT_R_OK;
}

// Contiguous physical-memory regions (type 7, same permission) are kept as one, as the console's QueryMemory reports
// them: the SDK's virtual-address-memory manager maps page by page.
static void phys_coalesce(void) {
    int o = 0;
    for (int i = 0; i < nregions; i++) {
        if (o > 0 && regions[i].type == 0x7 && regions[o - 1].type == 0x7 && regions[o - 1].perm == regions[i].perm &&
            regions[o - 1].addr + regions[o - 1].size == regions[i].addr) {
            regions[o - 1].size += regions[i].size;
            continue;
        }
        regions[o++] = regions[i];
    }
    nregions = o;
}

// MapPhysicalMemory backs the pages of [addr, addr + size) that are not mapped yet and leaves mapped pages (and
// their contents) alone, as the console kernel does: the SDK maps a region's first page, writes headers into it,
// then maps a larger range from the same start.
void nxrt_map_physical(uint64_t addr, uint64_t size) {
    uint64_t end = addr + size, at = addr;
    enum { MAXGAP = 64 };
    uint64_t gap_a[MAXGAP], gap_n[MAXGAP];
    int ng = 0;
    MLOCK();
    for (int i = 0; i < nregions && at < end; i++) {   // the unmapped gaps first (the table is not touched while scanning)
        Region *r = &regions[i];
        uint64_t re = r->addr + r->size;
        if (re <= at || r->addr >= end) continue;
        if (r->addr > at) {
            if (ng == MAXGAP) { MUNLOCK(); FATAL("MapPhysicalMemory: more than %d gaps\n", MAXGAP); }
            gap_a[ng] = at, gap_n[ng++] = r->addr - at;
        }
        at = re;
    }
    if (at < end) {
        if (ng == MAXGAP) { MUNLOCK(); FATAL("MapPhysicalMemory: more than %d gaps\n", MAXGAP); }
        gap_a[ng] = at, gap_n[ng++] = end - at;
    }
    for (int g = 0; g < ng; g++) { memset(nxrt_g2h(gap_a[g]), 0, gap_n[g]); add(gap_a[g], gap_n[g], 0x7, 3); }
    phys_coalesce();
    MUNLOCK();
}

// UnmapPhysicalMemory: drop the physical-memory regions inside [addr, addr + size), cutting one that straddles an end.
void nxrt_unmap_physical(uint64_t addr, uint64_t size) {
    uint64_t end = addr + size;
    MLOCK();
    for (int i = 0; i < nregions; i++) {
        Region *r = &regions[i];
        uint64_t re = r->addr + r->size;
        if (r->type != 0x7 || re <= addr || r->addr >= end) continue;
        if (r->addr < addr && re > end) {  // a hole in the middle: keep both sides
            r->size = addr - r->addr;
            add(end, re - end, 0x7, 3);
            break;
        }
        if (r->addr < addr) { r->size = addr - r->addr; continue; }
        if (re > end) { r->size = re - end; r->addr = end; continue; }  // (order unchanged)
        memmove(&regions[i], &regions[i + 1], (size_t)(nregions - i - 1) * sizeof(Region));
        nregions--;
        i--;
    }
    MUNLOCK();
}

uint64_t nxrt_tls_alloc_locked(void) {
    uint64_t off;
    if (tls_nfree) {
        // the lowest free slot: with no thread churn the numbering is the old bump order
        int best = 0;
        for (int i = 1; i < tls_nfree; i++) if (tls_free[i] < tls_free[best]) best = i;
        off = tls_free[best];
        tls_free[best] = tls_free[--tls_nfree];
        memset(nxrt_g2h(LAY.tls_base + off), 0, TLS_SLOT);   // (a fresh slot is zero: so is a used one)
    } else {
        if (tls_next + TLS_SLOT > LAY.tls_size) return 0;
        off = tls_next;
        tls_next += TLS_SLOT;
    }
    __atomic_add_fetch(&tls_live, 1, __ATOMIC_RELAXED);
    return LAY.tls_base + off;
}

void nxrt_tls_free_locked(uint64_t tlr) {
    if (!tlr) return;
    if (tls_nfree == tls_cap) {
        int cap = tls_cap ? tls_cap * 2 : 64;
        uint64_t *v = realloc(tls_free, (size_t)cap * sizeof *v);
        if (!v) return;   // (the slot is lost until the next boot)
        tls_free = v, tls_cap = cap;
    }
    tls_free[tls_nfree++] = tlr - LAY.tls_base;
    __atomic_sub_fetch(&tls_live, 1, __ATOMIC_RELAXED);
}

// Zeroed guest-visible memory for host code. A bump allocator: nothing is given back before the next boot, whose
// guest wipe zeroes it all again.
void *nxrt_hle_alloc(uint64_t size) {
    if (nxrt_k.host.hle_alloc) return nxrt_k.host.hle_alloc(nxrt_k.host.ctx, size);   // (the port's one allocator)
    size = (size + 15) & ~15ull;
    uint64_t at = __atomic_fetch_add(&hle_used, size, __ATOMIC_RELAXED);
    if (at + size > LAY.hle_heap_size) FATAL("HLE heap full (%llu + %llu bytes)\n", U(at), U(size));
    if (nxrt_k.host.commit) nxrt_k.host.commit(nxrt_k.host.ctx, LAY.hle_heap + at, size);
    return nxrt_g2h(LAY.hle_heap + at);
}

// GetInfo 20: the SDK writes into this page at start-up. One per boot, from the HLE heap.
static uint64_t exc_page;
uint64_t nxrt_mem_exc_page(void) {
    uint64_t p = __atomic_load_n(&exc_page, __ATOMIC_ACQUIRE);
    if (p) return p;
    uint64_t n = (uint64_t)(uintptr_t)nxrt_hle_alloc(0x1000);
    if (__atomic_compare_exchange_n(&exc_page, &p, n, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return n;
    return p;   // (another thread's page won; ours stays unused until the next boot)
}

void nxrt_mem_reset_locked(void) {
    __atomic_store_n(&exc_page, 0, __ATOMIC_RELEASE);
    MLOCK();
    nregions = 0;
    __atomic_store_n(&heap_size, 0, __ATOMIC_RELAXED);
    MUNLOCK();
    tls_next = 0;
    tls_nfree = 0;
    free(tls_free);
    tls_free = NULL, tls_cap = 0;
    __atomic_store_n(&tls_live, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&hle_used, 0, __ATOMIC_RELAXED);
}

// (bridge only, not in the installed API: core/rt/bridge/bridge_internal.h) copy n bytes between the guest range
// [addr, addr + n) and buf when the range lies inside ONE region of the list: readable for a read; writable and not
// code (type 3) for a write. The copy runs under the map lock, so a concurrent unmap cannot pull the range away
// mid-copy. 0 ok, -1 not mapped (or crosses a region end), -2 not readable / not writable / code. Never faults on a
// range the list has (CONTRACTS 6, 12). Used by the nxmod bridge (memory read, write and watches).
int nxrt__mem_copy(uint64_t addr, void *buf, uint64_t n, int write) {
    int rc = -1;
    if (!n || addr + n < addr) return -1;
    MLOCK();
    for (int i = 0; i < nregions; i++) {
        Region *r = &regions[i];
        if (addr < r->addr) break;                                 // sorted: no later region can hold it
        if (addr - r->addr >= r->size) continue;
        if (n > r->size - (addr - r->addr)) break;                 // runs past this region's end
        if (write ? (!(r->perm & 2) || r->type == 3) : !(r->perm & 1)) { rc = -2; break; }
        if (write) memcpy(nxrt_g2h(addr), buf, (size_t)n); else memcpy(buf, nxrt_g2h(addr), (size_t)n);
        rc = 0;
        break;
    }
    MUNLOCK();
    return rc;
}
