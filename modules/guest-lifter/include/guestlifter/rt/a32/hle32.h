// guest-lifter src/a32 (arch = a32, CONTRACTS r5 draft): host functions for guest symbols of an AArch32 game
// (src/a32/dispatch32.c) and the A32 calls into guest code. Origin: MANIFEST.sha256 (MIT).
// SPDX-License-Identifier: MIT
//
// The port's runtime headers come from its include path, as for src/dispatch.c (CONTRACTS section 2): rt.h gives
// LOG / FATAL, HLE32_BASE / HLE32_SIZE, GUEST32_LO / GUEST32_HI, HLE32_HEAP / HLE32_HEAP_SIZE (the A32 layout, r21: the
// runtime also holds the A64 layer, which uses the A64 names), Module / loader_*, HostFn and the AArch64 Cpu (cpu.h, the
// view HLE32_VIA64 bodies and the SVC handlers read).
#pragma once
#include <stddef.h>
#include <string.h>

#include "rt.h"
#include "cpu32_state.h"
#include "guest32.h"

typedef void (*HostFn32)(Cpu32 *c);
typedef struct { const char *name; HostFn32 fn; } Hle32Impl;

// HLE32_FUNC("mangled A32 symbol", fn) { ... c->r[0] ... }: binds a guest import (or a function on the profile's hle
// list, e.g. src/a32/hle32_symbols.txt) to a host function on the A32 register file. AAPCS32: word arguments in r0-r3,
// then the stack (HA_STACK(k): the k-th word at the call's sp); 64-bit arguments in an even register pair; results in r0
// (and r1); floats in s0-s15 (hard-float).
#ifdef __APPLE__
#define HLE32_SECTION "__DATA,__hle32_impls"
#elif defined(__linux__) && defined(NXGLUE_UNIT)
#define HLE32_STR2(a) #a
#define HLE32_STR(a) HLE32_STR2(a)
#define HLE32_SECTION "hle32_impls_" HLE32_STR(NXGLUE_UNIT)   // (a port unit's own rows, r17: hle32_impl_rows)
#elif defined(__linux__)
#define HLE32_SECTION "hle32_impls"
#else
#define HLE32_SECTION ".h32$m"
#endif
// NX_SECTION_RETAIN_: clang (zig cc) links with --gc-sections and drops a section only __start_/__stop_ name; retain
// (SHF_GNU_RETAIN) keeps it. GCC + GNU ld never dropped them, and old binutils warn on retain: clang only.
#ifndef NX_SECTION_RETAIN_
#if defined(__clang__) && defined(__has_attribute)
#if __has_attribute(retain) && !defined(_WIN32)
#define NX_SECTION_RETAIN_ retain,
#endif
#endif
#ifndef NX_SECTION_RETAIN_
#define NX_SECTION_RETAIN_
#endif
#endif
#define HLE32_CAT2(a, b) a##b
#define HLE32_CAT(a, b) HLE32_CAT2(a, b)
#define HLE32_FUNC(sym, fn)                                                                 \
    static void fn(Cpu32 *c);                                                               \
    __attribute__((used, NX_SECTION_RETAIN_ section(HLE32_SECTION))) static const Hle32Impl                    \
        HLE32_CAT(hle32_entry_, __LINE__) = {sym, fn};                                      \
    static void fn(Cpu32 *c)

#define HA_STACK(k) (*(const uint32_t *)G2H(c->r[13] + 4u * (k)))
#define HA_PTR(i) G2H(c->r[(i)])
#define HA_RET64(v) do { uint64_t v_ = (v); c->r[0] = (uint32_t)v_; c->r[1] = (uint32_t)(v_ >> 32); } while (0)

// HLE32_VIA64(c, fn, n): runs an A64 host body (HLE_FUNC fn) for the A32 game: the first n word arguments (r0-r3,
// then the stack) as x0..x(n-1), lr as x30, the 32-bit result back in r0 (a 64-bit one in r0:r1). Only for bodies that
// read and write plain data through their pointers (the guest window is at host 0, so a guest address is the host
// one) - not for those that store pointers or call guest code: those get their own HLE32_FUNC.
static inline void hle32_via64(Cpu32 *c, HostFn fn, unsigned n) {
    Cpu x;
    memset(&x, 0, offsetof(Cpu, v));
    for (unsigned i = 0; i < n && i < 8; i++) x.x[i] = i < 4 ? c->r[i] : HA_STACK(i - 4);
    x.x[30] = c->r[14];
    x.sp = c->r[13];
    fn(&x);
    c->r[0] = (uint32_t)x.x[0];
    c->r[1] = (uint32_t)(x.x[0] >> 32);
}
#define HLE32_VIA64(sym, fn64, n) HLE32_FUNC(sym, HLE32_CAT(fn64, _a32)) { hle32_via64(c, fn64, n); }

HostFn32 hle32_lookup_impl(const char *name);
void hle32_impl_rows(const void *start, const void *stop);   // r17: the selected port unit's own rows
uint32_t hle32_register(const char *name, HostFn32 fn);  // its fake guest address (HLE32_BASE + 16 * i)
// zeroed guest-visible memory in the A32 HLE heap (HLE32_HEAP), 64-byte steps; given back by a reset only (r21: the
// A64 hle_alloc's heap is the A64 layout's)
void *hle32_alloc(uint64_t size);

void dispatch32_init(void);
GuestFn32 dispatch32_lookup(uint32_t addr);
void guest_call32(Cpu32 *c, uint32_t addr);
uint32_t guest_call32_args(Cpu32 *c, uint32_t addr, const uint32_t *args, uint32_t n);
void rt32_print_guest_chain(const Cpu32 *c);

// ---- provided by the PORT (hooks.h; its A32 binder)
// the calling guest thread's A32 register file (NULL off guest threads); kernel_current_cpu() is the same thread's
// AArch64-shaped Cpu, the view rt32_svc (src/a32/svc32.c) fills for the port's rt_svc
Cpu32 *kernel_current_cpu32(void);
Cpu *kernel_current_cpu(void);
void kernel_gate_reenter(void);
void rt_unwind_point(void);
const char *ct_env(const char *suffix);
// optional (weak NULL in src/a32/dispatch32.c): called before every HLE call with the slot's name (bring-up traces,
// e.g. a port's NVN object-size log); one predictable branch per HLE call when unset
extern void (*rt32_hle_trace_hook)(Cpu32 *c, const char *name);
// the A32 HLE slot's name at a fake address (NULL if none): rt/a32/dispatch32_impl.h (r21; hle_slot_name is the A64 one)
const char *hle32_slot_name(uint64_t addr);
// src/a32/fnprof32.c: the A32 entry watches of src/fnprof.c's fnprof_hit (<PREFIX>_A32_WATCH, _A32_MEMWATCH)
void fnprof32_hit(uint64_t addr, uint64_t lr);
