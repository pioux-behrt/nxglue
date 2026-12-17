// src/guestlifter_rt.c: the library's implementing file of the header-only runtime (guestlifter_rt.h, CONTRACTS r13),
// for a port that has not switched yet (r13 transition, prop/guest-lifter/rt-impl-unit 11-22). SPDX-License-Identifier: MIT
//
// A port whose Makefile still lists $(GUESTLIFTER_RT_SRCS) (the pre-r13 rule: dispatch.c + fnprof.c compiled with its
// runtime include path + GUESTLIFTER_CFLAGS [+ GUESTLIFTER_RT_CFLAGS]) now compiles this one file through the same rule,
// so its build links again without a port copy. It is that port's ONE implementing file. A port with its own
// runtime/guestlifter_rt.c (a switched port) must not list GUESTLIFTER_RT_SRCS too:
// the link would define the runtime twice (G0 lifter-rt-impl fails that port first). Deleted once no port lists it.
#define GUESTLIFTER_RT_IMPLEMENTATION
#include "../include/guestlifter/guestlifter_rt.h"
