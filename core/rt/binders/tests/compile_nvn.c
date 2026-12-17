// Compile-only check of nxglue_rt_nvn.h (make binders-check): the NVN binder against the compat headers, gfx-host's
// gfxhost.h and a sample entry-point list (tests/port/gfxhost_procs.inc), with the port names renamed as a port does.
// SPDX-License-Identifier: MIT
#include "hle.h"
#define NXRT_NVN_INST tst_gfxhost_inst
#define NXRT_NVN_BIND tst_procs_bind
#include "nxglue_rt_nvn.h"
_Static_assert(nxrt_nvn_n_ == 3, "three sample entry points");
_Static_assert(NXRT_NVN_BLOCKS_(nvnSyncWait) == 1 && NXRT_NVN_BLOCKS_(nvnQueueFinish) == 1, "blocking entry points");
_Static_assert(NXRT_NVN_BLOCKS_(nvnDeviceInitialize) == 0, "a non-blocking entry point");
