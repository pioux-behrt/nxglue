// Thread suspension for stop-the-world collectors: SetThreadActivity (0x32) and GetThreadContext3 (0x33).
// SPDX-License-Identifier: MIT
//
// A collector that scans thread stacks conservatively (the Boehm GC of Unity IL2CPP titles) pauses every other guest
// thread, reads each one's registers, scans its whole stack, then resumes them. Recompiled code cannot be stopped from
// outside, and with REGS=lazy a guest register lives in a C local: a host register or a host stack slot of some lifted
// frame. The Cpu struct holds only what the last call or SVC stored, and a callee's prologue no longer saves its
// caller's x19-x28 into the guest stack (they are dead code), so neither the context nor the guest stack shows them.
//
// So a paused thread stops at a safe point instead: a function entry or loop back edge (the preempt word's bit 1 stays
// on while any thread is paused), an SVC, or a kernel or host wait it is blocked in (it is stopped already). There it
// records its host stack pointer and its callee-saved host registers. GetThreadContext3 reports the Cpu struct and
// copies every word of the thread's host stack above that point (and those registers) that points into the guest
// window into the low end of the thread's guest stack mapping, which the collector scans as a whole (nn::os gives it
// the thread's mapped stack and size). It cannot tell guest pointers from integers either: it is conservative, as the
// collector is. Resuming the thread clears those words. The pausing thread's own lifted frames are harvested the same
// way at the first pause of a round (the collector runs on it), and cleared when the round's last thread resumes.
//
// Nothing here runs unless a game calls SetThreadActivity: no cost on any path of other games.
#include "internal.h"

int nxrt_suspend_pending;
static pthread_cond_t suspend_cv = PTHREAD_COND_INITIALIZER;   // a paused thread became safe (kernel lock)
static KThread *round_owner;                                    // the thread that paused the first one of this round
static uint64_t n_harvested, n_dropped, n_slow;                 // (counters for the log)

// ---- the host side of a stopped thread: stack pointer and callee-saved registers, from the frame that stays live
// while the thread is stopped (everything above it is frozen until it goes on)
#if defined(__aarch64__)
#define CAPTURE(t)                                                                                            \
    do {                                                                                                      \
        uint64_t *r_ = (t)->safe_regs;                                                                        \
        uintptr_t sp_;                                                                                        \
        __asm__ volatile("stp x19, x20, [%1, #0]\n\tstp x21, x22, [%1, #16]\n\tstp x23, x24, [%1, #32]\n\t"  \
                         "stp x25, x26, [%1, #48]\n\tstp x27, x28, [%1, #64]\n\tmov %0, sp"                    \
                         : "=&r"(sp_) : "r"(r_) : "memory");                                                  \
        (t)->safe_sp = sp_;                                                                                   \
    } while (0)
// (x29 is the frame pointer, a host address; x30 likewise)
#elif defined(__x86_64__) && defined(_WIN32)
// Win64: rbx rbp rdi rsi r12-r15 and xmm6-xmm15 are callee-saved (a lifted frame's guest pointer may sit in any of
// them); both quadwords of each xmm register go into safe_regs[8..27]
#define CAPTURE(t)                                                                                            \
    do {                                                                                                      \
        uint64_t *r_ = (t)->safe_regs;                                                                        \
        uintptr_t sp_;                                                                                        \
        __asm__ volatile("mov %%rbx, 0(%1)\n\tmov %%rbp, 8(%1)\n\tmov %%r12, 16(%1)\n\tmov %%r13, 24(%1)\n\t" \
                         "mov %%r14, 32(%1)\n\tmov %%r15, 40(%1)\n\tmov %%rsi, 48(%1)\n\tmov %%rdi, 56(%1)\n\t"  \
                         "movdqu %%xmm6, 64(%1)\n\tmovdqu %%xmm7, 80(%1)\n\tmovdqu %%xmm8, 96(%1)\n\t"           \
                         "movdqu %%xmm9, 112(%1)\n\tmovdqu %%xmm10, 128(%1)\n\tmovdqu %%xmm11, 144(%1)\n\t"      \
                         "movdqu %%xmm12, 160(%1)\n\tmovdqu %%xmm13, 176(%1)\n\tmovdqu %%xmm14, 192(%1)\n\t"     \
                         "movdqu %%xmm15, 208(%1)\n\tmov %%rsp, %0"                                             \
                         : "=&r"(sp_) : "r"(r_) : "memory");                                                  \
        (t)->safe_sp = sp_;                                                                                   \
    } while (0)
