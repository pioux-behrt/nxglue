// Fibers (CONTRACTS 10): user-mode contexts that guest code switches between by hand on one guest thread (the SDK's
// nn::os fiber calls; the port's host functions call these). A fiber has a guest context of its own (registers, and
// the guest stack its creator gave) and a host stack of its own, because guest recursion runs on the host stack.
// A switch saves the host's callee-saved registers on the running host stack and loads the target's (a few
// instructions per architecture, below; no signal mask, no system call). Guest registers need no copy: each fiber
// has its own context, and only the state that belongs to the thread (TLS registers, owner, FP mode) is carried
// across by NxrtCpuOps.ctx_inherit. A suspended fiber may be resumed by another guest thread (as on Horizon).
// ExitThread or a reboot on a fiber first goes back to the thread's own host stack and unwinds from there.
// Design after astral-chain-pc-recomp's kernel fibers (MIT), re-implemented; two ports carried a ucontext version
// of it first. Built for aarch64 and x86-64 on ELF and Mach-O; elsewhere every call answers NXRT_E_UNSUPPORTED, as
// when the profile has no NXRT_F_FIBERS.
// Windows (plan D7): Win32 fibers instead of the hand-made switch. The OS then keeps the thread's stack bounds (TEB)
// right on every switch, which the vectored fault handler and the compiler's stack probes rely on. A guest thread
// becomes a Win32 fiber at its first switch away from its own context and stops being one when it ends; each
// NxrtFiber owns one Win32 fiber (CreateFiberEx: the host stack is reserved, committed as it grows; the OS guard
// page ends it), made again when InitializeFiber starts it over. No FIBER_FLAG_FLOAT_SWITCH: the FP mode is the
// thread's and goes on, as with the hand-made switch.
// SPDX-License-Identifier: MIT
#include "internal.h"

#if defined(__aarch64__) || defined(__x86_64__)
#define FIBERS_BUILT 1
#include "nxplat_vm.h"   // (shared/plat)
#include <unistd.h>
#if defined(_WIN32)
#define FIB_WIN 1
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00   // (GetCurrentThreadStackLimits)
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#define FIB_WIN 0
#include <sys/mman.h>
#endif
#if defined(__linux__)
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#else
#define FIBERS_BUILT 0
#define FIB_WIN 0
#endif

// Sanitizers do not see a hand-made stack switch: tell them (the test-asan and test-tsan runs).
#if defined(__SANITIZE_ADDRESS__)
#define FIB_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define FIB_ASAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__)
#define FIB_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define FIB_TSAN 1
#endif
#endif
#ifdef FIB_ASAN
void __sanitizer_start_switch_fiber(void **fake_stack_save, const void *bottom, size_t size);
void __sanitizer_finish_switch_fiber(void *fake_stack_save, const void **bottom_old, size_t *size_old);
#endif
#ifdef FIB_TSAN
void *__tsan_get_current_fiber(void);
void *__tsan_create_fiber(unsigned flags);
void __tsan_destroy_fiber(void *fiber);
void __tsan_switch_to_fiber(void *fiber, unsigned flags);
#endif

#define FIB_BUCKETS 256
#define FIB_GUARD_MIN (64u << 10)            // no-access bytes below each host stack (at least one page)
#define FIB_STACK_MIN (256u << 10)
#define FIB_BUSY ((KThread *)(uintptr_t)1)   // `on` while nxrt_fiber_init rebuilds a fiber

struct NxrtFiber {
    uint64_t key, entry, arg, stack_top;
    void *ctx;                       // the guest context (NxrtCpuOps.ctx_size bytes)
    uint8_t *map;                    // host stack mapping: [map, map + guard) no access, then the stack
    size_t map_len, guard;           // (Windows: map = the stack's low end, learnt when it first runs; map_len - guard
                                     // = the reserve asked for)
    void *sp;                        // the saved host stack pointer (suspended, or a fresh start frame)
    KThread *on;                     // the guest thread running it, FIB_BUSY, or NULL (fiber lock)
    bool started, done;              // done: its function returned, or its thread ended on it
    void *tsan;
#if FIB_WIN
    void *win;                       // its Win32 fiber
#endif
    NxrtFiber *hnext;                // bucket chain (fiber lock)
};

