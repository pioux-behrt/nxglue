// nxglue internals. SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include "nxglue.h"
#include "nxglue_testing.h"

typedef struct NxglueState {
    bool inited;
    NxglueConfig cfg;            // (hooks inside; app_name points at name)
    char name[96];
    SDL_Window *window;
    uint32_t window_flags;
    bool sdl_started, no_window;
    NxglueTestSource src;
    bool have_src;
    atomic_int fullscreen_req;   // -1: none, 0 / 1: asked
    atomic_bool quitting;
    atomic_uint generation;      // (nxglue_test_reset disarms an older watchdog)
    atomic_uint_fast64_t rounds, events, drains_cut, max_round_ns;
    char err[256];
} NxglueState;
extern NxglueState nxglue__s;

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void nxglue__log(const char *fmt, ...);
uint64_t nxglue__now(void);
#define H (nxglue__s.cfg.hooks)
#define CTX (nxglue__s.cfg.ctx)
