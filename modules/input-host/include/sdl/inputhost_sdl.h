// input-host SDL3 back end (libinputhost_sdl.a): the only part of input-host that includes SDL. The port owns SDL's
// event loop and hands every event to inputhost_sdl_event(); the back end opens and closes the pads, turns their
// events into inputhost_be_* calls and carries the core's output (rumble, player indicator) back to the device.
// Include path: -I<input-host>/include, then #include "sdl/inputhost_sdl.h". CONTRACTS 2.2.
// SPDX-License-Identifier: MIT
#pragma once
#include <SDL3/SDL.h>
#include "inputhost.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct InputhostSdl InputhostSdl;

// Starts SDL's gamepad subsystem when the port has not, and adds the pads already connected. One per instance.
// Call on the thread that runs the event loop. *out NULL on failure.
InputhostErr inputhost_sdl_attach(InputhostInstance *ih, InputhostSdl **out);
// Every event of the loop, on that thread. Returns 1 when the core consumed it (a binding capture took the press):
// the port must not act on it either. Events of no interest return 0.
int inputhost_sdl_event(InputhostSdl *s, const SDL_Event *e);
// Removes its devices from the core (their motors are stopped first) and closes them. Before inputhost_destroy.
void inputhost_sdl_detach(InputhostSdl *s);
// The open pad behind a core device id (NULL: none). For diagnostics only; the pointer dies with the device.
SDL_Gamepad *inputhost_sdl_gamepad(InputhostSdl *s, uint32_t device_id);

#ifdef __cplusplus
}
#endif
