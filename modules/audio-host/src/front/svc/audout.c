// src/front/svc/audout.c: audout:u and IAudioOut: s16 buffers to the output, released as the device queue drains
// (or in real time without one) by the audout timer (moved from the service library, AH2). SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include "../front_internal.h"

// ------------------------------------------------------------------ audout (buffers released in real time)
// Buffers go to the sink (s16 -> float) and are released once the device queue has drained below its target, so the
// queue plays the role of the hardware's. Without a device queue they are released in real time.
typedef struct AudioOut {
    AudiohostInstance *inst;
    uint32_t rate, channels, state;
    uint64_t tags[64], sizes[64], datas[64];
    void *stream;
    int queued, released_n;
    uint64_t released[64];
    uint32_t ev_r, event_id;
    uint64_t played;
    pthread_mutex_t lock;
    uint32_t timer;
    int named, log;
    ProducerRt prt;
    // the buffer being played (the timer's own state)
    int cur;
    uint64_t cur_tag, cur_frames, cur_deadline;
    float *fbuf;
    size_t fcap;
} AudioOut;

static void audout_tick_body(AudioOut *a) {
    AudiohostInstance *inst = a->inst;
    AudiohostOut *k = inst->sink;
    const AudiohostClock *c = inst->clock;
    uint32_t ch = a->channels ? a->channels : 2;
    if (!a->cur) {
        uint64_t size = 0, data = 0, tag = 0;
        pthread_mutex_lock(&a->lock);
        if (a->state == 0 && a->queued) size = a->sizes[0], tag = a->tags[0], data = a->datas[0];
        pthread_mutex_unlock(&a->lock);
        if (!size) return;
        uint64_t frames = size / (2 * ch);
        const int16_t *pcm = data ? (const int16_t *)GI(inst, data, size, 0) : NULL;
        if (a->stream && pcm && frames) {
            size_t need = (size_t)frames * ch;
            if (need > a->fcap) {
                float *nb = (float *)realloc(a->fbuf, need * sizeof(float));
                if (nb) a->fbuf = nb, a->fcap = need;
            }
            if (need <= a->fcap) {
                for (size_t i = 0; i < need; i++) a->fbuf[i] = pcm[i] / 32768.0f;
                k->submit(k->ctx, a->stream, a->fbuf, (uint32_t)frames);
            }
        }
        a->cur = 1, a->cur_tag = tag, a->cur_frames = frames;
        a->cur_deadline = c->monotonic_ns(c->ctx) + frames * 1000000000ull / (a->rate ? a->rate : 48000);
    }
    uint32_t q = a->stream ? k->queued(k->ctx, a->stream) : AUDIOHOST_OUT_NO_QUEUE;
    if (q != AUDIOHOST_OUT_NO_QUEUE) {
        uint32_t p = k->period(k->ctx, a->stream);
        if (q > 2 * (p ? p : 1024)) return;   // (the device still has more than two periods queued)
    } else if (c->monotonic_ns(c->ctx) < a->cur_deadline) {
        return;
    }
    pthread_mutex_lock(&a->lock);
    if (a->queued && a->tags[0] == a->cur_tag) {
        if (a->released_n < 64) a->released[a->released_n++] = a->tags[0];
        memmove(a->tags, a->tags + 1, (a->queued - 1) * 8);
        memmove(a->sizes, a->sizes + 1, (a->queued - 1) * 8);
        memmove(a->datas, a->datas + 1, (a->queued - 1) * 8);
        a->queued--;
        a->played += a->cur_frames;
    }
    pthread_mutex_unlock(&a->lock);
    a->cur = 0;
    event_signal(inst, a->event_id);
}
// the audout timer, every 1 ms: names its thread and asks for real time on the first tick (rt.c)
static void audout_tick(void *user) {
    AudioOut *a = (AudioOut *)user;
    AudiohostInstance *inst = a->inst;
    if (!a->named) {
        a->named = 1;
        if (inst->host.thread_name) inst->host.thread_name(inst->host.ctx, "audout");
        if (inst->rt) audiohost__producer_rt(inst, &a->prt, "audout", 1000000);
    }
    uint64_t t0 = a->prt.on ? inst->clock->monotonic_ns(inst->clock->ctx) : 0;
    audout_tick_body(a);
    if (a->prt.on) audiohost__producer_rt_tick(inst, &a->prt, "audout", inst->clock->monotonic_ns(inst->clock->ctx) - t0, 1000000);
}

