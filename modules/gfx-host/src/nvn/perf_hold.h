// SPDX-License-Identifier: MIT
// gfx-host: ask a desktop Linux OS for CPU performance while the game runs (NXGLUE_PERF_HOLD; perf_hold.c).
#pragma once
#include <stddef.h>

// Is this a desktop Linux session the hold is for (auto)? root: "" for the live system (tests pass a fake root).
// session_bus: whether a session D-Bus was found (the caller reads the environment). Returns 1 yes, 0 no with why
// filled ("ROCKNIX (/storage)", "Batocera", "Steam Deck", "on battery", "no session D-Bus", "not Linux").
int gfxhost__perf_hold_desktop(const char *root, int session_bus, char *why, size_t n);
// At the game's start (window open; main thread, once): NXGLUE_PERF_HOLD auto (default) on desktop Linux asks Feral
// GameMode, else power-profiles-daemon / tuned-ppd, for performance; off: nothing. Logs one [perf-hold] line. The hold
// ends at exit (an exit handler) and, as the daemons watch the caller, when the process dies.
void gfxhost__perf_hold_start(void);
// Release now (idempotent; the exit handler).
void gfxhost__perf_hold_stop(void);
