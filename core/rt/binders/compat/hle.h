// compat/hle.h: HLE_FUNC (guest-lifter's mechanism, section hle_impls; a port unit's: hle_impls_<code>), RT_ON_RESET (the port collects the section
// into NxrtConfig.resets), ENV() over the port's settings lookup (outside the ABI; layer rt-binders).
// The port names its lookup with NXRT_COMPAT_ENV_NAMED (in rt_port.h or -D); default port_env_named.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdlib.h>
#include "rt.h"

#ifndef NXRT_COMPAT_ENV_NAMED
#define NXRT_COMPAT_ENV_NAMED port_env_named
#endif
const char *NXRT_COMPAT_ENV_NAMED(const char *name);
#define ENV(name) ({ static const char *env_v_; static int env_i_; if (!env_i_) { env_v_ = NXRT_COMPAT_ENV_NAMED(name); env_i_ = 1; } env_v_; })

typedef struct { const char *name; HostFn fn; } HleImplEntry;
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
#define HLE_STR2(a) #a
#define HLE_STR(a) HLE_STR2(a)
#define HLE_CAT2(a, b) a##b
#define HLE_CAT(a, b) HLE_CAT2(a, b)
#ifdef __APPLE__
#define HLE_SECTION "__DATA,__hle_impls"
#elif defined(__linux__) && defined(NXGLUE_UNIT)
// a port unit's own rows (ports-in-monorepo U1): the skeleton compiles the unit's files with -DNXGLUE_UNIT=<code>; the
// app registers only the selected unit's section (nxglue_port_inst.h, guest-lifter hle_impl_rows)
#define HLE_SECTION "hle_impls_" HLE_STR(NXGLUE_UNIT)
#elif defined(__linux__)
#define HLE_SECTION "hle_impls"
#else
#define HLE_SECTION ".hle$m"
#endif
#define HLE_FUNC(sym, fn)                                                                   \
    static void fn(Cpu *c);                                                                 \
    __attribute__((used, NX_SECTION_RETAIN_ section(HLE_SECTION))) static const HleImplEntry                   \
        HLE_CAT(hle_entry_, __LINE__) = {sym, fn};                                          \
    static void fn(Cpu *c)

typedef NxrtResetFn ResetFn;
#ifdef __APPLE__
#define RESET_SECTION "__DATA,__rt_reset"
#elif defined(__linux__) && defined(NXGLUE_UNIT)
#define RESET_SECTION "resets_" HLE_STR(NXGLUE_UNIT)   // (a port unit's own reset hooks: nxglue_port_inst.h)
#elif defined(__linux__)
#define RESET_SECTION "resets"
#else
#define RESET_SECTION ".rst$m"
#endif
#define RT_ON_RESET(fn)                                                                     \
    static void fn(void);                                                                   \
    __attribute__((used, section(RESET_SECTION))) static const ResetFn                      \
        HLE_CAT(reset_entry_, fn) = fn;   /* (keyed on the hook name: two headers with a hook on the same line in one TU collided) */\
    static void fn(void)

#define RES_OK 0u
#define MAKE_RESULT(module, desc) ((uint32_t)(module) | ((uint32_t)(desc) << 9))
