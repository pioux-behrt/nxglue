// papier: the port's own calls between its files. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "hle.h"

extern const uint8_t papier_main_build[1][8];   // main 1.0.1 (the warp's hand-written offsets)
void papier_warp_tick(Cpu *c, uint64_t frame);  // port.c: the game tick (NxgluePort.on_game_tick)
