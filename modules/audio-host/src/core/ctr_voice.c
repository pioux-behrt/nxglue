// src/core/ctr_voice.c: the CTR voice engine: 24 voices, PCM8 / PCM16 / DSP-ADPCM, the buffer queue, interpolation
// none / linear / polyphase, the voice filters, gains into the intermediate mixes (CONTRACTS 4.1). Design after
// zakuro-core dsp_voices.rs (MIT, (c) 2026 fearkov), re-implemented in C. SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdlib.h>
#include "ctr_internal.h"

// ---- the polyphase filter: an interpolating windowed sinc (Kaiser, beta 6, half width 4 samples, cut at half the
// input rate: phase 0 is the input sample itself, so a whole step plays the samples as they are).
// Taps at the inputs -3 .. +4 around the output point; each phase is rounded to Q15 and made to sum to exactly 32768.
static double bessel_i0(double x) {   // the series, to its last term that still counts
    double sum = 1.0, term = 1.0, q = x * x / 4.0;
    for (int k = 1; k < 64; k++) {
        term *= q / ((double)k * (double)k);
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}
double ctr_poly_tap(double t) {
    const double fc = 0.5, beta = 6.0, half = 4.0, pi = 3.14159265358979323846;
    if (t <= -half || t >= half) return 0.0;
    double x = 2.0 * fc * t, s = x == 0.0 ? 1.0 : sin(pi * x) / (pi * x);
    double r = t / half;
    return 2.0 * fc * s * bessel_i0(beta * sqrt(1.0 - r * r)) / bessel_i0(beta);
}
void ctr_poly_init(int32_t poly[CTR_PHASES + 1][CTR_TAPS]) {
    for (int p = 0; p <= CTR_PHASES; p++) {
        double f = (double)p / CTR_PHASES, h[CTR_TAPS], sum = 0;
        for (int k = 0; k < CTR_TAPS; k++) sum += h[k] = ctr_poly_tap((double)(k - 3) - f);
        int32_t q[CTR_TAPS], qs = 0, big = 0;
        for (int k = 0; k < CTR_TAPS; k++) {
            q[k] = (int32_t)lround(h[k] / sum * 32768.0);
            qs += q[k];
            if (abs(q[k]) > abs(q[big])) big = k;
        }
        q[big] += 32768 - qs;   // the rounding left over goes to the largest tap
        for (int k = 0; k < CTR_TAPS; k++) poly[p][k] = q[k];
    }
}

static int32_t clamp16(int64_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int32_t)v; }
static int32_t wrap32(int64_t v) { return (int32_t)(uint32_t)(uint64_t)v; }
// f32 -> i32 as a saturating cast: NaN = 0
static int32_t sat_i32(float x) {
    if (x != x) return 0;
    if (x >= 2147483648.0f) return INT32_MAX;
    if (x <= -2147483648.0f) return INT32_MIN;
    return (int32_t)x;
}
static int32_t wadd(int32_t a, int32_t b) { return (int32_t)((uint32_t)a + (uint32_t)b); }

void ctr_voice_default(CtrVoice *v) {
    int16_t *dec = v->decoded;
    uint32_t cap = v->decoded_cap, scap = v->src_cap;
    uint8_t *sb = v->src_bytes;
    memset(v, 0, sizeof *v);
    v->decoded = dec, v->decoded_cap = cap, v->src_bytes = sb, v->src_cap = scap;   // (the allocations stay)
    v->rate = 1.0;
    v->format = AUDIOHOST_CTR_PCM16;
    v->interp = AUDIOHOST_CTR_INTERP_POLYPHASE;
    v->s_b0 = 1 << 15;
    v->b_b[0] = 1 << 14;
}

static void forget_decoded(CtrVoice *v) {
    v->ndecoded = 0;
    v->src_valid = 0;
}

