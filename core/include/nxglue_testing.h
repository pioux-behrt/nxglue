// nxglue test seams (not part of NXGLUE_CORE_ABI; tests only). A fake event source and clock replace SDL's, so the drain
// bound can be tested with an endless synthetic event stream and no window.
// SPDX-License-Identifier: MIT
#pragma once
#include "nxglue.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct NxglueTestSource {
    bool (*wait)(void *u, SDL_Event *e, uint32_t ms);   // as SDL_WaitEventTimeout
    bool (*poll)(void *u, SDL_Event *e);                // as SDL_PollEvent
    uint64_t (*now_ns)(void *u);                        // as SDL_GetTicksNS
    void *u;
} NxglueTestSource;
void nxglue_test_source(const NxglueTestSource *src);   // NULL: SDL again
// The loop runs without a window (nxglue_window() stays NULL, focused reads false, no SDL call is made by the loop).
void nxglue_test_no_window(bool on);
// Forget everything (a new nxglue_init may follow). A quit watchdog still asleep is disarmed.
void nxglue_test_reset(void);
#ifdef __cplusplus
}
#endif
