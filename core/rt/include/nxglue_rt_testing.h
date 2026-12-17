// Test kit for code built on nxglue_rt.h: a fake CPU (a "guest thread" is a C function), a fake host table, and a
// window of real memory so the kernel's atomics on guest words are real. Header-only, outside the ABI.
// SPDX-License-Identifier: MIT
#pragma once
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "nxplat_time.h"   // (shared/plat)
#include "nxplat_vm.h"
#include <time.h>
#include "nxglue_debug.h"

#include "nxglue_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- the fake CPU. A context is a register array; "running guest code at entry" calls a host function:
// entry is a `void fn(NxrtTestCtx *)` cast to an integer, or, for an address inside the guest window, the world's
// guest_entry hook (loader tests: the entry symbol of a synthetic module).
typedef struct NxrtTestCtx {
    uint64_t x[32];
    uint64_t sp, tls, entry;
    NxrtThread *owner;
} NxrtTestCtx;
typedef void (*NxrtTestFn)(NxrtTestCtx *c);

#define NXRT_TEST_WINDOW 0x20000000ull   // 512 MB of address space, committed on touch
typedef struct NxrtTestWorld {
    uint8_t *base;
    NxrtLayout layout;
    NxrtGame profile;
    NxrtCpuOps cpu;
    NxrtHost host;
    NxrtConfig config;
    volatile int preempt_word;
    int n_preempt_changed;           // (r6) NxrtCpuOps.preempt_changed calls
    // the fake clock: real monotonic time plus clock_skew; or clock_fixed when nonzero
    uint64_t clock_skew, clock_fixed;
    // knobs for nxrt_init ("NXGLUE_DEBUG_TEST:core_gates" -> "0"): up to 8 pairs
    const char *env_key[8], *env_val[8];
    int nenv;
    // records
    pthread_mutex_t log_lock;
    char log[1 << 16];
    size_t log_len;
    int quits, quitting, thread_starts, boot_stages[8];
    char quit_why[64];
    // loader hooks
    uint64_t (*host_symbol)(const char *name);
    uint64_t stub_next, stubs;
    char last_stub[128];
    int (*module_lifted)(const char *name);          // NULL: the library's default
    NxrtTestFn guest_entry;
    uint64_t entry_args[5];
    uint32_t entry_nargs, entry_handle;
    const char *mods_off;                            // a mod id reported as switched off (NULL: none)
    char mod_set_id[128];
    int mod_set_off;
} NxrtTestWorld;
static NxrtTestWorld nxrt_tw;

static inline uint64_t nxrt_test_real_ns(void) {
    return nxplat_now_ns();
}

static inline void nxrt_test_ctx_init(void *ctx, const NxrtThreadStart *s, NxrtThread *owner) {
    NxrtTestCtx *c = (NxrtTestCtx *)ctx;
    memset(c, 0, sizeof *c);
    for (uint32_t i = 0; i < s->nargs && i < 5; i++) c->x[i] = s->args[i];
    c->sp = s->sp;
    c->tls = s->tls;
    c->entry = s->entry;
    c->owner = owner;
}
static inline void nxrt_test_ctx_run(void *ctx, uint64_t entry) {
    NxrtTestWorld *w = &nxrt_tw;
    NxrtTestFn fn;
    if (entry >= w->layout.guest_lo && entry < w->layout.guest_hi) fn = w->guest_entry;
    else { void *p = (void *)(uintptr_t)entry; memcpy(&fn, &p, sizeof fn); }
    if (fn) fn((NxrtTestCtx *)ctx);
}
static inline void nxrt_test_ctx_describe(const void *ctx, NxrtCtxInfo *out) {
    const NxrtTestCtx *c = (const NxrtTestCtx *)ctx;
    out->pc = c->entry; out->lr = c->x[30]; out->sp = c->sp; out->fp = c->x[29];
}
static inline void nxrt_test_ctx_print_chain(const void *ctx) { (void)ctx; }
static inline void nxrt_test_ctx_regs(const void *ctx, NxrtCtxRegs *out) {   // (r7)
    const NxrtTestCtx *c = (const NxrtTestCtx *)ctx;
    memset(out, 0, sizeof *out);
    memcpy(out->x, c->x, sizeof out->x);
    out->sp = c->sp, out->pc = c->entry;
}
// fibers: the thread's state (TLS, owner) goes on into the context switched to; the result is x0
static inline void nxrt_test_ctx_inherit(void *to, const void *from) {
    NxrtTestCtx *t = (NxrtTestCtx *)to;
    const NxrtTestCtx *f = (const NxrtTestCtx *)from;
    t->tls = f->tls;
    t->owner = f->owner;
}
static inline uint64_t nxrt_test_ctx_result(const void *ctx) { return ((const NxrtTestCtx *)ctx)->x[0]; }
static inline void nxrt_test_preempt_changed(void) { __atomic_fetch_add(&nxrt_tw.n_preempt_changed, 1, __ATOMIC_RELAXED); }   // (r6)

