// The address arbiter (WaitForAddress / SignalToAddress). SPDX-License-Identifier: MIT
#include "internal.h"

enum { ARB_WAIT_LESS = 0, ARB_DEC_WAIT_LESS = 1, ARB_WAIT_EQ = 2 };
enum { ARB_SIGNAL = 0, ARB_SIGNAL_INC_EQ = 1, ARB_SIGNAL_MOD_EQ = 2 };

// Set the guest word from *cur to nv; false (and *cur = the word now) if it no longer holds *cur. A compare-and-swap:
// guest atomics do not take the kernel lock, so a plain store after the load undid a guest write that landed between
// the two (CONTRACTS 5, `t_arbiter_cas_race`). Test variant ARB_STORE: the plain store of before 12-01.
static bool arb_update(uint64_t addr, int32_t *cur, int32_t nv) {
#ifdef NXRT_TEST_VARIANT_ARB_STORE
    (void)cur;
    __atomic_store_n(nxrt_u32p(addr), (uint32_t)nv, __ATOMIC_SEQ_CST);
    return true;
#else
    uint32_t e = (uint32_t)*cur;
    bool ok = __atomic_compare_exchange_n(nxrt_u32p(addr), &e, (uint32_t)nv, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    *cur = (int32_t)e;
    return ok;
#endif
}

uint32_t nxrt_svc_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout) {
    if (!nxrt_cur) FATAL("WaitForAddress outside a guest thread\n");
    klock();
    int32_t cur = (int32_t)__atomic_load_n(nxrt_u32p(addr), __ATOMIC_SEQ_CST);
    bool wait;
    if (type == ARB_WAIT_LESS) wait = cur < value;
    else if (type == ARB_DEC_WAIT_LESS) {
        while ((wait = cur < value) && !arb_update(addr, &cur, (int32_t)((uint32_t)cur - 1u))) {}   // (a failed update reloaded cur)
    } else if (type == ARB_WAIT_EQ) wait = cur == value;
    else { kunlock(); return NXRT_R_INVALID_ENUM; }
    if (!wait) { kunlock(); nxrt_zpoll_reset(nxrt_cur); return NXRT_R_INVALID_STATE; }
    if (timeout == 0) { kunlock(); return nxrt_zpoll_timeout(nxrt_cur); }
    nxrt_zpoll_reset(nxrt_cur);
    nxrt_cur->wait_kind = WAIT_ARBITER;
    nxrt_cur->wait_addr = addr;
    uint32_t r = nxrt_block_current(timeout);
    kunlock();
    return r;
}

// Wake `count` waiters of addr (count <= 0: all) in wake order: priority, then the longest waiting (nxrt_wait_before).
static void arb_wake_one(KThread *t) {
    t->wait_kind = WAIT_NONE;
    t->wait_result = NXRT_R_OK;
    nxrt_wake(t);
}
static int arbiter_wake(uint64_t addr, int32_t count) {
    int woken = 0;
    if (count <= 0) {
        for (KThread *t = nxrt_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) { arb_wake_one(t); woken++; }
        return woken;
    }
    for (; woken < count; woken++) {
        KThread *best = NULL;
        for (KThread *t = nxrt_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr && (!best || nxrt_wait_before(t, best))) best = t;
        if (!best) break;
        arb_wake_one(best);
    }
    return woken;
}

uint32_t nxrt_svc_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    klock();
    uint32_t r = NXRT_R_OK;
    int32_t cur = (int32_t)__atomic_load_n(nxrt_u32p(addr), __ATOMIC_SEQ_CST);
    if (type == ARB_SIGNAL) {
        arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_INC_EQ) {
        if (cur != value || !arb_update(addr, &cur, (int32_t)((uint32_t)cur + 1u))) r = NXRT_R_INVALID_STATE;
        else arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_MOD_EQ) {
        int waiting = 0;
        for (KThread *t = nxrt_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) waiting++;
        int32_t nv;
        if (count <= 0) nv = waiting > 0 ? value - 2 : value + 1;
        else nv = waiting == 0 ? value + 1 : (waiting <= count ? value - 1 : value);
        if (cur != value || !arb_update(addr, &cur, nv)) r = NXRT_R_INVALID_STATE;
        else arbiter_wake(addr, count);
    } else {
        r = NXRT_R_INVALID_ENUM;
    }
    kunlock();
    return r;
}
