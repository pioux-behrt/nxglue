// grelot (Fur Ball: Super Mario 3D World + Bowser's Fury 1.2.0): the game-unique hooks' entry points
// (runtime/furball_*.c), called from runtime/port.c. SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "nxglue_rt.h"
#include "rt.h"   // (core/rt compat, with the generated rt_port.h: GAME_* tags, MAIN_BASE)
#include "syshost_warp.h"

void furball_loop_boot(void);                         // furball_catchup.c: the loop sites (frame body, controllers)
bool furball_cu_active(void *cpu);                    // furball_catchup.c: NxgluePort.catchup.active
void furball_cu_before_extra(void *cpu, uint32_t k);  // furball_catchup.c: NxgluePort.catchup.before_extra
extern const SyshostWarpBackend furball_warp_backend;   // furball_warp.c: NxgluePort.warp (dev warp points)