void audiohost__audout_free(AudioOut *a) {
    AudiohostInstance *inst = a->inst;
    if (a->timer) inst->clock->timer_stop(inst->clock->ctx, a->timer);
    if (a->stream) inst->sink->close(inst->sink->ctx, a->stream);
    pthread_mutex_destroy(&a->lock);
    free(a->fbuf);
    free(a);
}

static void audio_out_request(AudioOut *a, const AudiohostReq *req, AudiohostResp *resp) {
    AudiohostInstance *inst = a->inst;
    if (a->log && req->cmd != 3 && req->cmd != 7) {
        const AudiohostBuf *ob = req_out_buf(req, 0);
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audout] cmd %u out %llx/%llx", req->cmd, ob ? (unsigned long long)ob->addr : 0ull,
                     ob ? (unsigned long long)ob->size : 0ull);
    }
    switch (req->cmd) {
    case 0: OUTW(uint32_t, 0) = a->state; resp_size(resp, 4); break;   // GetAudioOutState
    case 1: a->state = 0; break;                                       // Start
    case 2: a->state = 1; break;                                       // Stop
    case 3: case 7: {  // AppendAudioOutBuffer(tag) <- AudioOutBuffer {next, samples, capacity, size, offset}
        const AudiohostBuf *b = req_in_buf(req, 0);
        uint64_t tag = 0;
        if (req->data && req->data_size >= 8) memcpy(&tag, req->data, 8);
        const uint64_t *ab = b && b->size >= 0x28 ? (const uint64_t *)GI(inst, b->addr, 0x28, 0) : NULL;
        uint64_t size = ab ? ab[3] : 0, data = ab ? ab[1] + ab[4] : 0;
        if (a->log && ab)
            audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audout] append tag %llx buf %llx size %llx: %llx %llx %llx %llx %llx",
                         (unsigned long long)tag, (unsigned long long)b->addr, (unsigned long long)b->size,
                         (unsigned long long)ab[0], (unsigned long long)ab[1], (unsigned long long)ab[2],
                         (unsigned long long)ab[3], (unsigned long long)ab[4]);
        pthread_mutex_lock(&a->lock);
        if (a->queued < 64) {
            a->tags[a->queued] = tag;
            a->sizes[a->queued] = size ? size : 4096;
            a->datas[a->queued] = size ? data : 0;
            a->queued++;
        }
        pthread_mutex_unlock(&a->lock);
        break;
    }
    case 4: resp_copy(resp, a->ev_r); break;  // RegisterBufferEvent
    case 5: case 8: {  // GetReleasedAudioOutBuffers -> tags
        const AudiohostBuf *b = req_out_buf(req, 0);
        uint64_t *o = b && b->size ? (uint64_t *)GI(inst, b->addr, b->size, 1) : NULL;
        pthread_mutex_lock(&a->lock);
        int n = a->released_n;
        int max = o ? (int)(b->size / 8) : 0;
        if (n > max) n = max;
        if (o) memset(o, 0, b->size);  // SDK reads entry 0 even when n == 0
        for (int i = 0; i < n; i++) o[i] = a->released[i];
        if (a->log && n) audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audout] released %d (first %llx)", n, (unsigned long long)a->released[0]);
        memmove(a->released, a->released + n, (a->released_n - n) * 8);
        a->released_n -= n;
        pthread_mutex_unlock(&a->lock);
        OUTW(uint32_t, 0) = (uint32_t)n;
        resp_size(resp, 4);
        break;
    }
    case 6: OUTW(uint8_t, 0) = 0; resp_size(resp, 1); break;
    case 9: OUTW(uint32_t, 0) = (uint32_t)a->queued; resp_size(resp, 4); break;
    case 10: OUTW(uint64_t, 0) = a->played; resp_size(resp, 8); break;
    case 11: OUTW(uint8_t, 0) = 1; resp_size(resp, 1); break;
    case 12: break;
    case 13: OUTW(float, 0) = 1.0f; resp_size(resp, 4); break;
    default: audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audout] IAudioOut cmd %u (ok)", req->cmd);
    }
}

