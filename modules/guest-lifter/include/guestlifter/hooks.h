// guestlifter/hooks.h: what a port provides to guest-lifter's generated code and runtime (CONTRACTS.md r0, section 2).
// SPDX-License-Identifier: MIT
//
// r0 (LH0) state: the imported files (cpu.h, rt/dispatch_impl.h, rt/fnprof_impl.h) are byte-identical to the v021 import and do
// not include this header yet; they reach these symbols through the port's own runtime headers (rt.h, hle.h,
// gamelib.h; since shape port-skeleton the plat_* names come from core/rt compat nxglue_platform_names.h and ct_env from
// this header, no port file), found on the port's include path. This header is the written contract: `make
// contract-check PORT=<port>` compiles dispatch.c and fnprof.c with `-include hooks.h` against the port's headers,
// so a port declaration that drifts from these is a compile error. LH1 moves dispatch.c/fnprof.c onto this header
// (env prefix through guestlifter_env, no ct_env.h).
#ifndef GUESTLIFTER_HOOKS_H
#define GUESTLIFTER_HOOKS_H

#include <stdbool.h>
#include <stdint.h>

#define GUESTLIFTER_ABI 3  // Cpu layout (cpu.h) + these hooks; a change bumps it. 3 (r21): one guest-kind-neutral runtime for A64 and A32 units (hle32_slot_name, hle32_alloc, kernel_current_cpu32 optional; Cpu layout unchanged); 2 (L2, r15): Cpu.gate_flags at 344 read by FN_ENTER / FN_ENTER_L / LOOP_EDGE, the rt_gate_* functions; 1 (LH1): cpu.h excl_val_hi at 336, cas8..64, cas128, ldx128, stx128

struct Cpu;

// ---- called by generated code (declared in cpu.h; defined by guest-lifter or the port as noted)
void rt_dispatch(struct Cpu *c);                                       // rt/dispatch_impl.h: call the function at c->pc
void rt_udf(struct Cpu *c, uint64_t pc) __attribute__((noreturn));     // rt/dispatch_impl.h: undefined/unsupported insn
void rt_brk(struct Cpu *c, uint32_t imm, uint64_t pc) __attribute__((noreturn));  // rt/dispatch_impl.h
void rt_cold_miss(struct Cpu *c, uint64_t addr) __attribute__((noreturn));  // rt/dispatch_impl.h: a pruned function's trap stub (r9)
void rt_sj_catch(struct Cpu *c);                                       // rt/sjlj_impl.h: a guest longjmp to a live setjmp site (r20)
//   gl_sj_buf *rt_sj_begin(Cpu *, uint64_t ret, uint64_t gsp, const void *hframe)   rt/sjlj_impl.h: a setjmp call site (r20; cpu.h)
void rt_svc(struct Cpu *c, uint32_t imm, uint64_t pc);                 // PORT (or sys-host): supervisor call
uint64_t rt_ticks(void);                                               // PORT: the guest CNTVCT_EL0 value
extern volatile int g_fnprof;                                          // rt/fnprof_impl.h (FN_ENTER)
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0);              // rt/fnprof_impl.h

// ---- the gate copy (ABI 2): rt/fnprof_impl.h keeps Cpu.gate_flags of every running guest thread equal to g_fnprof.
// Called by the core/rt binder (or a port's own kernel); a64 Cpu only (Cpu32 entries read g_fnprof itself).
void rt_gate_publish(void);                    // after a change of g_fnprof: copy it into every thread's current Cpu
struct Cpu *rt_gate_enter(struct Cpu *c);      // c runs on this host thread from now (returns the one it replaces)
void rt_gate_switch(struct Cpu *c);            // a fiber switch: c runs on this host thread from now
void rt_gate_thread_leave(void);               // the host thread ends: forget it

