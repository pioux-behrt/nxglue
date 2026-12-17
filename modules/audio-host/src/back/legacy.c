// src/back/legacy.c: an embedder's size-first device table behind AudiohostOut (the outputs ports wrote before
// audio-host owned the device; kept until they move to the library's output). SPDX-License-Identifier: MIT
#include <stddef.h>
#include <string.h>
#include "audiohost_out.h"

static void *ps_open(void *ctx, const char *who, uint32_t rate, uint32_t ch) {
    AudiohostOutTable *p = &((AudiohostOutLegacy *)ctx)->table;
    return p->open ? p->open(p->ctx, who, rate, ch) : NULL;
}
static int ps_submit(void *ctx, void *st, const float *f, uint32_t n) {
    AudiohostOutTable *p = &((AudiohostOutLegacy *)ctx)->table;
    return p->submit ? p->submit(p->ctx, st, f, n) : 0;
}
static uint32_t ps_queued(void *ctx, void *st) {
    AudiohostOutTable *p = &((AudiohostOutLegacy *)ctx)->table;
    return p->queued ? p->queued(p->ctx, st) : AUDIOHOST_OUT_NO_QUEUE;
}
static uint32_t ps_period(void *ctx, void *st) {
    AudiohostOutTable *p = &((AudiohostOutLegacy *)ctx)->table;
    return p->period ? p->period(p->ctx, st) : 0;
}
static void ps_close(void *ctx, void *st) {
    AudiohostOutTable *p = &((AudiohostOutLegacy *)ctx)->table;
    if (p->close) p->close(p->ctx, st);
}
int audiohost_out_legacy_init(AudiohostOutLegacy *l, const AudiohostOutTable *t) {
    if (!l || !t || t->size < offsetof(AudiohostOutTable, close) + sizeof t->close) return -1;
    memcpy(&l->table, t, sizeof l->table);
    AudiohostOut *b = &l->out;
    b->ctx = l, b->open = ps_open, b->submit = ps_submit, b->queued = ps_queued, b->period = ps_period, b->close = ps_close;
    return 0;
}
