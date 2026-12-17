// glslc, the NVN SDK's online GLSL -> NVN shader compiler module (a game's subsdk), answered for a port that does not
// load it (layer rt-binders, header-only, outside the ABI; shape sdk-rows-3 i, was a port's runtime/glslc.c). A game
// that ships precompiled shaders may still import glslc entry points from main; with the module not loaded (not
// lifted: it can be too big to fit below SDK_BASE) nothing defines them. The rows: set-up calls succeed and do nothing
// (glslcInitialize answers 1 = ready; glslcGetVersion 0, 0; glslcGetDefaultOptions leaves the caller's result buffer
// as it is: its size is not known here), and every Compile* call stops the game with the library FATAL naming the
// caller (the library compiles no guest GLSL at run time). Signatures from the public NVN SDK glslc API.
// Bound by the port entry's SDK row lookup (nxglue_port_a64_sdk.h: nxrt_glslc__symbol). The loader asks the host
// before the guest modules, so a row is given only for a name no loaded module defines (nxrt_symbol): a port that
// loads the glslc module binds to it as before, and a port's own HLE row of a name still wins.
// Use: include after hle.h (compat) and the guest-lifter binder. AArch64 guests.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include <string.h>
#include "nxglue_rt.h"

static void nxrt_glslc__note(atomic_int *once, const char *what, Cpu *c) {   // (one line per name)
    if (!atomic_exchange(once, 1))
        LOG("[glslc] %s: glslc module not loaded, library answer (caller %llx)\n", what, (unsigned long long)c->x[30]);
}
#define NXRT_GLSLC__NOTE(what) do { static atomic_int nxrt_glslc__once_; nxrt_glslc__note(&nxrt_glslc__once_, what, c); } while (0)
// uint8_t glslcInitialize(GLSLCcompileObject *): true = ready
static void nxrt_glslc__initialize(Cpu *c) { NXRT_GLSLC__NOTE("glslcInitialize"); c->x[0] = 1; }
static void nxrt_glslc__finalize(Cpu *c) { NXRT_GLSLC__NOTE("glslcFinalize"); }
static void nxrt_glslc__set_allocator(Cpu *c) { NXRT_GLSLC__NOTE("glslcSetAllocator"); }
// GLSLCversion glslcGetVersion(void): a small struct in registers: zeros
static void nxrt_glslc__get_version(Cpu *c) { NXRT_GLSLC__NOTE("glslcGetVersion"); c->x[0] = 0, c->x[1] = 0; }
// GLSLCoptions glslcGetDefaultOptions(void): returned through x8; the caller's buffer is left as it is
static void nxrt_glslc__get_default_options(Cpu *c) { NXRT_GLSLC__NOTE("glslcGetDefaultOptions (result buffer untouched)"); }
#define NXRT_GLSLC__COMPILE(fn, name) static void fn(Cpu *c) { \
        FATAL("glslc: %s called from %llx: the library compiles no guest GLSL at run time (glslc module not loaded)\n", \
              name, (unsigned long long)c->x[30]); }
NXRT_GLSLC__COMPILE(nxrt_glslc__compile, "glslcCompile")
NXRT_GLSLC__COMPILE(nxrt_glslc__compile_pre_specialized, "glslcCompilePreSpecialized")
NXRT_GLSLC__COMPILE(nxrt_glslc__compile_specialized, "glslcCompileSpecialized")
#undef NXRT_GLSLC__COMPILE

// X(import name, host function)
#define NXRT_GLSLC_ROWS(X) \
    X("glslcInitialize", nxrt_glslc__initialize) \
    X("glslcFinalize", nxrt_glslc__finalize) \
    X("glslcSetAllocator", nxrt_glslc__set_allocator) \
    X("glslcGetVersion", nxrt_glslc__get_version) \
    X("glslcGetDefaultOptions", nxrt_glslc__get_default_options) \
    X("glslcCompile", nxrt_glslc__compile) \
    X("glslcCompilePreSpecialized", nxrt_glslc__compile_pre_specialized) \
    X("glslcCompileSpecialized", nxrt_glslc__compile_specialized)

// the row of an import name; NULL for other names and for a name a loaded module defines (the glslc module wins)
__attribute__((unused)) static HostFn nxrt_glslc__symbol(const char *name) {
    if (strncmp(name, "glslc", 5)) return NULL;
    static const struct { const char *name; HostFn fn; } rows[] = {
#define NXRT_GLSLC__R(n, f) {n, f},
        NXRT_GLSLC_ROWS(NXRT_GLSLC__R)
#undef NXRT_GLSLC__R
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++)
        if (!strcmp(rows[i].name, name)) return nxrt_symbol(name) ? NULL : rows[i].fn;
    return NULL;
}