static void audout_u_request(AudiohostInstance *inst, const AudiohostReq *req, AudiohostResp *resp) {
    switch (req->cmd) {
    case 0: case 2: {  // ListAudioOuts
        const AudiohostBuf *b = req_out_buf(req, 0);
        char *p = b && b->size >= 0x100 ? (char *)GI(inst, b->addr, 0x100, 1) : NULL;
        if (p) strcpy(p, "DeviceOut");
        OUTW(uint32_t, 0) = 1;
        resp_size(resp, 4);
        break;
    }
    case 1: case 3: {  // OpenAudioOut(rate, channels, aruid, name) -> rate, channels, format, state + IAudioOut
        AudioOut *a = (AudioOut *)calloc(1, sizeof *a);
        if (!a) return;
        uint32_t rate = 0;
        uint16_t chans = 0;
        if (req->data && req->data_size >= 6) memcpy(&rate, req->data, 4), memcpy(&chans, req->data + 4, 2);
        a->inst = inst;
        a->rate = rate ? rate : 48000;
        a->channels = chans ? chans : 2;
        if (a->channels != 1 && a->channels != 2 && a->channels != 6) a->channels = 2;
        a->state = 1;
        a->log = flag(audiohost__setting(inst, "NXGLUE_DEBUG_LOG:audio_log"));
        pthread_mutex_init(&a->lock, NULL);
        a->event_id = event_new(inst, &a->ev_r);
        AudiohostOut *k = inst->sink;
        a->stream = k->open(k->ctx, "audout", a->rate, a->channels);
        if (!audiohost__track(inst, NULL, a)) { audiohost__log(inst, AUDIOHOST_LOG_WARN, "[audout] too many outputs"); audiohost__audout_free(a); return; }
        a->timer = inst->clock->timer_start(inst->clock->ctx, "audout", 1000000, audout_tick, a);
        const AudiohostBuf *b = req_out_buf(req, 0);
        char *p = b && b->size ? (char *)GI(inst, b->addr, b->size, 1) : NULL;
        if (p) strncpy(p, "DeviceOut", b->size);
        OUTW(uint32_t, 0) = a->rate;
        OUTW(uint32_t, 4) = a->channels;
        OUTW(uint32_t, 8) = 2;  // PCM16
        OUTW(uint32_t, 12) = 1; // stopped
        resp_size(resp, 16);
        resp_object(inst, resp, AUDIOHOST_OBJ_AUDIO_OUT, a);
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audout] opened %u Hz, %u ch", a->rate, a->channels);
        break;
    }
    default: audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audout] cmd %u (ok)", req->cmd);
    }
}

int audiohost__audout_request(AudiohostInstance *inst, AudiohostObject *o, const AudiohostReq *req, AudiohostResp *resp) {
    switch (o->kind) {
    case AUDIOHOST_OBJ_AUDOUT_U: audout_u_request(inst, req, resp); break;
    case AUDIOHOST_OBJ_AUDIO_OUT: audio_out_request((struct AudioOut *)o->p, req, resp); break;
    default: return AUDIOHOST_E_NOT_FOUND;
    }
    return AUDIOHOST_OK;
}