// The fiber lock is a leaf: nothing is called under it. (Taken under the kernel lock only by the reset.)
static pthread_mutex_t fib_lock = PTHREAD_MUTEX_INITIALIZER;
static NxrtFiber *fib_bucket[FIB_BUCKETS];
static uint64_t fib_live;

uint64_t nxrt_fibers_live(void) { return __atomic_load_n(&fib_live, __ATOMIC_RELAXED); }

// The calling guest thread, read again after a switch (a resumed fiber may be on another host thread, and the
// compiler may keep a thread-local's address across a call within one function).
__attribute__((noinline)) static KThread *cur_thread(void) {
    __asm__ volatile("" ::: "memory");
    return nxrt_cur;
}

#if FIBERS_BUILT
void nxrt_fiber_main_(NxrtFiber *f) __attribute__((used, noreturn));
#if FIB_WIN
// ---- the switch: SwitchToFiber (the OS saves the Win64 callee-saved set, xmm6-xmm15 included, and the TEB stack
// bounds). A fresh Win32 fiber starts in fib_proc, which learns its stack's low end for the overflow note.
static void WINAPI fib_proc(void *p) {
    NxrtFiber *f = p;
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    f->map = (uint8_t *)lo;
    nxrt_fiber_main_(f);
}
static void frame_fresh(NxrtFiber *f) {   // (a fiber cannot be rewound: a new one replaces it; f->win NULL if none)
    if (f->win) DeleteFiber(f->win);
    f->map = NULL;
    f->win = CreateFiberEx(0, f->map_len - f->guard, 0, fib_proc, f);
}
// The thread's own context as a Win32 fiber (at its first switch away): false if the OS gives none.
static bool base_fiber(KThread *t) {
    if (t->fiber_base_win) return true;
    if (IsThreadAFiber()) t->fiber_base_win = GetCurrentFiber();   // (a host made it a fiber already: kept as it is)
    else if ((t->fiber_base_win = ConvertThreadToFiberEx(NULL, 0))) t->fiber_base_ours = true;
    return t->fiber_base_win != NULL;
}
static void host_switch(KThread *t, NxrtFiber *to, void **save, void *to_sp) {
    (void)save, (void)to_sp;
    SwitchToFiber(to ? to->win : t->fiber_base_win);
}
#else
// ---- the switch. nxrt_fiber_swap(save, to): push the callee-saved registers, *save = sp, sp = to, pop, return.
// A fresh fiber's frame "returns" into nxrt_fiber_stub with the fiber in a callee-saved register (x19 / rbx).
// FPCR / MXCSR are not saved: the FP mode is the thread's and goes on (ctx_inherit carries the lifter's copy).
void nxrt_fiber_swap(void **save, void *to);
void nxrt_fiber_stub(void);
#if defined(__APPLE__)
#define FN(n) ".globl _" #n "\n.private_extern _" #n "\n.p2align 4\n_" #n ":\n"
#define CSYM(n) "_" #n
#else
#define FN(n) ".globl " #n "\n.hidden " #n "\n.type " #n ", %function\n.p2align 4\n" #n ":\n"
#define CSYM(n) #n
#endif
#if defined(__aarch64__)
#define FIB_FRAME 160   // x19-x28, x29, x30, d8-d15
__asm__(".text\n" FN(nxrt_fiber_swap)
        "hint #34\n"   // (bti c: a no-op without BTI)
        "sub sp, sp, #160\n"
        "stp x19, x20, [sp, #0]\n stp x21, x22, [sp, #16]\n stp x23, x24, [sp, #32]\n stp x25, x26, [sp, #48]\n"
        "stp x27, x28, [sp, #64]\n stp x29, x30, [sp, #80]\n stp d8, d9, [sp, #96]\n stp d10, d11, [sp, #112]\n"
        "stp d12, d13, [sp, #128]\n stp d14, d15, [sp, #144]\n"
        "mov x9, sp\n str x9, [x0]\n mov sp, x1\n"
        "ldp x19, x20, [sp, #0]\n ldp x21, x22, [sp, #16]\n ldp x23, x24, [sp, #32]\n ldp x25, x26, [sp, #48]\n"
        "ldp x27, x28, [sp, #64]\n ldp x29, x30, [sp, #80]\n ldp d8, d9, [sp, #96]\n ldp d10, d11, [sp, #112]\n"
        "ldp d12, d13, [sp, #128]\n ldp d14, d15, [sp, #144]\n"
        "add sp, sp, #160\n ret\n"
        FN(nxrt_fiber_stub)
        "hint #34\n mov x0, x19\n mov x29, #0\n bl " CSYM(nxrt_fiber_main_) "\n brk #1\n");
