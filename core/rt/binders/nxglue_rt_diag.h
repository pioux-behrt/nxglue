// nxglue_rt_diag.h: binds sys-host's SDK diagnostics (modules/sys-host/include/syshost_diag.h: nn::diag reports, sead
// halts, the heap wrappers) into a port's runtime: the hle_<name> functions the generator calls for the diag names,
// one HLE table row per heaps name, the call of the SDK's own body, the guest calls, the reset hook. Header only, for
// ONE .c file of the port, after the port's own hle.h (the runtime names: Cpu, HleImplEntry, HLE_SECTION,
// RT_ON_RESET, guest_call, guest_sym, loader_find_symbol, kernel_dump_threads, FATAL, LOG, GUEST_LO, GUEST_HI).
// Layer rt-binders. Links with libsyshost.a (no other dependency). A64 guests (an A32 port keeps its own files).
//
// The port's file is its configuration, nothing else (per-game behaviour is profile values, CONTRACTS sys-host 4.19):
//   #include "hle.h"
//   #define NXRT_DIAG_PREFIX "MYPORT"            // optional: MYPORT_LOG_HEAPS etc. through the port's settings lookup
//                                                // (NXRT_COMPAT_ENV_NAMED), then the environment
//   #define NXRT_DIAG_PROFILE "UNIT_HEAP_SCALE=2"     // optional: the port's defaults of profile values ("X=v;Y=w")
//   #define NXRT_DIAG_STDALLOC_CAP_MB (expr)          // optional: the STDALLOC_CAP_MB default as a C expression (typed:
//                                                     // SyshostDiagHost.stdalloc_cap_mb; 0 = none)
//   #define NXRT_DIAG_NO_HEAPS 1                 // optional: bind the diag names only
//   #include "nxglue_rt_diag.h"
// NXRT_DIAG_ROWS_TABLE (the port entry, core/port nxglue_port_a64.h; NXRT_DIAG_PREFIX and NXRT_DIAG_STDALLOC_CAP_MB are
// then run-time expressions, the port table's names.env_prefix and stdalloc_cap_mb): the heaps rows are plain functions in the table nxrt_diag__heap_rows (lookup
// nxrt_diag__symbol), not HLE section rows, and the hle_<name> functions are weak, so a port's own file of this binder
// (its rows, its hle_<name>) still wins and no name is bound twice.
// The port's runtime/hle/hle_symbols.txt keeps the diag names (SYSHOST_DIAG_NAMES) so the generator replaces their
// bodies (the SDK bundle's share/nxglue/hle/diag_symbols.txt is the same list).SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "syshost_diag.h"
#include "nxglue_debug.h"

static void nxrt_diag__log(void *ctx, const char *text) { (void)ctx; LOG("%s", text); }
static void *nxrt_diag__g2h(void *ctx, uint64_t a, uint64_t n) {
    (void)ctx;
    return a >= GUEST_LO && a < GUEST_HI && n <= GUEST_HI - a ? (void *)(uintptr_t)a : (void *)0;
}
static uint64_t nxrt_diag__sym(void *ctx, const char *name) { (void)ctx; return guest_sym(name); }
static uint64_t nxrt_diag__call(void *ctx, void *cpu, uint64_t fn, const uint64_t *a, int n) {
    (void)ctx;
    Cpu *c = (Cpu *)cpu;
    uint64_t saved[8];
    memcpy(saved, c->x, sizeof saved);
    for (int i = 0; i < n && i < 8; i++) c->x[i] = a[i];
    guest_call(c, fn);
    uint64_t r = c->x[0];
    memcpy(c->x, saved, sizeof saved);
    return r;
}
#ifdef NXRT_DIAG_PREFIX
static const char *nxrt_diag__setting(void *ctx, const char *x) {
    (void)ctx;
    if (nxglue_debug_is_key(x)) return nxglue_debug_key(x);   // (developer lists)
    const char *prefix = NXRT_DIAG_PREFIX;
    if (!prefix || !*prefix) return getenv(x);   // (no prefix: the plain name, environment only)
    char name[128];
    snprintf(name, sizeof name, "%s_%s", prefix, x);
    const char *v = NXRT_COMPAT_ENV_NAMED(name);
    return v ? v : getenv(name);
}
#endif

#ifndef NXRT_DIAG_NO_HEAPS
static const char *const nxrt_diag__heap_names[SYSHOST_HEAPS_N_ENTRIES] = {
#define NXRT_DIAG_HN_(id, sym) #sym,
    SYSHOST_HEAPS_NAMES(NXRT_DIAG_HN_)
#undef NXRT_DIAG_HN_
};
static uint64_t nxrt_diag__heap_orig[SYSHOST_HEAPS_N_ENTRIES];
// the SDK's own body: the guest definition of the name (an import binding replaced only main's import of it)
static void nxrt_diag__call_orig(void *ctx, const SyshostDiagCall *k, uint32_t entry) {
    (void)ctx;
    Cpu *c = (Cpu *)k->cpu;
    if (entry >= SYSHOST_HEAPS_N_ENTRIES) return;
    uint64_t a = __atomic_load_n(&nxrt_diag__heap_orig[entry], __ATOMIC_RELAXED);
    if (!a) {
        a = loader_find_symbol(nxrt_diag__heap_names[entry]);
        if (!a) FATAL("heaps: no SDK implementation of %s\n", nxrt_diag__heap_names[entry]);
        __atomic_store_n(&nxrt_diag__heap_orig[entry], a, __ATOMIC_RELAXED);
    }
    uint64_t lr = c->x[30];
    guest_call(c, a);
    c->x[30] = lr;
}
#endif

