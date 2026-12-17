// The guest-lifter binder of core/rt (AArch64 guests): header-only, compiled in the port, outside every archive and
// outside the ABI (layer rt-binders). It maps guest-lifter's runtime hooks (guestlifter/hooks.h section 2) onto the
// library and gives the library its CPU operations (NxrtCpuOps) on guest-lifter's Cpu.
// Use: every port file may include it; exactly one defines NXRT_GUESTLIFTER_DEFINE before it (the hook functions
// and the ops table are defined there). The port then sets NxrtConfig.cpu = nxrt_guestlifter_cpu_ops(),
// NxrtConfig.preempt_word = NXRT_GUESTLIFTER_PREEMPT_WORD and NxrtHost.hle_alloc = nxrt_guestlifter_hle_alloc.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <string.h>
#include "cpu.h"                 // guest-lifter (modules/guest-lifter/include/guestlifter)
#include "hooks.h"
#include "nxglue_platform_names.h"   // (plat_crash_handler_install: compat, the sys-host name)
#include "nxglue_rt.h"

_Static_assert(GUESTLIFTER_ABI == 3, "core/rt binder: written for GUESTLIFTER_ABI 3 (Cpu.gate_flags, rt_gate_*; r21: one runtime for A64 and A32 units)");
_Static_assert(offsetof(Cpu, x) == 0, "core/rt binder: the register view is Cpu.x[0..7]");

// fnprof.c's word: bit 1 asks for kernel_preempt_point at the next function entry (the core gates set it). Generated
// code reads each thread's copy in Cpu.gate_flags (GUESTLIFTER_ABI 2): the ops below keep the copies current
// (preempt_changed = rt_gate_publish after a kernel change; ctx_run / ctx_inherit name the Cpu a host thread runs).
#define NXRT_GUESTLIFTER_PREEMPT_WORD (&g_fnprof)

// guest-lifter runtime functions the binder calls (rt/dispatch_impl.h)
void guest_call(Cpu *c, uint64_t addr);
void rt_print_guest_chain(const Cpu *c);
void *hle_alloc(uint64_t size);

const NxrtCpuOps *nxrt_guestlifter_cpu_ops(void);
void *nxrt_guestlifter_hle_alloc(void *ctx, uint64_t size);

#ifdef NXRT_GUESTLIFTER_DEFINE
// (weak: an app of port units instantiates this binder in every unit; the copies are identical and the link keeps one)
#define NXRT_GL_DEF __attribute__((weak))
// ---- the hooks guest-lifter's code calls (hooks.h section 2; real functions: hooks.h declares them extern)
NXRT_GL_DEF void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) { nxrt_svc(c->x, imm, pc); }
NXRT_GL_DEF uint64_t rt_ticks(void) { return nxrt_ticks(); }
NXRT_GL_DEF void rt_unwind_point(void) { nxrt_unwind_point(); }
NXRT_GL_DEF void kernel_gate_reenter(void) { nxrt_gate_reenter(); }
NXRT_GL_DEF void kernel_preempt_point(void) { nxrt_preempt_point(); }
NXRT_GL_DEF Cpu *kernel_current_cpu(void) { return (Cpu *)nxrt_current_ctx(); }
NXRT_GL_DEF uint64_t loader_find_symbol(const char *name) { return nxrt_symbol(name); }
NXRT_GL_DEF const char *loader_symbol_at(uint64_t addr, uint64_t *offset) { return nxrt_symbol_at(addr, offset); }