#else
#define FIB_FRAME 64    // r15 r14 r13 r12 rbx rbp, the return address, padding
#if defined(__CET__) && (__CET__ & 1)
#define ENDBR "endbr64\n"
#else
#define ENDBR ""
#endif
__asm__(".text\n" FN(nxrt_fiber_swap) ENDBR
        "pushq %rbp\n pushq %rbx\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n"
        "movq %rsp, (%rdi)\n movq %rsi, %rsp\n"
        "popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rbx\n popq %rbp\n ret\n"
        FN(nxrt_fiber_stub) ENDBR
        "movq %rbx, %rdi\n xorl %ebp, %ebp\n andq $-16, %rsp\n call " CSYM(nxrt_fiber_main_) "\n ud2\n");
#endif

static void frame_fresh(NxrtFiber *f) {
    uintptr_t top = ((uintptr_t)f->map + f->map_len) & ~(uintptr_t)15;
    uint64_t *fr = (uint64_t *)(top - FIB_FRAME);
    memset(fr, 0, FIB_FRAME);
#if defined(__aarch64__)
    fr[0] = (uint64_t)(uintptr_t)f;                          // x19
    fr[11] = (uint64_t)(uintptr_t)nxrt_fiber_stub;           // x30
#else
    fr[4] = (uint64_t)(uintptr_t)f;                          // rbx
    fr[6] = (uint64_t)(uintptr_t)nxrt_fiber_stub;            // the return address
#endif
    f->sp = fr;
}
static void host_switch(KThread *t, NxrtFiber *to, void **save, void *to_sp) {
    (void)t, (void)to;
    nxrt_fiber_swap(save, to_sp);
}
#endif

// ---- a host stack overflow on a fiber (CONTRACTS 10). The library sets no signal handler (the host owns them); the
// host's fault handler asks here, on its alternate signal stack (Windows: its vectored handler, with the stack
// overflow or access violation address). Async-signal-safe: reads only this thread's state.
static size_t ap_str(char *b, size_t n, const char *s) { while (*s) b[n++] = *s++; return n; }
static size_t ap_hex(char *b, size_t n, uint64_t v) {
    n = ap_str(b, n, "0x");
    int d = 1;
    while (d < 16 && (v >> (4 * d))) d++;
    for (int i = d - 1; i >= 0; i--) b[n++] = "0123456789abcdef"[(v >> (4 * i)) & 15];
    return n;
}
static bool fault_note(uint64_t addr) {
    KThread *t = nxrt_cur;
    NxrtFiber *f = t ? t->fiber : NULL;
    if (!f || !f->map || addr < (uint64_t)(uintptr_t)f->map || addr >= (uint64_t)(uintptr_t)f->map + f->guard) return false;
    char m[256];
    size_t n = ap_str(m, 0, "[fiber] host stack overflow: fiber key ");
    n = ap_hex(m, n, f->key);
    n = ap_str(m, n, " hit its guard page at ");
    n = ap_hex(m, n, addr);
    n = ap_str(m, n, " (host stack ");
    n = ap_hex(m, n, f->map_len - f->guard);
    n = ap_str(m, n, " bytes; the profile's fiber_host_stack_bytes sets it)\n");
    ssize_t w = write(2, m, n);
    (void)w;
    return true;
}

