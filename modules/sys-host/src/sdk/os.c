// src/sdk/os.c: nn::os sync rows (families os.*, tier L2): the SDK's user-space algorithms on the SDK's own structs
// in guest memory, over the kernel's SVCs (SyshostSync: the same SVC bodies the lifted code reaches). State stays in
// guest memory, so these rows and lifted code (inline header code, the functions left lifted: Event, Semaphore,
// MultiWait, MessageQueue ...) work on the same objects at the same time. Each row's behaviour (field offsets, the
// order of the CAS steps, the SVC arguments and results, the abort cases) was observed on the user's own executable
// (black-box observation, design 3.2); nothing from other sources. Layout variant "os1" (CONTRACTS 4.9 "L2"):
//   thread    TLS + 0x1F8 = the current thread's ThreadType; ThreadType + 0x1B0 = its kernel handle
//   ICS       u32 word: owner handle | 0x40000000 (waiters); 0 = free
//   ICV       u32 key (the kernel's condition-variable word)
//   MutexType u8 state +0, u8 recursive +1, i32 level +4, i32 nest +8, ThreadType* owner +0x10, ICS +0x18
//   ConditionVariableType  u8 state +0, ICV +4
//   SdkMutexType = ICS; SdkRecursiveMutexType ICS +0, u32 count +4; SdkConditionVariableType = ICV
//   LightEventType u32 state +0 (0 clear, 1 clear with waiters, 2 signalled), u8 auto-clear +4, u8 state +5, u32 +8
//   BarrierType u16 total +0, u16 arrived +2, u64 generation +4 (unaligned), ICS +0xC, ICV +0x10
//   TimeoutHelper  u64 deadline tick (0 = none left)
// The variant binds only on an sdk build listed below (verified sdk build-id lists are committed);
// a build is listed after the S4a gates pass on a port with it. SPDX-License-Identifier: MIT
#include <stdint.h>
#include <string.h>
#include "sdk_internal.h"

#define OS1 "os1:3ae34e689d7a35f13cbf42bfd672af8b5eb64a9d"
#define OS_FN(family, mangled, sig, fn) { family, NX_SDK_L2, 0u, mangled, sig, (NxSdkFn)(fn), OS1 }

#define WAITERS 0x40000000u
#define R_MASK 0x3FFFFFu
#define R_TIMEOUT 0xEA01u
#define R_INVALID_STATE 0xFA01u
#define TICK_HZ 19200000
#define NS 1000000000

