// src/core/ctr_mix.c: the CTR mixer: 3 intermediate mixes of 4 channels, the AUX A / B buses (straight, a caller's hook,
// the core's reverb or delay), the master at 32728 Hz in 160-sample frames (CONTRACTS 4.1). Design after zakuro-core
// dsp_mixer.rs (MIT, (c) 2026 fearkov), re-implemented in C. SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "ctr_internal.h"

#define CTR_SR_MS 32   // the effect kernels' whole samples per millisecond (32728 Hz: their times read about 2 % short)

void ctr_log(const AudiohostCtr *c, const char *fmt, ...) {
    if (!c->cfg.log) return;
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    c->cfg.log(c->cfg.user, msg);
}

int audiohost_ctr_create(const AudiohostCtrConfig *cfg, AudiohostCtr **out) {
    if (!out) return -1;
    *out = NULL;
    if (!cfg || cfg->size < offsetof(AudiohostCtrConfig, mem) + sizeof cfg->mem) return -1;
    AudiohostCtrConfig k;
    memset(&k, 0, sizeof k);
    memcpy(&k, cfg, cfg->size < sizeof k ? cfg->size : sizeof k);
    if (!k.mem) return -1;
    AudiohostCtr *c = (AudiohostCtr *)calloc(1, sizeof *c);
    if (!c) return -2;
    c->cfg = k;
    for (int i = 0; i < AUDIOHOST_CTR_VOICES; i++) ctr_voice_default(&c->v[i]);
    ctr_poly_init(c->poly);
    *out = c;
    return 0;
}

static void dl_free(DelayLine *d) { free(d->buf); d->buf = NULL; }
void ctr_aux_free(CtrAux *a) {
    for (int i = 0; i < 4; i++) dl_free(&a->rv.fdn[i]), dl_free(&a->rv.decay[i].dl);
    dl_free(&a->rv.pre), dl_free(&a->rv.fc);
    for (int i = 0; i < 6; i++) dl_free(&a->dl.dl[i]);
    memset(a, 0, sizeof *a);
}

void audiohost_ctr_destroy(AudiohostCtr *c) {
    if (!c) return;
    for (int i = 0; i < AUDIOHOST_CTR_VOICES; i++) free(c->v[i].decoded), free(c->v[i].src_bytes);
    for (int b = 0; b < 2; b++) ctr_aux_free(&c->aux[b]);
    free(c);
}

void audiohost_ctr_mix_volume(AudiohostCtr *c, uint32_t mix, float volume) {
    if (c && mix < AUDIOHOST_CTR_MIXES) c->volume[mix] = isfinite(volume) ? volume : 0.0f;
}
void audiohost_ctr_mix_mono(AudiohostCtr *c, int mono) { if (c) c->mono = mono != 0; }

static int q14ok(float x) { return isfinite(x) && x >= 0.0f && x < 131072.0f; }
static int32_t q14(float x) { return (int32_t)lroundf(x * 16384.0f); }

int audiohost_ctr_aux(AudiohostCtr *c, uint32_t bus, const AudiohostCtrAux *aux) {
    if (!c || bus > 1) return -1;
    CtrAux *a = &c->aux[bus];
    ctr_aux_free(a);
    if (!aux || aux->size < offsetof(AudiohostCtrAux, mode) + sizeof aux->mode) return -1;
    AudiohostCtrAux p;
    memset(&p, 0, sizeof p);
    memcpy(&p, aux, aux->size < sizeof p ? aux->size : sizeof p);
    switch (p.mode) {
    case AUDIOHOST_CTR_AUX_OFF:
    case AUDIOHOST_CTR_AUX_HOOK: a->mode = p.mode; return 0;
    case AUDIOHOST_CTR_AUX_REVERB: {
        const float g[] = {p.early_gain, p.late_gain, p.pre_delay_ms, p.decay_time_s, p.hf_decay_ratio, p.coloration,
                           p.reverb_gain, p.out_gain, p.dry_gain};
        for (unsigned i = 0; i < sizeof g / sizeof g[0]; i++) if (!q14ok(g[i])) return -1;
        if (p.early_mode > 4 || p.late_mode > 4 || p.pre_delay_ms > 150.0f) return -1;
        ReverbParam *r = &a->rv.p;
        r->ch = r->ch_max = 4;
        for (int i = 0; i < 4; i++) r->input[i] = r->output[i] = (uint8_t)i;
        r->sample_rate = CTR_SR_MS * 16384;
        r->early_mode = (int32_t)p.early_mode, r->late_mode = (int32_t)p.late_mode;
        r->early_gain = q14(p.early_gain), r->late_gain = q14(p.late_gain), r->pre_delay = q14(p.pre_delay_ms);
        r->decay_time = q14(p.decay_time_s), r->hf_decay_ratio = q14(p.hf_decay_ratio), r->coloration = q14(p.coloration);
        r->reverb_gain = q14(p.reverb_gain), r->out_gain = q14(p.out_gain), r->dry_gain = q14(p.dry_gain);
        reverb_init(&a->rv);
        if (!a->rv.pre.buf || !a->rv.fc.buf) { ctr_aux_free(a); return -1; }
        a->mode = p.mode;
        return 0;
    }
    case AUDIOHOST_CTR_AUX_DELAY: {
        const float g[] = {p.in_gain, p.feedback, p.delay_out_gain, p.delay_dry_gain, p.spread, p.lowpass};
        for (unsigned i = 0; i < sizeof g / sizeof g[0]; i++) if (!q14ok(g[i])) return -1;
        if (!isfinite(p.delay_ms) || !isfinite(p.delay_max_ms) || p.delay_ms < 0 || p.delay_max_ms <= 0 ||
            p.delay_max_ms > 10000.0f || p.delay_ms > p.delay_max_ms || p.spread > 1.0f || p.lowpass > 1.0f)
            return -1;
        Effect *fx = &a->dl;
        fx->type = 3, fx->enabled = 1, fx->dl_ch = 4;
        for (int i = 0; i < 4; i++) fx->dl_in[i] = fx->dl_out[i] = (uint8_t)i;
        uint32_t q[6] = {(uint32_t)q14(p.in_gain), (uint32_t)q14(p.feedback), (uint32_t)q14(p.delay_out_gain),
                         (uint32_t)q14(p.delay_dry_gain), (uint32_t)q14(p.spread), (uint32_t)q14(p.lowpass)};
        memcpy(fx->dl_raw + 0x1C, q, sizeof q);
        for (int i = 0; i < 4; i++) {
            dl_init(&fx->dl[i], CTR_SR_MS, p.delay_max_ms);
            if (!fx->dl[i].buf) { ctr_aux_free(a); return -1; }
            dl_set(&fx->dl[i], p.delay_ms);
        }
        delay_gains(fx);
        fx->dl_ready = true;
        a->mode = p.mode;
        return 0;
    }
    default: return -1;
    }
}