// A user-space shadow stack (x86 CET, arm64 GCS) would refuse the switch: say so rather than crash. (Windows: the OS
// switches the shadow stack with the fiber.)
static bool shadow_stack_on(void) {
#if defined(__linux__) && defined(__x86_64__)
    unsigned long feat = 0;
    return syscall(SYS_arch_prctl, 0x5005 /* ARCH_SHSTK_STATUS */, &feat) == 0 && (feat & 1);
#elif defined(__linux__) && defined(__aarch64__)
    unsigned long st = 0;
    return prctl(74 /* PR_GET_SHADOW_STACK_STATUS */, &st, 0, 0, 0) == 0 && (st & 1);
#else
    return false;
#endif
}
#endif

static bool fibers_on(void) {
    if (!FIBERS_BUILT || !nxrt_k.inited || !(nxrt_k.prof.flags & NXRT_F_FIBERS)) return false;
#if FIBERS_BUILT
    static int ok = -1;   // (a process fact: checked once)
    if (__atomic_load_n(&ok, __ATOMIC_RELAXED) < 0) {
        int v = !shadow_stack_on();
        if (!v) LOG("[fiber] a user-space shadow stack is on: fibers unsupported in this process\n");
        __atomic_store_n(&ok, v, __ATOMIC_RELAXED);
    }
    return __atomic_load_n(&ok, __ATOMIC_RELAXED);
#else
    return false;
#endif
}

static unsigned bucket_of(uint64_t key) { return (unsigned)(((key >> 4) * 0x9E3779B97F4A7C15ull) >> 56); }

static NxrtFiber *find_locked(uint64_t key) {
    if (!key) return NULL;
    for (NxrtFiber *f = fib_bucket[bucket_of(key)]; f; f = f->hnext)
        if (f->key == key) return f;
    return NULL;
}

#if FIBERS_BUILT
static void fiber_free(NxrtFiber *f) {
#ifdef FIB_TSAN
    if (f->tsan) __tsan_destroy_fiber(f->tsan);
#endif
#if FIB_WIN
    if (f->win) DeleteFiber(f->win);   // (never the running one: a fiber is freed only while nothing runs it)
#else
    if (f->map) nxplat_vm_release(f->map, f->map_len);
#endif
    nxplat_aligned_free(f->ctx);
    free(f);
}

static size_t ctx_bytes(void) { return (nxrt_k.cpu.ctx_size + nxrt_k.cpu.ctx_align - 1) & ~(size_t)(nxrt_k.cpu.ctx_align - 1); }

// (false: no host stack for it: Windows only, where each start makes a new Win32 fiber)
static bool start_ctx(NxrtFiber *f) {
    KThread *t = nxrt_cur;
    NxrtThreadStart s = {.entry = f->entry, .sp = f->stack_top, .tls = t ? t->tlr : 0, .nargs = 1};
    s.args[0] = f->arg;
    memset(f->ctx, 0, ctx_bytes());
    nxrt_k.cpu.ctx_init(f->ctx, &s, t);
    f->started = f->done = false;
    frame_fresh(f);
#if FIB_WIN
    return f->win != NULL;
#else
    return true;
#endif
}

