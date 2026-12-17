// The guest-lifter binder of core/rt for AArch32 guests (guest-lifter arch = a32, its src/a32 runtime layer):
// header-only, compiled in the port, outside every archive and outside the ABI (layer rt-binders), as
// nxglue_rt_guestlifter.h is for AArch64 guests. It maps guest-lifter's runtime hooks (hooks.h section 2 and its
// GUESTLIFTER_A32 list) onto the library and gives the library its CPU operations (NxrtCpuOps) on a context that holds
// the thread's A32 register file (Cpu32, what generated code runs on) and its AArch64-shaped view (Cpu, what
// src/a32/svc32.c fills for an SVC and what HLE32_VIA64 / diagnostics read).
// SVC path (per SVC, hot): generated code -> rt32_svc (guest-lifter src/a32/svc32.c: the 32-bit SVC ABI's register
// pairs and moved arguments into the Cpu view, the one implementation of that table) -> rt_svc (here) -> nxrt_svc on
// the view's x[0..7] -> svc32.c copies the results back. The same two copies the port kernels did; no new work.
// Use: exactly one port file defines NXRT_GUESTLIFTER32_DEFINE before including it. The port then sets
// NxrtConfig.cpu = nxrt_guestlifter32_cpu_ops(), NxrtConfig.preempt_word = NXRT_GUESTLIFTER_PREEMPT_WORD,
// NxrtHost.hle_alloc = nxrt_guestlifter32_hle_alloc, NxrtHost.host_symbol = nxrt_guestlifter32_host_symbol and
// NxrtHost.stub_symbol = nxrt_guestlifter32_stub_symbol (imports: src/a32's HLE32 table first, else a logging stub),
// and a profile with guest_bits 32 and NXRT_LAYOUT_A32 (the 4 GB guest window at host address 0).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <string.h>
#include "cpu.h"                 // guest-lifter (modules/guest-lifter/include/guestlifter)
#include "cpu32_state.h"         // (include/guestlifter/a32)
#include "hooks.h"
#include "nxglue_platform_names.h"   // (plat_crash_handler_install: compat, the sys-host name)
#include "nxglue_rt.h"

#ifndef GUESTLIFTER_A32
#error "core/rt A32 binder: build with guest-lifter's GUESTLIFTER_RT_CFLAGS (arch = a32: -DGUESTLIFTER_A32=1)"
#endif
_Static_assert(GUESTLIFTER_ABI == 3, "core/rt A32 binder: written for GUESTLIFTER_ABI 3 (one runtime for A64 and A32 units: hle32_alloc; Cpu32 entries read g_fnprof itself: no gate copy)");
_Static_assert(offsetof(Cpu, x) == 0, "core/rt A32 binder: the register view is Cpu.x[0..7]");

#ifndef NXRT_GUESTLIFTER_PREEMPT_WORD
#define NXRT_GUESTLIFTER_PREEMPT_WORD (&g_fnprof)   // fnprof.c's word (bit 1: kernel_preempt_point at the next entry)
#endif

// One guest thread's context (NxrtCpuOps.ctx_size): the AArch64-shaped view of the thread first, then its A32 register
// file (generated code's Cpu32 *). The view first (guest-lifter r21, owner 12-13: one app holds A64 and A32 units): the
// context pointer is the Cpu * in both binders, so their kernel_current_cpu (weak, the link keeps one) are the same function.
typedef struct NxrtGl32Ctx {
    Cpu a64;
    Cpu32 a32;
} NxrtGl32Ctx;
_Static_assert(offsetof(NxrtGl32Ctx, a64) == 0, "core/rt A32 binder: the context starts with its Cpu view (kernel_current_cpu)");

// guest-lifter runtime functions the binder calls (src/a32/dispatch32.c, src/dispatch.c)
void guest_call32(Cpu32 *c, uint32_t addr);
void rt32_print_guest_chain(const Cpu32 *c);
void *hle32_alloc(uint64_t size);
typedef void (*NxrtGl32HostFn)(Cpu32 *c);
NxrtGl32HostFn hle32_lookup_impl(const char *name);
void hle32_impl_rows(const void *start, const void *stop);
uint32_t hle32_register(const char *name, NxrtGl32HostFn fn);

