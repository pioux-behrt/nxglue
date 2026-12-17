// src/back/sink.c: the null and hashing audio sinks (tests, benches with audio off, audio soaks). SPDX-License-Identifier: MIT
#include <string.h>
#include "syshost_back.h"

uint64_t syshost__back_fnv1a64(uint64_t h, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static void *null_open(void *ctx, const char *who, uint32_t rate, uint32_t ch) { (void)ctx, (void)who, (void)rate, (void)ch; return NULL; }
static int null_submit(void *ctx, void *st, const float *f, uint32_t n) { (void)ctx, (void)st, (void)f, (void)n; return 0; }
static uint32_t no_queue(void *ctx, void *st) { (void)ctx, (void)st; return SYSHOST_BACK_SINK_NO_QUEUE; }
static uint32_t no_period(void *ctx, void *st) { (void)ctx, (void)st; return 0; }
static void null_close(void *ctx, void *st) { (void)ctx, (void)st; }
void syshost__back_sink_null(SyshostBackSink *out) {
    out->ctx = NULL, out->open = null_open, out->submit = null_submit, out->queued = no_queue, out->period = no_period;
    out->close = null_close;
}

static void *hash_open(void *ctx, const char *who, uint32_t rate, uint32_t ch) {
    SyshostBackHashSink *s = (SyshostBackHashSink *)ctx;
    (void)who;
    if (!rate || !ch) return NULL;
    s->rate = rate, s->channels = ch, s->opened++;
    return s;
}
static int hash_submit(void *ctx, void *st, const float *f, uint32_t n) {
    SyshostBackHashSink *s = (SyshostBackHashSink *)ctx;
    if (st != s || !s->opened || s->closed >= s->opened) return -1;
    s->hash = syshost__back_fnv1a64(s->hash, f, (size_t)n * s->channels * sizeof(float));
    for (uint32_t i = 0; i < n; i++) {
        for (uint32_t c = 0; c < s->channels; c++)
            if (f[(size_t)i * s->channels + c] != 0.0f) { s->nonzero_frames++; break; }
    }
    s->frames += n, s->submits++;
    return 0;
}
static void hash_close(void *ctx, void *st) { (void)st; ((SyshostBackHashSink *)ctx)->closed++; }
void syshost__back_sink_hash_init(SyshostBackHashSink *s) {
    memset(s, 0, sizeof *s);
    s->hash = SYSHOST_BACK_FNV_SEED;
    s->sink.ctx = s, s->sink.open = hash_open, s->sink.submit = hash_submit;
    s->sink.queued = no_queue, s->sink.period = no_period, s->sink.close = hash_close;
}