static NxrtFiber *fiber_alloc(void) {
    size_t page = nxplat_vm_granularity();   // (Windows: the 64 KB a stack reserve rounds to; else the page size)
    size_t guard = FIB_GUARD_MIN > page ? FIB_GUARD_MIN : page;
    uint64_t want = nxrt_k.prof.fiber_host_stack_bytes < FIB_STACK_MIN ? FIB_STACK_MIN : nxrt_k.prof.fiber_host_stack_bytes;
    size_t len = ((size_t)want + page - 1) & ~(page - 1);
    NxrtFiber *f = calloc(1, sizeof *f);
    if (!f || !(f->ctx = nxplat_aligned_alloc(nxrt_k.cpu.ctx_align, ctx_bytes()))) { free(f); return NULL; }
#if FIB_WIN
    // the Win32 fiber (its stack: reserved, committed as it grows, the OS guard page below) comes at start_ctx;
    // fault_note's guard range is the low `guard` bytes of that reserve
    f->map_len = guard + len;
    f->guard = guard;
    return f;
#else
    // reserved, not committed: a page costs memory when the fiber's guest recursion first reaches it
    void *m = nxplat_vm_reserve(NULL, guard + len, NXPLAT_PROT_RW, NXPLAT_VM_NORESERVE | NXPLAT_VM_STACK);
    if (!m) { nxplat_aligned_free(f->ctx); free(f); return NULL; }
    if (nxplat_vm_protect(m, guard, NXPLAT_PROT_NONE)) { nxplat_vm_release(m, guard + len); nxplat_aligned_free(f->ctx); free(f); return NULL; }
    f->map = (uint8_t *)m;
    f->map_len = guard + len;
    f->guard = guard;
#ifdef FIB_TSAN
    f->tsan = __tsan_create_fiber(0);
#endif
    return f;
#endif
}

// ---- sanitizer bookkeeping around a switch (empty in normal builds)
static void san_before(KThread *t, NxrtFiber *from, NxrtFiber *to, bool dying, void **fake) {
    (void)t, (void)from, (void)to, (void)dying, (void)fake;
#ifdef FIB_ASAN
    const void *lo = to ? (const void *)(to->map + to->guard) : t->fiber_base_lo;
    size_t len = to ? to->map_len - to->guard : t->fiber_base_len;
    __sanitizer_start_switch_fiber(dying ? NULL : fake, lo, len);
#endif
#ifdef FIB_TSAN
    if (!from) t->fiber_base_tsan = __tsan_get_current_fiber();
    __tsan_switch_to_fiber(to ? to->tsan : t->fiber_base_tsan, 0);
#endif
}
static void san_after(KThread *t, void *fake) {
    (void)t, (void)fake;
#ifdef FIB_ASAN
    const void *lo = NULL;
    size_t len = 0;
    __sanitizer_finish_switch_fiber(fake, &lo, &len);
    if (t->fiber_from_base) t->fiber_base_lo = lo, t->fiber_base_len = len;   // (the thread's own stack: learnt here)
#endif
}

// After every switch, on the context that was resumed (maybe on another host thread than the one it left).
__attribute__((noinline)) static void resumed(void *fake) {
    KThread *t = cur_thread();
    san_after(t, fake);
    NxrtFiber *r = t->fiber_release;
    if (r) {   // its registers are saved now: another thread may resume it
        t->fiber_release = NULL;
        pthread_mutex_lock(&fib_lock);
        r->on = NULL;
        pthread_mutex_unlock(&fib_lock);
    }
    if (!t->fiber && t->fiber_unwind) {   // back on the thread's own stack to end the thread (or a reboot)
        t->fiber_unwind = false;
        NXRT_LONGJMP(t->unwind);
    }
}

// Leave the running context (from: NULL = the thread's own) for `to` (NULL = the thread's own). `to` is already
// marked as running on t. Returns when something switches back to the context that called it.
static void switch_now(KThread *t, NxrtFiber *from, NxrtFiber *to, bool dying) {
    KASSERT(nxrt_klock_depth == 0);
    void *from_ctx = from ? from->ctx : t->ctx, *to_ctx = to ? to->ctx : t->ctx;
    if (nxrt_k.cpu.ctx_inherit) nxrt_k.cpu.ctx_inherit(to_ctx, from_ctx);
    void **save = from ? &from->sp : &t->fiber_base_sp;
    void *to_sp = to ? to->sp : t->fiber_base_sp;
    t->fiber = to;
    __atomic_store_n(&t->run_ctx, to_ctx, __ATOMIC_RELEASE);
    t->fiber_release = from;
    t->fiber_from_base = from == NULL;
    void *fake = NULL;
    san_before(t, from, to, dying, &fake);
    host_switch(t, to, save, to_sp);
    resumed(fake);   // (t, from and to are stale here)
}

