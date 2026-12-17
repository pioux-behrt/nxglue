// The port skeleton (shape port-skeleton, 12-07): the port's ONE implementing file of guest-lifter's header-only runtime
// (guest-lifter CONTRACTS r13). mk/nxglue-port.mk compiles it from the SDK bundle (src/port/) with the port's runtime
// flags + GUESTLIFTER_RT_CFLAGS; a port file runtime/guestlifter_rt.c replaces it. SPDX-License-Identifier: MIT
#define GUESTLIFTER_RT_IMPLEMENTATION
#include "guestlifter_rt.h"
