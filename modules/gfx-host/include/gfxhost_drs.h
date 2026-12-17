// gfx-host: the game's own dynamic resolution, held off by a port's lever (CONTRACTS §1.46, r81 PROPOSED, HOST_ABI 37;
// owner 12-04, proposals/gfx-host/20261204-game-drs-lever.md). The library owns the on / off setting
// (NXGLUE_GAME_DYNAMIC_RESOLUTION; default off, owner 11-11); the port registers the
// lever that pins its game's own scaler (an HLE hook on the game's scale or size writer). With a lever registered the
// game's GPU timing counters report real GPU time; GFXHOST_FAST_GPU_TIME (dividing them) is the DEPRECATED fallback of
// a port with no lever, removed once every port has one (proposal step R).
// The scene size watch (drs_watch.c) names the lever in its "[drs] game DRS:" line: port_hook (<name>), gpu_timer
// (deprecated: no port hook), gpu_frozen (deprecated), none.
// Includable next to either gfxhost.h (stage A) or gfxhost_next.h, like gfxhost_menu.h.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifndef GFXHOST_OK   // (the result codes, as in gfxhost_next.h)
#define GFXHOST_OK                0u
#define GFXHOST_E_INVALID         0x100u
#define GFXHOST_E_BUSY            0x10Bu
#endif
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_DRS_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_DRS_EXPORT
#endif
#ifdef __cplusplus
extern "C" {
#endif

// GfxhostGameDrsLever.flags
// The port's lever IS the GPU timer, scoped to this port: with game DRS off the library divides the game's GPU timing
// counters (by GFXHOST_FAST_GPU_TIME when it is 2 or more, else 256), with it on they read real time. For a game whose
// scaler is known to run on GPU time only (shown fixed by the [drs] lines) and whose scale pin is not found yet; apply
// may then be NULL. Without this flag the counters always report real GPU time.
#define GFXHOST_GAME_DRS_LEVER_GPU_TIMER 1u
// The port's lever FREEZES the game's GPU timing counters, scoped to this port: with game DRS off they read one value
// per presented frame (the old GFXHOST_COUNTER=frozen), with it on they read real time. For a game whose scaler still
// moves on divided counters (GPU_TIMER) and whose scale pin is not found yet; apply may then be NULL. Not with GPU_TIMER.
#define GFXHOST_GAME_DRS_LEVER_GPU_FROZEN 2u

typedef struct GfxhostGameDrsLever {
    uint32_t size;              // sizeof(GfxhostGameDrsLever)
    uint32_t flags;             // GFXHOST_GAME_DRS_LEVER_*
    const char *name;           // the log name ("[drs] ... lever port_hook (<name>)"), e.g. "wonder_scale_hold"; copied
    // off = true: pin the game's own scale at its full size; false: let the game's scaler run. Called once with the
    // setting's value, when the library first needs the lever after the instance exists (the game's first GPU timing
    // counter or its first present, on that thread), or from gfxhost_game_drs_lever itself when registered after that.
    // The setting is restart-class: a change reaches the lever at the next start, through this same call. Keep it short
    // and lock-free (it may run on the executor or present thread). NULL: only with GFXHOST_GAME_DRS_LEVER_GPU_TIMER.
    void (*apply)(void *ctx, bool off);
    void *ctx;
} GfxhostGameDrsLever;

// Register the process's one lever, before the game's first frame (a port's settings / HLE install). Any thread, no
// instance needed. GFXHOST_OK; GFXHOST_E_INVALID (0x100: NULL, size too small, name NULL or empty, apply NULL without a GPU_TIMER / GPU_FROZEN flag, both flags,
// an unknown flag); GFXHOST_E_BUSY (0x10B: one is registered already; the first stays).
GFXHOST_DRS_EXPORT uint32_t gfxhost_game_drs_lever(const GfxhostGameDrsLever *lever);
// The setting: true = the game's own dynamic resolution is off (NXGLUE_GAME_DYNAMIC_RESOLUTION unset or 0, and the
// unset or 0). For hooks that check it per call. Any thread; read through the
// instance's settings once it exists (cached from then on), through the environment lookup before.
GFXHOST_DRS_EXPORT bool gfxhost_game_drs_off(void);

#ifdef __cplusplus
}
#endif
