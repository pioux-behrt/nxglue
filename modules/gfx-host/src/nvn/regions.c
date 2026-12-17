// Guest memory regions (regions.h): a table of the game's NVN memory pools, sorted by address, with the backing each
// one's flags call for and the uses seen. Lookups take a read lock and binary-search a leaf index (rgn_leaf: the
// address space cut into non-overlapping pieces, each naming the region a lookup there answers), rebuilt by every
// writer. gfxhost__region_use first looks in a small per-thread cache of the last leaves it hit: when the uses asked
// for are already set there (uses only grow) it returns without the lock (cache-audit-20261125 fix 3: the rwlock and
// the backward walk over every pool were 3-6 % of the game thread's L1d misses).
#include "regions.h"
#include "nvn.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// The game memory pool flag bits we act on (gfx-host names; the bit values are what the guest passes)
#define GFXHOST_POOLFLAG_CPU_NO_ACCESS 0x1
#define GFXHOST_POOLFLAG_CPU_UNCACHED 0x2
#define GFXHOST_POOLFLAG_CPU_CACHED 0x4
#define GFXHOST_POOLFLAG_GPU_NO_ACCESS 0x8
#define GFXHOST_POOLFLAG_SHADER_CODE 0x40

static pthread_rwlock_t rgn_lock = PTHREAD_RWLOCK_INITIALIZER;
static GfxhostRegion *rgn;  // sorted by lo; live regions may nest (pools over storage inside a bigger pool), a retired one may be covered by a newer one
static int rgn_n, rgn_cap;
static uint64_t rgn_next_id;
// The leaf index (rgn_lock): sorted, non-overlapping [lo, hi) pieces, each with the rgn[] index of the region that
// answers every address in it (rebuilt by leaves_rebuild after each change). Addresses in no piece are in no region.
typedef struct { uint64_t lo, hi; int idx; } RgnLeaf;
static RgnLeaf *rgn_leaf;
static int rgn_nleaf, rgn_leaf_cap;
static uint64_t *rgn_pts;   // (leaves_rebuild scratch: the region bounds, sorted)
static int *rgn_act;        // (leaves_rebuild scratch: the regions over the current piece)
static int rgn_scratch_cap;
// Changes with every table change (written under the write lock): a per-thread cache entry is good while it matches.
static _Atomic uint64_t rgn_gen = 1;

int gfxhost__region_backing(uint32_t f) {
    if (f & GFXHOST_POOLFLAG_SHADER_CODE) return RGN_SHADER_CODE;
    if (f & GFXHOST_POOLFLAG_GPU_NO_ACCESS) return RGN_NO_GPU;
    if (f & GFXHOST_POOLFLAG_CPU_NO_ACCESS) return RGN_DEVICE;
    if (f & GFXHOST_POOLFLAG_CPU_UNCACHED) return RGN_HOST_IMPORT;
    return RGN_HOST_COPY;  // (CPU_CACHED, or no CPU flag)
}
const char *gfxhost__region_backing_name(int b) {
    static const char *n[RGN_BACKINGS] = {"device", "host+copy", "host import", "shader code", "no GPU"};
    return b >= 0 && b < RGN_BACKINGS ? n[b] : "?";
}

bool gfxhost__whole_heap(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:whole_heap");
        on = e && atoi(e) != 0;   // (unset: off; =1 is a user-only debug path, CONTRACTS §1.14)
        if (on) LOG("[gfx-host] WARN: NXGLUE_DEBUG_TEST=whole_heap=1: whole guest heap as one region: debug only, unsupported, not for bug reports\n");
    }
    return on;
}

static int find_le(uint64_t addr) {  // index of the last region with lo <= addr, or -1
    int a = 0, b = rgn_n - 1, r = -1;
    while (a <= b) {
        int m = (a + b) / 2;
        if (rgn[m].lo <= addr) r = m, a = m + 1; else b = m - 1;
    }
    return r;
}

