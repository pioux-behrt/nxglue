// ctoad: the game-unique hooks' entry points (runtime/ctoad_*.c), used by runtime/port.c. SPDX-License-Identifier: MIT
#pragma once
#include "syshost_warp.h"

extern const SyshostWarpBackend ctoad_warp_backend;   // NxgluePort.warp: course warps (warps off unless SHROOM_WARP / _ROUTE)
extern const SyshostWarpUnlock ctoad_unlocks[];       // SHROOM_UNLOCK ids and the Gameplay > Cheats rows
#define CTOAD_NUNLOCKS 3u
