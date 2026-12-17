// nn::os fibers as host functions on core/rt's fibers (CONTRACTS 10), for guest-lifter ports (layer rt-binders,
// header-only, outside the ABI). The SDK's SwitchToFiber swaps the guest register context and stack in assembly,
// which lifted code ("a guest return is a C return") cannot follow, so the four calls a game imports are host
// functions: InitializeFiber, FinalizeFiber, SwitchToFiber, GetCurrentFiber. The guest FiberType address is the
// fiber's key. The profile needs NXRT_F_FIBERS; without it the first call stops with a message naming the flag.
// Two forms:
//  - table mode (NXRT_GL_FIBERS_ROWS_TABLE defined before the include; the port entry's form, shape sdk-rows-2 g):
//    no HLE section rows; nxrt_gl_fibers__symbol(name) answers the four names, and the entry asks it only when the
//    port's .rt.flags has NXRT_F_FIBERS (a port without the flag sees no fiber rows at all). A port's own rows win.
//  - section mode (default): the four rows in the HLE section, for a port file that includes this header.
// Use: include in exactly one file after hle.h (compat) and nxglue_rt_guestlifter.h.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>
#include <string.h>
#include "nxglue_rt.h"

#define NXRT_GL_FIBER_SYM_INIT "_ZN2nn2os15InitializeFiberEPNS0_9FiberTypeEPFS2_PvES3_S3_mi"
#define NXRT_GL_FIBER_SYM_FINI "_ZN2nn2os13FinalizeFiberEPNS0_9FiberTypeE"
#define NXRT_GL_FIBER_SYM_SWITCH "_ZN2nn2os13SwitchToFiberEPNS0_9FiberTypeE"
#define NXRT_GL_FIBER_SYM_CURRENT "_ZN2nn2os15GetCurrentFiberEv"

static void nxrt_gl_fiber_fail(const char *what, uint64_t fiber, NxrtErr e) {
    char m[192];
    snprintf(m, sizeof m, "[fiber] %s %llx: %s\n", what, (unsigned long long)fiber,
             e == NXRT_E_UNSUPPORTED ? "fibers are off (profile flag NXRT_F_FIBERS) or not built on this host"
             : e == NXRT_E_STATE     ? "the fiber is running or finished"
             : e == NXRT_E_NOMEM     ? "no memory for its host stack"
                                     : "unknown fiber");
    nxrt_host_fatal(m);
}
#if defined(NXRT_GL_FIBERS_ROWS_TABLE)
#define NXRT_GL_FIBER_HLE(sym, fn) static void fn(Cpu *c)
#else
// (HLE_FUNC's entry names use __LINE__, which a port file including this header could repeat: named entries here)
#define NXRT_GL_FIBER_HLE(sym, fn)                                                          \
    static void fn(Cpu *c);                                                                 \
    __attribute__((used, NX_SECTION_RETAIN_ section(HLE_SECTION))) static const HleImplEntry fn##_entry = {sym, fn}; \
    static void fn(Cpu *c)
#endif

// void InitializeFiber(FiberType *, FiberType *(*)(void *), void *arg, void *stack, size_t stack_size, int flags)
NXRT_GL_FIBER_HLE(NXRT_GL_FIBER_SYM_INIT, nxrt_gl_os_initialize_fiber) {
    NxrtFiber *f;
    NxrtErr e = nxrt_fiber_init(c->x[0], c->x[1], c->x[2], c->x[3] + c->x[4], &f);
    if (e) nxrt_gl_fiber_fail("InitializeFiber", c->x[0], e);
}
// void FinalizeFiber(FiberType *)
NXRT_GL_FIBER_HLE(NXRT_GL_FIBER_SYM_FINI, nxrt_gl_os_finalize_fiber) {
    NxrtFiber *f = nxrt_fiber_find(c->x[0]);
    NxrtErr e = f ? nxrt_fiber_destroy(f) : NXRT_OK;
    if (e) nxrt_gl_fiber_fail("FinalizeFiber", c->x[0], e);
}
// void SwitchToFiber(FiberType *): NULL goes back to the thread's own context (what GetCurrentFiber answers there)
NXRT_GL_FIBER_HLE(NXRT_GL_FIBER_SYM_SWITCH, nxrt_gl_os_switch_to_fiber) {
    uint64_t key = c->x[0];
    NxrtFiber *f = key ? nxrt_fiber_find(key) : NULL;
    NxrtErr e = key && !f ? NXRT_E_NOT_FOUND : nxrt_fiber_switch(f);
    if (e && !(e == NXRT_E_UNSUPPORTED && !key)) nxrt_gl_fiber_fail("SwitchToFiber", key, e);
}
// FiberType *GetCurrentFiber(void)
NXRT_GL_FIBER_HLE(NXRT_GL_FIBER_SYM_CURRENT, nxrt_gl_os_get_current_fiber) { c->x[0] = nxrt_fiber_key(nxrt_fiber_current()); }

#if defined(NXRT_GL_FIBERS_ROWS_TABLE)
__attribute__((unused)) static void (*nxrt_gl_fibers__symbol(const char *name))(Cpu *) {
    static const struct { const char *name; void (*fn)(Cpu *); } rows[] = {
        {NXRT_GL_FIBER_SYM_INIT, nxrt_gl_os_initialize_fiber}, {NXRT_GL_FIBER_SYM_FINI, nxrt_gl_os_finalize_fiber},
        {NXRT_GL_FIBER_SYM_SWITCH, nxrt_gl_os_switch_to_fiber}, {NXRT_GL_FIBER_SYM_CURRENT, nxrt_gl_os_get_current_fiber},
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++)
        if (!strcmp(rows[i].name, name)) return rows[i].fn;
    return NULL;
}
// the entry's lookup: the rows only for a port whose .rt.flags has NXRT_F_FIBERS
__attribute__((unused)) static void (*nxrt_gl_fibers__row(uint32_t flags, const char *name))(Cpu *) {
    return flags & NXRT_F_FIBERS ? nxrt_gl_fibers__symbol(name) : NULL;
}
#endif
