// nn::os thread names on the host threads, for guest-lifter ports (layer rt-binders, header-only, outside the ABI;
// shape sdk-rows-2 f, was each port's runtime/threadname.c, a port lineage, PORT-BASELINE item 5: schedparse, the
// bench and thread dumps read them). Rows for SetThreadName, SetThreadNamePointer and the C name
// nnosSetThreadNamePointer: each runs the SDK's own function (its guest definition, as nxglue_rt_diag.h's
// nxrt_diag__call_orig), reads the name back the SDK's way (GetThreadNamePointer, so no ThreadType layout is
// assumed), finds the thread (the one created with the ThreadType as its argument; else, AArch64, the one whose TLS
// +0x1f8 word holds it; AArch32, the calling thread when GetCurrentThread answers it) and names it
// (nxrt_thread_set_name: the guest's name and the host thread's). A name the SDK does not define gets no row (the
// import binds to the guest as before). Bound by the port entry from its SDK row table (nxglue_port_a64_sdk.h /
// nxglue_port_a32_sdk.h): nxrt_threadname__symbol(name); a port's own HLE row for the same name still wins.
// Use: include after hle.h (compat) and the guest-lifter binder; AArch32: after hle32.h (GUESTLIFTER_A32).
// SPDX-License-Identifier: MIT
#pragma once
#include <string.h>
#include "nxglue_rt.h"

#define NXRT_THREADNAME__N 3
static const char *const nxrt_threadname__names[NXRT_THREADNAME__N + 2] = {
    "_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc",
    "_ZN2nn2os20SetThreadNamePointerEPNS0_10ThreadTypeEPKc",
    "nnosSetThreadNamePointer",
    "_ZN2nn2os20GetThreadNamePointerEPKNS0_10ThreadTypeE",   // [3] the read-back
    "_ZN2nn2os16GetCurrentThreadEv",                          // [4] (AArch32: the calling thread's ThreadType)
};
static uint64_t nxrt_threadname__addr[NXRT_THREADNAME__N + 2];   // the guest definitions (0: not looked up yet)
static uint64_t nxrt_threadname__guest(int i) {
    uint64_t a = __atomic_load_n(&nxrt_threadname__addr[i], __ATOMIC_RELAXED);
    if (!a && (a = loader_find_symbol(nxrt_threadname__names[i]))) __atomic_store_n(&nxrt_threadname__addr[i], a, __ATOMIC_RELAXED);
    return a;
}
static int nxrt_threadname__index(const char *name) {
    for (int i = 0; i < NXRT_THREADNAME__N; i++)
        if (!strcmp(nxrt_threadname__names[i], name)) return i;
    return -1;
}
static void nxrt_threadname__apply(NxrtThread *t, const char *name) {
    if (t && name && *name) nxrt_thread_set_name(t, name);
}

#if defined(GUESTLIFTER_A32)
static void nxrt_threadname__row32(Cpu32 *c, int i) {
    uint32_t tt = c->r[0], lr = c->r[14];
    uint32_t args[2] = {c->r[0], c->r[1]};
    guest_call32_args(c, (uint32_t)nxrt_threadname__guest(i), args, 2);
    uint32_t p = guest_call32_args(c, (uint32_t)nxrt_threadname__guest(3), &tt, 1);
    NxrtThread *t = tt ? nxrt_thread_by_arg(tt) : NULL;
    if (!t && tt && nxrt_threadname__guest(4) && guest_call32_args(c, (uint32_t)nxrt_threadname__guest(4), NULL, 0) == tt)
        t = nxrt_thread_current();
    nxrt_threadname__apply(t, p ? (const char *)G2H(p) : NULL);
    c->r[14] = lr;
}
static void nxrt_threadname__set32(Cpu32 *c) { nxrt_threadname__row32(c, 0); }
static void nxrt_threadname__ptr32(Cpu32 *c) { nxrt_threadname__row32(c, 1); }
static void nxrt_threadname__c32(Cpu32 *c) { nxrt_threadname__row32(c, 2); }
__attribute__((unused)) static HostFn32 nxrt_threadname__symbol(const char *name) {
    static const HostFn32 fns[NXRT_THREADNAME__N] = {nxrt_threadname__set32, nxrt_threadname__ptr32, nxrt_threadname__c32};
    int i = nxrt_threadname__index(name);
    return i >= 0 && nxrt_threadname__guest(i) && nxrt_threadname__guest(3) ? fns[i] : NULL;
}
#else
static void nxrt_threadname__row(Cpu *c, int i) {
    uint64_t tt = c->x[0], lr = c->x[30];
    guest_call(c, nxrt_threadname__guest(i));
    uint64_t saved[8];
    memcpy(saved, c->x, sizeof saved);
    c->x[0] = tt;
    guest_call(c, nxrt_threadname__guest(3));
    uint64_t p = c->x[0];
    memcpy(c->x, saved, sizeof saved);
    c->x[30] = lr;
    NxrtThread *t = tt ? nxrt_thread_by_arg(tt) : NULL;
    if (!t && tt) t = nxrt_thread_by_tls_word(0x1f8, tt);   // (TLS +0x1f8: the SDK's ThreadType pointer; the main thread)
    nxrt_threadname__apply(t, p ? (const char *)nxrt_g2h(p) : NULL);
}
static void nxrt_threadname__set(Cpu *c) { nxrt_threadname__row(c, 0); }
static void nxrt_threadname__ptr(Cpu *c) { nxrt_threadname__row(c, 1); }
static void nxrt_threadname__c(Cpu *c) { nxrt_threadname__row(c, 2); }
__attribute__((unused)) static HostFn nxrt_threadname__symbol(const char *name) {
    static const HostFn fns[NXRT_THREADNAME__N] = {nxrt_threadname__set, nxrt_threadname__ptr, nxrt_threadname__c};
    int i = nxrt_threadname__index(name);
    return i >= 0 && nxrt_threadname__guest(i) && nxrt_threadname__guest(3) ? fns[i] : NULL;
}
#endif
