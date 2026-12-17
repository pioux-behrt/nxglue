// ombres: the game-unique hooks' entry points (runtime/ombres_*.c), called from runtime/port.c and the patch table
// (tools/game_patches.tsv). Hand-written offsets of the Echoes of Wisdom 1.1.0 main (build 9f221e1afa65ba54) only.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

struct Cpu;
struct SyshostWarpBackend;
enum { FM_AUTO = 0, FM_60 = 1, FM_30 = 2, FM_GAME = 3 };   // runtime/values.tsv frame_mode
enum { OM_DOF_GAME = 0, OM_DOF_OFF = 1 };                  // runtime/values.tsv dof

void ombres_game_boot(void);                         // ombres_game.c: tilt-shift site check
void ombres_game_tick(uint64_t frame);               // ombres_game.c: once per presented frame (frame mode, depth of field)
void ombres_rwlock_scan(void);                       // ombres_rwlock.c: the game's write-if-alive lock copies, bounded wait
void ombres_warp_log_boot(void);                     // ombres_warp.c: OMBRES_WARP_LOG with no warp armed (point discovery)
void ombres_warp_tick(struct Cpu *c, uint64_t frame);   // ombres_warp.c: game main thread, once per presented frame
extern const struct SyshostWarpBackend ombres_warp_backend;   // ombres_warp.c: NxgluePort.warp

// tools/game_patches.tsv call sites (names kept from the old port's patch table)
uint32_t om_fm_limit(int site, uint64_t ctl, uint32_t w);
void om_tilt_obj(uint64_t obj);