// ---- NxrtCpuOps on Cpu
static void nxrt_gl_ctx_init(void *ctx, const NxrtThreadStart *s, NxrtThread *owner) {
    Cpu *c = (Cpu *)ctx;
    memset(c, 0, sizeof *c);
    for (uint32_t i = 0; i < s->nargs && i < 5; i++) c->x[i] = s->args[i];
    c->sp = s->sp;
    c->tpidrro = s->tls;          // the thread's TLS block (IPC messages, the SDK's thread pointer)
    c->pc = s->entry;
    c->thread = owner;
    c->excl_addr = ~0ull;         // (no exclusive monitor)
}
static void nxrt_gl_ctx_run(void *ctx, uint64_t entry) {
    Cpu *c = (Cpu *)ctx, *prev = rt_gate_enter(c);
    guest_call(c, entry);
    rt_gate_enter(prev == c ? NULL : prev);   // (a fiber's function returned: the switch to the next one names it)
}
// Fibers (CONTRACTS 10): what belongs to the thread rather than to one fiber goes on into the context switched to:
// the thread pointers (TPIDR_EL0, TPIDRRO_EL0), the owner, the FP mode and status; a switch clears the monitor.
static void nxrt_gl_ctx_inherit(void *to, const void *from) {
    Cpu *t = (Cpu *)to;
    const Cpu *f = (const Cpu *)from;
    t->tpidr = f->tpidr, t->tpidrro = f->tpidrro, t->thread = f->thread;
    t->fpcr = f->fpcr, t->fpsr = f->fpsr;
    t->excl_addr = ~0ull;
    rt_gate_switch(t);            // (the host thread runs `to` from now: its gate copy)
}
static uint64_t nxrt_gl_ctx_result(const void *ctx) { return ((const Cpu *)ctx)->x[0]; }
static void nxrt_gl_ctx_describe(const void *ctx, NxrtCtxInfo *out) {
    const Cpu *c = (const Cpu *)ctx;
    out->pc = c->pc, out->lr = c->x[30], out->sp = c->sp, out->fp = c->x[29];
}
static void nxrt_gl_ctx_print_chain(const void *ctx) { rt_print_guest_chain((const Cpu *)ctx); }
// Per guest host thread: the alternate signal stack, and FPCR 0 (round to nearest, no flush-to-zero, as a fresh
// Horizon thread starts): a host thread inherits its creator's FPCR, and guest code may have changed it (every
// port kernel did this, census 14/14).
static void nxrt_gl_thread_enter(void) { plat_crash_handler_install(); rt_set_fpcr(0); }
#ifndef NXRT_GUESTLIFTER_THREAD_LEAVE
#define NXRT_GUESTLIFTER_THREAD_LEAVE()   // a port with an uninstall call defines this (the stack is freed at thread end)
#endif
static void nxrt_gl_thread_leave(void) { rt_gate_thread_leave(); NXRT_GUESTLIFTER_THREAD_LEAVE(); }
// (r7) GetThreadContext3: the Cpu struct as it stands at the safe point the thread stopped at. With REGS=lazy the
// struct holds the arguments, sp, x29/x30 at calls and everything at SVCs; values that live in C locals are reported by
// the kernel's host stack harvest instead (src/kernel/suspend.c).
static void nxrt_gl_ctx_regs(const void *ctx, NxrtCtxRegs *out) {
    const Cpu *c = (const Cpu *)ctx;
    memcpy(out->x, c->x, sizeof out->x);
    out->sp = c->sp, out->pc = c->pc, out->tpidr = c->tpidr;
    out->pstate = (uint32_t)c->nzcv, out->fpcr = (uint32_t)c->fpcr, out->fpsr = (uint32_t)c->fpsr;
    memcpy(out->v, c->v, sizeof out->v);
}
static const NxrtCpuOps nxrt_gl_ops = {
    sizeof(NxrtCpuOps), NXGLUE_ABI, sizeof(Cpu), _Alignof(Cpu),
    nxrt_gl_ctx_init, nxrt_gl_ctx_run, nxrt_gl_ctx_inherit, nxrt_gl_ctx_describe, nxrt_gl_ctx_print_chain,
    nxrt_gl_thread_enter, nxrt_gl_thread_leave, nxrt_gl_ctx_result, rt_gate_publish, nxrt_gl_ctx_regs,
};
NXRT_GL_DEF const NxrtCpuOps *nxrt_guestlifter_cpu_ops(void) { return &nxrt_gl_ops; }
NXRT_GL_DEF void *nxrt_guestlifter_hle_alloc(void *ctx, uint64_t size) { (void)ctx; return hle_alloc(size); }
#endif
