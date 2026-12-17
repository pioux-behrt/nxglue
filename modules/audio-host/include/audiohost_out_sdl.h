// audio-host's SDL3 back end (libaudiohost_sdl.a): devices, streams and calibration trials on SDL3's audio API.
// SPDX-License-Identifier: MIT
#ifndef AUDIOHOST_OUT_SDL_H
#define AUDIOHOST_OUT_SDL_H
#include "audiohost_out.h"
#ifdef __cplusplus
extern "C" {
#endif
// The back end table for AudiohostOutConfig.backend (one per process; SDL's audio subsystem is process-wide). start
// sets SDL_HINT_AUDIO_DRIVER to the profile's driver list (when SDL audio is not up yet) and inits the subsystem.
AUDIOHOST_OUT_API const AudiohostOutBackend *audiohost_out_backend_sdl(void);
#ifdef __cplusplus
}
#endif
#endif
