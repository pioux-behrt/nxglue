// guestlifter/guestlifter_rt.h: the guest-lifter runtime, header-only (stb style; CONTRACTS r13, owner O1 11-21).
// SPDX-License-Identifier: MIT
//
// Public part (every includer): the runtime's declarations (hooks.h: what generated code calls, what the runtime
// calls back in the port) and the version macros. Implementation part: the dispatcher (address -> function, the HLE
// registry, the crash header), the function-entry profiler, the A32 runtime layer (every build, r21) and with
// GUESTLIFTER_NCE=1 the NCE patcher. Exactly ONE source file of a port (of an app: one for all its units) compiles it:
//
//     // runtime/guestlifter_rt.c (the port's one implementing file; first line, before any other include)
//     #define GUESTLIFTER_RT_IMPLEMENTATION
//     #include "guestlifter_rt.h"
//
// compiled with the flags the port compiled dispatch.c / fnprof.c with: its runtime include path (the port headers
// the code uses: ct_env.h gamelib.h hle.h rt.h platform.h, CONTRACTS section 2) + GUESTLIFTER_CFLAGS +
// GUESTLIFTER_RT_CFLAGS. Its globals (signal handlers, tables, atomics) then exist once. A port that defines the macro
// in two files gets duplicate symbols at link; the G0 rule tools/check.sh "lifter-rt-impl" counts the files.
// (The file is not called rt.h: ports have their own rt.h on the same include path, which this code includes.)
#ifndef GUESTLIFTER_RT_H
#define GUESTLIFTER_RT_H

#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && defined(GUESTLIFTER_NCE)
#if defined(_FEATURES_H) && !defined(__USE_GNU)
#error "guestlifter_rt.h: the NCE implementation needs _GNU_SOURCE: include guestlifter_rt.h first in the implementing file"
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

// the bundle's ids (an nxglue SDK bundle writes guestlifter_sdk_id.h next to this file: GUESTLIFTER_SDK_VERSION,
// GUESTLIFTER_LIFTER_ID); a source tree has none
#if defined(__has_include)
#if __has_include("guestlifter_sdk_id.h")
#include "guestlifter_sdk_id.h"
#endif
#endif
#ifndef GUESTLIFTER_LIFTER_ID
#define GUESTLIFTER_LIFTER_ID "source"
#endif
#ifndef GUESTLIFTER_SDK_VERSION
#define GUESTLIFTER_SDK_VERSION "source"
#endif
#define GUESTLIFTER_RT_CONTRACT 21  // CONTRACTS r13: the runtime is this header (no src/*.c to compile); r21: guest-kind neutral

#include "hooks.h"

#endif  // GUESTLIFTER_RT_H

// ---- implementation part (outside the include guard: a TU that included the header before defining the macro
// still gets it; each part has its own guard)
#ifdef GUESTLIFTER_RT_IMPLEMENTATION
#define GUESTLIFTER_RT_WITH_DISPATCH 1

// The build id as an ELF note: core/rt names it in the run-ident line, read from the running process.
#if defined(__ELF__)
#include <stdint.h>
#define GUESTLIFTER__ID_NOTE "guest-lifter=" GUESTLIFTER_LIFTER_ID
__attribute__((section(".note.nxglue"), used, aligned(4))) static const struct {
    uint32_t namesz, descsz, type; char name[8]; char desc[(sizeof GUESTLIFTER__ID_NOTE + 3) & ~3u];
} guestlifter__id_note = {7, sizeof GUESTLIFTER__ID_NOTE, 1, "nxglue", GUESTLIFTER__ID_NOTE};
#endif
// r21 (one app, A64 and A32 units): the runtime is guest-kind neutral. The implementing file always holds the AArch64
// runtime AND the A32 layer (rt/a32: dispatch32, sjlj32, divide32, svc32, fnprof32), with GUESTLIFTER_RT_CFLAGS (the
// same for every guest kind); one kind runs in a process (the selected unit's). Port code of an A32 unit is built with
// GUESTLIFTER_A32_CFLAGS; the implementing file never is.
#ifdef GUESTLIFTER_A32
#error "guestlifter_rt.h: the implementing file is guest-kind neutral (r21): compile it without GUESTLIFTER_A32 (GUESTLIFTER_RT_CFLAGS only)"
#endif
#ifdef GUESTLIFTER_NCE
#include "rt/nce/nce_impl.h"
#endif
#include "rt/dispatch_impl.h"
#include "rt/sjlj_impl.h"
#include "rt/sampler_impl.h"
#include "rt/fnprof_impl.h"
#include "rt/a32/dispatch32_impl.h"
#include "rt/a32/sjlj32_impl.h"
#include "rt/a32/divide32_impl.h"
#include "rt/a32/svc32_impl.h"
#include "rt/a32/fnprof32_impl.h"
#endif
