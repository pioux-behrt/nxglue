// gfx-host util internal (port side: libgfxhost_util.a). Errors go to the calling thread's gfxhost_last_error.
// SPDX-License-Identifier: MIT
#pragma once
#include "gfxhost_util.h"

GfxhostResult gfxhost__fail(GfxhostResult r, const char *call, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
GfxhostResult gfxhost__ok(GfxhostResult r);
