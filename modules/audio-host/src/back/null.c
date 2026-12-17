// src/back/null.c: the null output: every stream is "none" (silent; the caller paces in real time: benches).
// SPDX-License-Identifier: MIT
#include "audiohost_out.h"

static void *null_open(void *ctx, const char *who, uint32_t rate, uint32_t ch) { (void)ctx, (void)who, (void)rate, (void)ch; return NULL; }
static int null_submit(void *ctx, void *st, const float *f, uint32_t n) { (void)ctx, (void)st, (void)f, (void)n; return 0; }
static uint32_t no_queue(void *ctx, void *st) { (void)ctx, (void)st; return AUDIOHOST_OUT_NO_QUEUE; }
static uint32_t no_period(void *ctx, void *st) { (void)ctx, (void)st; return 0; }
static void null_close(void *ctx, void *st) { (void)ctx, (void)st; }
void audiohost_out_null(AudiohostOut *out) {
    out->ctx = NULL, out->open = null_open, out->submit = null_submit, out->queued = no_queue, out->period = no_period;
    out->close = null_close;
}
