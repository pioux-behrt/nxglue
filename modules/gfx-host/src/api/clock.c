// gfx-host: the guest clock (CONTRACTS §1.6 set_guest_clock): what the game reads from
// timers and GPU counters is host * num / den + offset_ns, kept monotonic across changes. A change is rebased at the
// moment it is made: from then on the guest clock runs at the new rate from where it was, and the difference
// between the new and the old offset moves it (forward only: a backward step is held until the clock catches up,
// so no read ever goes back). Before any call the rate is 1 / 1 with offset 0, so guest time is host time.
// Reads (gfxhost__guest_now_ns, the one internal entry the core uses) are lock-free: a sequence lock over the
// mapping, then a monotonic floor shared by every reader.
// SPDX-License-Identifier: MIT
#include "api.h"

static uint64_t map(const GfxhostGuestClock *c, uint64_t host) {
    uint64_t dh = host > c->base_host ? host - c->base_host : 0;
    unsigned __int128 d = (unsigned __int128)dh * c->num / c->den;
    unsigned __int128 g = (unsigned __int128)c->base_guest + d;
    return g > UINT64_MAX ? UINT64_MAX : (uint64_t)g;
}

static void snapshot(GfxhostInstance *inst, GfxhostGuestClock *out) {
    GfxhostGuestClock *c = &inst->gclock;
    for (;;) {
        uint64_t s0 = atomic_load_explicit(&c->seq, memory_order_acquire);
        if (s0 & 1) continue;   // a writer is in the middle
        out->base_host = atomic_load_explicit(&c->a_base_host, memory_order_relaxed);
        out->base_guest = atomic_load_explicit(&c->a_base_guest, memory_order_relaxed);
        out->num = atomic_load_explicit(&c->a_num, memory_order_relaxed);
        out->den = atomic_load_explicit(&c->a_den, memory_order_relaxed);
        out->offset = atomic_load_explicit(&c->a_offset, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&c->seq, memory_order_relaxed) == s0) return;
    }
}

void gfxhost__guest_clock_init(GfxhostInstance *inst) {
    GfxhostGuestClock *c = &inst->gclock;
    uint64_t now = gfxhost__now_ns(inst);
    atomic_store(&c->a_base_host, now);
    atomic_store(&c->a_base_guest, now);
    atomic_store(&c->a_num, 1u);
    atomic_store(&c->a_den, 1u);
    atomic_store(&c->a_offset, 0);
    atomic_store(&c->floor, 0);
    atomic_store(&c->seq, 0);
}

uint64_t gfxhost__guest_now_ns(GfxhostInstance *inst) {
    GfxhostGuestClock m;
    snapshot(inst, &m);
    uint64_t g = map(&m, gfxhost__now_ns(inst));
    uint64_t f = atomic_load_explicit(&inst->gclock.floor, memory_order_relaxed);
    while (g > f && !atomic_compare_exchange_weak_explicit(&inst->gclock.floor, &f, g, memory_order_relaxed,
                                                            memory_order_relaxed)) {}
    return g > f ? g : f;
}

// GPU timestamp ticks (the Tegra X1 GPU timer runs at 614.4 MHz: 384 ticks per 625 ns) of the guest clock
uint64_t gfxhost__guest_now_ticks(GfxhostInstance *inst) {
    unsigned __int128 t = (unsigned __int128)gfxhost__guest_now_ns(inst) * 384u / 625u;
    return (uint64_t)t;
}

GfxhostResult gfxhost_set_guest_clock(GfxhostInstance *inst, uint32_t num, uint32_t den, int64_t offset_ns) {
    GFXHOST__LANE("gfxhost_set_guest_clock", GFXHOST__ON_PR);
    static const char *call = "gfxhost_set_guest_clock";
    if (!gfxhost__is_live(inst)) return gfxhost__fail(GFXHOST_E_INVALID, call, "inst is NULL");
    if (!num || !den) return gfxhost__fail(GFXHOST_E_INVALID, call, "rate %u / %u: neither may be 0", num, den);
    GFXHOST__ALIVE(call);
    GfxhostGuestClock *c = &inst->gclock;
    pthread_mutex_lock(&c->writer);   // one writer at a time (P and R may both call it)
    GfxhostGuestClock m;
    snapshot(inst, &m);
    uint64_t host = gfxhost__now_ns(inst);
    uint64_t g = gfxhost__guest_now_ns(inst);   // where the clock is now (with the floor)
    __int128 delta = (__int128)offset_ns - m.offset;
    uint64_t base = g;
    if (delta > 0) base = (unsigned __int128)g + (unsigned __int128)delta > UINT64_MAX ? UINT64_MAX : g + (uint64_t)delta;
    // a negative delta is not applied backwards: the floor holds reads until the new mapping passes it
    else if (delta < 0) base = (uint64_t)((__int128)g + delta < 0 ? 0 : (__int128)g + delta);
    atomic_fetch_add_explicit(&c->seq, 1, memory_order_acq_rel);   // odd: writing
    atomic_store_explicit(&c->a_base_host, host, memory_order_relaxed);
    atomic_store_explicit(&c->a_base_guest, base, memory_order_relaxed);
    atomic_store_explicit(&c->a_num, num, memory_order_relaxed);
    atomic_store_explicit(&c->a_den, den, memory_order_relaxed);
    atomic_store_explicit(&c->a_offset, offset_ns, memory_order_relaxed);
    atomic_fetch_add_explicit(&c->seq, 1, memory_order_release);   // even: done
    pthread_mutex_unlock(&c->writer);
    return gfxhost__ok(GFXHOST_OK);   // no setter number (§1.6 r5: not frame-aligned)
}