static void *gp(const NxSdkEnv *e, uint64_t a, uint64_t n) {
    void *p = sdk_g2h(e, a, n, 1);
    if (!p) syshost__sdk_fatal(e, "nn::os row: guest address not mapped");
    return p;
}
static uint32_t *gw(const NxSdkEnv *e, uint64_t a) { return gp(e, a, 4); }
static uint32_t ld32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t ld64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void st32(void *p, uint32_t v) { memcpy(p, &v, 4); }
static void st64(void *p, uint64_t v) { memcpy(p, &v, 8); }
// The owner field of MutexType is read without the lock (the SDK compares it with the caller's own thread, which
// only the caller can have written): relaxed atomics, the same instructions as plain 64-bit accesses.
static uint64_t ldown(const uint8_t *p) { return __atomic_load_n((const uint64_t *)(const void *)(p + 0x10), __ATOMIC_RELAXED); }
static void stown(uint8_t *p, uint64_t v) { __atomic_store_n((uint64_t *)(void *)(p + 0x10), v, __ATOMIC_RELAXED); }
static uint16_t ld16(const void *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static void st16(void *p, uint16_t v) { memcpy(p, &v, 2); }
static uint32_t aload(uint32_t *w) { return __atomic_load_n(w, __ATOMIC_ACQUIRE); }
static int acas(uint32_t *w, uint32_t *expect, uint32_t v) {
    return __atomic_compare_exchange_n(w, expect, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_ACQUIRE);
}
#define ABORT(e, what) syshost__sdk_fatal(e, "nn::os: " what " (the SDK aborts here)")

static const SyshostSync *need_sync(const NxSdkEnv *e) {
    const SyshostSync *s = syshost__sdk_sync(e);
    if (!s->cur_tls) syshost__sdk_fatal(e, "nn::os row called with no SyshostSync (syshost_set_sync)");
    return s;
}
static uint64_t cur_thread(const NxSdkEnv *e, const SyshostSync *s) { return ld64(gp(e, s->cur_tls(s->ctx) + 0x1F8, 8)); }
static uint32_t cur_handle(const NxSdkEnv *e, const SyshostSync *s) { return ld32(gp(e, cur_thread(e, s) + 0x1B0, 4)); }

// ---- ticks (the SDK's TickManager: 19.2 MHz; TimeSpan in ns)
static int64_t to_tick(int64_t ns) {
    int64_t q = ns / NS, r = ns - q * NS;
    uint64_t ar = (uint64_t)(r < 0 ? -r : r), aq = (uint64_t)(q < 0 ? -q : q);
    uint64_t t = aq * TICK_HZ + (ar * TICK_HZ + NS - 1) / NS;
    return ns < 0 ? -(int64_t)t : (int64_t)t;
}
static int64_t to_span(int64_t t) {
    int64_t q = t / TICK_HZ, r = t - q * TICK_HZ;
    int64_t ns = (int64_t)((uint64_t)q * NS + (uint64_t)((r * NS) / TICK_HZ));
    return ns < 0 && t > 0 ? INT64_MAX : ns;
}
static uint64_t deadline(const SyshostSync *s, int64_t ts) {   // (0 = no wait: the helper of a zero timeout)
    if (!ts) return 0;
    uint64_t d = s->ticks(s->ctx) + (uint64_t)to_tick(ts);
    return d + 1 >= (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : d + 1;
}
static int64_t left_ns(const SyshostSync *s, uint64_t dl) {
    if (!dl) return 0;
    int64_t d = (int64_t)(dl - s->ticks(s->ctx));
    return d <= 0 ? 0 : to_span(d);
}

// ---- InternalCriticalSection (the SDK's lock under every nn::os object)
static void ics_enter_w(const NxSdkEnv *e, const SyshostSync *s, uint64_t a, uint32_t *w) {
    uint32_t self = cur_handle(e, s), v = aload(w);
    for (;;) {
        if (v == 0) { if (acas(w, &v, self)) return; continue; }
        if (!(v & WAITERS) && !acas(w, &v, v | WAITERS)) continue;
        if (s->arb_lock(s->ctx, a, v & ~WAITERS, self)) ABORT(e, "ArbitrateLock failed");
        v = aload(w);
        if ((v & ~WAITERS) == self) return;
    }
}
static int ics_try_w(const NxSdkEnv *e, const SyshostSync *s, uint32_t *w) {
    uint32_t self = cur_handle(e, s);
    for (;;) {
        uint32_t v = aload(w);
        if (v) return 0;
        if (acas(w, &v, self)) return 1;
    }
}
static void ics_leave_w(const NxSdkEnv *e, const SyshostSync *s, uint64_t a, uint32_t *w) {
    uint32_t self = cur_handle(e, s), v = aload(w);
    for (;;) {
        if (v != self) {
            if ((v & WAITERS) && s->arb_unlock(s->ctx, a)) ABORT(e, "ArbitrateUnlock failed");
            return;
        }
        if (acas(w, &v, 0)) return;
    }
}
static int ics_locked_w(const NxSdkEnv *e, const SyshostSync *s, uint32_t *w) {
    return (aload(w) & ~WAITERS) == cur_handle(e, s);
}
static void ics_enter(const NxSdkEnv *e, const SyshostSync *s, uint64_t a) { ics_enter_w(e, s, a, gw(e, a)); }
static void ics_leave(const NxSdkEnv *e, const SyshostSync *s, uint64_t a) { ics_leave_w(e, s, a, gw(e, a)); }
static int ics_locked(const NxSdkEnv *e, const SyshostSync *s, uint64_t a) { return ics_locked_w(e, s, gw(e, a)); }

static void os_ics_init(const NxSdkEnv *e, uint64_t a) { __atomic_store_n(gw(e, a), 0u, __ATOMIC_RELAXED); }
static void os_ics_enter(const NxSdkEnv *e, uint64_t a) { ics_enter(e, need_sync(e), a); }
static int32_t os_ics_try(const NxSdkEnv *e, uint64_t a) { return ics_try_w(e, need_sync(e), gw(e, a)); }
static void os_ics_leave(const NxSdkEnv *e, uint64_t a) { ics_leave(e, need_sync(e), a); }
static int32_t os_ics_locked(const NxSdkEnv *e, uint64_t a) { return ics_locked(e, need_sync(e), a); }

// ---- InternalConditionVariable (over WaitProcessWideKeyAtomic / SignalProcessWideKey)
static void icv_wait(const NxSdkEnv *e, const SyshostSync *s, uint64_t cv, uint64_t ics) {
    uint32_t self = cur_handle(e, s);
    if ((aload(gw(e, ics)) & ~WAITERS) != self) ABORT(e, "condition variable wait without the lock");
    if (s->wait_key(s->ctx, ics, cv, self, -1)) ABORT(e, "WaitProcessWideKeyAtomic failed");
}
static int32_t icv_timed(const NxSdkEnv *e, const SyshostSync *s, uint64_t cv, uint64_t ics, uint64_t dl) {
    uint32_t self = cur_handle(e, s);
    if ((aload(gw(e, ics)) & ~WAITERS) != self) ABORT(e, "condition variable wait without the lock");
    int64_t left = left_ns(s, dl);
    if (left < 1) return 0;
    int rc = s->wait_key(s->ctx, ics, cv, self, left);
    if (!rc) return 1;
    if (((uint32_t)rc & R_MASK) != R_TIMEOUT) ABORT(e, "WaitProcessWideKeyAtomic failed");
    ics_enter(e, s, ics);
    return 0;
}
static void os_icv_init(const NxSdkEnv *e, uint64_t a) { __atomic_store_n(gw(e, a), 0u, __ATOMIC_RELAXED); }
static void os_icv_signal(const NxSdkEnv *e, uint64_t a) { const SyshostSync *s = need_sync(e); s->signal_key(s->ctx, a, 1); }
static void os_icv_broadcast(const NxSdkEnv *e, uint64_t a) { const SyshostSync *s = need_sync(e); s->signal_key(s->ctx, a, -1); }
static void os_icv_wait(const NxSdkEnv *e, uint64_t cv, uint64_t ics) { icv_wait(e, need_sync(e), cv, ics); }
static int32_t os_icv_timed(const NxSdkEnv *e, uint64_t cv, uint64_t ics, uint64_t helper) {
    const SyshostSync *s = need_sync(e);
    return icv_timed(e, s, cv, ics, ld64(gp(e, helper, 8)));
}

// ---- MutexType
static void os_mutex_init(const NxSdkEnv *e, uint64_t m, int32_t recursive, int32_t level) {
    uint8_t *p = gp(e, m, 0x1C);
    st32(p + 0x18, 0);
    p[1] = (uint8_t)(recursive & 1);
    st32(p + 4, (uint32_t)level);
    st32(p + 8, 0);
    stown(p, 0);
    p[0] = 1;
}
static void os_mutex_fini(const NxSdkEnv *e, uint64_t m) { *(uint8_t *)gp(e, m, 1) = 0; }
static void mutex_lock(const NxSdkEnv *e, const SyshostSync *s, uint64_t m) {
    uint8_t *p = gp(e, m, 0x1C);
    uint64_t self = cur_thread(e, s);
    if (!p[1] || ldown(p) != self) ics_enter_w(e, s, m + 0x18, (uint32_t *)(p + 0x18));
    st32(p + 8, ld32(p + 8) + 1);
    stown(p, self);
}
static int32_t mutex_try(const NxSdkEnv *e, const SyshostSync *s, uint64_t m) {
    uint8_t *p = gp(e, m, 0x1C);
    uint64_t self = cur_thread(e, s);
    if (!(p[1] && ldown(p) == self) && !ics_try_w(e, s, (uint32_t *)(p + 0x18))) return 0;
    stown(p, self);
    st32(p + 8, ld32(p + 8) + 1);
    return 1;
}
static void mutex_unlock(const NxSdkEnv *e, const SyshostSync *s, uint64_t m) {
    uint8_t *p = gp(e, m, 0x1C);
    uint32_t n = ld32(p + 8) - 1;
    st32(p + 8, n);
    if (n) return;
    stown(p, 0);
    ics_leave_w(e, s, m + 0x18, (uint32_t *)(p + 0x18));
}
static void os_mutex_lock(const NxSdkEnv *e, uint64_t m) { mutex_lock(e, need_sync(e), m); }
static int32_t os_mutex_try(const NxSdkEnv *e, uint64_t m) { return mutex_try(e, need_sync(e), m); }
static void os_mutex_unlock(const NxSdkEnv *e, uint64_t m) { mutex_unlock(e, need_sync(e), m); }
static int32_t os_mutex_locked(const NxSdkEnv *e, uint64_t m) { return ldown(gp(e, m, 0x18)) == cur_thread(e, need_sync(e)); }
// libc++'s thread layer over MutexType (results: 0 = success; trylock 0 = taken)
static int32_t cpp_lock(const NxSdkEnv *e, uint64_t m) { mutex_lock(e, need_sync(e), m); return 0; }
static int32_t cpp_try(const NxSdkEnv *e, uint64_t m) { return !mutex_try(e, need_sync(e), m); }
static int32_t cpp_unlock(const NxSdkEnv *e, uint64_t m) { mutex_unlock(e, need_sync(e), m); return 0; }
static int32_t cpp_destroy(const NxSdkEnv *e, uint64_t m) { os_mutex_fini(e, m); return 0; }
static int32_t cpp_rinit(const NxSdkEnv *e, uint64_t m) { os_mutex_init(e, m, 1, 0); return 0; }

// ---- ConditionVariableType (with a MutexType)
static void os_cv_init(const NxSdkEnv *e, uint64_t c) { uint8_t *p = gp(e, c, 8); st32(p + 4, 0); p[0] = 1; }
static void os_cv_fini(const NxSdkEnv *e, uint64_t c) { *(uint8_t *)gp(e, c, 1) = 0; }
static void os_cv_signal(const NxSdkEnv *e, uint64_t c) { os_icv_signal(e, c + 4); }
static void os_cv_broadcast(const NxSdkEnv *e, uint64_t c) { os_icv_broadcast(e, c + 4); }
static uint8_t *cv_release(const NxSdkEnv *e, const SyshostSync *s, uint64_t m) {   // (the mutex part before a wait)
    uint8_t *p = gp(e, m, 0x1C);
    if (ldown(p) != cur_thread(e, s)) ABORT(e, "condition variable wait without the mutex");
    uint32_t n = ld32(p + 8) - 1;
    st32(p + 8, n);
    if (!n) stown(p, 0);
    return p;
}
static void cv_retake(const NxSdkEnv *e, const SyshostSync *s, uint8_t *p) {
    st32(p + 8, ld32(p + 8) + 1);
    stown(p, cur_thread(e, s));
}
static void os_cv_wait(const NxSdkEnv *e, uint64_t c, uint64_t m) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = cv_release(e, s, m);
    icv_wait(e, s, c + 4, m + 0x18);
    cv_retake(e, s, p);
}
static int32_t os_cv_timed(const NxSdkEnv *e, uint64_t c, uint64_t m, uint64_t ts) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = cv_release(e, s, m);
    int32_t r = 0;
    if (!ts) { ics_leave(e, s, m + 0x18); ics_enter(e, s, m + 0x18); }
    else r = icv_timed(e, s, c + 4, m + 0x18, deadline(s, (int64_t)ts));
    cv_retake(e, s, p);
    return r;
}

