// bloc: the game-unique hooks' entry points (runtime/bloc_*.c), named in runtime/port.c's port table. Hand-written
// offsets of the Mario vs. Donkey Kong 1.0.0 main (build 37ce685a99f0bc0f) only. SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

struct SyshostWarpBackend;
extern const struct SyshostWarpBackend bloc_warp_backend;   // bloc_warp.c: dev warps / routes (.warp.backend)
void bloc_warp_tick(void *cpu, uint64_t frame);             // bloc_warp.c: the game-thread tick (.on_game_tick)
void bloc_scene_file(const char *path);                     // bloc_warp.c: each RomFS file the game opens (the scene starts)
