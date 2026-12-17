// merveilles: the game-unique hooks' entry points (runtime/flower_*.c), called from runtime/port.c. SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "nxglue_rt.h"
#include "rt.h"   // (core/rt compat, with the generated rt_port.h: GAME_* tags, MAIN_BASE)
#include "syshost_warp.h"

void flower_warp_tick(void *cpu, uint64_t frame);   // flower_warp.c: NxgluePort.on_game_tick: the arrival probe
extern const SyshostWarpBackend flower_warp_backend;   // flower_warp.c: NxgluePort.warp (dev warps)
