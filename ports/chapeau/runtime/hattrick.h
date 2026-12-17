// chapeau (Hat Trick: Super Mario Odyssey 1.0.0): the game-unique hooks' entry points (runtime/hattrick_*.c), called
// from runtime/port.c. SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "nxglue_rt.h"
#include "rt.h"   // (core/rt compat, with the generated rt_port.h: GAME_* tags)
#include "syshost_warp.h"

void hattrick_warp_boot(void);     // hattrick_warp.c: per-boot state, the save tools and the motion trace (kernel ready)
extern const SyshostWarpBackend hattrick_warp_backend;   // NxgluePort.warp: stage / world warps, unlocks
extern const SyshostWarpUnlock hattrick_unlocks[];       // HATTRICK_UNLOCK ids and the Gameplay > Cheats rows
#define HATTRICK_NUNLOCKS 1u
void hattrick_motion_boot(void);   // hattrick_motion.c: the down throw on motion buttons
static inline bool game_is_odyssey(void) { const NxrtBuildId *b = nxrt_build(); return b && b->tag == GAME_ODYSSEY; }
