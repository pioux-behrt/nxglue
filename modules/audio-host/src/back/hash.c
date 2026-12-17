// src/back/hash.c: the hashing output: a running FNV-1a 64 of the submitted bytes and counters (tests, audio soaks:
// two runs compare without listening). No device queue (real-time pacing; a fake clock makes that deterministic).
// SPDX-License-Identifier: MIT
#include <string.h>
#include "audiohost_out.h"

uint64_t audiohost_out_fnv1a64(uint64_t h, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static uint32_t no_queue(void *ctx, void *st) { (void)ctx, (void)st; return AUDIOHOST_OUT_NO_QUEUE; }
static uint32_t no_period(void *ctx, void *st) { (void)ctx, (void)st; return 0; }
static void *hash_open(void *ctx, const char *who, uint32_t rate, uint32_t ch) {
    AudiohostOutHash *s = (AudiohostOutHash *)ctx;
    (void)who;
    if (!rate || !ch) return NULL;
    s->rate = rate, s->channels = ch, s->opened++;
    return s;
}
static int hash_submit(void *ctx, void *st, const float *f, uint32_t n) {
    AudiohostOutHash *s = (AudiohostOutHash *)ctx;
    if (st != s || !s->opened || s->closed >= s->opened) return -1;
    s->hash = audiohost_out_fnv1a64(s->hash, f, (size_t)n * s->channels * sizeof(float));
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t c = 0; c < s->channels; c++)
            if (f[(size_t)i * s->channels + c] != 0.0f) { s->nonzero_frames++; break; }
    }
    s->frames += n, s->submits++;
    return 0;
}
static void hash_close(void *ctx, void *st) { (void)st; ((AudiohostOutHash *)ctx)->closed++; }
void audiohost_out_hash_init(AudiohostOutHash *s) {
    memset(s, 0, sizeof *s);
    s->hash = AUDIOHOST_OUT_FNV_SEED;
    s->out.ctx = s, s->out.open = hash_open, s->out.submit = hash_submit;
    s->out.queued = no_queue, s->out.period = no_period, s->out.close = hash_close;
}
