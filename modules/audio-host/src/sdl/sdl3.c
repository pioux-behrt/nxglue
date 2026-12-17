// src/back/sdl/sdl3.c: the SDL3 back end (audiohost_out_sdl.h). The only file of audio-host that includes SDL.
// SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "audiohost_out_sdl.h"

typedef struct SdlStream { SDL_AudioStream *s; uint32_t rate, ch; char name[AUDIOHOST_OUT_NAME]; } SdlStream;
static int g_inited;   // (this back end started SDL audio: stop quits it)

static const char *b_start(void *ctx, const char *drivers) {
    (void)ctx;
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (drivers && *drivers) SDL_SetHint(SDL_HINT_AUDIO_DRIVER, drivers);
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return NULL;
        g_inited = 1;
    }
    return SDL_GetCurrentAudioDriver();
}
static void b_stop(void *ctx) {
    (void)ctx;
    if (g_inited) SDL_QuitSubSystem(SDL_INIT_AUDIO), g_inited = 0;
}
// The devices in the order SDL added them (its ids grow; the list itself comes from a hash table), each named once:
// a repeated name gets " #2", " #3", ... (four HDMI / analog sinks all called "Built-in Audio Stereo" on a board).
// ids_out (optional) gets the matching ids.
static int listed(char (*names)[AUDIOHOST_OUT_NAME], SDL_AudioDeviceID *ids_out, int cap) {
    int n = 0, k = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&n);
    if (!ids) return -1;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && ids[j] < ids[j - 1]; j--) { SDL_AudioDeviceID t = ids[j]; ids[j] = ids[j - 1]; ids[j - 1] = t; }
    for (int i = 0; i < n && k < cap; i++) {
        const char *s = SDL_GetAudioDeviceName(ids[i]);
        if (!s || !*s) continue;
        int rep = 1;
        for (int j = 0; j < i; j++) {
            const char *o = SDL_GetAudioDeviceName(ids[j]);
            rep += o && !strcmp(o, s);
        }
        if (rep == 1) snprintf(names[k], AUDIOHOST_OUT_NAME, "%s", s);
        else snprintf(names[k], AUDIOHOST_OUT_NAME, "%.*s #%d", AUDIOHOST_OUT_NAME - 8, s, rep);
        if (ids_out) ids_out[k] = ids[i];
        k++;
    }
    SDL_free(ids);
    return k;
}
static int b_devices(void *ctx, char (*names)[AUDIOHOST_OUT_NAME], int cap) { (void)ctx; return listed(names, NULL, cap); }
static int b_default(void *ctx, char *name, size_t n) {
    (void)ctx;
    const char *s = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);   // (the current default's name)
    if (!s) return -1;
    snprintf(name, n, "%s", s);
    return 0;
}
static SDL_AudioDeviceID find(const char *device) {
    if (!device || !*device) return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    enum { CAP = 32 };
    char (*names)[AUDIOHOST_OUT_NAME] = calloc(CAP, AUDIOHOST_OUT_NAME);
    SDL_AudioDeviceID ids[CAP], id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    int n = names ? listed(names, ids, CAP) : -1;
    for (int i = 0; i < n; i++) if (!strcmp(names[i], device)) { id = ids[i]; break; }
    free(names);
    return id;
}
static void set_period_hint(uint32_t period) {   // (read when SDL opens the physical device)
    char t[16];
    snprintf(t, sizeof t, "%u", period);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, period ? t : NULL);
}
static void *b_open(void *ctx, const char *device, uint32_t rate, uint32_t ch, uint32_t period) {
    (void)ctx;
    SdlStream *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->rate = rate, p->ch = ch;
    set_period_hint(period);
    SDL_AudioSpec spec = {SDL_AUDIO_F32, (int)ch, (int)rate};
    p->s = SDL_OpenAudioDeviceStream(find(device), &spec, NULL, NULL);
    if (!p->s) { free(p); return NULL; }
    if (device && *device && find(device) != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) snprintf(p->name, sizeof p->name, "%s", device);
    SDL_ResumeAudioStreamDevice(p->s);
    return p;
}
static int b_submit(void *ctx, void *st, const float *f, uint32_t n) {
    (void)ctx;
    SdlStream *p = st;
    return SDL_PutAudioStreamData(p->s, f, (int)(n * p->ch * sizeof(float))) ? 0 : -1;
}
static uint32_t b_queued(void *ctx, void *st) {
    (void)ctx;
    SdlStream *p = st;
    int q = SDL_GetAudioStreamQueued(p->s);
    return q > 0 ? (uint32_t)q / (p->ch * (uint32_t)sizeof(float)) : 0;
}
static uint32_t b_period(void *ctx, void *st) {   // the device period at the stream's rate
    (void)ctx;
    SdlStream *p = st;
    SDL_AudioSpec dev;
    int frames = 0;
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(p->s), &dev, &frames) || frames <= 0) return 0;
    return (uint32_t)((uint64_t)frames * p->rate / (uint32_t)(dev.freq ? dev.freq : 48000));
}
static void b_gain(void *ctx, void *st, float g) { (void)ctx; SDL_SetAudioStreamGain(((SdlStream *)st)->s, g); }
static int b_device_of(void *ctx, void *st, char *name, size_t n) {
    (void)ctx;
    if (((SdlStream *)st)->name[0]) { snprintf(name, n, "%s", ((SdlStream *)st)->name); return 0; }   // (the listed name)
    const char *s = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(((SdlStream *)st)->s));
    if (!s) return -1;
    snprintf(name, n, "%s", s);
    return 0;
}
static void b_close(void *ctx, void *st) {
    (void)ctx;
    SdlStream *p = st;
    SDL_DestroyAudioStream(p->s);
    free(p);
}

