// WaitSynchronization: wait until one of the objects is signaled, a timeout, or a cancel.
// SPDX-License-Identifier: MIT
#include "internal.h"

// The objects are resolved and referenced once, at entry (review F3, 11-21): a handle closed during the wait leaves the
// waiter on the object it named, and a new object that takes the freed handle number is not waited on by mistake.
#define WAIT_STACK 64   // (the console's limit; more is still served, from the heap, as before)

static void put_locked(KObject *o) {
    if (o->type == KOBJ_THREAD) { o->refs--; nxrt_thread_maybe_free_locked((KThread *)o); }
    else nxrt_obj_unref_locked(o);
}

// Back-off for a guest that polls with timeout 0 (WaitSynchronization, WaitForAddress) in a loop: Horizon answers each poll
// at once and so do we, but a loop with nothing ready would spin a host core. The first polls are free; a run of them
// yields, then sleeps for a growing, capped time. Any other result, or ZP_GAP_NS of guest time between two polls (the guest
// did real work between them: a cancel check per work item, one poll per frame), starts over, so only a tight spin slows
// down. The first poll of a run always sees the state at once. The thread keeps its core gate while it backs off: on the
// console a polling thread never lets a lower-priority thread of its core run (games rely on that: sched_gate.c), and a
// higher-priority waiter still gets the core at the next SVC (preempt point).
enum { ZP_FREE = 32, ZP_YIELD = 96, ZP_SLEEP_MIN_NS = 10000, ZP_SLEEP_MAX_NS = 200000 };
#define ZP_GAP_NS 100000ull

void nxrt_zpoll_reset(KThread *t) { t->zpoll_n = 0; }

uint32_t nxrt_zpoll_timeout(KThread *t) {
    uint64_t now = nxrt_now();
    if (now - t->zpoll_ns > ZP_GAP_NS) t->zpoll_n = 0;
    uint32_t n = ++t->zpoll_n;
    if (n > ZP_FREE && !__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED)) {
        if (n <= ZP_YIELD) nxplat_yield();
        else {
            uint32_t k = (n - ZP_YIELD) / 8;   // doubles every 8 polls: 10 us up to the 200 us cap
            uint64_t ns = k >= 5 ? ZP_SLEEP_MAX_NS : (uint64_t)ZP_SLEEP_MIN_NS << k;
            if (ns > ZP_SLEEP_MAX_NS) ns = ZP_SLEEP_MAX_NS;
            nxplat_sleep_ns(ns);
            nxrt_blocked += nxrt_now() - now;
        }
        t->zpoll_ns = nxrt_now();
    } else t->zpoll_ns = now;
    return NXRT_R_TIMEOUT;
}

// (a library kind's ready hook, else the flag; NX objects never take the hook branch)
static inline bool obj_ready(KObject *o, KThread *t) { return __builtin_expect(o->hooked, 0) ? nxrt_kobj_ready_locked(o, t) : o->signaled; }