// Which of two regions over the same address answers it: the newest live one; with none live, the last in table order
// (the one with the highest start; of equal starts the later added), as the old backward walk chose.
static bool rgn_better(int a, int b) {  // (a, b: rgn[] indexes, b == -1: none yet)
    if (b < 0) return true;
    if (rgn[a].live != rgn[b].live) return rgn[a].live;
    return rgn[a].live ? rgn[a].id > rgn[b].id : a > b;
}
static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
static void *grow(void *p, size_t n, size_t each) {
    void *q = realloc(p, n * each);
    if (!q) FATAL("regions: out of memory\n");
    return q;
}
// (write lock) The leaf index from rgn[]: cut the address space at every region bound and give each piece between two
// bounds the region rgn_better picks among those over it; neighbours with the same answer are merged.
static void leaves_rebuild(void) {
    if (rgn_scratch_cap < rgn_cap) {
        rgn_scratch_cap = rgn_cap;
        rgn_pts = grow(rgn_pts, 2 * (size_t)rgn_scratch_cap, sizeof *rgn_pts);
        rgn_act = grow(rgn_act, (size_t)rgn_scratch_cap, sizeof *rgn_act);
    }
    if (rgn_leaf_cap < 2 * rgn_cap) {
        rgn_leaf_cap = 2 * rgn_cap;
        rgn_leaf = grow(rgn_leaf, (size_t)rgn_leaf_cap, sizeof *rgn_leaf);
    }
    int np = 0;
    for (int i = 0; i < rgn_n; i++) rgn_pts[np++] = rgn[i].lo, rgn_pts[np++] = rgn[i].hi;
    qsort(rgn_pts, (size_t)np, sizeof *rgn_pts, u64_cmp);
    int nact = 0, next = 0, nl = 0;
    for (int k = 0; k + 1 < np; k++) {
        uint64_t lo = rgn_pts[k], hi = rgn_pts[k + 1];
        if (lo == hi) continue;
        int w = 0;   // (drop the regions that end at or before this piece, take in the ones that start at it)
        for (int a = 0; a < nact; a++) if (rgn[rgn_act[a]].hi > lo) rgn_act[w++] = rgn_act[a];
        nact = w;
        while (next < rgn_n && rgn[next].lo <= lo) { if (rgn[next].hi > lo) rgn_act[nact++] = next; next++; }
        int best = -1;
        for (int a = 0; a < nact; a++) if (rgn_better(rgn_act[a], best)) best = rgn_act[a];
        if (best < 0) continue;
        if (nl && rgn_leaf[nl - 1].idx == best && rgn_leaf[nl - 1].hi == lo) rgn_leaf[nl - 1].hi = hi;
        else rgn_leaf[nl++] = (RgnLeaf){lo, hi, best};
    }
    rgn_nleaf = nl;
    atomic_fetch_add_explicit(&rgn_gen, 1, memory_order_release);
}

void gfxhost__region_add(uint64_t lo, uint64_t size, uint32_t flags) {
    if (!size) return;
    pthread_rwlock_wrlock(&rgn_lock);
    // a live region at the same range: the game made a second pool over the same storage; drop retired ones there
    int w = 0;
    for (int i = 0; i < rgn_n; i++)
        if (rgn[i].live || rgn[i].hi <= lo || rgn[i].lo >= lo + size) rgn[w++] = rgn[i];
    rgn_n = w;
    if (rgn_n == rgn_cap) {
        rgn_cap = rgn_cap ? rgn_cap * 2 : 256;
        rgn = grow(rgn, (size_t)rgn_cap, sizeof *rgn);
    }
    int at = find_le(lo) + 1;
    memmove(&rgn[at + 1], &rgn[at], (size_t)(rgn_n - at) * sizeof *rgn);
    rgn[at] = (GfxhostRegion){.lo = lo, .hi = lo + size, .flags = flags, .backing = (uint8_t)gfxhost__region_backing(flags),
                              .live = true, .id = rgn_next_id++};
    rgn_n++;
    leaves_rebuild();
    pthread_rwlock_unlock(&rgn_lock);
}

void gfxhost__region_retire(uint64_t lo, uint64_t size) {
    pthread_rwlock_wrlock(&rgn_lock);
    for (int i = 0; i < rgn_n; i++)
        if (rgn[i].live && rgn[i].lo == lo && rgn[i].hi == lo + size) { rgn[i].live = false; break; }
    leaves_rebuild();
    pthread_rwlock_unlock(&rgn_lock);
}

static GfxhostRegion *at_locked(uint64_t addr, int *leaf) {
    // the newest live region containing addr; else a retired one (a texture still in a finalized pool). Pools may
    // nest (one game makes dozens of shader-code pools inside its 810 MB data pool): the leaf index has the answer for
    // every piece between region bounds, so this is one binary search however deep they nest.
    int a = 0, b = rgn_nleaf - 1, k = -1;
    while (a <= b) {
        int m = (a + b) / 2;
        if (rgn_leaf[m].lo <= addr) k = m, a = m + 1; else b = m - 1;
    }
    if (k < 0 || addr >= rgn_leaf[k].hi) return NULL;
    if (leaf) *leaf = k;
    return &rgn[rgn_leaf[k].idx];
}

bool gfxhost__region_at(uint64_t addr, GfxhostRegion *out) {
    pthread_rwlock_rdlock(&rgn_lock);
    GfxhostRegion *r = at_locked(addr, NULL);
    if (r && out) *out = *r;
    pthread_rwlock_unlock(&rgn_lock);
    return r != NULL;
}