// ---- SdkMutexType, SdkRecursiveMutexType, SdkConditionVariableType
static void os_smx_lock(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    if (ics_locked(e, s, a)) ABORT(e, "SdkMutex locked twice");
    ics_enter(e, s, a);
}
static int32_t os_smx_try(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    if (ics_locked(e, s, a)) ABORT(e, "SdkMutex locked twice");
    return ics_try_w(e, s, gw(e, a));
}
static void os_smx_unlock(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    if (!ics_locked(e, s, a)) ABORT(e, "SdkMutex unlocked by a thread that does not hold it");
    ics_leave(e, s, a);
}
static void os_srm_init(const NxSdkEnv *e, uint64_t a) { uint8_t *p = gp(e, a, 8); st32(p, 0); st32(p + 4, 0); }
static void srm_count_up(const NxSdkEnv *e, uint8_t *p) {
    uint32_t n = ld32(p + 4) + 1;
    st32(p + 4, n);
    if (!n) ABORT(e, "SdkRecursiveMutex count overflow");
}
static void os_srm_lock(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, a, 8);
    if (!ics_locked_w(e, s, (uint32_t *)p)) ics_enter_w(e, s, a, (uint32_t *)p);
    srm_count_up(e, p);
}
static int32_t os_srm_try(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, a, 8);
    if (!ics_locked_w(e, s, (uint32_t *)p) && !ics_try_w(e, s, (uint32_t *)p)) return 0;
    srm_count_up(e, p);
    return 1;
}
static void os_srm_unlock(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, a, 8);
    if (!ics_locked_w(e, s, (uint32_t *)p)) ABORT(e, "SdkRecursiveMutex unlocked by a thread that does not hold it");
    uint32_t n = ld32(p + 4) - 1;
    st32(p + 4, n);
    if (!n) ics_leave_w(e, s, a, (uint32_t *)p);
}
static void os_scv_wait(const NxSdkEnv *e, uint64_t cv, uint64_t m) {
    const SyshostSync *s = need_sync(e);
    if (!ics_locked(e, s, m)) ABORT(e, "SdkConditionVariable wait without the lock");
    icv_wait(e, s, cv, m);
}
static void os_scv_wait_r(const NxSdkEnv *e, uint64_t cv, uint64_t m) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, m, 8);
    if (!ics_locked_w(e, s, (uint32_t *)p) || ld32(p + 4) != 1) ABORT(e, "SdkConditionVariable wait without the lock held once");
    st32(p + 4, 0);
    icv_wait(e, s, cv, m);
    srm_count_up(e, p);
}
static int32_t os_scv_timed(const NxSdkEnv *e, uint64_t cv, uint64_t m, uint64_t ts) {
    const SyshostSync *s = need_sync(e);
    if (!ics_locked(e, s, m)) ABORT(e, "SdkConditionVariable wait without the lock");
    if (!ts) { ics_leave(e, s, m); ics_enter(e, s, m); return 0; }
    return icv_timed(e, s, cv, m, deadline(s, (int64_t)ts)) == 1;
}
static int32_t os_scv_timed_r(const NxSdkEnv *e, uint64_t cv, uint64_t m, uint64_t ts) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, m, 8);
    if (!ics_locked_w(e, s, (uint32_t *)p)) ABORT(e, "SdkConditionVariable wait without the lock");
    if (!ts) { ics_leave(e, s, m); ics_enter(e, s, m); return 0; }
    if (ld32(p + 4) != 1) ABORT(e, "SdkConditionVariable wait without the lock held once");
    st32(p + 4, 0);
    int32_t r = icv_timed(e, s, cv, m, deadline(s, (int64_t)ts));
    srm_count_up(e, p);
    return r == 1;
}

