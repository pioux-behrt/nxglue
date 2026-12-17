// compat/rt.h: the old runtime header's names over core/rt, for port files and guest-lifter's dispatch.c / fnprof.c
// until they move to the library names (outside the ABI; layer rt-binders). Put core/rt/binders/compat first on the
// include path. Port-only declarations of the old rt.h (window loop, quit, reboot request, romfs folder, the port's
// own build checks) go in rt_port.h, included at the end when it exists: the port skeleton generates it (mk/nxglue-port.mk:
// module bases, GAME_* tags), or a port keeps its own.
// Not here on purpose: g_klock and kernel_signal (edit those lines: nxrt_event_signal, or a lock of the file's own).
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

#include "cpu.h"
#include "nxglue_platform_names.h"   // (the plat_* names; was each port's platform.h)
#include "nxglue_rt.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define FATAL(...) (fprintf(stderr, "FATAL: " __VA_ARGS__), rt_fatal_trace())

// ---- the address layout. The NXRT_LAYOUT_A32 preset's numbers have their own names in every file (r21: one
// guest-lifter runtime serves A64 and A32 units, and its A32 layer uses these); GUEST_LO ... HEAP_MAX are this file's
// guest kind's: the NXRT_LAYOUT_A64 preset's, or with GUESTLIFTER_A32 (an A32 unit's code) the A32 ones. The profile's
// layout must be that preset.
#define GUEST32_LO      0x00200000ull   // (32-bit guests: the 4 GB guest window at host address 0)
#define GUEST32_HI      0x100000000ull
#define HLE32_BASE      0x08000000ull
#define HLE32_SIZE      0x00100000ull
#define TLS32_BASE      0x08200000ull
#define TLS32_SIZE      0x00100000ull
#define HLE32_HEAP      0x08400000ull
#define HLE32_HEAP_SIZE 0x07C00000ull
#define ALIAS32_BASE    0xE0000000ull
#define ALIAS32_SIZE    0x10000000ull
#define HEAP32_BASE     0x10000000ull
#define HEAP32_MAX      0xD0000000ull
#if !defined(NXRT_COMPAT_CUSTOM_LAYOUT) && defined(GUESTLIFTER_A32)
#define GUEST_LO      GUEST32_LO
#define GUEST_HI      GUEST32_HI
#define HLE_BASE      HLE32_BASE
#define HLE_SIZE      HLE32_SIZE
#define TLS_BASE      TLS32_BASE
#define TLS_SIZE      TLS32_SIZE
#define HLE_HEAP      HLE32_HEAP
#define HLE_HEAP_SIZE HLE32_HEAP_SIZE
#define ALIAS_BASE    ALIAS32_BASE
#define ALIAS_SIZE    ALIAS32_SIZE
#define HEAP_BASE     HEAP32_BASE
#define HEAP_MAX      HEAP32_MAX
#elif !defined(NXRT_COMPAT_CUSTOM_LAYOUT)
#define GUEST_LO      0x7000000000ull
#define GUEST_HI      0x7320000000ull
#define HLE_BASE      0x7080000000ull
#define HLE_SIZE      0x0000100000ull
#define TLS_BASE      0x7090000000ull
#define TLS_SIZE      0x0000100000ull
#define HLE_HEAP      0x7092000000ull
#define HLE_HEAP_SIZE 0x000E000000ull
#define ALIAS_BASE    0x7100000000ull
#define ALIAS_SIZE    0x0100000000ull
#define HEAP_BASE     0x7240000000ull
#define HEAP_MAX      0x00D0000000ull
#endif

// ---- loader: Module is NxrtModule (its byte size is `bytes`; `size` is the struct's size prefix)
typedef NxrtModule Module;
static inline Module *nxrt_compat_modules_(void) { return (Module *)(uintptr_t)nxrt_modules(NULL); }
static inline int nxrt_compat_nmodules_(void) { uint32_t n = 0; nxrt_modules(&n); return (int)n; }
#define g_modules (nxrt_compat_modules_())
#define g_nmodules (nxrt_compat_nmodules_())
static inline Module *loader_module(const char *name) { return (Module *)(uintptr_t)nxrt_module(name); }
uint64_t loader_find_symbol(const char *name);                   // (the binder defines these two)
const char *loader_symbol_at(uint64_t addr, uint64_t *offset);

// ---- dispatch.c (guest-lifter)
typedef void (*HostFn)(Cpu *c);
void dispatch_init(void);
GuestFn dispatch_lookup(uint64_t addr);
uint64_t hle_register(const char *name, HostFn fn);
HostFn hle_lookup_impl(const char *name);
void hle_impl_rows(const void *start, const void *stop);   // the selected port unit's own HLE rows (guest-lifter r17)
void hle_override(uint64_t guest_addr, HostFn fn, const char *name);
void rt_fatal_trace(void) __attribute__((noreturn));
void rt_print_guest_chain(const Cpu *c);
void crash_handler_install(void);
void guest_call(Cpu *c, uint64_t addr);
uint64_t guest_sym(const char *name);
void *hle_alloc(uint64_t size);

// ---- kernel
typedef NxrtThread KThread;
static inline void kernel_block_begin(void) { nxrt_block_begin(); }
void kernel_gate_reenter(void);                                  // (binder)
void kernel_preempt_point(void);                                 // (binder)
Cpu *kernel_current_cpu(void);                                   // (binder)
static inline uint32_t kernel_current_thread_handle(void) { NxrtThread *t = nxrt_thread_current(); return t ? nxrt_thread_handle(t) : 0; }
static inline void kernel_stop_threads(void (*idle)(void)) { (void)nxrt_stop_threads(idle); }
static inline void kernel_reset(void) { nxrt_reset(); }
#define g_rt_unwind nxrt_unwind_flag
void rt_unwind_point(void);                                      // (binder)
extern volatile int g_fnprof;

#if defined(__has_include)
#if __has_include("rt_port.h")
#include "rt_port.h"
#endif
#endif
