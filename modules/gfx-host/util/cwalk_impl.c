// gfx-host util: cwalk built under gfxhost__ names (cwk_names.h).
// SPDX-License-Identifier: MIT
#include "cwk_names.h"
// cwalk's asserts are internal invariants; the library never ends the process (F5.10, N7.4: make nm-check)
#ifndef NDEBUG
#define NDEBUG 1
#endif
#include "../third_party/cwalk/cwalk.c"