// ---- a calibration trial: a silent callback stream; the device thread's callback times are the measure
#define MAX_CB 512
typedef struct Trial { _Atomic int n; uint64_t t[MAX_CB]; } Trial;
static void SDLCALL cb(void *user, SDL_AudioStream *s, int additional, int total) {
    (void)total;
    Trial *tr = user;
    int i = atomic_load(&tr->n);
    if (i < MAX_CB) tr->t[i] = SDL_GetTicksNS(), atomic_store(&tr->n, i + 1);
    static const float zeros[4096];
    while (additional > 0) {
        int k = additional < (int)sizeof zeros ? additional : (int)sizeof zeros;
        SDL_PutAudioStreamData(s, zeros, k);
        additional -= k;
    }
}
static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
static int b_trial(void *ctx, const char *device, uint32_t rate, uint32_t ch, uint32_t period, uint32_t ms, AudiohostOutTrial *out) {
    (void)ctx;
    Trial *tr = calloc(1, sizeof *tr);
    if (!tr) return -1;
    set_period_hint(period);
    SDL_AudioSpec spec = {SDL_AUDIO_F32, (int)ch, (int)rate};
    SDL_AudioStream *s = SDL_OpenAudioDeviceStream(find(device), &spec, cb, tr);
    if (!s) { free(tr); return -1; }
    SDL_ResumeAudioStreamDevice(s);
    SDL_Delay(ms);
    SDL_AudioSpec dev;
    int frames = 0;
    uint32_t actual = SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s), &dev, &frames) && frames > 0
                          ? (uint32_t)((uint64_t)frames * rate / (uint32_t)(dev.freq ? dev.freq : 48000)) : period;
    SDL_DestroyAudioStream(s);
    int n = atomic_load(&tr->n);
    memset(out, 0, sizeof *out);
    out->size = sizeof *out, out->period = actual;
    uint32_t gaps[MAX_CB];
    int k = 0;
    uint64_t per_ns = (uint64_t)actual * 1000000000ull / rate;
    for (int i = 3; i < n; i++) {   // (the first callbacks prefill: skipped)
        uint64_t g = tr->t[i] - tr->t[i - 1];
        gaps[k++] = (uint32_t)(g / 1000u);
        if (g > 2 * per_ns) out->late++;
        if (g / 1000u > out->max_gap_us) out->max_gap_us = (uint32_t)(g / 1000u);
    }
    out->callbacks = (uint32_t)k;
    if (k) {
        qsort(gaps, (size_t)k, sizeof gaps[0], cmp_u32);
        out->p99_gap_us = gaps[(k * 99) / 100 < k ? (k * 99) / 100 : k - 1];
    }
    free(tr);
    return 0;
}

static const AudiohostOutBackend g_be = {
    sizeof(AudiohostOutBackend), "sdl3", NULL, b_start, b_stop, b_devices, b_default, b_open, b_submit, b_queued,
    b_period, b_gain, b_device_of, b_close, b_trial,
};
const AudiohostOutBackend *audiohost_out_backend_sdl(void) { return &g_be; }
