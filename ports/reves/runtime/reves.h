// reves: the game-unique hooks' entry points (runtime/reves_*.c), called from runtime/port.c and the patch table
// (tools/game_patches.tsv). Hand-written offsets of the Link's Awakening 1.0.0 main (build ae16f71e002af8cb) only.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct Cpu;

void reves_warp_tick(void *cpu, uint64_t frame);   // reves_warp.c: .on_game_tick (dev warps, off unless REVES_WARP / ROUTE)
struct SyshostWarpBackend;
extern const struct SyshostWarpBackend reves_warp_backend;   // reves_warp.c: .warp.backend

// tools/game_patches.tsv call sites (names kept from the old port's patch table)
int rt_delegate_null(struct Cpu *c, int slot);
void rt_frame_job_kickoff(uint64_t owner);