_Static_assert(NXRT_SAFE_REGS * 8 >= 224, "safe_regs holds the Win64 set");
#elif defined(__x86_64__)
#define CAPTURE(t)                                                                                            \
    do {                                                                                                      \
        uint64_t *r_ = (t)->safe_regs;                                                                        \
        uintptr_t sp_;                                                                                        \
        __asm__ volatile("mov %%rbx, 0(%1)\n\tmov %%rbp, 8(%1)\n\tmov %%r12, 16(%1)\n\tmov %%r13, 24(%1)\n\t" \
                         "mov %%r14, 32(%1)\n\tmov %%r15, 40(%1)\n\tmov %%rsi, 48(%1)\n\tmov %%rdi, 56(%1)\n\t"  \
                         "mov %%rsp, %0"                                                                      \
                         : "=&r"(sp_) : "r"(r_) : "memory");                                                  \
        (t)->safe_sp = sp_;                                                                                   \
    } while (0)
#else
#error "suspend.c: CAPTURE for this host"
#endif

// noinline: the frame CAPTURE reads is this one; the caller's frames above it stay put while the thread blocks, and
// the registers' values are those of the caller's callers (a callee that reuses one saves it first, in its own frame)
__attribute__((noinline)) void nxrt_safe_enter(KThread *t) {
    if (!t) return;
    CAPTURE(t);
    __atomic_store_n(&t->safe, 1, __ATOMIC_SEQ_CST);
}

// (kernel lock) stay here while paused; the frame of this call is the one recorded
__attribute__((noinline)) static void park_locked(KThread *t) {
    CAPTURE(t);
    __atomic_store_n(&t->safe, 1, __ATOMIC_SEQ_CST);
    pthread_cond_broadcast(&suspend_cv);
    while (__atomic_load_n(&t->suspend_req, __ATOMIC_SEQ_CST) && !__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED)) {
        nxrt_klock_depth--;
        pthread_cond_wait(&t->cond, &nxrt_klock);
        nxrt_klock_depth++;
    }
    __atomic_store_n(&t->safe, 0, __ATOMIC_SEQ_CST);
}

// Leaving a block: `safe` goes to 0 before suspend_req is read, and the pauser sets suspend_req before it reads
// `safe` (both sequentially consistent), so either the pauser waits for this thread or this thread parks.
void nxrt_safe_leave_locked(KThread *t) {
    if (!t) return;
    __atomic_store_n(&t->safe, 0, __ATOMIC_SEQ_CST);
    if (__builtin_expect(__atomic_load_n(&t->suspend_req, __ATOMIC_SEQ_CST), 0)) park_locked(t);
}
void nxrt_safe_leave(KThread *t) {
    if (!t) return;
    __atomic_store_n(&t->safe, 0, __ATOMIC_SEQ_CST);
    if (__builtin_expect(__atomic_load_n(&t->suspend_req, __ATOMIC_SEQ_CST), 0)) nxrt_suspend_point(t);
}

// A safe point in guest code (preempt point, SVC entry) while paused: hand the core on and wait for the resume.
void nxrt_suspend_point(KThread *t) {
    KASSERT(nxrt_klock_depth == 0);
    nxrt_gate_leave(t);
    klock();
    park_locked(t);
    kunlock();
    nxrt_gate_sync(t);
}

// ---- the harvest
#define HARVEST_MARGIN 0x10000ull   // (bytes kept free below the struct's sp: REGS=lazy stores sp at calls, so the
                                    // current function's own frame may reach below it)

static bool in_guest(uint64_t v) { return v >= LAY.guest_lo && v < LAY.guest_hi; }

