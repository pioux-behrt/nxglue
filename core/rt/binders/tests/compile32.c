// Compile-only check of the A32 binder and the compat headers against guest-lifter's headers with arch = a32 (make
// binders-check): the binder defined, guest-lifter's src/a32 HLE header and an HLE32 function. SPDX-License-Identifier: MIT
#define NXRT_GUESTLIFTER32_DEFINE
#include "nxglue_rt_guestlifter32.h"
#include "hle32.h"
#include "rt.h"
#include "nxglue_rt_hooks.h"   // (the game hooks on A32)
#include "nxglue_rt_al.h"      // (the al:: engine helpers: answer 0 on A32)

HLE32_FUNC("_Z9test_hle32v", test_hle32) { c->r[0] = nxrt_guestlifter32_cpu_ops()->ctx_size; }
#include "nxglue_rt_threadname.h"   // (the thread-name rows on AArch32: shape sdk-rows-2 f)
