// Horizon mutex words and condition-variable keys. Mutex word: owner tag | WAITERS_BIT. A waiting thread sleeps on
// its own condition and is handed ownership by the releaser (CONTRACTS 5 states each rule and its test).
// Every kernel write to a guest word is a seq-cst host atomic under the kernel lock, so a guest exclusive store
// that raced it fails by value.
// SPDX-License-Identifier: MIT
#include "internal.h"

// Test-only builds of the two faults one port copy still had (tests/variants.sh proves the regression tests catch
// each): OLD_RACE, a timed wait woken as it times out reports the timeout; OLD_RETAKE, a condvar timeout retakes
// the mutex in the kernel. KEY_LATE (12-01, rpg): the condvar key is set after the mutex is released. (NEWEST_FIRST:
// internal.h.)
#ifdef NXRT_TEST_VARIANT_KEY_LATE
#define KEY_LATE 1
#else
#define KEY_LATE 0
#endif
#ifdef NXRT_TEST_VARIANT_OLD_RACE
#define OLD_RACE 1
#else
#define OLD_RACE 0
#endif
#ifdef NXRT_TEST_VARIANT_OLD_RETAKE
#define OLD_RETAKE 1
#else
#define OLD_RETAKE 0
#endif
// NO_KEEPBIT (12-01): a kernel take of a free mutex word drops the waiters bit while other threads wait on it.
#ifdef NXRT_TEST_VARIANT_NO_KEEPBIT
#define NO_KEEPBIT 1
#else
#define NO_KEEPBIT 0
#endif

uint64_t nxrt_wait_seq;

static bool has_waiter(WaitKind kind, uint64_t addr) {
    for (KThread *t = nxrt_waitlist; t; t = t->wnext)
        if (t->wait_kind == kind && t->wait_addr == addr) return true;
    return false;
}