// (kernel lock) copy the guest-looking words of t's host stack (from safe_sp up to its thread_main frame) and of its
// saved host registers into the low end of its guest stack mapping. gsp: its guest sp now.
static void harvest(KThread *t, uint64_t gsp) {
    if (t->harvest_n) return;   // (already done in this pause)
    if (!t->host_top || !t->safe_sp || t->safe_sp >= t->host_top) return;
    if (t->fiber) {   // (a fiber's host stack is its own: not walked yet)
        static int nlog;
        if (nlog++ < 5) LOG("[kernel] GetThreadContext3: thread %llu runs a fiber: its lifted frames are not harvested\n", U(t->id));
        return;
    }
    uint64_t base, size;
    if (!nxrt_region_of(t->stack_top - 16, 0xB, &base, &size)) {
        static int nlog;
        if (nlog++ < 5) LOG("[kernel] GetThreadContext3: thread %llu: no stack mapping holds its stack top %llx\n", U(t->id), U(t->stack_top));
        return;
    }
    uint64_t room_end = gsp - base > HARVEST_MARGIN && gsp - base <= size ? gsp - HARVEST_MARGIN : base;
    uint64_t cap = (room_end - base) / 8, n = 0, dropped = 0;
    uint64_t *dst = (uint64_t *)nxrt_g2h(base);
    for (int i = 0; i < NXRT_SAFE_REGS; i++) {
        uint64_t v = t->safe_regs[i];
        if (in_guest(v)) { if (n < cap) dst[n++] = v; else dropped++; }
    }
    for (uintptr_t p = t->safe_sp & ~(uintptr_t)7; p < t->host_top; p += 8) {
        uint64_t v = *(const volatile uint64_t *)p;
        if (in_guest(v)) { if (n < cap) dst[n++] = v; else dropped++; }
    }
    t->harvest_at = base, t->harvest_n = n;
    __atomic_add_fetch(&n_harvested, n, __ATOMIC_RELAXED);
    if (dropped) {
        __atomic_add_fetch(&n_dropped, dropped, __ATOMIC_RELAXED);
        static int nlog;
        if (nlog++ < 20) LOG("[kernel] GetThreadContext3: thread %llu: %llu guest words did not fit below its sp (kept %llu): a collector may miss them\n",
                             U(t->id), U(dropped), U(n));
    }
}

static void harvest_clear(KThread *t) {   // (kernel lock)
    if (t->harvest_n) memset(nxrt_g2h(t->harvest_at), 0, t->harvest_n * 8);
    t->harvest_n = 0;
}

static void ctx_regs(KThread *t, NxrtCtxRegs *r) {
    memset(r, 0, sizeof *r);
    void *ctx = __atomic_load_n(&t->run_ctx, __ATOMIC_ACQUIRE);
    if (nxrt_k.cpu.ctx_regs) { nxrt_k.cpu.ctx_regs(ctx, r); return; }
    NxrtCtxInfo i;
    memset(&i, 0, sizeof i);
    if (nxrt_k.cpu.ctx_describe) nxrt_k.cpu.ctx_describe(ctx, &i);
    r->pc = i.pc, r->sp = i.sp, r->x[29] = i.fp, r->x[30] = i.lr;
}

// The pausing thread's own lifted frames: from here up (it is in this SVC: its callers' frames stay until it returns)
__attribute__((noinline)) static void harvest_self(KThread *self) {
    if (!self || self->harvest_n) return;
    CAPTURE(self);
    NxrtCtxRegs r;
    ctx_regs(self, &r);
    harvest(self, r.sp);
    self->safe_sp = 0;
}

