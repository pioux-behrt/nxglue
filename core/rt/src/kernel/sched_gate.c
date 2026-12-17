// Core gates. On the console a core runs one thread at a time: the highest-priority ready one, the others only
// while it waits. Games rely on that (a helper thread of the main thread's core with a lower priority never runs
// during the main thread's update). So a thread pinned to one core (affinity mask, or the process's core 0 by
// default) holds that core's gate while it runs guest code. It hands the gate on when it waits in the kernel
// (nxrt_kwait, sleep, IPC) or in host code (nxrt_block_begin: vsync, GPU) and takes it back on returning to guest
// code (SVC exit, host-function return). A higher-priority thread waiting for the gate gets it at the holder's next
// function entry (the preempt word's bit 1) or SVC. Equal priorities take turns at waits and yields only.
// Safety valve: a thread that waited gate_give_up_ms runs without the gate this time (logged and counted: a
// holder stuck in a host wait that does not hand the core on, or a spin loop with no preemption point).
// The valve is for a holder that is NOT in guest code. A holder that is (a long load on a thread of the same core
// and an equal or higher priority) keeps the core, as on the console, where the waiter would not run either: the
// waiter asks (probe: the preempt word's bit 1), the holder answers at its next preemption point (ack), and the
// waiter then waits another gate_give_up_ms, at most GATE_ALIVE_WINDOWS of them in all.
// SPDX-License-Identifier: MIT
#include "internal.h"

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t cv;
    KThread *owner, *waiters;
    uint64_t ticket;
    bool preempt;  // a waiter with a higher priority than the owner
    bool probe;    // a waiter that waited long asks: is the holder in guest code? (answered in nxrt_preempt_point)
    uint64_t ack_ns;  // (gate lock) when a holder last answered a probe
} Gate;
#define GATE_ALIVE_WINDOWS 40   // a holder that keeps answering: the waiter gives up after 40 x gate_give_up_ms (10 s)
static Gate g_gates[MAX_GATES];
static bool gates_ready;
int nxrt_gates_on;
static __thread int gate_lock_depth;

void nxrt_gate_init(void) {
    if (gates_ready) return;
    gates_ready = true;
    for (int i = 0; i < MAX_GATES; i++) { pthread_mutex_init(&g_gates[i].m, NULL); nxrt_cond_init(&g_gates[i].cv); }
}

static void glock(Gate *g) { KASSERT(gate_lock_depth == 0); pthread_mutex_lock(&g->m); gate_lock_depth++; }
static void gunlock(Gate *g) { gate_lock_depth--; pthread_mutex_unlock(&g->m); }

// The core a new thread is pinned to: CreateThread's core, -2 = the process's ideal core (0); -1 = any.
int nxrt_gate_for_core(int core) { return core == -1 ? -1 : core < 0 ? 0 : core < (int)nxrt_k.prof.gate_cores ? core : -1; }

// (gate lock) the waiter that gets the gate next: highest priority (lowest number), then the earliest
static KThread *gate_best(Gate *g) {
    KThread *best = NULL;
    for (KThread *w = g->waiters; w; w = w->gnext)
        if (!best || w->prio < best->prio || (w->prio == best->prio && w->gate_ticket < best->gate_ticket)) best = w;
    return best;
}

static void gate_update_preempt(Gate *g) {  // (gate lock)
    KThread *b = gate_best(g);
    __atomic_store_n(&g->preempt, g->owner && b && b->prio < g->owner->prio, __ATOMIC_RELAXED);
    bool any = __atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED) != 0;   // (a stop keeps the bit: reboot.c)
    any |= __atomic_load_n(&nxrt_suspend_pending, __ATOMIC_RELAXED) != 0;   // (a paused thread stops at its next safe point)
    for (uint32_t i = 0; i < nxrt_k.prof.gate_cores; i++)
        any |= __atomic_load_n(&g_gates[i].preempt, __ATOMIC_RELAXED) || __atomic_load_n(&g_gates[i].probe, __ATOMIC_RELAXED);
    nxrt_preempt_bit(any);
}

void nxrt_gate_update_all(void) {   // (no gate lock held)
    bool any = __atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED) != 0 || __atomic_load_n(&nxrt_suspend_pending, __ATOMIC_RELAXED) != 0;
    for (uint32_t i = 0; i < nxrt_k.prof.gate_cores && i < MAX_GATES; i++) any |= __atomic_load_n(&g_gates[i].preempt, __ATOMIC_RELAXED) || __atomic_load_n(&g_gates[i].probe, __ATOMIC_RELAXED);
    nxrt_preempt_bit(any);
}

void nxrt_gate_leave(KThread *t) {
    if (!t || !t->gate_held) return;
    Gate *g = &g_gates[t->gate];
    glock(g);
    t->gate_held = false;
    if (g->owner == t) g->owner = NULL;
    __atomic_store_n(&g->probe, false, __ATOMIC_RELAXED);   // (the next holder is asked again)
    gate_update_preempt(g);
    pthread_cond_broadcast(&g->cv);
    gunlock(g);
}