static int32_t sat_i32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}
static int32_t clamp16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

// a bus through the core's reverb / delay: the i32 mix as float samples (the kernels are linear), back saturated
static void aux_fx(CtrAux *a, int32_t in[4][CTR_N], int32_t out[4][CTR_N]) {
    float buf[4 * CTR_N], obuf[4 * CTR_N];
    float *pi[4], *po[4];
    for (int ch = 0; ch < 4; ch++) {
        for (uint32_t i = 0; i < CTR_N; i++) buf[ch * CTR_N + i] = (float)in[ch][i];
        pi[ch] = buf + ch * CTR_N, po[ch] = obuf + ch * CTR_N;
    }
    if (a->mode == AUDIOHOST_CTR_AUX_REVERB) {
        reverb_process(&a->rv, pi, po, CTR_N);
    } else {
        Graph g;
        memset(&g, 0, sizeof g);
        Mix m;
        memset(&m, 0, sizeof m);
        m.bufs = 4, m.buf = buf;
        delay_process(&g, &a->dl, &m, CTR_N);   // (in place: each sample's inputs are read before its outputs are written)
        memcpy(obuf, buf, sizeof obuf);
    }
    for (int ch = 0; ch < 4; ch++)
        for (uint32_t i = 0; i < CTR_N; i++) out[ch][i] = sat_i32(obuf[ch * CTR_N + i]);
}

const int32_t *audiohost_ctr_mix_samples(const AudiohostCtr *c, uint32_t mix, uint32_t ch) {
    return c && mix < AUDIOHOST_CTR_MIXES && ch < 4 ? c->out[mix][ch] : NULL;
}

void audiohost_ctr_frame(AudiohostCtr *c, int16_t *s16, float *f32) {
    if (!c) return;
    memset(c->mixes, 0, sizeof c->mixes);
    for (int i = 0; i < AUDIOHOST_CTR_VOICES; i++) {
        CtrVoice *v = &c->v[i];
        if (v->enabled) ctr_voice_frame(c, v);
        ctr_voice_mix(v, c->mixes);
    }
    memcpy(c->out[0], c->mixes[0], sizeof c->out[0]);
    for (uint32_t b = 0; b < 2; b++) {
        CtrAux *a = &c->aux[b];
        memcpy(c->out[b + 1], c->mixes[b + 1], sizeof c->out[b + 1]);
        if (a->mode == AUDIOHOST_CTR_AUX_HOOK && c->cfg.aux) c->cfg.aux(c->cfg.user, b, &c->mixes[b + 1][0][0], &c->out[b + 1][0][0]);
        else if (a->mode == AUDIOHOST_CTR_AUX_REVERB || a->mode == AUDIOHOST_CTR_AUX_DELAY) aux_fx(a, c->mixes[b + 1], c->out[b + 1]);
    }
    int16_t frame[CTR_N][2];
    memset(frame, 0, sizeof frame);
    for (int m = 0; m < AUDIOHOST_CTR_MIXES; m++) {
        float vol = c->volume[m];
        if (vol == 0.0f) continue;   // a mix at no volume adds nothing
        for (uint32_t i = 0; i < CTR_N; i++) {
            float a = (float)c->out[m][0][i] * vol, b = (float)c->out[m][1][i] * vol;
            float cc = (float)c->out[m][2][i] * vol, d = (float)c->out[m][3][i] * vol;
            int32_t l, r;
            if (c->mono) l = r = clamp16(sat_i32((a + b + cc + d) / 2.0f));
            else l = clamp16(sat_i32(a + cc)), r = clamp16(sat_i32(b + d));
            frame[i][0] = (int16_t)clamp16(frame[i][0] + l);
            frame[i][1] = (int16_t)clamp16(frame[i][1] + r);
        }
    }
    if (s16) memcpy(s16, frame, sizeof frame);
    if (f32) for (uint32_t i = 0; i < CTR_N; i++) f32[2 * i] = frame[i][0] / 32768.0f, f32[2 * i + 1] = frame[i][1] / 32768.0f;
}
