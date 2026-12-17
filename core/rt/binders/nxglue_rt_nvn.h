// nxglue_rt_nvn.h: binds gfx-host's NVN entry points into a port's runtime (layer rt-binders): the guest's two lookups
// (nvnBootstrapLoader, nvnDeviceGetProcAddress), one HLE row per gfx-host entry point (the list gfx-host's build writes,
// include/gfx-host/gfxhost_procs.inc of the SDK), the call through GfxhostArgs, and the bind after gfxhost_create.
// It replaces the ports' runtime/hle/nvn_boot.c and tools/gfxhost_procs.sh (owner 11-18 #97, libraries first).
// Header only, for ONE .c file of the port, after the port's own hle.h (the runtime names: Cpu, HostFn, HleImplEntry, HLE_SECTION,
// hle_register, hle_lookup_impl, LOG, FATAL, kernel_block_begin, kernel_gate_reenter). A64 guests only.
//
//   #include "hle.h"
//   #include "gfxhost.h"   // gfx-host HOST_ABI header, from the port
//   #define NXRT_NVN_INST ct_gfxhost_inst   // optional: the name of the instance variable defined here (default nxrt_nvn_inst)
//   #define NXRT_NVN_BIND ct_procs_bind     // optional: the name of the bind function defined here (default nxrt_nvn_bind)
//   #include "nxglue_rt_nvn.h"
//
// The port sets NXRT_NVN_INST = gfxhost_create(...) and calls NXRT_NVN_BIND(inst) once (FATAL when a listed name has no
// entry point: the list and the archive come from one build). A name the guest looks up that gfx-host has no function
// for gets the runtime's unimplemented slot (hle_register with NULL: calls log and return 0), logged once per name.
// Entry points that can block the calling thread on the host (GPU fences, the render queue, present pacing) hand the
// thread's core gate on while they wait, as a Horizon thread asleep in the kernel would (kernel_block_begin).
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <string.h>
// gfxhost.h comes from the port (the layer rule keeps rt-binders from including gfx-host): include it before this file

// HLE rows named by function, not by line (HLE_FUNC's __LINE__ names collide between this file and the .inc)
#if !defined(HLE_SECTION) || !defined(NX_SECTION_RETAIN_)
#error "nxglue_rt_nvn.h: include the port's hle.h (core/rt compat) first"
#endif
#define NXRT_NVN_HLE_(sym, fn)                                                                                     \
    static void fn(Cpu *c);                                                                                        \
    __attribute__((used, NX_SECTION_RETAIN_ section(HLE_SECTION))) static const HleImplEntry fn##_row_ = {sym, fn}; \
    static void fn(Cpu *c)

#ifndef NXRT_NVN_INST
#define NXRT_NVN_INST nxrt_nvn_inst
#endif
#ifndef NXRT_NVN_BIND
#define NXRT_NVN_BIND nxrt_nvn_bind
#endif

GfxhostInstance *NXRT_NVN_INST;
void NXRT_NVN_BIND(GfxhostInstance *inst);

// the entry points that block (compile-time choice per name: NXRT_NVN_BLOCKS_(name) is 1 for these, else 0)
#define NXRT_NVN_PROBE_(x) x, 1,
#define NXRT_NVN_2ND_(a, b, ...) b
#define NXRT_NVN_CHECK_(...) NXRT_NVN_2ND_(__VA_ARGS__, 0, )
#define NXRT_NVN_CAT_(a, b) a##b
#define NXRT_NVN_BLOCKS_(n) NXRT_NVN_CHECK_(NXRT_NVN_CAT_(NXRT_NVN_BLK_, n))
#define NXRT_NVN_BLK_nvnSyncWait NXRT_NVN_PROBE_(~)
#define NXRT_NVN_BLK_nvnQueueFinish NXRT_NVN_PROBE_(~)
#define NXRT_NVN_BLK_nvnQueueFlush NXRT_NVN_PROBE_(~)
#define NXRT_NVN_BLK_nvnQueueSubmitCommands NXRT_NVN_PROBE_(~)
#define NXRT_NVN_BLK_nvnQueueWaitSync NXRT_NVN_PROBE_(~)
#define NXRT_NVN_BLK_nvnQueuePresentTexture NXRT_NVN_PROBE_(~)
#define NXRT_NVN_BLK_nvnWindowAcquireTexture NXRT_NVN_PROBE_(~)

enum {
#define GFXHOST_PROC(n) nxrt_nvn_i_##n,
#include "gfxhost_procs.inc"
#undef GFXHOST_PROC
    nxrt_nvn_n_
};
static GfxhostProc nxrt_nvn_p_[nxrt_nvn_n_];
static const char *const nxrt_nvn_names_[nxrt_nvn_n_] = {
#define GFXHOST_PROC(n) #n,
#include "gfxhost_procs.inc"
#undef GFXHOST_PROC
};

static inline void nxrt_nvn_go_(Cpu *c, uint32_t i, int blocks) {
    GfxhostArgs a = {.size = sizeof a, .x = c->x, .v = (void *)c->v, .stack = (const uint8_t *)(uintptr_t)c->sp,
                     .lr = c->x[30], .fp = c->x[29], .guest_ctx = c, .inst = NXRT_NVN_INST};
    if (blocks) kernel_block_begin();
    nxrt_nvn_p_[i](&a);
    if (blocks) kernel_gate_reenter();
}
#define GFXHOST_PROC(n) \
    NXRT_NVN_HLE_(#n, nxrt_nvn_t_##n) { nxrt_nvn_go_(c, nxrt_nvn_i_##n, NXRT_NVN_BLOCKS_(n)); }
#include "gfxhost_procs.inc"
#undef GFXHOST_PROC

void NXRT_NVN_BIND(GfxhostInstance *inst) {
    for (uint32_t i = 0; i < nxrt_nvn_n_; i++)
        if (!(nxrt_nvn_p_[i] = gfxhost_proc(inst, nxrt_nvn_names_[i]))) FATAL("gfx-host: no entry point %s\n", nxrt_nvn_names_[i]);
}

// a name with no host function: logged once (games look procs up more than once; startup only, so a lock is fine)
static int nxrt_nvn_seen_(const char *name) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static char *seen[128];
    static int n;
    int found = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n && !found; i++) found = !strcmp(seen[i], name);
    if (!found && n < 128) seen[n++] = strdup(name);
    pthread_mutex_unlock(&mu);
    return found;
}
static uint64_t nxrt_nvn_proc_(const char *name) {
    if (!name || !*name) return 0;
    HostFn fn = hle_lookup_impl(name);
    if (!fn && !nxrt_nvn_seen_(name)) LOG("[nvn] proc %s: no host function, logging no-op returning 0\n", name);
    return hle_register(name, fn);
}
// void *nvnBootstrapLoader(const char *name)
NXRT_NVN_HLE_("nvnBootstrapLoader", nxrt_nvn_bootstrap_loader) { c->x[0] = nxrt_nvn_proc_((const char *)(uintptr_t)c->x[0]); }
// void *nvnDeviceGetProcAddress(const NVNdevice *device, const char *name)
NXRT_NVN_HLE_("nvnDeviceGetProcAddress", nxrt_nvn_device_get_proc_address) {
    c->x[0] = nxrt_nvn_proc_((const char *)(uintptr_t)c->x[1]);
}