static inline void nxrt_test_log(void *ctx, const char *text) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    pthread_mutex_lock(&w->log_lock);
    size_t n = strlen(text);
    if (w->log_len + n + 1 < sizeof w->log) { memcpy(w->log + w->log_len, text, n + 1); w->log_len += n; }
    pthread_mutex_unlock(&w->log_lock);
    { const char *tl = nxglue_getenv("NXGLUE_DEBUG_LOG:test_log"); if (tl && *tl && strcmp(tl, "0") && strcasecmp(tl, "off") && strcasecmp(tl, "false") && strcasecmp(tl, "no")) fputs(text, stderr); }
}
static inline void nxrt_test_fatal(void *ctx, const char *text) {
    (void)ctx;
    fprintf(stderr, "FATAL (library): %s", text);
    abort();
}
static inline const char *nxrt_test_env(void *ctx, const char *suffix) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    for (int i = 0; i < w->nenv; i++)
        if (!strcmp(w->env_key[i], suffix)) return w->env_val[i];
    return NULL;
}
static inline uint64_t nxrt_test_now(void *ctx) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    uint64_t f = __atomic_load_n(&w->clock_fixed, __ATOMIC_RELAXED);
    return f ? f : nxrt_test_real_ns() + __atomic_load_n(&w->clock_skew, __ATOMIC_RELAXED);
}
static inline bool nxrt_test_reset_guest(void *ctx, uint64_t lo, uint64_t hi) {
    (void)ctx;
    // fresh zero pages, as the host's wipe gives
    size_t n = (size_t)(hi - lo);
    return nxplat_vm_decommit((void *)(uintptr_t)lo, n) == 0 && nxplat_vm_commit((void *)(uintptr_t)lo, n, NXPLAT_PROT_RW) == 0;
}
static inline void nxrt_test_quit(void *ctx, const char *why) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    snprintf(w->quit_why, sizeof w->quit_why, "%s", why);
    __atomic_add_fetch(&w->quits, 1, __ATOMIC_SEQ_CST);
}
static inline bool nxrt_test_quitting(void *ctx) { return __atomic_load_n(&((NxrtTestWorld *)ctx)->quitting, __ATOMIC_SEQ_CST) != 0; }
static inline uint64_t nxrt_test_host_symbol(void *ctx, const char *name) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    return w->host_symbol ? w->host_symbol(name) : 0;
}
static inline uint64_t nxrt_test_stub_symbol(void *ctx, const char *name) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    snprintf(w->last_stub, sizeof w->last_stub, "%s", name);
    w->stubs++;
    w->stub_next += 16;
    return w->layout.hle_base + 0x80000 + w->stub_next;
}
static inline bool nxrt_test_module_lifted(void *ctx, const char *name) { return ((NxrtTestWorld *)ctx)->module_lifted(name) != 0; }
static inline void nxrt_test_entry_args(void *ctx, uint32_t handle, uint32_t nargs, uint64_t args[5]) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    w->entry_handle = handle;
    w->entry_nargs = nargs;
    for (uint32_t i = 1; i < nargs && i < 5; i++) args[i] = 0x1000 + i;
    memcpy(w->entry_args, args, sizeof w->entry_args);
}
static inline void nxrt_test_on_boot(void *ctx, int stage) { if (stage > 0 && stage < 8) ((NxrtTestWorld *)ctx)->boot_stages[stage]++; }
static inline void nxrt_test_on_thread_start(void *ctx, NxrtThread *t) { (void)t; __atomic_add_fetch(&((NxrtTestWorld *)ctx)->thread_starts, 1, __ATOMIC_RELAXED); }
static inline bool nxrt_test_mod_off(void *ctx, const char *id) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    return w->mods_off && !strcmp(w->mods_off, id);
}
static inline void nxrt_test_mod_set_off(void *ctx, const char *id, bool off) {
    NxrtTestWorld *w = (NxrtTestWorld *)ctx;
    snprintf(w->mod_set_id, sizeof w->mod_set_id, "%s", id);
    w->mod_set_off = off;
}