// decodes an ADPCM buffer on from the history (unless the last decode was of the same bytes, coefficients and
// starting history: then the history goes where decoding again would leave it)
static void decode(CtrVoice *v, const uint8_t *data, uint32_t bytes, uint32_t count) {
    if (v->src_valid && v->src_count == count && v->src_len == bytes && !memcmp(v->src_start, v->hist, sizeof v->hist) &&
        !memcmp(v->src_coefs, v->coefs, sizeof v->coefs) && !memcmp(v->src_bytes, data, bytes)) {
        memcpy(v->hist, v->src_end, sizeof v->hist);
        return;
    }
    v->src_valid = 0;
    if (count > v->decoded_cap) {
        int16_t *d = (int16_t *)realloc(v->decoded, (size_t)count * sizeof(int16_t));
        if (!d) { forget_decoded(v); return; }
        v->decoded = d, v->decoded_cap = count;
    }
    if (bytes > v->src_cap) {
        uint8_t *b = (uint8_t *)realloc(v->src_bytes, bytes);
        if (!b) { forget_decoded(v); return; }
        v->src_bytes = b, v->src_cap = bytes;
    }
    memcpy(v->src_start, v->hist, sizeof v->hist);
    ChanState cs;
    memset(&cs, 0, sizeof cs);
    cs.h0 = v->hist[0], cs.h1 = v->hist[1];
    for (uint32_t s = 0; s < count; s++) v->decoded[s] = adpcm_next(data, bytes, s, v->coefs, &cs);
    v->ndecoded = count;
    v->hist[0] = cs.h0, v->hist[1] = cs.h1;
    memcpy(v->src_bytes, data, bytes);
    v->src_len = bytes, v->src_count = count;
    memcpy(v->src_coefs, v->coefs, sizeof v->coefs);
    memcpy(v->src_end, v->hist, sizeof v->hist);
    v->src_valid = 1;
}

// starts the next buffer, the lowest id waiting (the first of equal ids)
static int dequeue(AudiohostCtr *c, CtrVoice *v) {
    if (!v->nqueue) return 0;
    uint32_t i = 0;
    for (uint32_t k = 1; k < v->nqueue; k++) if (v->queue[k].id < v->queue[i].id) i = k;
    CtrBuf b = v->queue[i];
    if (b.looping) {
        v->queue[i].has_played = 1;
    } else {
        memmove(&v->queue[i], &v->queue[i + 1], (v->nqueue - i - 1) * sizeof(CtrBuf));
        v->nqueue--;
    }
    uint32_t start = b.has_played ? 0 : b.play_position < b.length ? b.play_position : b.length;  // the first pass only
    v->length = b.length;
    v->remaining = b.length - start;
    v->position = start;
    v->fraction = 0.0;
    v->current_id = b.id;
    v->last_id = 0;
    v->buffer_update = b.from_queue && !b.has_played;
    if (b.has_adpcm) v->hist[0] = b.adpcm_yn[0], v->hist[1] = b.adpcm_yn[1];
    if (b.format == AUDIOHOST_CTR_ADPCM) {
        uint32_t bytes = (uint32_t)(((uint64_t)b.length + 13) / 14 * 8);
        const uint8_t *data = bytes ? c->cfg.mem(c->cfg.user, b.addr & ~3u, bytes) : NULL;
        if (data) decode(v, data, bytes, b.length);
        else {
            forget_decoded(v);
            if (bytes) ctr_log(c, "[ctr] an ADPCM buffer at 0x%08X is not in memory", b.addr);
        }
    } else {
        forget_decoded(v);
    }
    v->playing = b;
    v->has_playing = 1;
    return 1;
}

// ---- sample sources: one sample (both channels) of the buffer at hand by index
enum { SRC_ZERO, SRC_ADPCM, SRC_PCM8, SRC_PCM16, SRC_SLOW };
typedef struct {
    int kind, stereo;
    const uint8_t *data;
    const int16_t *dec;
    uint32_t ndec;
    const CtrBuf *b;
    AudiohostCtr *c;
} Src;

