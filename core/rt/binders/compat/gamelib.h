// compat/gamelib.h: the game code library's tables with guest-lifter's types, over core/rt's loader (outside the
// ABI; layer rt-binders). The port's file names (GAMELIB_NAME, GAMELIB_ENTRY) come from its gamelib_port.h, or -D.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cpu.h"
#include "nxglue_rt.h"

#if defined(_WIN32)
#define GAMELIB_EXPORT __declspec(dllexport)
#else
#define GAMELIB_EXPORT __attribute__((visibility("default")))
#endif
#ifndef GAMELIB_ID
#define GAMELIB_ID "dev"
#endif
#define GAMELIB_MAX_MODULES NXRT_GAMELIB_MAX_MODULES

// A64 game code: 64-bit addresses, GuestFn. A32 game code (r21: their own names, one runtime holds both): 32-bit
// addresses, GuestFn32; in an A32 unit's files and the guest-lifter runtime's implementing file (cpu32_state.h on its
// path). Both have NxrtGamelibModule's layout.
#define GAMELIB_ABI NXRT_GAMELIB_ABI
#define GAMELIB_ABI32 NXRT_GAMELIB_ABI_A32
typedef struct {
    const char *name;
    const uint64_t *addrs;
    const GuestFn *fns;
    const uint64_t *count;
} GameLibModule;
typedef struct {
    uint32_t abi;
    const char *id;
    uint32_t nmodules;
    GameLibModule modules[GAMELIB_MAX_MODULES];
} GameLibTables;
_Static_assert(sizeof(GameLibModule) == sizeof(NxrtGamelibModule), "GameLibModule = NxrtGamelibModule");
_Static_assert(offsetof(GameLibTables, modules) == offsetof(NxrtGamelibTables, modules), "GameLibTables = NxrtGamelibTables");
_Static_assert(sizeof(GameLibTables) == sizeof(NxrtGamelibTables), "GameLibTables = NxrtGamelibTables");
#if defined(GUESTLIFTER_A32) || defined(GUESTLIFTER_RT_IMPLEMENTATION)
#include "cpu32_state.h"
typedef struct {
    const char *name;
    const uint32_t *addrs;
    const GuestFn32 *fns;
    const uint32_t *count;
} GameLibModule32;
typedef struct {
    uint32_t abi;
    const char *id;
    uint32_t nmodules;
    GameLibModule32 modules[GAMELIB_MAX_MODULES];
} GameLibTables32;
_Static_assert(sizeof(GameLibModule32) == sizeof(NxrtGamelibModule), "GameLibModule32 = NxrtGamelibModule");
_Static_assert(sizeof(GameLibTables32) == sizeof(NxrtGamelibTables), "GameLibTables32 = NxrtGamelibTables");
typedef const GameLibTables32 *(*GameLibEntry32)(void);
#define GAMELIB_HAS_A32 1
#endif
typedef const GameLibTables *(*GameLibEntry)(void);

#if defined(__has_include)
#if __has_include("gamelib_port.h")
#include "gamelib_port.h"
#endif
#endif

static inline bool gamelib_load(const char *game_dir, char *why, size_t why_size) { return nxrt_gamelib_load(game_dir, why, why_size); }
static inline const GameLibTables *gamelib_tables(void) { return (const GameLibTables *)(const void *)nxrt_gamelib_tables(); }
#ifdef GAMELIB_HAS_A32   // (the loaded library's tables, of an A32 game: core/rt checked NXRT_GAMELIB_ABI_A32)
static inline const GameLibTables32 *gamelib32_tables(void) { return (const GameLibTables32 *)(const void *)nxrt_gamelib_tables(); }
#endif
static inline bool gamelib_present(const char *game_dir) { return nxrt_gamelib_present(game_dir); }
