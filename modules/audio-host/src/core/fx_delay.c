// src/core/fx_delay.c: delay lines, the decay delay and the delay effect (Ryujinx DelayCommand / DelayState, MIT; moved, AH2). SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdlib.h>
#include "core_internal.h"

void dl_set(DelayLine *d, float ms) {
    uint32_t n = (uint32_t)roundf(d->sr * ms);
    d->count = n < d->max ? n : d->max;
    d->cur = 0;
    d->last = d->count ? d->count - 1 : 0;
}
void dl_init(DelayLine *d, uint32_t sr, float ms_max) {
    d->sr = sr;
    d->max = (uint32_t)roundf(sr * ms_max);
    free(d->buf);
    d->buf = calloc(d->max + 1, sizeof(float));
    dl_set(d, ms_max);
}
float dl_read(DelayLine *d) { return d->buf[d->cur]; }
float dl_update(DelayLine *d, float v) {
    float o = d->buf[d->cur];
    d->buf[d->cur++] = v;
    if (d->cur >= d->last) d->cur = 0;
    return o;
}
float dl_tap_unsafe(DelayLine *d, uint32_t idx, int off) {
    int t = (int)d->cur - ((int)idx + off);
    if (t < 0) t += (int)d->count;
    if (t < 0 || (uint32_t)t > d->max) return 0;
    return d->buf[t];
}
float dl_tap(DelayLine *d, uint32_t idx) {
    if (idx >= d->count) idx = d->count ? d->count - 1 : 0;
    return dl_tap_unsafe(d, idx, -1);
}

float dd_update(DecayDelay *d, float v) {
    float p = v - d->rate * dl_read(&d->dl);
    return dl_update(&d->dl, p) + p * d->rate;
}

// The delay's gains from its parameters (DelayState.UpdateParameter).
void delay_gains(Effect *fx) {
    uint32_t q[6];  // in, feedback, out, dry, channel spread, low pass (Q14)
    memcpy(q, fx->dl_raw + 0x1C, sizeof q);
    float spread = q[4] / 16384.0f;
    fx->dl_in_gain = q[0] / 16384.0f;
    fx->dl_fb_raw = q[1] / 16384.0f;
    fx->dl_fb = fx->dl_fb_raw * 0.98f;
    fx->dl_out_gain = q[2] / 16384.0f;
    fx->dl_dry = q[3] / 16384.0f;
    fx->dl_base = (1.0f - spread) * fx->dl_fb;
    fx->dl_cross = (fx->dl_ch == 4 || fx->dl_ch == 6 ? spread * 0.5f : spread) * fx->dl_fb;
    fx->dl_lp_fb = 0.95f * (q[5] / 16384.0f);
    fx->dl_lp_base = 1.0f - fx->dl_lp_fb;
}

// A delay as Ryujinx' DelayCommand runs it: each channel's delay line is fed with the input (in gain) plus the
// delayed signal through a feedback matrix (base gain on the channel itself, cross gain to its neighbours; mono:
// feedback only), through a one-pole low pass; out = input * dry + delayed * out gain. (Ryujinx scales by 64 and
// back: linear, left out.) Disabled or NXGLUE_DEBUG_TEST=no_delay=1: input to output.
void delay_process(Graph *r, Effect *fx, Mix *m, uint32_t N) {
    int ch = fx->dl_ch;
    float *in[6], *out[6];
    for (int c = 0; c < ch; c++) {
        if (fx->dl_in[c] >= m->bufs || fx->dl_out[c] >= m->bufs) return;
        in[c] = m->buf + (fx->dl_in[c] % MIXBUF_MAX) * N;
        out[c] = m->buf + (fx->dl_out[c] % MIXBUF_MAX) * N;
    }
    if (!fx->enabled || r->no_delay) {
        for (int c = 0; c < ch; c++) if (in[c] != out[c]) memcpy(out[c], in[c], N * sizeof(float));
        return;
    }
    float b = fx->dl_base, x = fx->dl_cross, f[6][6] = {{0}};
    if (ch == 2) {
        f[0][0] = f[1][1] = b, f[0][1] = f[1][0] = x;
    } else if (ch == 4) {  // (front left, front right, rear left, rear right: each channel with its two neighbours)
        static const int8_t q[4][4] = {{0, 1, 1, -1}, {1, 0, -1, 1}, {1, -1, 0, 1}, {-1, 1, 1, 0}};
        for (int i = 0; i < 4; i++) for (int k = 0; k < 4; k++) f[i][k] = q[i][k] == 0 ? b : q[i][k] > 0 ? x : 0;
    } else if (ch == 6) {  // (a ring 0-2-3-1-4-0, channel 5 only with itself)
        static const int8_t q[6][6] = {{0, -1, 1, -1, 1, -1}, {-1, 0, -1, 1, 1, -1}, {1, -1, 0, 1, -1, -1},
                                       {-1, 1, 1, 0, -1, -1}, {1, 1, -1, -1, 0, -1}, {-1, -1, -1, -1, -1, 0}};
        for (int i = 0; i < 6; i++) for (int k = 0; k < 6; k++) f[i][k] = q[i][k] == 0 ? b : q[i][k] > 0 ? x : 0;
    }
    for (uint32_t s = 0; s < N; s++) {
        float cin[6], dv[6];
        for (int c = 0; c < ch; c++) cin[c] = in[c][s], dv[c] = dl_read(&fx->dl[c]);
        if (ch == 1) {
            float lp = (cin[0] * fx->dl_in_gain + dv[0] * fx->dl_fb_raw) * fx->dl_lp_base + fx->dl_z[0] * fx->dl_lp_fb;
            fx->dl_z[0] = lp;
            dl_update(&fx->dl[0], lp);
        } else {
            for (int c = 0; c < ch; c++) {
                float t = cin[c] * fx->dl_in_gain;
                for (int k = 0; k < ch; k++) t += f[c][k] * dv[k];
                float lp = fx->dl_lp_fb * fx->dl_z[c] + t * fx->dl_lp_base;
                fx->dl_z[c] = lp;
                dl_update(&fx->dl[c], lp);
            }
        }
        for (int c = 0; c < ch; c++) out[c][s] = cin[c] * fx->dl_dry + dv[c] * fx->dl_out_gain;
    }
}
