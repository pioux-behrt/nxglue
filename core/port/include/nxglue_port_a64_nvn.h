// nxglue port entry, AArch64 guests, r2: the AArch64 half of the library's gfx-host host table and NVN entry points
// (the rest: nxglue_port_nvn.h, shared with AArch32 guests). Included by nxglue_port_a64.h only (it needs the guest CPU:
// compiled in the port's link, layer port-binders).
//  - the call: gfx-host reads the AAPCS64 registers in place (x0-x8, v0-v7, the stack past them)
//  - the nested guest call: an AAPCS64 call on the calling thread's registers
//  - the whole guest window's writes are tracked (4 KB pages; gfx-host GFXHOST_TRACK_OUTSIDE)
// SPDX-License-Identifier: MIT
#pragma once
#define NXGLUE_PORT__G2H(a) ((void *)(uintptr_t)(a))
#define NXGLUE_PORT__WINDOW_FLAGS GFXHOST_MEM_WRITES_TRACKED
#include "nxglue_port_nvn.h"

static void nxglue_port__nvn_go(Cpu *c, uint32_t i) {
    GfxhostArgs a = {.size = sizeof a, .x = c->x, .v = (void *)c->v, .stack = (const uint8_t *)(uintptr_t)c->sp,
                     .lr = c->x[30], .fp = c->x[29], .guest_ctx = c, .inst = nxglue_port__nvn};
    if (nxglue_port__nvn_blk[i]) {
        nxrt_block_begin();
        nxglue_port__nvn_p[i](&a);
        kernel_gate_reenter();
    } else nxglue_port__nvn_p[i](&a);
}
// a nested AAPCS64 call on this thread's registers (gfx-host CONTRACTS 1.9 r20)
static uint64_t nxglue_port__nh_call_guest(void *hc, void *gc, uint64_t addr, const uint64_t *args, uint32_t n) {
    (void)hc;
    Cpu *c = (Cpu *)gc;
    for (uint32_t i = 0; i < n && i < 8; i++) c->x[i] = args[i];
    guest_call(c, addr);
    return c->x[0];
}
// (one entry of the HLE section, so its bounds exist in a port with no HLE_FUNC of its own; never imported)
HLE_FUNC("<nxglue_port_anchor>", nxglue_port__anchor) { (void)c; }