// ---- called by rt/dispatch_impl.h and rt/fnprof_impl.h, provided by the PORT
const char *ct_env(const char *suffix);       // <PREFIX>_<suffix> knob or NULL (r0 name; LH1: guestlifter_env)
struct Cpu *kernel_current_cpu(void);         // the calling guest thread's Cpu
void kernel_preempt_point(void);              // fnprof.c: a function entry while a higher-priority thread waits
void kernel_gate_reenter(void);               // dispatch.c: take the core back after HLE
void rt_unwind_point(void);                   // dispatch.c: unwind a guest thread when a reboot stops it
extern void (*rt_rumble_stop_hook)(bool fatal);  // dispatch.c fatal path; optional (weak NULL in dispatch.c)
extern void (*rt_thread_name_hook)(const char *name);  // dispatch.c debug watch thread; optional (weak NULL in dispatch.c)
uint64_t loader_find_symbol(const char *name);
const char *loader_symbol_at(uint64_t addr, uint64_t *offset);
void plat_commit(uint64_t addr, uint64_t size);
int plat_protect(uint64_t addr, uint64_t size, int prot);
const char *plat_symbol(uint64_t pc, uint64_t *offset);
void plat_print_backtrace(void);
void plat_fatal_notice(void);
void plat_crash_handler_install(void);
#ifdef GUESTLIFTER_NCE  // (CONTRACTS r3 draft, not in force: NCE, mk EXEC=native on aarch64 Linux)
void rt_hle_call(struct Cpu *c, uint32_t slot);  // rt/dispatch_impl.h (every build): an HLE call, lifted or native
void rt_hook_call(struct Cpu *c, uint32_t id);   // rt/dispatch_impl.h: a replace hook (rt/nce nce_hook_replace)
void rt_kick_point(void);                        // PORT: preemption + reboot safe point (rt/nce kick)
extern __thread int rt_native_thread;            // rt/dispatch_impl.h: set by the port in a native guest thread
extern uint64_t rt_nce_return;                   // rt/dispatch_impl.h: a return thunk, set by the port after patching
#endif
// ---- the A32 runtime layer rt/a32 (CONTRACTS r5; every runtime since r21: one runtime serves A64 and A32 units)
struct Cpu32;
// rt/a32 provides (generated A32 code calls the first five; cpu32_state.h / cpu32.h declare them):
void rt32_dispatch(struct Cpu32 *c);                                    // rt/a32/dispatch32_impl.h
void rt32_udf(struct Cpu32 *c, uint32_t pc) __attribute__((noreturn));  // rt/a32/dispatch32_impl.h
void rt32_brk(struct Cpu32 *c, uint32_t imm, uint32_t pc) __attribute__((noreturn));  // rt/a32/dispatch32_impl.h
void rt32_svc(struct Cpu32 *c, uint32_t imm, uint32_t pc);              // rt/a32/svc32_impl.h: A32 regs -> rt_svc(Cpu *) -> back
//   jmp_buf *rt32_setjmp_begin(Cpu32 *)                                   rt/a32/sjlj32_impl.h (RT32_SETJMP; + longjmp, __cxa_throw)
//   hle_longjmp, hle___udivsi3, hle___aeabi_uidiv, hle___umodsi3, hle___udivmodsi4   (rt/a32/hle32_symbols.txt names)
//   dispatch32_init, dispatch32_lookup, guest_call32, guest_call32_args, hle32_lookup_impl, hle32_register,
//   hle32_slot_name, hle32_alloc, rt32_print_guest_chain, fnprof32_hit    (rt/a32/hle32.h)
// the PORT's A32 binder provides, besides section 2's list (rt_svc gets the AArch64-shaped Cpu of kernel_current_cpu(),
// and an app's A64 and A32 binders define kernel_current_cpu alike: the thread's context starts with that Cpu):
// kernel_current_cpu32: the calling guest thread's A32 register file (NULL off guest threads). Optional since r21 (the
// runtime refers to it weakly): an app with no A32 unit has none, and the A32 layer then never runs.
struct Cpu32 *kernel_current_cpu32(void);
//   rt.h: GUEST32_LO / GUEST32_HI (the A32 guest window, identity at host 0), HLE32_BASE / HLE32_SIZE, HLE32_HEAP /
//   HLE32_HEAP_SIZE (the NXRT_LAYOUT_A32 numbers, next to the A64 ones), the 32-bit loader binding imports with
//   hle32_register; the HLE32_FUNC section "hle32_impls" (its own bindings: services, NVN)
extern void (*rt32_hle_trace_hook)(struct Cpu32 *c, const char *name);  // optional (weak NULL in rt/a32/dispatch32_impl.h)
// Typed through the port's headers (not redeclared here):
//   rt.h       Module g_modules[]; int g_nmodules; Module *loader_module(const char *); LOG(...); FATAL(...)
//   gamelib.h  const GameLibTables *gamelib_tables(void), const GameLibTables32 *gamelib32_tables(void) (A32 tables)
//              (the generated <module>_fn_addrs/_fn_ptrs/_fn_count)
//   hle.h      HleImplEntry {name, fn} in section HLE_SECTION ("hle_impls": __start_/__stop_hle_impls)

#endif
