// src/back/out_internal.h: what the library output's files share (not installed). SPDX-License-Identifier: MIT
#ifndef AUDIOHOST_OUT_INTERNAL_H
#define AUDIOHOST_OUT_INTERNAL_H
#include "audiohost_out.h"
// The calibration's choice: the first of n trials (requested periods req[]) that ran stably, else fallback.
uint32_t audiohost__out_pick(const AudiohostOutTrial *t, const uint32_t *req, int n, uint32_t fallback);

// ---- the display rule (display_sink.c): the facts it reads, the pure steps (tests), the live lookup
typedef struct AudiohostSinkFact {   // a sound server sink (`pactl list sinks`)
    int serial, card, device;        // card / device: alsa.card / alsa.device, -1 = none
    char desc[AUDIOHOST_OUT_NAME], card_name[64];
} AudiohostSinkFact;
typedef struct AudiohostDisplayFact {   // a DRM connector
    char conn[32], type[16];            // "HDMI-A-2"; type "HDMI" (HDMI-A / HDMI-B), "DP", "eDP", "DSI", ...
    int index, connected;               // the trailing number; connected (after choose: how many are connected)
    char monitor[16];                   // EDID monitor name ("" = none)
} AudiohostDisplayFact;
typedef struct AudiohostCardFact {   // one ELD or Jack control of an ALSA card
    int card, device, digital;       // device: the PCM device (-1 = the whole card); digital: an HDMI / DP card
    int jack;                        // 1 plugged, 0 not, -1 an ELD control
    int eld_present;
    char eld_monitor[32];
} AudiohostCardFact;
int audiohost__pactl_parse(const char *text, AudiohostSinkFact *s, int max);
void audiohost__edid_name(const unsigned char *edid, size_t n, char *out, size_t on);
void audiohost__eld_name(const unsigned char *eld, size_t n, char *out, size_t on);
int audiohost__display_choose(const char *name, const AudiohostDisplayFact *all, int n, AudiohostDisplayFact *out);
int audiohost__display_pick(const AudiohostDisplayFact *d, const AudiohostCardFact *c, int nc, const AudiohostSinkFact *s,
                            int ns, char *why, size_t wn);
int audiohost__sink_device(const AudiohostSinkFact *s, int ns, int k, const char (*devs)[AUDIOHOST_OUT_NAME], int ndev,
                           char *out, size_t n);
// The back-end device name of display's sink (0), or -1 with the reason. Linux; elsewhere -1.
int audiohost__display_sink(const char *display, const char (*devs)[AUDIOHOST_OUT_NAME], int ndev, char *out, size_t on,
                            char *why, size_t wn);
// Tests: replace the live lookup (NULL = the live one).
typedef int (*AudiohostDisplayLookup)(const char *display, const char (*devs)[AUDIOHOST_OUT_NAME], int ndev, char *out,
                                      size_t on, char *why, size_t wn);
void audiohost__out_display_lookup_set(AudiohostDisplayLookup fn);
#endif