void nxrt_fiber_main_(NxrtFiber *f) {
    resumed(NULL);
    f->started = true;
    nxrt_k.cpu.ctx_run(f->ctx, f->entry);
    // The fiber's function returned: its result names the fiber to go on with (0: the thread's own context).
    uint64_t next = nxrt_k.cpu.ctx_result ? nxrt_k.cpu.ctx_result(f->ctx) : 0;
    KThread *t = cur_thread();
    pthread_mutex_lock(&fib_lock);
    f->done = true;
    NxrtFiber *to = find_locked(next);
    bool bad = to && (to->on || to->done);
    if (to && !bad) to->on = t;
    pthread_mutex_unlock(&fib_lock);
    if (next && !to) FATAL("[fiber] fiber %llx returned an unknown fiber %llx\n", U(f->key), U(next));
    if (bad) FATAL("[fiber] fiber %llx returned fiber %llx, which is running or finished\n", U(f->key), U(next));
    switch_now(t, f, to, true);
    FATAL("[fiber] a finished fiber was resumed\n");
}

void nxrt_fiber_unwind_thread(void) {
    KThread *t = cur_thread();
    NxrtFiber *f = t->fiber;
    pthread_mutex_lock(&fib_lock);
    f->done = true;   // (its registers belonged to the thread that ends: it cannot go on)
    pthread_mutex_unlock(&fib_lock);
    t->fiber_unwind = true;
    switch_now(t, f, NULL, true);
    FATAL("[fiber] unwind: resumed a fiber whose thread ended\n");
}

#if FIB_WIN
// The thread ends (thread_main, on its own stack): it stops being a Win32 fiber if this file made it one.
void nxrt_fiber_thread_end(KThread *t) {
    if (t->fiber_base_ours) ConvertFiberToThread();
    t->fiber_base_win = NULL;
    t->fiber_base_ours = false;
}
#endif

#else
void nxrt_fiber_unwind_thread(void) { NXRT_LONGJMP(nxrt_cur->unwind); }
#if defined(_WIN32)
void nxrt_fiber_thread_end(KThread *t) { (void)t; }
#endif
#endif

// ---- the API
NxrtErr nxrt_fiber_init(uint64_t key, uint64_t entry, uint64_t arg, uint64_t stack_top, NxrtFiber **out) {
    if (out) *out = NULL;
    if (!fibers_on()) return NXRT_E_UNSUPPORTED;
#if FIBERS_BUILT
    if (!out || !entry) return NXRT_E_ARG;
    NxrtFiber *f = NULL;
    pthread_mutex_lock(&fib_lock);
    if ((f = find_locked(key))) {   // InitializeFiber again on the same object: the fiber starts over
        if (f->on) { pthread_mutex_unlock(&fib_lock); return NXRT_E_STATE; }
        f->on = FIB_BUSY;
    }
    pthread_mutex_unlock(&fib_lock);
    bool fresh = !f;
    if (fresh && !(f = fiber_alloc())) {
        LOG("[fiber] no memory for a fiber (%llu live, host stack %llu bytes)\n", U(nxrt_fibers_live()), U(nxrt_k.prof.fiber_host_stack_bytes));
        return NXRT_E_NOMEM;
    }
    f->key = key, f->entry = entry, f->arg = arg, f->stack_top = stack_top & ~15ull;
    if (!start_ctx(f)) {   // (Windows: no Win32 fiber; a fiber started over stays finished: it cannot be switched to)
        LOG("[fiber] no host stack for a fiber (%llu live, host stack %llu bytes)\n", U(nxrt_fibers_live()), U(nxrt_k.prof.fiber_host_stack_bytes));
        if (fresh) { fiber_free(f); return NXRT_E_NOMEM; }
        pthread_mutex_lock(&fib_lock);
        f->done = true;
        f->on = NULL;
        pthread_mutex_unlock(&fib_lock);
        return NXRT_E_NOMEM;
    }
    pthread_mutex_lock(&fib_lock);
    if (fresh) {
        unsigned b = bucket_of(key);
        f->hnext = fib_bucket[b];
        fib_bucket[b] = f;
        __atomic_add_fetch(&fib_live, 1, __ATOMIC_RELAXED);
    }
    f->on = NULL;
    pthread_mutex_unlock(&fib_lock);
    *out = f;
    return NXRT_OK;
#else
    (void)key, (void)entry, (void)arg, (void)stack_top;
    return NXRT_E_UNSUPPORTED;
#endif
}

