// The in-place reboot: stop every guest thread, then a fresh kernel. SPDX-License-Identifier: MIT
#include <unistd.h>

#include "internal.h"

// Step 1: stop every guest thread (thread.c, nxrt_unwind_now) and join it. `idle` keeps the window responsive.
// A quit that starts meanwhile is legal: the wait ends at once and the threads are left as they are (false).
bool nxrt_stop_threads(void (*idle)(void)) {
    const NxrtHost *h = &nxrt_k.host;
    __atomic_store_n(&nxrt_unwind_flag, 1, __ATOMIC_SEQ_CST);
    // Generated code tests the preempt word's bit 1 at function entries and loop back edges: set it, so a thread
    // that makes no SVC and no host call (a spin-wait on a word a stopped thread no longer writes) reaches
    // nxrt_preempt_point and ends there. The gates keep the bit while the flag is set (sched_gate.c).
    nxrt_preempt_bit(1);
    uint64_t t0 = nxrt_now(), logged = t0;
    for (;;) {
        int live = 0;
        klock();
        for (KThread *t = nxrt_threads; t; t = t->anext)
            if (t->started && !t->finished) { live++; nxrt_wake(t); }
        pthread_cond_broadcast(&nxrt_nothread_cond);
        kunlock();
        if (!live) break;
        if (h->quitting && h->quitting(h->ctx)) {
            LOG("[reboot] quit during the stop: %d guest threads left running\n", live);
            return false;
        }
        uint64_t now = nxrt_now();
        if (now - logged > 3000000000ull) {  // (a thread that never reaches a safe point: who and where)
            logged = now;
            LOG("[reboot] still waiting for %d guest threads after %llums:\n", live, U((now - t0) / 1000000));
            klock();
            for (KThread *t = nxrt_threads; t; t = t->anext)
                if (t->started && !t->finished) {
                    NxrtCtxInfo ci = {0, 0, 0, 0};
                    if (nxrt_k.cpu.ctx_describe) nxrt_k.cpu.ctx_describe(__atomic_load_n(&t->run_ctx, __ATOMIC_ACQUIRE), &ci);
                    LOG("[reboot]   thread %llu (entry %llx) pc %llx lr %llx wait %d sync %d\n", U(t->id), U(t->entry), U(ci.pc),
                        U(ci.lr), t->wait_kind, t->in_sync_wait);
                }
            kunlock();
        }
        if (idle) idle();
        nxplat_sleep_ns(2000000);
    }
    int n = 0;
    for (;;) {   // (all finished: each published its host thread before that)
        KThread *j = NULL;
        pthread_t host;
        klock();
        for (KThread *t = nxrt_threads; t && !j; t = t->anext)
            if (t->started && !t->joined) { t->joined = true; j = t; host = t->host; }
        kunlock();
        if (!j) break;
        pthread_join(host, NULL);
        n++;
    }
    LOG("[reboot] %d guest threads stopped in %llums\n", n, U((nxrt_now() - t0) / 1000000));
    return true;
}

// Step 2 (threads stopped): a fresh kernel. Every handle is closed and every object freed, except those host code
// holds a pointer to (nxrt_event_create, nxrt_shmem_create): they turn dead and go at their release call.
void nxrt_reset(void) {
    klock();
    nxrt_ipc_reset_locked();
    nxrt_handle_reset_locked();
    nxrt_ipc_reset_done_locked();
    nxrt_fiber_reset_locked();
    nxrt_thread_reset_locked();

    nxrt_mem_reset_locked();
    nxrt_k.n_boots++;
    __atomic_store_n(&nxrt_unwind_flag, 0, __ATOMIC_SEQ_CST);
    nxrt_preempt_bit(0);   // (no thread is left: no gate has a waiter)
    kunlock();
    nxrt_loader_reset();
}