static void src_read(const Src *s, uint32_t i, int32_t x[2]) {
    switch (s->kind) {
    case SRC_ADPCM: x[0] = x[1] = i < s->ndec ? s->dec[i] : 0; return;
    case SRC_PCM8:
        if (s->stereo) x[0] = (int8_t)s->data[i * 2] * 256, x[1] = (int8_t)s->data[i * 2 + 1] * 256;
        else x[0] = x[1] = (int8_t)s->data[i] * 256;
        return;
    case SRC_PCM16: {
        const uint8_t *p = s->data + (size_t)i * (s->stereo ? 4 : 2);
        x[0] = (int16_t)(uint16_t)(p[0] | p[1] << 8);
        x[1] = s->stereo ? (int16_t)(uint16_t)(p[2] | p[3] << 8) : x[0];
        return;
    }
    case SRC_SLOW: {   // not all of the buffer is in memory: each sample read by itself
        uint32_t ch = s->b->stereo ? 2 : 1, at = s->b->addr & ~3u;
        if (s->b->format == AUDIOHOST_CTR_PCM8) {
            const uint8_t *d = s->c->cfg.mem(s->c->cfg.user, at + i * ch, ch);
            if (d) x[0] = (int8_t)d[0] * 256, x[1] = (int8_t)d[ch - 1] * 256;
            else x[0] = x[1] = 0;
        } else {
            const uint8_t *d = s->c->cfg.mem(s->c->cfg.user, at + i * ch * 2, ch * 2);
            if (d) x[0] = (int16_t)(uint16_t)(d[0] | d[1] << 8), x[1] = (int16_t)(uint16_t)(d[ch * 2 - 2] | d[ch * 2 - 1] << 8);
            else x[0] = x[1] = 0;
        }
        return;
    }
    default: x[0] = x[1] = 0; return;
    }
}

static int16_t lerp1(int32_t a, int32_t b, double f) { return (int16_t)(int32_t)((double)a + ((double)b - (double)a) * f); }

// the polyphase output at input `at` + fraction f: inputs before the buffer come from the tail of the one before
static void poly_sample(const AudiohostCtr *c, const CtrVoice *v, const Src *s, uint32_t at, uint32_t last, double f, int16_t out[2]) {
    int p = (int)(f * CTR_PHASES + 0.5);
    if (p > CTR_PHASES) p = CTR_PHASES;
    int64_t acc[2] = {0, 0};
    for (int k = 0; k < CTR_TAPS; k++) {
        int64_t j = (int64_t)at + k - 3;
        int32_t x[2];
        if (j < 0) x[0] = v->tail[0][CTR_TAIL + j], x[1] = v->tail[1][CTR_TAIL + j];
        else src_read(s, (uint32_t)j < last ? (uint32_t)j : last, x);
        acc[0] += (int64_t)c->poly[p][k] * x[0];
        acc[1] += (int64_t)c->poly[p][k] * x[1];
    }
    out[0] = (int16_t)clamp16((acc[0] + 16384) >> 15);
    out[1] = (int16_t)clamp16((acc[1] + 16384) >> 15);
}

// plays the buffer at hand into the frame from `output` on: at least one sample, on until the frame is full or the
// buffer ran out; returns where the frame got to
static uint32_t play_from(AudiohostCtr *c, CtrVoice *v, const Src *s, uint32_t output, uint32_t last) {
    for (;;) {
        uint32_t at = v->length - v->remaining;
        int32_t x0[2];
        src_read(s, at < last ? at : last, x0);
        if (v->interp == AUDIOHOST_CTR_INTERP_NONE || v->fraction == 0.0) {
            v->frame[output][0] = (int16_t)x0[0], v->frame[output][1] = (int16_t)x0[1];
        } else if (v->interp == AUDIOHOST_CTR_INTERP_LINEAR) {
            int32_t x1[2];
            src_read(s, at + 1 < last ? at + 1 : last, x1);
            v->frame[output][0] = lerp1(x0[0], x1[0], v->fraction);
            v->frame[output][1] = lerp1(x0[1], x1[1], v->fraction);
        } else {
            poly_sample(c, v, s, at, last, v->fraction, v->frame[output]);
        }
        output++;
        // each output sample consumes `rate` input samples
        double input = v->fraction + v->rate;
        uint32_t whole = input >= 4294967296.0 ? UINT32_MAX : (uint32_t)input;
        uint32_t consumed = whole < v->remaining ? whole : v->remaining;
        double f = input - (double)consumed;
        v->fraction = f > 0.0 ? f : 0.0;
        v->remaining -= consumed;
        if (output == CTR_N || v->remaining == 0) return output;
    }
}