uint32_t nxrt_svc_set_thread_activity(uint32_t handle, uint32_t activity) {
    if (activity > 1) return NXRT_R_INVALID_ENUM;
    KThread *self = nxrt_cur;
    klock();
    KThread *t = (KThread *)nxrt_handle_get_type_locked(handle, KOBJ_THREAD);
    if (!t) { kunlock(); return NXRT_R_INVALID_HANDLE; }
    if (t == self) { kunlock(); return NXRT_R_INVALID_STATE; }   // (Horizon: a thread does not pause itself)
    if (activity == 1) {
        if (__atomic_load_n(&t->suspend_req, __ATOMIC_RELAXED)) { kunlock(); return NXRT_R_INVALID_STATE; }
        if (!nxrt_suspend_pending++) { round_owner = self; harvest_self(self); }
        __atomic_store_n(&t->suspend_req, 1, __ATOMIC_SEQ_CST);
        kunlock();
        nxrt_gate_update_all();   // (bit 1 on: the thread's next function entry or back edge is a safe point)
        nxrt_gate_leave(self);    // (it may need this core to get there; the SVC exit takes it back)
        klock();
        // Wait until it is stopped where it can be read. A thread that never started or has ended has no frames.
        uint64_t t0 = nxrt_now();
        int logged = 0;
        while (t->started && !t->finished && !__atomic_load_n(&t->safe, __ATOMIC_SEQ_CST) &&
               !__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED)) {
            struct timespec ts;
            nxrt_deadline(&ts, 1000000);
            nxrt_klock_depth--;
            pthread_cond_timedwait(&suspend_cv, &nxrt_klock, &ts);
            nxrt_klock_depth++;
            if (!logged && nxrt_now() - t0 > 500000000ull) {
                logged = 1;
                __atomic_add_fetch(&n_slow, 1, __ATOMIC_RELAXED);
                LOG("[kernel] SetThreadActivity: thread %llu reached no safe point in 500 ms (a call-free loop? profile preempt = loop_edge); still waiting\n",
                    U(t->id));
            }
        }
    } else {
        if (!__atomic_load_n(&t->suspend_req, __ATOMIC_RELAXED)) { kunlock(); return NXRT_R_INVALID_STATE; }
        harvest_clear(t);
        __atomic_store_n(&t->suspend_req, 0, __ATOMIC_SEQ_CST);
        pthread_cond_broadcast(&t->cond);
        if (!--nxrt_suspend_pending) {
            if (round_owner && nxrt_thread_listed_locked(round_owner)) harvest_clear(round_owner);
            round_owner = NULL;
            kunlock();
            nxrt_gate_update_all();
            return NXRT_R_OK;
        }
    }
    kunlock();
    return NXRT_R_OK;
}

// Horizon's ThreadContext (0x320 bytes): x0-x28, fp, lr, sp, pc, pstate, pad, v0-v31, fpcr, fpsr, tpidr
uint32_t nxrt_svc_get_thread_context3(uint64_t out, uint32_t handle) {
    klock();
    KThread *t = (KThread *)nxrt_handle_get_type_locked(handle, KOBJ_THREAD);
    if (!t) { kunlock(); return NXRT_R_INVALID_HANDLE; }
    if (t == nxrt_cur || !__atomic_load_n(&t->suspend_req, __ATOMIC_RELAXED) ||
        (t->started && !t->finished && !__atomic_load_n(&t->safe, __ATOMIC_SEQ_CST))) {
        kunlock();
        return NXRT_R_INVALID_STATE;
    }
    NxrtCtxRegs r;
    ctx_regs(t, &r);
    if (t->started && !t->finished) harvest(t, r.sp);
    uint8_t *o = (uint8_t *)nxrt_g2h(out);
    memset(o, 0, 0x320);
    memcpy(o, r.x, 31 * 8);           // x0-x28, fp (x29), lr (x30)
    memcpy(o + 0xF8, &r.sp, 8);
    memcpy(o + 0x100, &r.pc, 8);
    memcpy(o + 0x108, &r.pstate, 4);
    memcpy(o + 0x110, r.v, 0x200);
    memcpy(o + 0x310, &r.fpcr, 4);
    memcpy(o + 0x314, &r.fpsr, 4);
    memcpy(o + 0x318, &r.tpidr, 8);
    kunlock();
    return NXRT_R_OK;
}

// (tests, log) words harvested, words that did not fit, pauses that waited over 500 ms
void nxrt_suspend_counters(uint64_t out[3]) {
    out[0] = __atomic_load_n(&n_harvested, __ATOMIC_RELAXED);
    out[1] = __atomic_load_n(&n_dropped, __ATOMIC_RELAXED);
    out[2] = __atomic_load_n(&n_slow, __ATOMIC_RELAXED);
}