NxrtErr nxrt_fiber_create(uint64_t entry, uint64_t arg, uint64_t stack_top, NxrtFiber **out) {
    return nxrt_fiber_init(0, entry, arg, stack_top, out);
}

NxrtFiber *nxrt_fiber_find(uint64_t key) {
    if (!fibers_on()) return NULL;
    pthread_mutex_lock(&fib_lock);
    NxrtFiber *f = find_locked(key);
    pthread_mutex_unlock(&fib_lock);
    return f;
}

uint64_t nxrt_fiber_key(const NxrtFiber *f) { return f ? f->key : 0; }

bool nxrt_fiber_fault_note(uint64_t fault_addr) {
#if FIBERS_BUILT
    return fault_note(fault_addr);
#else
    (void)fault_addr;
    return false;
#endif
}

NxrtFiber *nxrt_fiber_current(void) {
    KThread *t = cur_thread();
    return t ? t->fiber : NULL;
}

NxrtErr nxrt_fiber_switch(NxrtFiber *to) {
    if (!fibers_on()) return NXRT_E_UNSUPPORTED;
#if FIBERS_BUILT
    KThread *t = cur_thread();
    if (!t) return NXRT_E_STATE;
    NxrtFiber *from = t->fiber;
    if (to == from) return NXRT_OK;
#if FIB_WIN
    if (!from && !base_fiber(t)) {   // (leaving the thread's own context: it must be a Win32 fiber first)
        LOG("[fiber] thread %llu: the OS made it no fiber (error %lu)\n", U(t->id), (unsigned long)GetLastError());
        return NXRT_E_NOMEM;
    }
#endif
    if (to) {
        pthread_mutex_lock(&fib_lock);
        bool bad = to->on || to->done;
        if (!bad) to->on = t;
        pthread_mutex_unlock(&fib_lock);
        if (bad) return NXRT_E_STATE;
    }
    switch_now(t, from, to, false);
    return NXRT_OK;
#else
    (void)to;
    return NXRT_E_UNSUPPORTED;
#endif
}

NxrtErr nxrt_fiber_destroy(NxrtFiber *f) {
    if (!fibers_on()) return NXRT_E_UNSUPPORTED;
#if FIBERS_BUILT
    if (!f) return NXRT_E_ARG;
    pthread_mutex_lock(&fib_lock);
    if (f->on) { pthread_mutex_unlock(&fib_lock); return NXRT_E_STATE; }
    for (NxrtFiber **p = &fib_bucket[bucket_of(f->key)]; *p; p = &(*p)->hnext)
        if (*p == f) { *p = f->hnext; break; }
    __atomic_sub_fetch(&fib_live, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&fib_lock);
    fiber_free(f);
    return NXRT_OK;
#else
    (void)f;
    return NXRT_E_UNSUPPORTED;
#endif
}

// Reboot / shutdown (kernel lock held, every guest thread stopped): no fiber runs; all go.
void nxrt_fiber_reset_locked(void) {
#if FIBERS_BUILT
    pthread_mutex_lock(&fib_lock);
    for (int b = 0; b < FIB_BUCKETS; b++)
        for (NxrtFiber *f = fib_bucket[b], *n; f; f = n) { n = f->hnext; fiber_free(f); }
    memset(fib_bucket, 0, sizeof fib_bucket);
    __atomic_store_n(&fib_live, 0, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&fib_lock);
#endif
}
