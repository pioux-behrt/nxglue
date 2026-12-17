// Guest threads: one host thread each. SPDX-License-Identifier: MIT
#include "internal.h"
#include "nxplat_vm.h"

KThread *nxrt_threads;
KThread *nxrt_waitlist;
volatile int nxrt_unwind_flag;
static uint64_t next_thread_id = 0x50;

// ---- in-place reboot. Recompiled guest code cannot be stopped from outside, so a reboot sets nxrt_unwind_flag,
// wakes every waiting thread, and each guest thread jumps back to thread_main at its next safe point: nxrt_svc
// (entry and exit), a host-function call (the port's dispatcher calls nxrt_unwind_point), a preemption point
// (nxrt_preempt_point: the stop sets the preempt word's bit 1), or a kernel wait, which returns early while the
// flag is set. The frames dropped are guest code (its state is in guest memory, wiped
// next) and host functions; none of those may hold a host lock across a call into the guest.
// On a fiber (CONTRACTS 10) the thread first goes back to its own host stack (fiber.c), then jumps.
void nxrt_unwind_now(void) {
    if (__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED) && nxrt_cur) {
        if (nxrt_cur->fiber) nxrt_fiber_unwind_thread();
        NXRT_LONGJMP(nxrt_cur->unwind);   // (never unwinds the frames it drops: internal.h)
    }
}

void nxrt_thread_exit(void) {
    if (!nxrt_cur) FATAL("ExitThread outside a guest thread\n");
    if (nxrt_cur->fiber) nxrt_fiber_unwind_thread();
    NXRT_LONGJMP(nxrt_cur->unwind);
}

NxrtThread *nxrt_thread_current(void) { return nxrt_cur; }
void *nxrt_current_ctx(void) { return nxrt_cur ? nxrt_cur->run_ctx : NULL; }   // (a fiber's while one runs)
uint32_t nxrt_thread_handle(const NxrtThread *t) { return t ? t->handle : 0; }
uint64_t nxrt_thread_id(const NxrtThread *t) { return t ? t->id : 0; }
uint64_t nxrt_thread_tls(const NxrtThread *t) { return t ? t->tlr : 0; }

// The host thread's name: the guest's own when a hook reported it, else <prefix><id>p<prio>c<core> and the main
// thread's name from the profile (defaults "g", "g-main").
void nxrt_thread_default_name(KThread *t) {
    if (t->named) return;
    if (t->is_main) snprintf(t->name, sizeof t->name, "%.31s", nxrt_k.prof.main_thread_name);
    else snprintf(t->name, sizeof t->name, "%.8s%llup%dc%d", nxrt_k.prof.thread_name_prefix, U(t->id), t->prio, t->core);
}

static void name_self(const KThread *t) {
    if (nxrt_k.host.thread_name) { nxrt_k.host.thread_name(nxrt_k.host.ctx, t->name); return; }
    char n[16];   // (host names: the first 15 bytes on every OS, as Linux allows)
    snprintf(n, sizeof n, "%.15s", t->name);
    nxplat_thread_name(n);
}

bool nxrt_thread_listed_locked(const KThread *t) {
    for (KThread *q = nxrt_threads; q; q = q->anext)
        if (q == t) return true;
    return false;
}

void nxrt_thread_set_name(NxrtThread *t, const char *name) {
    if (!t || !name) return;
    klock();
    if (nxrt_thread_listed_locked(t) && !t->finished) {
        snprintf(t->name, sizeof t->name, "%s", name);
        t->named = true;
        if (t->host_valid && !nxrt_k.host.thread_name) {
            char n[16];
            snprintf(n, sizeof n, "%.15s", t->name);
            nxplat_thread_name_pthread(t->host, n);
        }
    }
    bool self = t == nxrt_cur;
    kunlock();
    if (self && nxrt_k.host.thread_name) nxrt_k.host.thread_name(nxrt_k.host.ctx, name);
}

NxrtThread *nxrt_thread_by_arg(uint64_t arg0) {
    klock();
    KThread *hit = NULL;
    for (KThread *t = nxrt_threads; t && !hit; t = t->anext)
        if (!t->finished && t->arg0 == arg0) hit = t;
    kunlock();
    return hit;
}

