// Compile-only check of nxglue_rt_diag.h (sys-host SDK diagnostics, sys-host CONTRACTS 4.19) against the compat
// headers and guest-lifter's (make binders-check): the port file of a port with a prefix and a port default.
// SPDX-License-Identifier: MIT
#include "hle.h"
#include "kernel.h"
#define NXRT_DIAG_PREFIX "TESTPFX"
#define NXRT_DIAG_PROFILE "UNIT_HEAP_SCALE=2"
#define NXRT_DIAG_STDALLOC_CAP_MB ((ALIAS_SIZE >> 20) - 1088)
#include "nxglue_rt_diag.h"
