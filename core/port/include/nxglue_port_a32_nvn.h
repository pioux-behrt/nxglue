// nxglue port entry, AArch32 guests: the AArch32 half of the library's gfx-host host table and NVN entry points (the
// rest: nxglue_port_nvn.h, shared with AArch64 guests). Included by nxglue_port_a32.h only (compiled in the port's link,
// layer port-binders). Was each A32 port's a32/nvn32.c, gfxhost/<p>_host.c and the <p>_procs.c its
// tools/gfxhost_procs.sh generated.
//  - the call: gfx-host reads an AArch64-shaped view (x0-x8, v0-v7); the AAPCS32 slots (r0-r3, then the stack; a
//    64-bit argument in an even register pair) are widened into it by each entry point's argument class
//    (gfxhost_a32_sigs.h, gfx-host's table), and r0 / r1 and s0 come back from it. guest_ctx is the Cpu32.
//  - the nested guest call: word arguments in r0-r3 (gfx-host passes at most four), the result from r0
//  - gfx-host is told the guest is ILP32 (GFXHOST_INIT_GUEST_ILP32: 4-byte pointers in guest memory); the guest window
//    region has no write tracking (as the A32 ports had it), the heap region keeps it
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include "gfxhost_a32_sigs.h"
#define NXGLUE_PORT__G2H(a) G2H(a)
#define NXGLUE_PORT__WINDOW_FLAGS 0u
static const char *nxglue_port__nvn_cls[1024];   // (NXGLUE_PORT_NVN_SLOTS) each entry point's AAPCS32 argument class
#define NXGLUE_PORT__NVN_SLOT(i, name) do { \
        if (!(nxglue_port__nvn_cls[i] = gfxhost_a32_class(name))) FATAL("gfx-host: no a32 class for %s\n", name); \
    } while (0)
#include "nxglue_port_nvn.h"
_Static_assert(sizeof nxglue_port__nvn_cls / sizeof nxglue_port__nvn_cls[0] == NXGLUE_PORT_NVN_SLOTS, "one class per slot");

static void nxglue_port__nvn_go(Cpu32 *c, uint32_t i) {
    uint64_t x[9];
    uint8_t v[8 * 16] __attribute__((aligned(16)));
    gfxhost_a32_args(nxglue_port__nvn_cls[i], c->r, (const uint32_t *)G2H(c->r[13]), c->v.s, x, v);
    GfxhostArgs a = {.size = sizeof a, .x = x, .v = v, .stack = NULL, .lr = c->r[14], .fp = c->r[11],
                     .guest_ctx = c, .inst = nxglue_port__nvn};
    if (nxglue_port__nvn_blk[i]) {
        nxrt_block_begin();
        nxglue_port__nvn_p[i](&a);
        kernel_gate_reenter();
    } else nxglue_port__nvn_p[i](&a);
    uint32_t rr[2];
    gfxhost_a32_result(x, v, rr, &c->v.s[0]);
    c->r[0] = rr[0], c->r[1] = rr[1];
}
// a nested AAPCS32 call on this thread's registers: words into r0..r3, the result from r0. The NVN call's own view is
// the copy above (x / v), which guest code cannot touch.
static uint64_t nxglue_port__nh_call_guest(void *hc, void *gc, uint64_t addr, const uint64_t *args, uint32_t n) {
    (void)hc;
    uint32_t a[4] = {0};
    if (n > 4) FATAL("gfx-host: call_guest with %u arguments (an A32 guest takes 4 in registers)\n", n);
    for (uint32_t i = 0; i < n; i++) a[i] = (uint32_t)args[i];
    return guest_call32_args((Cpu32 *)gc, (uint32_t)addr, a, n);
}
// (one entry of each HLE section, so their bounds exist in a port with no host function of its own; never imported)
HLE32_FUNC("<nxglue_port_anchor32>", nxglue_port__anchor32) { (void)c; }
HLE_FUNC("<nxglue_port_anchor>", nxglue_port__anchor) { (void)c; }

// <P>_NVN_STACK_LOG=1 (bring-up; guest-lifter rt32_hle_trace_hook, before every HLE call): NVN calls whose object (r0)
// is on the caller's stack, once per (entry, caller): the object's offset from sp and fp, for the A32 object sizes
// (guest-lifter tools/a32/nvn_sizes.py reads the frames); elsewhere, each object's Initialize / SetDefaults (arrays of
// objects give their stride). Was each A32 port's a32/nvn32.c <P>_NVN_STACK_LOG.
static void nxglue_port__nvn_stack_log(Cpu32 *c, const char *name) {
    static struct { const char *name; uint32_t lr; } seen[4096];
    static int nseen;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    uint32_t o = c->r[0] - c->r[13];
    if (strncmp(name, "nvn", 3)) return;
    if (o >= 0x2000) {
        static _Atomic int nobj;
        size_t n = strlen(name);
        if ((n > 10 && !strcmp(name + n - 10, "Initialize")) || (n > 11 && !strcmp(name + n - 11, "SetDefaults")))
            if (nobj++ < 50000) LOG("[nvnobj] %s %x lr %x\n", name, c->r[0], c->r[14]);
        return;
    }
    pthread_mutex_lock(&mu);   // (slot names are interned: one pointer per slot)
    for (int k = 0; k < nseen; k++) if (seen[k].name == name && seen[k].lr == c->r[14]) { pthread_mutex_unlock(&mu); return; }
    if (nseen < 4096) seen[nseen].name = name, seen[nseen++].lr = c->r[14];
    pthread_mutex_unlock(&mu);
    LOG("[nvnstack] %s sp+%#x fp-%#x lr %x\n", name, o, c->r[11] - c->r[0], c->r[14]);
}
// NxgluePortLink.dispatch_init (NXRT_BOOT_KERNEL_READY): the A32 dispatcher's tables, then the bring-up trace if asked
static void nxglue_port__dispatch32_init(void) {
    dispatch32_init();
    const char *v = nxglue_port_env("NVN_STACK_LOG");
    if (v && *v && *v != '0') rt32_hle_trace_hook = nxglue_port__nvn_stack_log;
}