const NxrtCpuOps *nxrt_guestlifter32_cpu_ops(void);
void *nxrt_guestlifter32_hle_alloc(void *ctx, uint64_t size);
uint64_t nxrt_guestlifter32_host_symbol(void *ctx, const char *name);
uint64_t nxrt_guestlifter32_stub_symbol(void *ctx, const char *name);

#ifdef NXRT_GUESTLIFTER32_DEFINE
// (weak: an app of port units instantiates this binder in every unit; the copies are identical and the link keeps one)
#ifndef NXRT_GL_DEF
#define NXRT_GL_DEF __attribute__((weak))
#endif
// ---- the hooks guest-lifter's code calls (hooks.h; real functions)
NXRT_GL_DEF void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) { nxrt_svc(c->x, imm, pc); }   // (from src/a32/svc32.c rt32_svc)
NXRT_GL_DEF uint64_t rt_ticks(void) { return nxrt_ticks(); }
NXRT_GL_DEF void rt_unwind_point(void) { nxrt_unwind_point(); }
NXRT_GL_DEF void kernel_gate_reenter(void) { nxrt_gate_reenter(); }
NXRT_GL_DEF void kernel_preempt_point(void) { nxrt_preempt_point(); }
NXRT_GL_DEF Cpu32 *kernel_current_cpu32(void) { NxrtGl32Ctx *x = (NxrtGl32Ctx *)nxrt_current_ctx(); return x ? &x->a32 : NULL; }
NXRT_GL_DEF Cpu *kernel_current_cpu(void) { return (Cpu *)nxrt_current_ctx(); }   // (= &ctx->a64: the A64 binder's, same body)
NXRT_GL_DEF uint64_t loader_find_symbol(const char *name) { return nxrt_symbol(name); }
NXRT_GL_DEF const char *loader_symbol_at(uint64_t addr, uint64_t *offset) { return nxrt_symbol_at(addr, offset); }