// the 3 samples before the next buffer's first, when this one ran out
static void keep_tail(CtrVoice *v, const Src *s) {
    int16_t t[2][CTR_TAIL];
    for (int k = 0; k < CTR_TAIL; k++) {
        int64_t j = (int64_t)v->length - CTR_TAIL + k;   // relative to this buffer's start
        int32_t x[2];
        if (j < 0) x[0] = v->tail[0][CTR_TAIL + j], x[1] = v->tail[1][CTR_TAIL + j];
        else src_read(s, (uint32_t)j, x);
        t[0][k] = (int16_t)x[0], t[1][k] = (int16_t)x[1];
    }
    memcpy(v->tail, t, sizeof t);
}

static uint32_t play_buffer(AudiohostCtr *c, CtrVoice *v, uint32_t output) {
    Src s = {.kind = SRC_ZERO, .c = c};
    if (!v->has_playing) return play_from(c, v, &s, output, 0);
    const CtrBuf *b = &v->playing;
    s.b = b;
    s.stereo = b->stereo;
    uint32_t last = b->length ? b->length - 1 : 0;
    if (b->format == AUDIOHOST_CTR_ADPCM) {
        s.kind = SRC_ADPCM, s.dec = v->decoded, s.ndec = v->ndecoded;
    } else {
        uint64_t bytes = (uint64_t)b->length * (b->format == AUDIOHOST_CTR_PCM8 ? 1 : 2) * (b->stereo ? 2 : 1);
        const uint8_t *data = b->length && bytes <= UINT32_MAX ? c->cfg.mem(c->cfg.user, b->addr & ~3u, (uint32_t)bytes) : NULL;
        s.kind = data ? (b->format == AUDIOHOST_CTR_PCM8 ? SRC_PCM8 : SRC_PCM16) : SRC_SLOW;
        s.data = data;
    }
    uint32_t r = play_from(c, v, &s, output, last);
    if (v->remaining == 0) keep_tail(v, &s);
    return r;
}

static void filters(CtrVoice *v, uint32_t n) {
    if (!v->simple_on && !v->biquad_on) return;
    for (uint32_t i = 0; i < n; i++) {
        for (int ch = 0; ch < 2; ch++) {
            int32_t x = v->frame[i][ch];
            if (v->simple_on) {
                x = clamp16(wrap32((int64_t)v->s_b0 * x + (int64_t)v->s_a1 * v->s_y1[ch]) >> 15);
                v->s_y1[ch] = x;
            }
            if (v->biquad_on) {
                int32_t x0 = x;
                int64_t acc = (int64_t)v->b_b[0] * x0 + (int64_t)v->b_b[1] * v->b_x[0][ch] + (int64_t)v->b_b[2] * v->b_x[1][ch] +
                              (int64_t)v->b_a[0] * v->b_y[0][ch] + (int64_t)v->b_a[1] * v->b_y[1][ch];
                x = clamp16(wrap32(acc) >> 14);
                v->b_x[1][ch] = v->b_x[0][ch], v->b_x[0][ch] = x0;
                v->b_y[1][ch] = v->b_y[0][ch], v->b_y[0][ch] = x;
            }
            v->frame[i][ch] = (int16_t)x;
        }
    }
}