// The per-thread cache of gfxhost__region_use: the leaves this thread hit last, with the uses it knows are set there.
// Good while rgn_gen is the one it was filled at (no table change since). (NXGLUE_DEBUG_FEATURE=region_use_cache=0: off, every use
// takes the lock: the A/B arm and a fallback.)
#define RGN_MRU 4
typedef struct { uint64_t lo, hi, gen; uint32_t uses; } RgnMru;
static __thread RgnMru rgn_mru[RGN_MRU];
static __thread unsigned rgn_mru_next;
static int rgn_mru_on = -1;
void gfxhost__region_use(uint64_t addr, uint32_t use) {
    if (!addr) return;
    uint64_t g = atomic_load_explicit(&rgn_gen, memory_order_acquire);
    for (int i = 0; i < RGN_MRU; i++) {
        const RgnMru *m = &rgn_mru[i];
        if (m->gen == g && addr - m->lo < m->hi - m->lo && (m->uses & use) == use) return;
    }
    if (rgn_mru_on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:region_use_cache"); rgn_mru_on = !e || atoi(e) != 0; }
    pthread_rwlock_rdlock(&rgn_lock);  // (held: the table may move under a writer)
    int k = -1;
    GfxhostRegion *r = at_locked(addr, &k);
    if (r) {
        if ((__atomic_load_n(&r->uses, __ATOMIC_RELAXED) & use) != use) __atomic_fetch_or(&r->uses, use, __ATOMIC_RELAXED);
        if (rgn_mru_on) {   // (this leaf's entry if it has one, else the next in turn)
            uint64_t gl = atomic_load_explicit(&rgn_gen, memory_order_relaxed);   // (the table read here: a writer waits for the lock)
            RgnMru *m = NULL;
            for (int i = 0; i < RGN_MRU && !m; i++)
                if (rgn_mru[i].gen == gl && rgn_mru[i].lo == rgn_leaf[k].lo) m = &rgn_mru[i];
            if (!m) m = &rgn_mru[rgn_mru_next++ % RGN_MRU];
            *m = (RgnMru){rgn_leaf[k].lo, rgn_leaf[k].hi, gl, __atomic_load_n(&r->uses, __ATOMIC_RELAXED)};
        }
    }
    pthread_rwlock_unlock(&rgn_lock);
    if (!r) {
        static uint32_t told;
        if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 16)
            LOG("[regions] use %#x at %llx: outside every memory pool\n", use, (unsigned long long)addr);
    }
}
void gfxhost__region_use_ranges(const void *ranges, uint64_t count, uint32_t use) {
    const uint64_t *r = (const uint64_t *)ranges;
    if (!r) return;
    for (uint64_t i = 0; i < count && i < 64; i++) gfxhost__region_use(r[2 * i], use);
}

void gfxhost__regions_report(const char *why) {
    static const char *un[RGN_USES] = {"tex", "rt", "vtx", "idx", "ubo", "ssbo", "shader", "csrc", "cdst", "desc", "event"};
    uint64_t mb[RGN_BACKINGS] = {0}, n[RGN_BACKINGS] = {0};
    pthread_rwlock_rdlock(&rgn_lock);
    int live = 0;
    for (int i = 0; i < rgn_n; i++) {
        if (!rgn[i].live) continue;
        live++;
        mb[rgn[i].backing] += rgn[i].hi - rgn[i].lo, n[rgn[i].backing]++;
    }
    LOG("[regions] %s: %d live pools (%d kept retired)", why, live, rgn_n - live);
    for (int b = 0; b < RGN_BACKINGS; b++)
        if (n[b]) LOG(", %s %llu = %llu MB", gfxhost__region_backing_name(b), (unsigned long long)n[b], (unsigned long long)(mb[b] >> 20));
    LOG("%s\n", gfxhost__whole_heap() ? " [whole-heap debug path on]" : "");
    if (gfxhost__env_on("NXGLUE_DEBUG_LOG:log_regions", 0))
        for (int i = 0; i < rgn_n; i++) {
            char u[96] = "";
            for (int k = 0; k < RGN_USES; k++)
                if (rgn[i].uses & (1u << k)) { strcat(u, u[0] ? "," : ""); strcat(u, un[k]); }
            LOG("[regions]   %llx +%llu KB flags %#x %s%s uses %s\n", (unsigned long long)rgn[i].lo,
                (unsigned long long)((rgn[i].hi - rgn[i].lo) >> 10), rgn[i].flags, gfxhost__region_backing_name(rgn[i].backing),
                rgn[i].live ? "" : " (retired)", u[0] ? u : "-");
        }
    pthread_rwlock_unlock(&rgn_lock);
}

GFXHOST_ON_RESET(regions_reset) {  // (reboot: the game makes its pools again)
    pthread_rwlock_wrlock(&rgn_lock);
    rgn_n = 0;
    leaves_rebuild();
    pthread_rwlock_unlock(&rgn_lock);
}