// Try to take mutex `m` for `tag`, or mark it contended. Returns true if acquired. Uses CAS so a concurrent
// user-space unlock (the owner storing 0) is never overwritten.
static bool mutex_acquire_or_mark(uint64_t m, uint32_t tag) {
    for (;;) {
        uint32_t v = __atomic_load_n(nxrt_u32p(m), __ATOMIC_SEQ_CST);
#ifndef NXRT_TEST_VARIANT_NO_OURS
        if ((v & ~WAITERS_BIT) == tag) return true;  // already ours (CONTRACTS 5, "already ours"): never wait on ourselves
#endif
        if (v == 0) {
            // The word can read 0 while threads still wait on it (an owner that stored 0 itself). The new owner keeps
            // the waiters bit for them: without it, its user-space unlock stores 0, skips ArbitrateUnlock, and they
            // never wake (CONTRACTS 5, `t_mutex_take_keeps_waiters_bit`).
            uint32_t nv = tag | (!NO_KEEPBIT && has_waiter(WAIT_MUTEX, m) ? WAITERS_BIT : 0);
            if (__atomic_compare_exchange_n(nxrt_u32p(m), &v, nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return true;
        } else {
            if ((v & WAITERS_BIT) ||
                __atomic_compare_exchange_n(nxrt_u32p(m), &v, v | WAITERS_BIT, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                return false;
        }
    }
}

// Give mutex `addr` to its first waiter in wake order (kernel lock held); nobody waiting: the word becomes 0.
static void mutex_release(uint64_t addr) {
    KThread *next = NULL;
    int count = 0;
    for (KThread *t = nxrt_waitlist; t; t = t->wnext)
        if (t->wait_kind == WAIT_MUTEX && t->wait_addr == addr) {
            if (!next || nxrt_wait_before(t, next)) next = t;
            count++;
        }
    if (!next) {
        __atomic_store_n(nxrt_u32p(addr), 0, __ATOMIC_SEQ_CST);
        return;
    }
    // the new owner's tag: the value it waited with (its own handle for every SDK caller)
    __atomic_store_n(nxrt_u32p(addr), next->wait_tag | (count > 1 ? WAITERS_BIT : 0), __ATOMIC_SEQ_CST);
    next->wait_kind = WAIT_NONE;
    next->wait_result = NXRT_R_OK;
    nxrt_wake(next);
}

// (the stamp orders equal priorities: the longest waiting goes first, nxrt_wait_before)
static void waitlist_add(KThread *t) { t->wait_seq = ++nxrt_wait_seq; t->wnext = nxrt_waitlist; nxrt_waitlist = t; }
static void waitlist_remove(KThread *t) {
    for (KThread **p = &nxrt_waitlist; *p; p = &(*p)->wnext)
        if (*p == t) { *p = t->wnext; return; }
}

// Block until wait_kind is cleared by a waker, a timeout or a cancel. Kernel lock held.
uint32_t nxrt_block_current(int64_t timeout_ns) {
    KThread *t = nxrt_cur;
    struct timespec ts;
    if (timeout_ns >= 0) nxrt_deadline(&ts, timeout_ns);
    waitlist_add(t);
    while (t->wait_kind != WAIT_NONE) {
        if (__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED)) {  // reboot: give up the wait (the thread unwinds when its SVC returns)
            t->wait_kind = WAIT_NONE;
            t->wait_result = NXRT_R_CANCELLED;
            break;
        }
        if (t->cancel) {
            t->cancel = false;
            t->wait_kind = WAIT_NONE;
            t->wait_result = NXRT_R_CANCELLED;
            break;
        }
        if (!nxrt_kwait(timeout_ns, &ts)) {
            // A waker may have finished with this thread while the timed wait was returning: it was woken, then.
            // (A condvar waiter may already own its mutex; calling that a timeout made it wait for itself.)
            if (!OLD_RACE && t->wait_kind == WAIT_NONE) break;
            t->wait_kind = WAIT_NONE;
            t->wait_result = NXRT_R_TIMEOUT;
            break;
        }
    }
    waitlist_remove(t);
    return t->wait_result;
}

static KThread *need_thread(const char *what) {
    if (!nxrt_cur) FATAL("%s outside a guest thread\n", what);
    return nxrt_cur;
}

uint32_t nxrt_svc_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    KThread *t = need_thread("ArbitrateLock");
    klock();
    uint32_t v = __atomic_load_n(nxrt_u32p(addr), __ATOMIC_SEQ_CST);
    if (v != (owner | WAITERS_BIT)) {   // the owner changed since the caller looked: it tries again in user space
        kunlock();
        return NXRT_R_OK;
    }
    t->wait_kind = WAIT_MUTEX;
    t->wait_addr = addr;
    t->wait_tag = tag;
    uint32_t r = nxrt_block_current(-1);
    kunlock();
    return r == NXRT_R_CANCELLED ? NXRT_R_OK : r;
}

uint32_t nxrt_svc_arbitrate_unlock(uint64_t addr) {
    klock();
    mutex_release(addr);
    kunlock();
    return NXRT_R_OK;
}

uint32_t nxrt_svc_wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout) {
    KThread *t = need_thread("WaitProcessWideKeyAtomic");
    klock();
    // The key says "a thread waits" BEFORE the mutex is given up. The SDK signals only when it reads a non-zero key,
    // and it reads it in user space while it holds the mutex (no kernel lock). Key after release left a window: the
    // next owner took the free mutex, read key 0, skipped SignalProcessWideKey, and this thread then slept for ever
    // (rpg: the Unity graphics thread, 2 of 3 boots). Order as in Ryujinx KAddressArbiter (MIT): key, then mutex.
    if (!KEY_LATE) __atomic_store_n(nxrt_u32p(key), 1, __ATOMIC_SEQ_CST);
    mutex_release(mutex);
    t->wait_kind = WAIT_CONDVAR;
    t->wait_addr = key;
    t->wait_mutex = mutex;
    t->wait_tag = tag;
    if (KEY_LATE) __atomic_store_n(nxrt_u32p(key), 1, __ATOMIC_SEQ_CST);
    uint32_t r;
    if (timeout == 0) {   // no wait at all: Timeout, without the mutex
        t->wait_kind = WAIT_NONE;
        r = NXRT_R_TIMEOUT;
    } else {
        r = nxrt_block_current(timeout);
    }
    // Not woken by a signal and nobody else waits on the key: it reads 0 again, so the next signaller skips the
    // syscall (before 12-01 it stayed 1 until the next signal).
    if (r != NXRT_R_OK && !has_waiter(WAIT_CONDVAR, key)) __atomic_store_n(nxrt_u32p(key), 0, __ATOMIC_SEQ_CST);
    // Timed out or cancelled: the thread returns WITHOUT the mutex, as on the console; the SDK takes it again
    // itself after a timeout. Taking it here as well made the thread wait for a mutex it held.
    if (OLD_RETAKE && r != NXRT_R_OK && !mutex_acquire_or_mark(mutex, tag)) {
        t->wait_kind = WAIT_MUTEX;
        t->wait_addr = mutex;
        nxrt_block_current(-1);
    }
    kunlock();
    return r;
}

void nxrt_svc_signal_process_wide_key(uint64_t key, int32_t count) {
    klock();
    int woken = 0;
    for (;;) {
        if (count > 0 && woken >= count) break;
        KThread *best = NULL;
        for (KThread *t = nxrt_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key && (!best || nxrt_wait_before(t, best))) best = t;
        if (!best) break;
        woken++;
        // the woken thread must own its mutex again: at once if it is free, else as that mutex's waiter
        uint64_t m = best->wait_mutex;
        best->wait_result = NXRT_R_OK;
        if (mutex_acquire_or_mark(m, best->wait_tag)) {
            best->wait_kind = WAIT_NONE;
            nxrt_wake(best);
        } else {
            best->wait_kind = WAIT_MUTEX;
            best->wait_addr = m;
            best->wait_seq = ++nxrt_wait_seq;   // it queues for the mutex from now, behind its earlier waiters
        }
    }
    if (!has_waiter(WAIT_CONDVAR, key)) __atomic_store_n(nxrt_u32p(key), 0, __ATOMIC_SEQ_CST);
    kunlock();
}