// ---- LightEventType (over WaitForAddress type 2 "wait if equal" / SignalToAddress)
enum { LE_CLEAR = 0, LE_WAITING = 1, LE_SIGNALED = 2 };
static void os_le_init(const NxSdkEnv *e, uint64_t a, int32_t signaled, int32_t mode) {
    uint8_t *p = gp(e, a, 12);
    st64(p, 0);
    p[4] = mode == 1;
    st32(p, (signaled & 1) ? LE_SIGNALED : LE_CLEAR);
    st32(p + 8, 0);
    p[5] = 1;
}
static void os_le_fini(const NxSdkEnv *e, uint64_t a) { ((uint8_t *)gp(e, a, 6))[5] = 0; }
static void os_le_signal(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, a, 8);
    uint32_t *w = (uint32_t *)p;
    int autoclear = p[4] != 0;
    for (;;) {
        uint32_t v = aload(w);
        if (v == LE_SIGNALED) return;
        if (v == LE_WAITING) {   // auto: wake one, the kernel sets the word by the waiter count; manual: all, word 2
            int rc = autoclear ? s->signal_addr(s->ctx, a, 2, 1, 1) : s->signal_addr(s->ctx, a, 1, 1, -1);
            if (((uint32_t)rc & R_MASK) == R_INVALID_STATE) continue;
            if (rc) ABORT(e, "SignalToAddress failed");
            return;
        }
        if (v != LE_CLEAR) ABORT(e, "LightEvent state unknown");
        if (acas(w, &v, LE_SIGNALED)) return;
    }
}
static void os_le_clear(const NxSdkEnv *e, uint64_t a) {
    uint32_t *w = gw(e, a), v = LE_SIGNALED;
    __atomic_compare_exchange_n(w, &v, LE_CLEAR, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
static int32_t os_le_trywait(const NxSdkEnv *e, uint64_t a) {
    uint8_t *p = gp(e, a, 8);
    uint32_t *w = (uint32_t *)p, v = LE_SIGNALED;
    if (p[4]) return acas(w, &v, LE_CLEAR);
    return aload(w) == LE_SIGNALED;
}
// One wait for wait / timed wait. dl: the deadline (timed only). Returns 1 signalled, 0 timed out.
static int32_t le_wait(const NxSdkEnv *e, uint64_t a, int timed, uint64_t dl) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, a, 8);
    uint32_t *w = (uint32_t *)p;
    int autoclear = p[4] != 0;
    for (;;) {
        uint32_t v = aload(w);
        if (v == LE_SIGNALED) {
            if (!autoclear) return 1;
            if (acas(w, &v, LE_CLEAR)) return 1;
            continue;
        }
        if (v == LE_CLEAR) { if (!acas(w, &v, LE_WAITING)) continue; }
        else if (v != LE_WAITING) ABORT(e, "LightEvent state unknown");
        int rc = s->wait_addr(s->ctx, a, 2, LE_WAITING, timed ? left_ns(s, dl) : -1);
        uint32_t k = (uint32_t)rc & R_MASK;
        if (timed && k == R_TIMEOUT) return 0;
        if (k == R_INVALID_STATE) { if (autoclear) continue; return 1; }
        if (rc) ABORT(e, "WaitForAddress failed");
        return 1;
    }
}
static void os_le_wait(const NxSdkEnv *e, uint64_t a) { le_wait(e, a, 0, 0); }
static int32_t os_le_timed(const NxSdkEnv *e, uint64_t a, uint64_t ts) { return le_wait(e, a, 1, deadline(need_sync(e), (int64_t)ts)); }