void nxrt_gate_enter(KThread *t) {
    if (!t || t->gate_held || !nxrt_gates_on) return;
    KASSERT(nxrt_klock_depth == 0);   // (it waits: never under the kernel lock)
    if (t->gate_want != t->gate) t->gate = t->gate_want;  // (SetThreadCoreMask since: the new core from now on)
    if (t->gate < 0) return;
    Gate *g = &g_gates[t->gate];
    const uint64_t give_up_ns = (uint64_t)nxrt_k.prof.gate_give_up_ms * 1000000ull;
    glock(g);
    t->gate_ticket = ++g->ticket;
    t->gnext = g->waiters;
    g->waiters = t;
    t->gate_queued = true;
    uint64_t t0 = nxrt_now(), ref = t0;   // ref: the start of the current give-up window
    uint64_t asked = 0;                   // when this window's probe went up (0: not yet)
    bool give_up = false, timed_out = false, kept_waiting = false;
    uint64_t owner_id = 0, alive_id = 0;
    int owner_prio = -1, alive_prio = -1;
    while (g->owner || gate_best(g) != t) {
        gate_update_preempt(g);
        struct timespec ts;
        nxrt_deadline(&ts, 2000000);
        pthread_cond_timedwait(&g->cv, &g->m, &ts);
        if (__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED)) { give_up = true; break; }
        uint64_t now = nxrt_now();
        // half a window gone and no answer in it yet: ask the holder (the loop's gate_update_preempt sets the bit)
        if (g->owner && now - ref > give_up_ns / 2 && g->ack_ns < ref) {
            __atomic_store_n(&g->probe, true, __ATOMIC_RELAXED);
            if (!asked) asked = now;
        }
        if (now - ref > give_up_ns) {
            if (g->owner && g->ack_ns >= ref && now - t0 < give_up_ns * GATE_ALIVE_WINDOWS) {   // in guest code: its core
                if (!kept_waiting) { kept_waiting = true; alive_id = g->owner->id; alive_prio = g->owner->prio; }
                ref = now;
                asked = 0;
                continue;
            }
            // the holder left during the wait (the loop condition decides), or it was asked only in this pass (one wait
            // overran half a window: a coarse host timer, or a loaded host) and gets one wait to answer: no give-up yet
            if (!g->owner || asked == now) continue;
            if (g->owner) { owner_id = g->owner->id; owner_prio = g->owner->prio; }
            give_up = timed_out = true;
            break;
        }
    }
    if (!g->waiters || (g->waiters == t && !t->gnext)) __atomic_store_n(&g->probe, false, __ATOMIC_RELAXED);   // (the last waiter)
    for (KThread **p = &g->waiters; *p; p = &(*p)->gnext)
        if (*p == t) { *p = t->gnext; break; }
    t->gate_queued = false;
    if (!give_up) { g->owner = t; t->gate_held = true; }
    gate_update_preempt(g);
    gunlock(g);
    nxrt_blocked += nxrt_now() - t0;
    if (kept_waiting) {   // (reported with no lock held)
        static _Atomic int nalive;
        if (nalive++ < 20)
            LOG("[kernel] core gate %d: thread %llu (prio %d) waited %llu ms for thread %llu (prio %d), which was in guest code: no give-up\n",
                t->gate, U(t->id), t->prio, U((nxrt_now() - t0) / 1000000), U(alive_id), alive_prio);
    }
    if (timed_out) {   // (reported with no lock held)
        COUNT(n_give_ups);
        static _Atomic int nlog;
        if (nlog++ < 20) {
            LOG("[kernel] core gate %d: thread %llu (prio %d) waited %u ms, held by thread %llu (prio %d): runs beside it\n",
                t->gate, U(t->id), t->prio, nxrt_k.prof.gate_give_up_ms, U(owner_id), owner_prio);
            if (owner_id && t->prio < owner_prio && nxrt_k.cpu.ctx_print_chain) {   // (a host wait keeping the core?)
                klock();
                for (KThread *o = nxrt_threads; o; o = o->anext)
                    if (o->id == owner_id && !o->finished) { nxrt_k.cpu.ctx_print_chain(__atomic_load_n(&o->run_ctx, __ATOMIC_ACQUIRE));
 break; }
                kunlock();
            }
        }
    }
}

// Back to guest code: hold the gate again (a new core from SetThreadCoreMask: hand the old one on first)
void nxrt_gate_sync(KThread *t) {
    if (!t) return;
    if (t->gate_held && t->gate_want != t->gate) nxrt_gate_leave(t);
    nxrt_gate_enter(t);
}

void nxrt_block_begin(void) { nxrt_gate_leave(nxrt_cur); nxrt_safe_enter(nxrt_cur); }
void nxrt_block_end(void) { nxrt_safe_leave(nxrt_cur); nxrt_gate_sync(nxrt_cur); }
void nxrt_gate_reenter(void) { nxrt_gate_sync(nxrt_cur); }

// A function entry, loop back edge or SVC while the preempt word's bit 1 is set. Some gate has a higher-priority
// waiter: if that is this thread's gate, step aside. Or a stop is on (reboot.c sets the bit too): the thread ends
// here, so a call-free spin-wait (no SVC, no host call) is stopped as well.
void nxrt_preempt_point(void) {
    nxrt_unwind_point();
    KThread *t = nxrt_cur;
    if (t && __builtin_expect(__atomic_load_n(&t->suspend_req, __ATOMIC_RELAXED), 0)) nxrt_suspend_point(t);   // (suspend.c)
    if (!t || !t->gate_held) return;
    Gate *g = &g_gates[t->gate];
    if (__atomic_load_n(&g->probe, __ATOMIC_RELAXED)) {   // a waiter asks: the holder is in guest code
        glock(g);
        __atomic_store_n(&g->probe, false, __ATOMIC_RELAXED);
        g->ack_ns = nxrt_now();
        gate_update_preempt(g);
        gunlock(g);
    }
    if (!__atomic_load_n(&g->preempt, __ATOMIC_RELAXED)) return;
    nxrt_gate_leave(t);
    nxrt_gate_enter(t);  // (the higher-priority waiter goes first)
}