void ctr_voice_frame(AudiohostCtr *c, CtrVoice *v) {
    memset(v->frame, 0, sizeof v->frame);
    int follows_on = v->ran_out_at_frame_end && v->nqueue;
    v->ran_out_at_frame_end = 0;
    if (v->remaining == 0 && !follows_on) {
        // a buffer that starts here plays from the next frame on
        if (dequeue(c, v)) return;
        // out of buffers: the voice switches itself off and reports the buffer it finished as the last one
        v->enabled = 0;
        v->buffer_update = 1;
        v->last_id = v->current_id;
        v->current_id = 0;
        v->position = 0;
        return;
    }
    v->position = v->length - v->remaining;
    uint32_t output = 0;
    while (output < CTR_N) {
        if (v->remaining == 0 && !dequeue(c, v)) break;
        output = play_buffer(c, v, output);
    }
    // ran out on the frame's last sample: the next buffer follows on from the next frame's first
    v->ran_out_at_frame_end = v->remaining == 0 && output == CTR_N;
    filters(v, output);
}

// ---- into the mixes: f32 gain x sample, truncated, added (wrapping) to the i32 mix; a changed gain fades over the frame
static void add(int32_t *out, const float *in, float g) {
    for (uint32_t i = 0; i < CTR_N; i++) out[i] = wadd(out[i], sat_i32(g * in[i]));
}
static void fade(int32_t *out, const float *in, float from, float to) {
    float change = to - from;
    for (uint32_t i = 0; i < CTR_N; i++) {
        float progress = (float)i / (float)(CTR_N - 1);
        out[i] = wadd(out[i], sat_i32((from + change * progress) * in[i]));
    }
}

void ctr_voice_mix(CtrVoice *v, int32_t mixes[AUDIOHOST_CTR_MIXES][4][CTR_N]) {
    uint8_t ramp[AUDIOHOST_CTR_MIXES];
    memcpy(ramp, v->ramp, sizeof ramp);
    memset(v->ramp, 0, sizeof v->ramp);
    if (!v->enabled) return;
    float in[2][CTR_N];
    for (uint32_t i = 0; i < CTR_N; i++) in[0][i] = (float)v->frame[i][0], in[1][i] = (float)v->frame[i][1];
    for (int m = 0; m < AUDIOHOST_CTR_MIXES; m++) {
        for (int ch = 0; ch < 4; ch++) {
            float g = v->gain[m][ch];
            if (ramp[m] && v->ramp_from[m][ch] != g) fade(mixes[m][ch], in[ch & 1], v->ramp_from[m][ch], g);
            else if (g != 0.0f) add(mixes[m][ch], in[ch & 1], g);
        }
    }
}

// ---- the parameter calls
#define VOICE(c, v) \
    if (!(c) || (v) >= AUDIOHOST_CTR_VOICES) return; \
    CtrVoice *V = &(c)->v[(v)]