// ---- BarrierType
static void os_bar_init(const NxSdkEnv *e, uint64_t a, int32_t n) {
    uint8_t *p = gp(e, a, 0x14);
    st32(p + 0xC, 0);
    st32(p + 0x10, 0);
    st16(p, (uint16_t)n);
    st16(p + 2, 0);
    st64(p + 4, 0);
}
static void os_bar_fini(const NxSdkEnv *e, uint64_t a) { st16(gp(e, a, 2), 0); }
static int32_t os_bar_is_init(const NxSdkEnv *e, uint64_t a) { return ld16(gp(e, a, 2)) != 0; }
static void os_bar_await(const NxSdkEnv *e, uint64_t a) {
    const SyshostSync *s = need_sync(e);
    uint8_t *p = gp(e, a, 0x14);
    ics_enter_w(e, s, a + 0xC, (uint32_t *)(p + 0xC));
    uint16_t total = ld16(p), n = (uint16_t)(ld16(p + 2) + 1);
    uint64_t gen = ld64(p + 4), target = gen + total;
    if (n >= total) {
        st16(p + 2, 0);
        st64(p + 4, target);
        s->signal_key(s->ctx, a + 0x10, -1);
    } else {
        st16(p + 2, n);
        while (gen < target) {
            icv_wait(e, s, a + 0x10, a + 0xC);
            gen = ld64(p + 4);
        }
    }
    ics_leave_w(e, s, a + 0xC, (uint32_t *)(p + 0xC));
}

