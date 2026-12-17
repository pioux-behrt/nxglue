// gfx-host: ring counters (owner m176, 11-25: "upsize the rings to fit each port's needs" - measure first).
// One record per fixed ring of the core: the high-water mark of its use, the producer's waits on a full ring (count,
// total ns), the times it grew past its kept size (transient ring: a new chunk on the translating thread) and the
// times a request found no room and went another way (in place, merged). Always on: a relaxed load and compare per
// producer step, an add per wait. One "[rings]" line at the end of the run (backend_quit, gfxhost__rings_log), so
// each port's profile sizes (NXGLUE_DEBUG_TUNE=rq_items, NXGLUE_DEBUG_TUNE=recorder_mb, NXGLUE_DEBUG_TUNE=ring_keep, NXGLUE_DEBUG_TUNE=snap_half_mb,
// GFXHOST_GMEM_MIRROR_MB) can be set from the high-water marks of its gameplay runs.
#pragma once
#include <stdatomic.h>
#include <stdint.h>

enum { GFXHOST_RING_RQ, GFXHOST_RING_REC, GFXHOST_RING_TRANSIENT, GFXHOST_RING_SNAP, GFXHOST_RING_GMIR, GFXHOST_RING_N };
typedef struct {
    _Atomic uint64_t cap;               // the ring's size (its unit: items, bytes or chunks, see gfxhost__rings_log)
    _Atomic uint64_t hw;                // the most in use at once
    _Atomic uint64_t full_n, full_ns;   // producer waits on a full ring
    _Atomic uint64_t grow_n, grow_ns;   // grown past its kept size (a new transient chunk)
    _Atomic uint64_t nofit_n;           // no room: the request went another way (in place, no copy)
} GfxhostRingStat;
extern GfxhostRingStat gfxhost__rings[GFXHOST_RING_N];

static inline void gfxhost__ring_cap(int r, uint64_t cap) { atomic_store_explicit(&gfxhost__rings[r].cap, cap, memory_order_relaxed); }
// (one producer per ring, or the ring's own lock held: a plain load / store pair is enough)
static inline void gfxhost__ring_use(int r, uint64_t used) {
    if (used > atomic_load_explicit(&gfxhost__rings[r].hw, memory_order_relaxed))
        atomic_store_explicit(&gfxhost__rings[r].hw, used, memory_order_relaxed);
}
static inline void gfxhost__ring_full(int r, uint64_t ns) {
    atomic_fetch_add_explicit(&gfxhost__rings[r].full_n, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&gfxhost__rings[r].full_ns, ns, memory_order_relaxed);
}
static inline void gfxhost__ring_grow(int r, uint64_t ns) {
    atomic_fetch_add_explicit(&gfxhost__rings[r].grow_n, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&gfxhost__rings[r].grow_ns, ns, memory_order_relaxed);
}
static inline void gfxhost__ring_nofit(int r) { atomic_fetch_add_explicit(&gfxhost__rings[r].nofit_n, 1, memory_order_relaxed); }
void gfxhost__rings_log(void);  // (rqueue.c) the "[rings]" line; once