// Fill the world: map the window (first call) and set up layout, profile, CPU ops, host table and config with the
// test defaults. The caller may change any of them, then calls nxrt_init(&nxrt_tw.config).
// Window layout (offsets): modules 0 (16 MB apart), HLE +64 MB (1 MB), TLS +65 MB (1 MB), HLE heap +66 MB (8 MB),
// alias +80 MB (16 MB), stack +96 MB (16 MB), heap +128 MB (256 MB at most).
static inline bool nxrt_test_world(uint32_t profile_flags) {
    NxrtTestWorld *w = &nxrt_tw;
    uint8_t *base = w->base;
    if (!base) {
        void *p = nxplat_vm_reserve(NULL, NXRT_TEST_WINDOW, NXPLAT_PROT_RW, NXPLAT_VM_NORESERVE);
        if (!p) return false;
        if (nxplat_vm_commit(p, NXRT_TEST_WINDOW, NXPLAT_PROT_RW)) { nxplat_vm_release(p, NXRT_TEST_WINDOW); return false; }   // (Windows: commit; POSIX: already RW)
        base = (uint8_t *)p;
    }
    memset(w, 0, sizeof *w);
    pthread_mutex_init(&w->log_lock, NULL);
    w->base = base;
    uint64_t b = (uint64_t)(uintptr_t)base;
    NxrtLayout *l = &w->layout;
    l->guest_lo = b; l->guest_hi = b + NXRT_TEST_WINDOW;
    l->hle_base = b + 0x4000000; l->hle_size = 0x100000;
    l->tls_base = b + 0x4100000; l->tls_size = 0x100000;
    l->hle_heap = b + 0x4200000; l->hle_heap_size = 0x800000;
    l->alias_base = b + 0x5000000; l->alias_size = 0x1000000;
    l->stack_base = b + 0x6000000; l->stack_size = 0x1000000;
    l->heap_base = b + 0x8000000; l->heap_max = 0x10000000;
    l->addr_bits = 48;
    NxrtGame *p = &w->profile;
    p->size = sizeof *p; p->abi = NXGLUE_ABI;
    p->title_id = 0x0100000000001000ull;
    p->guest_bits = 64;
    p->layout = *l;
    p->flags = profile_flags;
    p->host_stack_bytes = 1 << 20;
    NxrtCpuOps *c = &w->cpu;
    c->size = sizeof *c; c->abi = NXGLUE_ABI;
    c->ctx_size = sizeof(NxrtTestCtx); c->ctx_align = 16;
    c->ctx_init = nxrt_test_ctx_init; c->ctx_run = nxrt_test_ctx_run;
    c->ctx_describe = nxrt_test_ctx_describe; c->ctx_print_chain = nxrt_test_ctx_print_chain;
    c->ctx_inherit = nxrt_test_ctx_inherit; c->ctx_result = nxrt_test_ctx_result;
    c->preempt_changed = nxrt_test_preempt_changed;
    c->ctx_regs = nxrt_test_ctx_regs;

    NxrtHost *h = &w->host;
    h->size = sizeof *h; h->abi = NXGLUE_ABI; h->ctx = w;
    h->log = nxrt_test_log; h->fatal = nxrt_test_fatal; h->env = nxrt_test_env; h->now_ns = nxrt_test_now;
    h->reset_guest = nxrt_test_reset_guest; h->quit = nxrt_test_quit; h->quitting = nxrt_test_quitting;
    h->host_symbol = nxrt_test_host_symbol; h->stub_symbol = nxrt_test_stub_symbol;
    h->entry_args = nxrt_test_entry_args; h->on_boot = nxrt_test_on_boot; h->on_thread_start = nxrt_test_on_thread_start;
    h->mod_off = nxrt_test_mod_off; h->mod_set_off = nxrt_test_mod_set_off;
    NxrtConfig *g = &w->config;
    g->size = sizeof *g; g->abi = NXGLUE_ABI;
    g->profile = p; g->cpu = c; g->host = h;
    g->preempt_word = &w->preempt_word;
    return true;
}
static inline void nxrt_test_knob(const char *key, const char *val) {
    NxrtTestWorld *w = &nxrt_tw;
    if (w->nenv < 8) { w->env_key[w->nenv] = key; w->env_val[w->nenv++] = val; }
}
// An SVC from the calling thread with up to 6 arguments; x[] holds the results.
static inline uint64_t nxrt_test_svc(uint64_t x[8], uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
    x[0] = a0; x[1] = a1; x[2] = a2; x[3] = a3; x[4] = a4; x[5] = a5; x[6] = 0; x[7] = 0;
    nxrt_svc(x, imm, 0);
    return x[0];
}

#ifdef __cplusplus
}
#endif