static const NxSdkRow g_rows[] = {
    OS_FN("os.ics", "_ZN2nn2os6detail36InternalCriticalSectionImplByHorizonC1Ev", "t", os_ics_init),
    OS_FN("os.ics", "_ZN2nn2os6detail36InternalCriticalSectionImplByHorizonC2Ev", "t", os_ics_init),
    OS_FN("os.ics", "_ZN2nn2os6detail36InternalCriticalSectionImplByHorizon10InitializeEv", "t", os_ics_init),
    OS_FN("os.ics", "_ZN2nn2os6detail36InternalCriticalSectionImplByHorizon5EnterEv", "Bt", os_ics_enter),
    OS_FN("os.ics", "_ZN2nn2os6detail36InternalCriticalSectionImplByHorizon8TryEnterEv", "t>i", os_ics_try),
    OS_FN("os.ics", "_ZN2nn2os6detail36InternalCriticalSectionImplByHorizon5LeaveEv", "t", os_ics_leave),
    OS_FN("os.ics", "_ZNK2nn2os6detail36InternalCriticalSectionImplByHorizon23IsLockedByCurrentThreadEv", "t>i", os_ics_locked),
    OS_FN("os.icv", "_ZN2nn2os6detail38InternalConditionVariableImplByHorizonC1Ev", "t", os_icv_init),
    OS_FN("os.icv", "_ZN2nn2os6detail38InternalConditionVariableImplByHorizonC2Ev", "t", os_icv_init),
    OS_FN("os.icv", "_ZN2nn2os6detail38InternalConditionVariableImplByHorizon10InitializeEv", "t", os_icv_init),
    OS_FN("os.icv", "_ZN2nn2os6detail38InternalConditionVariableImplByHorizon6SignalEv", "t", os_icv_signal),
    OS_FN("os.icv", "_ZN2nn2os6detail38InternalConditionVariableImplByHorizon9BroadcastEv", "t", os_icv_broadcast),
    OS_FN("os.icv", "_ZN2nn2os6detail38InternalConditionVariableImplByHorizon4WaitEPNS1_23InternalCriticalSectionE", "Btp", os_icv_wait),
    OS_FN("os.icv", "_ZN2nn2os6detail38InternalConditionVariableImplByHorizon9TimedWaitEPNS1_23InternalCriticalSectionERKNS1_13TimeoutHelperE", "Btpp>i", os_icv_timed),
    OS_FN("os.mutex", "_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi", "pii", os_mutex_init),
    OS_FN("os.mutex", "_ZN2nn2os13FinalizeMutexEPNS0_9MutexTypeE", "p", os_mutex_fini),
    OS_FN("os.mutex", "_ZN2nn2os9LockMutexEPNS0_9MutexTypeE", "Bp", os_mutex_lock),
    OS_FN("os.mutex", "_ZN2nn2os12TryLockMutexEPNS0_9MutexTypeE", "p>i", os_mutex_try),
    OS_FN("os.mutex", "_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE", "p", os_mutex_unlock),
    OS_FN("os.mutex", "_ZN2nn2os28IsMutexLockedByCurrentThreadEPKNS0_9MutexTypeE", "p>i", os_mutex_locked),
    OS_FN("os.mutex", "_ZNSt3__119__libcpp_mutex_lockEPN2nn2os9MutexTypeE", "Bp>i", cpp_lock),
    OS_FN("os.mutex", "_ZNSt3__122__libcpp_mutex_trylockEPN2nn2os9MutexTypeE", "p>i", cpp_try),
    OS_FN("os.mutex", "_ZNSt3__121__libcpp_mutex_unlockEPN2nn2os9MutexTypeE", "p>i", cpp_unlock),
    OS_FN("os.mutex", "_ZNSt3__122__libcpp_mutex_destroyEPN2nn2os9MutexTypeE", "p>i", cpp_destroy),
    OS_FN("os.mutex", "_ZNSt3__129__libcpp_recursive_mutex_initEPN2nn2os9MutexTypeE", "p>i", cpp_rinit),
    OS_FN("os.mutex", "_ZNSt3__129__libcpp_recursive_mutex_lockEPN2nn2os9MutexTypeE", "Bp>i", cpp_lock),
    OS_FN("os.mutex", "_ZNSt3__132__libcpp_recursive_mutex_trylockEPN2nn2os9MutexTypeE", "p>i", cpp_try),
    OS_FN("os.mutex", "_ZNSt3__131__libcpp_recursive_mutex_unlockEPN2nn2os9MutexTypeE", "p>i", cpp_unlock),
    OS_FN("os.mutex", "_ZNSt3__132__libcpp_recursive_mutex_destroyEPN2nn2os9MutexTypeE", "p>i", cpp_destroy),
    OS_FN("os.condvar", "_ZN2nn2os27InitializeConditionVariableEPNS0_21ConditionVariableTypeE", "p", os_cv_init),
    OS_FN("os.condvar", "_ZN2nn2os25FinalizeConditionVariableEPNS0_21ConditionVariableTypeE", "p", os_cv_fini),
    OS_FN("os.condvar", "_ZN2nn2os23SignalConditionVariableEPNS0_21ConditionVariableTypeE", "p", os_cv_signal),
    OS_FN("os.condvar", "_ZN2nn2os26BroadcastConditionVariableEPNS0_21ConditionVariableTypeE", "p", os_cv_broadcast),
    OS_FN("os.condvar", "_ZN2nn2os21WaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeE", "Bpp", os_cv_wait),
    OS_FN("os.condvar", "_ZN2nn2os26TimedWaitConditionVariableEPNS0_21ConditionVariableTypeEPNS0_9MutexTypeENS_8TimeSpanE", "Bppl>i", os_cv_timed),
    OS_FN("os.sdkmutex", "_ZN2nn2os12SdkMutexType10InitializeEv", "t", os_ics_init),
    OS_FN("os.sdkmutex", "_ZN2nn2os12SdkMutexType4LockEv", "Bt", os_smx_lock),
    OS_FN("os.sdkmutex", "_ZN2nn2os12SdkMutexType7TryLockEv", "t>i", os_smx_try),
    OS_FN("os.sdkmutex", "_ZN2nn2os12SdkMutexType6UnlockEv", "t", os_smx_unlock),
    OS_FN("os.sdkmutex", "_ZNK2nn2os12SdkMutexType23IsLockedByCurrentThreadEv", "t>i", os_ics_locked),
    OS_FN("os.sdkrmutex", "_ZN2nn2os21SdkRecursiveMutexType10InitializeEv", "t", os_srm_init),
    OS_FN("os.sdkrmutex", "_ZN2nn2os21SdkRecursiveMutexType4LockEv", "Bt", os_srm_lock),
    OS_FN("os.sdkrmutex", "_ZN2nn2os21SdkRecursiveMutexType7TryLockEv", "t>i", os_srm_try),
    OS_FN("os.sdkrmutex", "_ZN2nn2os21SdkRecursiveMutexType6UnlockEv", "t", os_srm_unlock),
    OS_FN("os.sdkrmutex", "_ZNK2nn2os21SdkRecursiveMutexType23IsLockedByCurrentThreadEv", "t>i", os_ics_locked),
    OS_FN("os.sdkcondvar", "_ZN2nn2os24SdkConditionVariableType4WaitERNS0_12SdkMutexTypeE", "Btp", os_scv_wait),
    OS_FN("os.sdkcondvar", "_ZN2nn2os24SdkConditionVariableType4WaitERNS0_21SdkRecursiveMutexTypeE", "Btp", os_scv_wait_r),
    OS_FN("os.sdkcondvar", "_ZN2nn2os24SdkConditionVariableType9TimedWaitERNS0_12SdkMutexTypeENS_8TimeSpanE", "Btpl>i", os_scv_timed),
    OS_FN("os.sdkcondvar", "_ZN2nn2os24SdkConditionVariableType9TimedWaitERNS0_21SdkRecursiveMutexTypeENS_8TimeSpanE", "Btpl>i", os_scv_timed_r),
    OS_FN("os.lightevent", "_ZN2nn2os20InitializeLightEventEPNS0_14LightEventTypeEbNS0_14EventClearModeE", "pii", os_le_init),
    OS_FN("os.lightevent", "_ZN2nn2os18FinalizeLightEventEPNS0_14LightEventTypeE", "p", os_le_fini),
    OS_FN("os.lightevent", "_ZN2nn2os16SignalLightEventEPNS0_14LightEventTypeE", "p", os_le_signal),
    OS_FN("os.lightevent", "_ZN2nn2os6detail20SignalLightEventImplEPNS0_14LightEventTypeE", "p", os_le_signal),
    OS_FN("os.lightevent", "_ZN2nn2os15ClearLightEventEPNS0_14LightEventTypeE", "p", os_le_clear),
    OS_FN("os.lightevent", "_ZN2nn2os17TryWaitLightEventEPNS0_14LightEventTypeE", "p>i", os_le_trywait),
    OS_FN("os.lightevent", "_ZN2nn2os14WaitLightEventEPNS0_14LightEventTypeE", "Bp", os_le_wait),
    OS_FN("os.lightevent", "_ZN2nn2os6detail18WaitLightEventImplEPNS0_14LightEventTypeE", "Bp", os_le_wait),
    OS_FN("os.lightevent", "_ZN2nn2os19TimedWaitLightEventEPNS0_14LightEventTypeENS_8TimeSpanE", "Bpl>i", os_le_timed),
    OS_FN("os.lightevent", "_ZN2nn2os6detail23TimedWaitLightEventImplEPNS0_14LightEventTypeENS_8TimeSpanE", "Bpl>i", os_le_timed),
    OS_FN("os.barrier", "_ZN2nn2os17InitializeBarrierEPNS0_11BarrierTypeEi", "pi", os_bar_init),
    OS_FN("os.barrier", "_ZN2nn2os15FinalizeBarrierEPNS0_11BarrierTypeE", "p", os_bar_fini),
    OS_FN("os.barrier", "_ZN2nn2os20IsBarrierInitializedEPNS0_11BarrierTypeE", "p>i", os_bar_is_init),
    OS_FN("os.barrier", "_ZN2nn2os12AwaitBarrierEPNS0_11BarrierTypeE", "Bp", os_bar_await),
};

const NxSdkRow *syshost__sdk_os_rows(uint32_t *count) {
    if (count) *count = sizeof g_rows / sizeof g_rows[0];
    return g_rows;
}
