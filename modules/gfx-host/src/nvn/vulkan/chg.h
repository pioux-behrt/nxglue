// SPDX-License-Identifier: MIT
// chg.h: the upload change oracle's page table (docs: research upload change-detection spec §2.1, Stage 1). One
// generation per 4 KB page of the guest window: the generation in which a CPU write to the page was last seen.
// Feeders stamp it - the port's write tracking through gfxhost__written_pages (each query stamps the pages it reports
// with a new generation: exec.c pages_written / vc_flush) and the library's own certain marks (chg_mark: the game's
// FlushMappedRange calls, WriteTexels, and the guest memory the library itself writes - buffer-to-buffer copies and
// texture readbacks). Consumers (vertex cache, region mirrors, texture checks, storage write watch) keep, per range,
// the generation they last looked at and ask whether any page is newer.
//
// A mark says "dirty now". The lack of a mark never says "clean" by itself: only the tracking can, except in a
// flush-trusted range (NXGLUE_DEBUG_TEST=pool_flush_trust, a port profile flag), where the marks are the only feeder.
//
// Threads: marks come from game threads (flush calls) while the render thread queries and stamps, so generations
// come from one atomic counter and a stamp never lowers a page's generation (chg_stamp keeps the newest). A consumer
// must record the generation its own look was stamped with (the value chg_next gave it), never the counter as read
// later: a mark taken in between would be lost.
// 32-bit generations: at ~16k looks a second the counter wraps after ~3 days of play (as before this header).
// Header-only, so tests/core/t_core_chg.c builds it with no GPU.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define CHG_PAGE 4096ull
enum { CHG_UNKNOWN = -1, CHG_CLEAN = 0, CHG_DIRTY = 1 };

typedef struct {
    uint32_t *gen;    // per page: generation of the last CPU write seen (0: no look and no mark yet)
    uint8_t *gpu;     // per page: written by the GPU (never clean for a CPU-side cache)
    uint64_t npages;  // table length
    uint32_t cur;     // the last generation handed out (atomic)
    uint64_t marks, mark_pages;  // stats: chg_mark calls and pages they stamped (atomic)
} ChgTab;

static inline uint32_t chg_next(ChgTab *t) { return __atomic_add_fetch(&t->cur, 1, __ATOMIC_RELAXED); }
static inline uint32_t chg_gen(const ChgTab *t, uint64_t p) { return __atomic_load_n(&t->gen[p], __ATOMIC_RELAXED); }

// Page p written as of generation g (a newer stamp already there stays)
static inline void chg_stamp(ChgTab *t, uint64_t p, uint32_t g) {
    uint32_t o = __atomic_load_n(&t->gen[p], __ATOMIC_RELAXED);
    while (o < g && !__atomic_compare_exchange_n(&t->gen[p], &o, g, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

// Pages [p0, p1) clipped to the table
static inline void chg_clip(const ChgTab *t, uint64_t off, uint64_t size, uint64_t *p0, uint64_t *p1) {
    *p0 = off / CHG_PAGE;
    *p1 = (off + size + CHG_PAGE - 1) / CHG_PAGE;
    if (*p1 > t->npages) *p1 = t->npages;
    if (*p0 > *p1) *p0 = *p1;
}

// F1: bytes [off, off + size) of the window (offsets) were written by the CPU just now. Returns the generation stamped
// (0: no table yet - nobody looks, so nothing is lost: a first look counts as written anyway).
static inline uint32_t chg_mark(ChgTab *t, uint64_t off, uint64_t size) {
    if (!t->gen || !size) return 0;
    uint64_t p0, p1;
    chg_clip(t, off, size, &p0, &p1);
    uint32_t g = chg_next(t);
    for (uint64_t p = p0; p < p1; p++) chg_stamp(t, p, g);
    __atomic_add_fetch(&t->marks, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&t->mark_pages, p1 - p0, __ATOMIC_RELAXED);
    return g;
}

// First look at pages [off, off + size): a page with no stamp yet counts as written in generation g (its contents
// predate every consumer's record). For ranges no tracking query covers (flush-trusted ones).
static inline void chg_first_look(ChgTab *t, uint64_t off, uint64_t size, uint32_t g) {
    uint64_t p0, p1;
    chg_clip(t, off, size, &p0, &p1);
    for (uint64_t p = p0; p < p1; p++)
        if (!chg_gen(t, p)) chg_stamp(t, p, g);
}

// Has any page of [off, off + size) been written after generation `since`? From the stamps alone (no tracking
// query: the caller just made one, or the range is flush-trusted). gpu_unknown: a GPU-written page answers UNKNOWN.
static inline int chg_span(const ChgTab *t, uint64_t off, uint64_t size, uint32_t since, bool gpu_unknown) {
    if (!t->gen || !size) return CHG_UNKNOWN;
    uint64_t p0, p1;
    chg_clip(t, off, size, &p0, &p1);
    int r = CHG_CLEAN;
    for (uint64_t p = p0; p < p1; p++) {
        if (gpu_unknown && t->gpu && t->gpu[p]) return CHG_UNKNOWN;
        if (chg_gen(t, p) > since) r = CHG_DIRTY;
    }
    return r;
}

// A second table over a tracked region outside the heap (exec_mirror.c chg_o: GFXHOST_TRACK_OUTSIDE). It has no
// counter of its own: its stamps take generations from the heap table's (chg_next on the heap table), so a consumer's
// record compares the same way whichever table its range is in. This picks the table for [addr, addr + size): the
// range must lie wholly inside the region [win_lo, win_lo + win_pages pages) and must not touch the heap
// [heap_lo, heap_hi) (a range in the heap is the heap table's; one straddling it stays unknown). *off: its offset in
// the region. false: not this table's.
static inline bool chg_win_range(uint64_t win_lo, uint64_t win_pages, uint64_t heap_lo, uint64_t heap_hi, uint64_t addr,
                                 uint64_t size, uint64_t *off) {
    if (!win_pages || addr + size < addr || addr < win_lo || addr + size > win_lo + win_pages * CHG_PAGE) return false;
    if (addr < heap_hi && addr + size > heap_lo) return false;
    *off = addr - win_lo;
    return true;
}