static void nxrt_diag__init(void) {
    SyshostDiagHost h;
    memset(&h, 0, sizeof h);
    h.size = sizeof h;
    h.log = nxrt_diag__log;
#ifdef NXRT_DIAG_PREFIX
    h.setting = nxrt_diag__setting;
#endif
    h.g2h = nxrt_diag__g2h;
#ifndef NXRT_DIAG_NO_HEAPS
    h.call_orig = nxrt_diag__call_orig;
#endif
    h.guest_sym = nxrt_diag__sym;
    h.guest_call = nxrt_diag__call;
    const NxrtModule *m = nxrt_module("main");
    if (m) h.main_lo = m->base, h.main_hi = m->base + m->bytes;
#if defined(NXRT_DIAG_STDALLOC_CAP_MB)
    h.stdalloc_cap_mb = (uint32_t)(NXRT_DIAG_STDALLOC_CAP_MB);   // (a typed value, shape sdk-rows-3 k; 0 = none)
#endif
#if defined(NXRT_DIAG_PROFILE)
    h.defaults = NXRT_DIAG_PROFILE;
#endif
    syshost_diag_init(&h);
}
static pthread_once_t nxrt_diag__once = PTHREAD_ONCE_INIT;   // (the modules are placed by the first call)
static inline SyshostDiagCall nxrt_diag__k(Cpu *c) {
    pthread_once(&nxrt_diag__once, nxrt_diag__init);
    SyshostDiagCall k = {c->x, c->sp, c};
    return k;
}

// diag: the generator makes each listed name's body a call to hle_<name>
static void nxrt_diag__run(uint32_t entry, Cpu *c) {
    SyshostDiagCall k = nxrt_diag__k(c);
    char why[256];
    if (syshost_diag_entry(entry, &k, why, sizeof why)) {
        kernel_dump_threads();  // (what the other threads were doing: races between them, e.g. on a heap without a lock)
        FATAL("%s\n", why);
    }
}
#ifdef NXRT_DIAG_ROWS_TABLE
#define NXRT_DIAG__WEAK __attribute__((weak))
#else
#define NXRT_DIAG__WEAK
#endif
#define NXRT_DIAG_FN_(id, sym) \
    void hle_##sym(Cpu *c); \
    NXRT_DIAG__WEAK void hle_##sym(Cpu *c) { nxrt_diag__run(SYSHOST_DIAG_##id, c); }
SYSHOST_DIAG_NAMES(NXRT_DIAG_FN_)
#undef NXRT_DIAG_FN_
#undef NXRT_DIAG__WEAK

#ifndef NXRT_DIAG_NO_HEAPS
// heaps: HLE table rows (the runtime binds those main imports), or in table mode the entry's lookup
#define NXRT_DIAG_HT_(id, sym) \
    static void nxrt_heaps_t_##id(Cpu *c) { SyshostDiagCall k = nxrt_diag__k(c); syshost_heaps_entry(SYSHOST_HEAPS_##id, &k); }
SYSHOST_HEAPS_NAMES(NXRT_DIAG_HT_)
#undef NXRT_DIAG_HT_
#ifdef NXRT_DIAG_ROWS_TABLE
static const struct { const char *name; void (*fn)(Cpu *); } nxrt_diag__heap_rows[] = {
#define NXRT_DIAG_HR_(id, sym) {#sym, nxrt_heaps_t_##id},
    SYSHOST_HEAPS_NAMES(NXRT_DIAG_HR_)
#undef NXRT_DIAG_HR_
};
static void (*nxrt_diag__symbol(const char *name))(Cpu *) {
    for (size_t i = 0; i < sizeof nxrt_diag__heap_rows / sizeof nxrt_diag__heap_rows[0]; i++)
        if (!strcmp(nxrt_diag__heap_rows[i].name, name)) return nxrt_diag__heap_rows[i].fn;
    return NULL;
}
#else
#define NXRT_DIAG_HF_(id, sym) \
    __attribute__((used, section(HLE_SECTION))) static const HleImplEntry nxrt_heaps_row_##id = {#sym, nxrt_heaps_t_##id};
SYSHOST_HEAPS_NAMES(NXRT_DIAG_HF_)
#undef NXRT_DIAG_HF_
#endif
RT_ON_RESET(nxrt_diag_on_reset) { syshost_heaps_reset(); }
#endif
