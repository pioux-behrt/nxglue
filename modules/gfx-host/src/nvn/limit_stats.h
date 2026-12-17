// SPDX-License-Identifier: MIT
// gfx-host: fixed-limit overflow counters (fixed-limits census 11-27, research/fixed-limits-census-20261127.md section 6
// ranks 6-9, and the scope add of the same day). Each counter is one relaxed atomic add on the overflow branch only
// (nothing on the path that fits), and the first overflow of each limit logs one line (then at 2, 4, 8, ... hits).
// "[vk] limits:" in the stats (vk_limits_stats, exec.c) gives the totals since the start, so a port's log shows
// whether any fixed size was hit instead of a census guessing it.
#pragma once
#include <stdatomic.h>
#include <stdint.h>

enum {
    GFXHOST_LIM_GSS_CUT,      // storage slot outside the heap cut to the copy cap: loads past it read 0 (#6)
    GFXHOST_LIM_GSS_RANGE,    // storage slot cut to maxStorageBufferRange: loads past it read 0 (#6)
    GFXHOST_LIM_GMIR_FIFO,    // gmem copies FIFO full: the range reads 0 / its stores are lost (#8)
    GFXHOST_LIM_GMIR_NOFIT,   // gmem copies ring had no room for another reason (too big, this submission's own copies)
    GFXHOST_LIM_VIEW_EVICT,   // image view table probe full: a view evicted, every cached descriptor set rebuilt (#7)
    GFXHOST_LIM_SEEN,         // shader seen list full: a record not kept for the next start (#9)
    GFXHOST_LIM_CODE,         // shader code store full: a stage's code not kept (#9)
    GFXHOST_LIM_CSW,          // compute write table full: a program's stores not tracked (CSW_MAX)
    GFXHOST_LIM_ORW,          // overlap watch: a GPU write still pending dropped from the ring (ORW_N)
    GFXHOST_LIM_ORI,          // overlap watch: an invalidate inside the window dropped (ORI_N)
    GFXHOST_LIM_LRT,          // linear render targets not copied back (LRT_MAX / LRT_PEND / the buffer): stale memory
    GFXHOST_LIM_LRT_RANGES,   // linear render target range table full: an older range dropped (LRT_RANGES)
    GFXHOST_LIM_GW_INV,       // storing shader invalidate list full: a range written back but not invalidated (GW_INV_MAX)
    GFXHOST_LIM_CQ,           // counter queries full: a timestamp report not written (CQ_MAX)
    GFXHOST_LIM_GC_SET,       // direct gmem descriptor set cache full: a set replaced round-robin, rebuilt later (GC_SET_CACHE 32)
    GFXHOST_LIM_RIMP,         // region import table full: the region is copied instead (REGION_IMPORTS 1024)
    GFXHOST_LIM_HEIRS,        // texture heirs at the cap: the oldest freed (TEX_HEIRS 256; also stat_heir_cap per window)
    GFXHOST_LIM_GCOPY,        // guest copy dedupe slot taken by another range of the same submission: copied again (GCOPY_TAB 4096)
    GFXHOST_LIM_N
};
extern _Atomic uint64_t gfxhost__lim[GFXHOST_LIM_N];
void gfxhost__lim_first(int k, uint64_t n, const char *what);  // (exec.c; cold) the rate-limited overflow line

// One overflow of limit k; what names it (and the range, where the caller formats one). Returns the count so far.
static inline uint64_t gfxhost__lim_hit(int k, const char *what) {
    uint64_t n = atomic_fetch_add_explicit(&gfxhost__lim[k], 1, memory_order_relaxed) + 1;
    if (!(n & (n - 1))) gfxhost__lim_first(k, n, what);
    return n;
}
// The same, without a line (callers that log their own, e.g. with the range)
static inline uint64_t gfxhost__lim_count(int k) {
    return atomic_fetch_add_explicit(&gfxhost__lim[k], 1, memory_order_relaxed) + 1;
}