// The one wait loop. neutral = nxrt_wait_handles (CONTRACTS 15): a host handle array, wait_all allowed, INVALID_STATE off a
// guest thread, *index = the bad handle's. The WaitSynchronization entry passes constants (neutral false, wait_all
// false): its code is the loop it always was, plus the hooked test on a ready object.
static inline __attribute__((always_inline)) uint32_t wait_impl(const uint32_t *hs, int32_t count, bool wait_all, int64_t timeout,
                                                                int32_t *index, bool neutral) {
    KThread *t = nxrt_cur;
    if (!t) {
        if (neutral) return NXRT_R_INVALID_STATE;
        FATAL("WaitSynchronization outside a guest thread\n");
    }
    klock();
    struct timespec ts;
    if (timeout > 0) nxrt_deadline(&ts, timeout);
    KObject *stack_objs[WAIT_STACK], **objs = stack_objs;
    int nobj = 0;
    uint32_t r;
    bool zp = false;
    if (count > WAIT_STACK && !(objs = malloc((size_t)count * sizeof *objs))) { kunlock(); return NXRT_R_OUT_OF_RESOURCE; }
    for (int i = 0; i < count; i++) {
        KObject *o = nxrt_handle_get_locked(hs[i]);
        if (!o) {
            static _Atomic int shown;  // a TryWait loop on a bad handle spins forever: say which handle, a few times
            if (shown < 8) {
                int nth = ++shown;
                LOG("[kernel] WaitSynchronization: invalid handle %x (index %d of %d), thread %llu\n", hs[i], i, count, U(t->id));
                // the guest calls that led here, for the first 3: usually a service that should have handed out an event
                // and did not (idea from shkankin/EoWRecomp c45ae525df, MIT). (ctx_print_chain is allowed under the lock.)
                void *ctx = __atomic_load_n(&t->run_ctx, __ATOMIC_ACQUIRE);
                if (nth <= 3 && ctx && nxrt_k.cpu.ctx_print_chain) nxrt_k.cpu.ctx_print_chain(ctx);
            }
            if (neutral) *index = i;
            r = NXRT_R_INVALID_HANDLE; goto out;
        }
        nxrt_obj_ref_locked(o);
        objs[nobj++] = o;
    }
    for (;;) {
        if (wait_all) {
            int i = 0;
            while (i < nobj && obj_ready(objs[i], t)) i++;
            if (i == nobj) {   // all of them at once: each taken in this one step
                for (i = 0; i < nobj; i++)
                    if (objs[i]->hooked) nxrt_kobj_acquire_locked(objs[i], t);
                *index = -1; r = NXRT_R_OK; goto out;
            }
        } else
            for (int i = 0; i < nobj; i++)
                if (obj_ready(objs[i], t)) {
                    if (__builtin_expect(objs[i]->hooked, 0)) nxrt_kobj_acquire_locked(objs[i], t);
                    *index = i; r = NXRT_R_OK; goto out;
                }
        if (t->cancel) { t->cancel = false; r = NXRT_R_CANCELLED; goto out; }
        if (__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED)) { r = NXRT_R_CANCELLED; goto out; }
        if (timeout == 0) { r = NXRT_R_TIMEOUT; zp = true; goto out; }
        t->in_sync_wait = true;
        t->sync_handles = hs;
        t->sync_count = count;
        t->snext = nxrt_syncwaiters;
        nxrt_syncwaiters = t;
        bool ok = nxrt_kwait(timeout < 0 ? -1 : timeout, &ts);
        for (KThread **p = &nxrt_syncwaiters; *p; p = &(*p)->snext)
            if (*p == t) { *p = t->snext; break; }
        t->in_sync_wait = false;
        t->sync_handles = NULL;
        if (!ok) { r = NXRT_R_TIMEOUT; goto out; }
    }
out:
    for (int i = 0; i < nobj; i++) put_locked(objs[i]);   // (the last reference of a closed one: freed here)
    if (objs != stack_objs) free(objs);
    kunlock();
    if (nxrt_ipc_pending) nxrt_ipc_drain();   // (a session freed above: its service releases run here, unlocked)
    if (zp) return nxrt_zpoll_timeout(t);
    nxrt_zpoll_reset(t);
    return r;
}

uint32_t nxrt_svc_wait_synchronization(uint64_t handles_ptr, int32_t count, int64_t timeout, int32_t *index) {
    return wait_impl(nxrt_g2h(handles_ptr), count, false, timeout, index, false);
}

uint32_t nxrt_wait_objects(const uint32_t *hs, int32_t count, bool wait_all, int64_t timeout, int32_t *index) {
    int32_t dummy;
    if (!index) index = &dummy;
    if (count < 0 || (count && !hs)) return NXRT_R_OUT_OF_RESOURCE;
    return wait_all ? wait_impl(hs, count, true, timeout, index, true) : wait_impl(hs, count, false, timeout, index, true);
}

uint32_t nxrt_wait_handles(const uint32_t *handles, int32_t count, uint32_t flags, int64_t timeout_ns, int32_t *index) {
    return nxrt_wait_objects(handles, count, (flags & NXRT_WAIT_ALL) != 0, timeout_ns, index);
}