void audiohost_ctr_voice_reset(AudiohostCtr *c, uint32_t v) { VOICE(c, v); ctr_voice_default(V); }
void audiohost_ctr_voice_clear_queue(AudiohostCtr *c, uint32_t v) {
    VOICE(c, v);
    V->nqueue = 0;
    V->ran_out_at_frame_end = 0;
}
void audiohost_ctr_voice_enable(AudiohostCtr *c, uint32_t v, int on) {
    VOICE(c, v);
    V->enabled = on != 0;
    V->ran_out_at_frame_end = 0;
}
void audiohost_ctr_voice_sync(AudiohostCtr *c, uint32_t v, uint16_t sync_count) { VOICE(c, v); V->sync_count = sync_count; }
void audiohost_ctr_voice_rate(AudiohostCtr *c, uint32_t v, float rate) {
    VOICE(c, v);
    double r = rate;
    V->rate = r > 0.0 && isfinite(r) ? r : 1.0;
}
void audiohost_ctr_voice_interp(AudiohostCtr *c, uint32_t v, uint32_t mode) {
    VOICE(c, v);
    V->interp = mode == AUDIOHOST_CTR_INTERP_LINEAR || mode == AUDIOHOST_CTR_INTERP_NONE ? (uint8_t)mode : AUDIOHOST_CTR_INTERP_POLYPHASE;
}
void audiohost_ctr_voice_adpcm_coefs(AudiohostCtr *c, uint32_t v, const int16_t coefs[16]) {
    VOICE(c, v);
    if (coefs) memcpy(V->coefs, coefs, sizeof V->coefs);
}
void audiohost_ctr_voice_gain(AudiohostCtr *c, uint32_t v, uint32_t mix, const float gain[4]) {
    VOICE(c, v);
    if (mix >= AUDIOHOST_CTR_MIXES || !gain) return;
    memcpy(V->ramp_from[mix], V->gain[mix], sizeof V->gain[mix]);
    V->ramp[mix] = 1;
    for (int ch = 0; ch < 4; ch++) V->gain[mix][ch] = isfinite(gain[ch]) ? gain[ch] : 0.0f;
}
void audiohost_ctr_voice_filters(AudiohostCtr *c, uint32_t v, uint32_t enabled) {
    VOICE(c, v);
    if (!(enabled & 1)) V->simple_on = 0, V->s_b0 = 1 << 15, V->s_a1 = 0, memset(V->s_y1, 0, sizeof V->s_y1);
    else V->simple_on = 1;
    if (!(enabled & 2)) {
        V->biquad_on = 0;
        memset(V->b_b, 0, sizeof V->b_b), memset(V->b_a, 0, sizeof V->b_a);
        memset(V->b_x, 0, sizeof V->b_x), memset(V->b_y, 0, sizeof V->b_y);
        V->b_b[0] = 1 << 14;
    } else {
        V->biquad_on = 1;
    }
}
void audiohost_ctr_voice_simple(AudiohostCtr *c, uint32_t v, int16_t b0, int16_t a1) {
    VOICE(c, v);
    V->simple_on = 1;
    V->s_b0 = b0, V->s_a1 = a1;
}
void audiohost_ctr_voice_biquad(AudiohostCtr *c, uint32_t v, const int16_t b[3], const int16_t a[2]) {
    VOICE(c, v);
    if (!b || !a) return;
    V->biquad_on = 1;
    for (int i = 0; i < 3; i++) V->b_b[i] = b[i];
    for (int i = 0; i < 2; i++) V->b_a[i] = a[i];
}
void audiohost_ctr_voice_format(AudiohostCtr *c, uint32_t v, uint32_t format, int stereo) {
    VOICE(c, v);
    V->format = format == AUDIOHOST_CTR_PCM8 || format == AUDIOHOST_CTR_ADPCM ? (uint8_t)format : AUDIOHOST_CTR_PCM16;
    V->stereo = stereo != 0;
}
void audiohost_ctr_voice_extend(AudiohostCtr *c, uint32_t v, uint32_t length) {
    VOICE(c, v);
    uint32_t played = V->length - V->remaining;
    V->length = length > played ? length : played;
    V->remaining = V->length - played;
    if (V->has_playing) V->playing.length = V->length;
}
int audiohost_ctr_voice_queue(AudiohostCtr *c, uint32_t v, const AudiohostCtrBuffer *b) {
    if (!c || v >= AUDIOHOST_CTR_VOICES || !b) return -1;
    CtrVoice *V = &c->v[v];
    if (V->nqueue >= AUDIOHOST_CTR_QUEUE_MAX) {
        ctr_log(c, "[ctr] voice %u: queue full (%u), buffer %u dropped", v, V->nqueue, b->id);
        return -1;
    }
    CtrBuf *q = &V->queue[V->nqueue++];
    memset(q, 0, sizeof *q);
    q->addr = b->addr, q->length = b->length, q->play_position = b->play_position, q->id = b->id;
    q->format = V->format, q->stereo = V->stereo, q->looping = b->looping != 0, q->from_queue = b->from_queue != 0;
    q->has_adpcm = b->has_adpcm != 0;
    q->adpcm_yn[0] = b->adpcm_yn[0], q->adpcm_yn[1] = b->adpcm_yn[1];
    return 0;
}
void audiohost_ctr_voice_status(AudiohostCtr *c, uint32_t v, AudiohostCtrStatus *st) {
    VOICE(c, v);
    if (!st) return;
    st->enabled = V->enabled;
    st->buffer_update = V->buffer_update;
    st->sync_count = V->sync_count;
    st->position = V->position;
    st->current_buffer_id = V->current_id;
    st->last_buffer_id = V->last_id;
    V->buffer_update = 0;
}