// ---- NxrtCpuOps on NxrtGl32Ctx
// AAPCS32: r0-r3 carry the first four word arguments, a fifth goes on the stack (8-byte aligned); TLS is TPIDRURO.
static void nxrt_gl32_ctx_init(void *ctx, const NxrtThreadStart *s, NxrtThread *owner) {
    NxrtGl32Ctx *x = (NxrtGl32Ctx *)ctx;
    memset(x, 0, sizeof *x);
    Cpu32 *c = &x->a32;
    uint32_t sp = (uint32_t)(s->sp & ~7ull);
    for (uint32_t i = 0; i < s->nargs && i < 4; i++) c->r[i] = (uint32_t)s->args[i];
    if (s->nargs > 4) {
        sp -= 8;
        uint32_t a4 = (uint32_t)s->args[4];
        memcpy(nxrt_g2h(sp), &a4, 4);
    }
    c->r[13] = sp;
    c->tpidruro = (uint32_t)s->tls;   // the thread's TLS block (IPC messages, the SDK's thread pointer)
    c->pc = (uint32_t)s->entry;
    c->thread = owner;
    c->excl_addr = ~0u;               // (no exclusive monitor)
    x->a64.tpidrro = s->tls;          // the view: the same thread, for SVC handlers and diagnostics
    x->a64.sp = sp;
    x->a64.pc = s->entry;
    x->a64.thread = owner;
    x->a64.excl_addr = ~0ull;
}
static void nxrt_gl32_ctx_run(void *ctx, uint64_t entry) { guest_call32(&((NxrtGl32Ctx *)ctx)->a32, (uint32_t)entry); }
// Fibers (CONTRACTS 10): the thread pointers, the owner and the FP mode go on into the context switched to; a switch
// clears the monitor.
static void nxrt_gl32_ctx_inherit(void *to, const void *from) {
    NxrtGl32Ctx *t = (NxrtGl32Ctx *)to;
    const NxrtGl32Ctx *f = (const NxrtGl32Ctx *)from;
    t->a32.tpidruro = f->a32.tpidruro, t->a32.tpidrurw = f->a32.tpidrurw, t->a32.thread = f->a32.thread;
    t->a32.fpscr = f->a32.fpscr;
    t->a32.excl_addr = ~0u;
    t->a64.tpidrro = f->a64.tpidrro, t->a64.thread = f->a64.thread;
    t->a64.excl_addr = ~0ull;
}
static uint64_t nxrt_gl32_ctx_result(const void *ctx) { return ((const NxrtGl32Ctx *)ctx)->a32.r[0]; }
static void nxrt_gl32_ctx_describe(const void *ctx, NxrtCtxInfo *out) {
    const Cpu32 *c = &((const NxrtGl32Ctx *)ctx)->a32;
    out->pc = c->pc, out->lr = c->r[14], out->sp = c->r[13], out->fp = c->r[11];
}
static void nxrt_gl32_ctx_print_chain(const void *ctx) { rt32_print_guest_chain(&((const NxrtGl32Ctx *)ctx)->a32); }
// Per guest host thread: the alternate signal stack, and the host FP mode reset (round to nearest, no flush-to-zero)
static void nxrt_gl32_thread_enter(void) { plat_crash_handler_install(); rt_set_fpcr(0); }
#ifndef NXRT_GUESTLIFTER_THREAD_LEAVE
#define NXRT_GUESTLIFTER_THREAD_LEAVE()
#endif
static void nxrt_gl32_thread_leave(void) { NXRT_GUESTLIFTER_THREAD_LEAVE(); }
// (r7) GetThreadContext3 for an A32 guest: r0-r14 in x[0..14], pc in x[15] and pc, d0-d31 in v[0..31]
static void nxrt_gl32_ctx_regs(const void *ctx, NxrtCtxRegs *out) {
    const Cpu32 *c = &((const NxrtGl32Ctx *)ctx)->a32;
    for (int i = 0; i < 15; i++) out->x[i] = c->r[i];
    out->x[15] = c->pc;
    out->sp = c->r[13], out->pc = c->pc, out->tpidr = c->tpidruro;
    out->pstate = c->nzcv, out->fpcr = c->fpscr;
    memcpy(out->v, c->v.d, sizeof c->v.d);
}
static const NxrtCpuOps nxrt_gl32_ops = {
    sizeof(NxrtCpuOps), NXGLUE_ABI, sizeof(NxrtGl32Ctx), _Alignof(NxrtGl32Ctx),
    nxrt_gl32_ctx_init, nxrt_gl32_ctx_run, nxrt_gl32_ctx_inherit, nxrt_gl32_ctx_describe, nxrt_gl32_ctx_print_chain,
    nxrt_gl32_thread_enter, nxrt_gl32_thread_leave, nxrt_gl32_ctx_result,
    NULL,   // preempt_changed (r6): Cpu32 has no gate copy, its entries read g_fnprof itself
    nxrt_gl32_ctx_regs,
};
NXRT_GL_DEF const NxrtCpuOps *nxrt_guestlifter32_cpu_ops(void) { return &nxrt_gl32_ops; }
NXRT_GL_DEF void *nxrt_guestlifter32_hle_alloc(void *ctx, uint64_t size) { (void)ctx; return hle32_alloc(size); }   // (the A32 HLE heap, below 4 GB)
// imports: a host implementation (src/a32's HLE32 table, the port's HLE32_FUNC bindings included) wins over the guest
// SDK's; an import nothing defines gets a logging stub (hle32_register with no body)
NXRT_GL_DEF uint64_t nxrt_guestlifter32_host_symbol(void *ctx, const char *name) {
    (void)ctx;
    NxrtGl32HostFn impl = hle32_lookup_impl(name);
    return impl ? hle32_register(name, impl) : 0;
}
NXRT_GL_DEF uint64_t nxrt_guestlifter32_stub_symbol(void *ctx, const char *name) { (void)ctx; return hle32_register(name, NULL); }
#endif
