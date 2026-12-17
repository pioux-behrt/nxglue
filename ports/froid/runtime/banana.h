// froid (Banana Split): the game-unique hooks' entry points (runtime/banana_*.c), called from runtime/port.c.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

uint32_t banana_game_clock(void *cpu, uint32_t max_steps, void (*body)(void *cpu));   // banana_catchup.c: .catchup.game_clock
void banana_streamfile_boot(void);   // banana_streamfile.c: the game's own streamed-file constructor race
void banana_warp_boot(void);         // banana_warp.c: the backend's extras (BANANA_WARP_LIST, BANANA_LOG_LEVELS)
extern const struct SyshostWarpBackend banana_warp_backend;   // banana_warp.c: NxgluePort.warp