NxrtThread *nxrt_thread_by_tls_word(uint32_t off, uint64_t value) {
    if (off + 8 > TLS_SLOT) return NULL;
    klock();
    KThread *hit = NULL;
    for (KThread *t = nxrt_threads; t && !hit; t = t->anext) {
        uint64_t v;
        if (t->finished || !t->started || !t->tlr) continue;
        memcpy(&v, nxrt_g2h(t->tlr + off), 8);
        if (v == value) hit = t;
    }
    kunlock();
    return hit;
}

#ifdef _WIN32
// Windows: a guest thread's host stack is the executable header's reserve (an explicit pthread size would be committed
// in full: November's 9.8 GB commit charge). Say once when that reserve is below the profile's host_stack_bytes.
static void stack_check(void) {
    static int said;
    uint64_t have = nxrt_os_stack_reserve();
    if (have && have < nxrt_k.prof.host_stack_bytes && !__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
        LOG("[kernel] host thread stacks are %llu bytes (the executable's stack reserve), below the profile's host_stack_bytes %llu: "
            "deep guest recursion may overflow (link the executable with a larger --stack)\n", U(have), U(nxrt_k.prof.host_stack_bytes));
}
#endif

static void *thread_main(void *arg) {
    KThread *t = arg;
    nxrt_cur = t;
    t->host_top = (uintptr_t)__builtin_frame_address(0);   // (suspend.c: the host stack a collector's harvest reads ends here)
    klock();
    t->host = pthread_self();   // (published here, under the lock: whoever sees `finished` can join)
    t->host_valid = true;
    nxrt_thread_default_name(t);
    kunlock();
    name_self(t);
    const NxrtHost *h = &nxrt_k.host;
    if (h->thread_class) h->thread_class(h->ctx, t->prio);
    if (nxrt_k.cpu.thread_enter) nxrt_k.cpu.thread_enter();
    if (h->on_thread_start) h->on_thread_start(h->ctx, t);
#ifdef _WIN32
    stack_check();
#endif
    if (!NXRT_SETJMP(t->unwind)) {
        nxrt_gate_enter(t);
        nxrt_k.cpu.ctx_run(t->ctx, t->entry);
    }
    nxrt_fiber_thread_end(t);
    nxrt_gate_leave(t);
    if (nxrt_k.cpu.thread_leave) nxrt_k.cpu.thread_leave();
    klock();
    t->finished = true;
    nxrt_signal_locked(&t->obj);
    kunlock();
    nxrt_cur = NULL;
    return NULL;
}

KThread *nxrt_thread_new(uint64_t entry, const uint64_t *args, uint32_t nargs, uint64_t stack_top, int prio, int core) {
    const NxrtCpuOps *ops = &nxrt_k.cpu;
    KThread *t = calloc(1, sizeof *t);
    size_t csz = (ops->ctx_size + ops->ctx_align - 1) & ~(size_t)(ops->ctx_align - 1);
    void *ctx = t ? nxplat_aligned_alloc(ops->ctx_align, csz) : NULL;
    if (!ctx) { free(t); return NULL; }
    memset(ctx, 0, csz);
    klock();
    uint64_t tlr = nxrt_tls_alloc_locked();
    if (!tlr) {
        kunlock();
        LOG("[kernel] CreateThread: no TLS slot left (%llu threads live)\n", U(nxrt_mem_tls_live()));
        nxplat_aligned_free(ctx); free(t);
        return NULL;
    }
    nxrt_cond_init(&t->cond);
    t->obj.type = KOBJ_THREAD;
    t->obj.refs = 1;   // the thread list
    t->ctx = t->run_ctx = ctx;
    t->entry = entry;

    t->arg0 = nargs ? args[0] : 0;
    t->prio = prio;
    t->core = core < 0 ? 0 : core;
    t->gate = t->gate_want = nxrt_gate_for_core(core);
    t->id = next_thread_id++;
    t->tlr = tlr;
    t->stack_top = stack_top & ~15ull;
    t->anext = nxrt_threads;
    nxrt_threads = t;
    kunlock();
    NxrtThreadStart s = {.entry = entry, .sp = stack_top & ~15ull, .tls = tlr, .nargs = nargs};
    for (uint32_t i = 0; i < nargs && i < 5; i++) s.args[i] = args[i];
    ops->ctx_init(ctx, &s, t);
    COUNT(n_created);
    return t;
}

// (kernel lock) unlink and free a thread nobody can reach any more
static void thread_free_locked(KThread *t) {
    for (KThread **p = &nxrt_threads; *p; p = &(*p)->anext)
        if (*p == t) { *p = t->anext; break; }
    if (!t->joined) nxrt_tls_free_locked(t->tlr);   // (never started; a joined thread's slot went at the join)
    pthread_cond_destroy(&t->cond);
    nxplat_aligned_free(t->ctx);
    free(t);
    COUNT(n_freed);
}

// A thread is freed when its host thread is joined (or it never started) and no handle names it.
void nxrt_thread_maybe_free_locked(KThread *t) {
    if (t->obj.refs > 1 || t == nxrt_cur) return;
    if (t->started ? t->joined : true) thread_free_locked(t);
}

// Join the host threads of guest threads that have ended. Until joined each one keeps its host stack mapped with
// every page it touched resident (20-26 MB of growth per attract loop in one game).
void nxrt_threads_reap(void) {
    if (nxrt_k.knob.no_reap) return;
    for (;;) {
        KThread *done = NULL;
        pthread_t host;
        klock();
        for (KThread *t = nxrt_threads; t && !done; t = t->anext)
            if (t->started && t->finished && !t->joined && t != nxrt_cur) { t->joined = true; done = t; }
        if (done) { host = done->host; nxrt_obj_ref_locked(&done->obj); }   // (kept over the join)
        kunlock();
        if (!done) return;
        pthread_join(host, NULL);   // (finished is set just before thread_main returns: no wait to speak of)
        COUNT(n_reaped);
        klock();
        nxrt_tls_free_locked(done->tlr);
        done->tlr = 0;
        done->obj.refs--;
        nxrt_thread_maybe_free_locked(done);
        kunlock();
    }
}

uint32_t nxrt_thread_start(KThread *t) {
    nxrt_threads_reap();
    klock();
    if (t->started) { kunlock(); return NXRT_R_INVALID_STATE; }   // (a second start would run two host threads on one context)
    t->started = true;
    kunlock();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
#ifndef _WIN32
    // guest recursion runs on the host stack. (Windows: the .exe header reserves it; an explicit size is committed in
    // full. thread_main says when that reserve is below host_stack_bytes.)
    pthread_attr_setstacksize(&attr, nxrt_k.prof.host_stack_bytes);
#endif
    pthread_t th;
    int rc = pthread_create(&th, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
    if (rc) {
        klock();
        t->started = false;
        kunlock();
        LOG("[kernel] StartThread: no host thread (error %d)\n", rc);
        return NXRT_R_OUT_OF_RESOURCE;
    }
    return NXRT_R_OK;
}

NxrtThread *nxrt_main_thread_create(uint64_t entry, uint64_t stack_size, int prio) {
    uint64_t stack = LAY.stack_base + LAY.stack_size - ((stack_size + 0xFFFF) & ~0xFFFFull);
    nxrt_region_add(stack, stack_size, 0xB, 3);
    KThread *t = nxrt_thread_new(entry, NULL, 0, stack + stack_size, prio, 0);
    if (!t) FATAL("cannot create the main thread\n");
    klock();
    t->is_main = true;
    t->handle = nxrt_handle_new_locked(&t->obj);
    kunlock();
    return t;
}

NxrtErr nxrt_main_thread_run(NxrtThread *t, const uint64_t *args, uint32_t nargs) {
    if (!t || nargs > 5 || (nargs && !args)) return NXRT_E_ARG;
    NxrtThreadStart s = {.entry = t->entry, .sp = t->stack_top, .tls = t->tlr, .nargs = nargs};
    for (uint32_t i = 0; i < nargs; i++) s.args[i] = args[i];
    t->arg0 = nargs ? args[0] : 0;
    nxrt_k.cpu.ctx_init(t->ctx, &s, t);
    return nxrt_thread_start(t) == NXRT_R_OK ? NXRT_OK : NXRT_E_STATE;   // the host main thread goes on to its event loop
}

void nxrt_thread_reset_locked(void) {
    for (KThread *t = nxrt_threads, *next; t; t = next) {
        next = t->anext;
        pthread_cond_destroy(&t->cond);
        nxplat_aligned_free(t->ctx);
        free(t);
    }
    nxrt_threads = NULL;
    nxrt_waitlist = NULL;
    next_thread_id = 0x50;
}
