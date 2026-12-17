// ctoad: the SDK diagnostics (nn::diag reports, sead halts, the heap wrappers) are sys-host diag (syshost_diag.h) bound
// by core/rt binders/nxglue_rt_diag.h; this file holds only the port's choices: the knob prefix (SHROOM_LOG_HEAPS, ...).
// Unit heaps x4 is the library default (was the old port's SHROOM_UNIT_HEAP_SCALE default). SPDX-License-Identifier: MIT
#include "hle.h"
#include "kernel.h"
#define NXRT_DIAG_PREFIX "SHROOM"
#include "nxglue_rt_diag.h"
