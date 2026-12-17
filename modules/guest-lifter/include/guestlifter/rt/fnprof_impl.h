// guestlifter/rt/fnprof_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/fnprof.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_FNPROF_IMPL_)
#define GUESTLIFTER_RT_FNPROF_IMPL_
// Function-entry profiler. <PREFIX>_FNPROF=<from>:<to> counts guest function entries (every generated
// function calls FN_ENTER) between those presented frames, then writes build/fnprof.txt (addr count, most
// called first). Diffing two runs shows which game functions a change brings in; counts also show hot code.
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "hooks.h"   // (ct_env: the port entry defines it; was the port's ct_env.h)
#include "hle.h"
#include "nxglue_platform_names.h"   // (core/rt compat: the plat_* names)
#include "rt.h"
#include "hle32.h"  // (the A32 layer, every runtime since r21: the A32 entry watches)
extern int fnprof32_on;

volatile int g_fnprof;  // bit 0: profiling (below); bit 1: a core gate's preemption pending (kernel.c)

// ---- the gate copy (ABI 2, CONTRACTS r15): generated code reads Cpu.gate_flags, the calling thread's copy of
// g_fnprof (a load off c: no GOT access from the game code library). The word stays the one truth (core/rt sets bit 1
// through NxrtConfig.preempt_word, then calls NxrtCpuOps.preempt_changed = rt_gate_publish); every host thread that
// runs guest code is on a list with the Cpu it runs now, and a publish copies the word into each. A Cpu that becomes
// current copies the word itself (gl_gate_sync). The lock is a leaf (nothing is called while it is held), so a publish
// may come from under any kernel lock; a context switch holds it while it changes `cur`, so a publish never writes a
// Cpu that has stopped being current (a finished fiber's context may be freed after the switch).
typedef struct GlGateRec { struct GlGateRec *next; Cpu *cur; bool linked; } GlGateRec;
static _Atomic int gl_gate_mu;
static GlGateRec *gl_gate_head;
static __thread GlGateRec gl_gate_self;
static void gl_gate_lock(void) {
    while (atomic_exchange_explicit(&gl_gate_mu, 1, memory_order_acquire))
        while (atomic_load_explicit(&gl_gate_mu, memory_order_relaxed)) {}
}
static void gl_gate_unlock(void) { atomic_store_explicit(&gl_gate_mu, 0, memory_order_release); }
static void gl_gate_sync(Cpu *c) {  // (until the word held still across the copy: a racing publish may have written an older value)
    int v;
    do {
        v = __atomic_load_n(&g_fnprof, __ATOMIC_SEQ_CST);
        __atomic_store_n(&c->gate_flags, (uint32_t)v, __ATOMIC_SEQ_CST);
    } while (__atomic_load_n(&g_fnprof, __ATOMIC_SEQ_CST) != v);
}
static Cpu *gl_gate_set(Cpu *c) {
    GlGateRec *r = &gl_gate_self;
    bool first = false;
    gl_gate_lock();
    if (!r->linked) r->next = gl_gate_head, gl_gate_head = r, r->linked = true, first = true;
    Cpu *prev = r->cur;
    r->cur = c;
    gl_gate_unlock();
    if (__builtin_expect(first, 0)) gl_samp_thread_on();  // (rt/sampler_impl.h: this thread runs guest code from now on)
    if (c) gl_gate_sync(c);
    return prev;
}
void rt_gate_publish(void) {
    gl_gate_lock();
    for (GlGateRec *r = gl_gate_head; r; r = r->next)
        if (r->cur) __atomic_store_n(&r->cur->gate_flags, (uint32_t)__atomic_load_n(&g_fnprof, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
    gl_gate_unlock();
}
Cpu *rt_gate_enter(Cpu *c) { return gl_gate_set(c); }
void rt_gate_switch(Cpu *c) { gl_gate_set(c); }
void rt_gate_thread_leave(void) {
    GlGateRec *r = &gl_gate_self;
    gl_gate_lock();
    if (r->linked)
        for (GlGateRec **p = &gl_gate_head; *p; p = &(*p)->next)
            if (*p == r) { *p = r->next; break; }
    r->linked = false, r->cur = NULL, r->next = NULL;
    gl_gate_unlock();
    gl_samp_thread_off();
}

#define NSLOT (1 << 18)
static struct { _Atomic uint64_t addr; _Atomic uint64_t count; } slots[NSLOT];

// <PREFIX>_FNPROF_BT=<hex addr>[,...]: also print the host backtrace (guest functions are f_<addr>) the first time
// each listed function is entered inside the window - who calls it
static uint64_t bt_addrs[256];
static int bt_n = -1;
static _Atomic uint8_t bt_done[256];

uint64_t g_bt_first_x0;

static void bt_check(uint64_t a, uint64_t lr, uint64_t x0) {
    if (bt_n < 0) {
        bt_n = 0;
        const char *e = ct_env("FNPROF_BT");
        for (const char *p = e; p && *p && bt_n < 256;) {
            bt_addrs[bt_n++] = strtoull(p, (char **)&p, 16);
            while (*p == ',' || *p == ' ') p++;
        }
    }
    for (int i = 0; i < bt_n; i++)
        if (bt_addrs[i] == a && !atomic_exchange(&bt_done[i], 1)) {
            if (i == 0) g_bt_first_x0 = x0;
            uint64_t vt = x0 >= 0x7000000000ull && x0 < 0x7800000000ull ? *(uint64_t *)(uintptr_t)x0 : 0;
            uint64_t v100 = vt >= 0x7000000000ull && vt < 0x7800000000ull ? *(uint64_t *)(uintptr_t)(vt + 0x100) : 0;
            uint64_t p8 = x0 >= 0x7000000000ull && x0 < 0x7800000000ull ? *(uint64_t *)(uintptr_t)(x0 + 8) : 0;
            fprintf(stderr, "[fnprof-bt] %llx entered from guest lr %llx x0 %llx (vtable %llx, +0x100 %llx, [x0+8] %llx):\n",
                    (unsigned long long)a, (unsigned long long)lr, (unsigned long long)x0, (unsigned long long)vt,
                    (unsigned long long)v100, (unsigned long long)p8);
            plat_print_backtrace();  // (execinfo is macOS / glibc only)
        }
}

// <PREFIX>_FNPROF_WATCH=<hex addr>:<x1> (decimal), or <hex addr>:* for any x1: every entry of that function with that x1
// inside the window: x0-x3, the first six words behind x0 / x1 when they are 8-aligned guest pointers (debug only: an
// unmapped address in 0x70_0000_0000..0x78_0000_0000 faults), the frame and the guest call chain
// (e.g. agl::driver::NVNMgr::releaseTexture with one descriptor slot)
static uint64_t watch_addr, watch_x1;
static int watch_on = -1;
extern uint64_t fnprof_cur_frame;
uint64_t fnprof_cur_frame;
static void watch_check(uint64_t a) {
    if (watch_on < 0) {
        const char *e = ct_env("FNPROF_WATCH");
        watch_on = e && sscanf(e, "%llx:%llu", (unsigned long long *)&watch_addr, (unsigned long long *)&watch_x1) == 2;
        if (e && !watch_on && sscanf(e, "%llx:*", (unsigned long long *)&watch_addr) == 1) watch_on = 2;  // any x1
    }
    if (!watch_on || a != watch_addr) return;
    Cpu *c = kernel_current_cpu();
    if (!c || (watch_on == 1 && c->x[1] != watch_x1)) return;
    fprintf(stderr, "[fnwatch] %llx x0 %llx x1 %llx x2 %llx x3 %llx at frame %llu:\n", (unsigned long long)a,
            (unsigned long long)c->x[0], (unsigned long long)c->x[1], (unsigned long long)c->x[2],
            (unsigned long long)c->x[3], (unsigned long long)fnprof_cur_frame);
    for (int r = 0; r < 2; r++) {  // the first words behind x0 and x1 when they are guest pointers
        uint64_t p = c->x[r];
        if (p >= 0x7000000000ull && p < 0x7800000000ull && !(p & 7)) {
            const uint64_t *q = (const uint64_t *)(uintptr_t)p;
            fprintf(stderr, "[fnwatch]   [x%d] %llx %llx %llx %llx %llx %llx\n", r, (unsigned long long)q[0],
                    (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                    (unsigned long long)q[4], (unsigned long long)q[5]);
        }
    }
    rt_print_guest_chain(c);
}

void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) {
    int f = g_fnprof;
    if (f & 2) kernel_preempt_point();
    if (!(f & 1)) return;
    // (the A32 entry watches, rt/a32/fnprof32_impl.h <PREFIX>_A32_WATCH / _A32_MEMWATCH: they set bit 0; an A32 game only)
    if (fnprof32_on && gl_rt32_active) fnprof32_hit(a, lr);
    if (bt_n) bt_check(a, lr, x0);
    if (watch_on) watch_check(a);
    uint32_t h = (uint32_t)((a >> 2) * 0x9E3779B1u) & (NSLOT - 1);
    for (int n = 0; n < NSLOT; n++, h = (h + 1) & (NSLOT - 1)) {
        uint64_t cur = atomic_load_explicit(&slots[h].addr, memory_order_relaxed);
        if (cur == a || (cur == 0 && atomic_compare_exchange_strong(&slots[h].addr, &cur, a)) || cur == a) {
            atomic_fetch_add_explicit(&slots[h].count, 1, memory_order_relaxed);
            return;
        }
    }
}

static int cmp(const void *x, const void *y) {
    uint64_t a = ((const uint64_t *)x)[1], b = ((const uint64_t *)y)[1];
    return a < b ? 1 : a > b ? -1 : 0;
}

void fnprof_frame(uint64_t frame) {
    fnprof_cur_frame = frame;
    gl_samp_frame(frame);  // (rt/sampler_impl.h: the <PREFIX>_PROF_SAMPLE=<from>:<to> window)
    static long from = -2, to;
    if (from == -2) {
        from = -1;
        const char *e = ct_env("FNPROF");
        if (e && sscanf(e, "%ld:%ld", &from, &to) != 2) from = -1;
    }
    if (from < 0) return;
    if ((long)frame == from) { __atomic_or_fetch(&g_fnprof, 1, __ATOMIC_SEQ_CST); rt_gate_publish(); LOG("[fnprof] on at frame %llu\n", (unsigned long long)frame); }
    if ((long)frame != to) return;
    __atomic_and_fetch(&g_fnprof, ~1, __ATOMIC_SEQ_CST);
    rt_gate_publish();
    uint64_t (*rows)[2] = malloc(sizeof(uint64_t[2]) * NSLOT);
    int n = 0;
    for (int i = 0; i < NSLOT; i++)
        if (slots[i].addr) { rows[n][0] = slots[i].addr; rows[n][1] = slots[i].count; n++; }
    qsort(rows, n, sizeof rows[0], cmp);
    const char *out = ct_env("FNPROF_OUT") ? ct_env("FNPROF_OUT") : "build/fnprof.txt";  // (parallel runs)
    FILE *f = fopen(out, "w");
    for (int i = 0; f && i < n; i++) fprintf(f, "%llx %llu\n", (unsigned long long)rows[i][0], (unsigned long long)rows[i][1]);
    if (f) fclose(f);
    free(rows);
    LOG("[fnprof] %d functions, written %s (frames %ld-%ld)\n", n, out, from, to);
    from = -1;
}

// <PREFIX>_FNPROF=0:<to>: profile from process start (threads the game starts before the first frame)
__attribute__((constructor)) static void fnprof_early(void) {
    const char *e = ct_env("FNPROF");
    if (e && e[0] == '0' && e[1] == ':') g_fnprof |= 1;
}
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
