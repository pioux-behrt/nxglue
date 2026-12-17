// tests/unit/t_synth.c: the audio move gate (design 8.2), on audio-host directly. SPDX-License-Identifier: MIT
//
// A scripted audren:u / audout:u session under NXGLUE_DEBUG_TEST=audio_lockstep with the hashing sink: PCM16 (resampled, two
// biquads, looped with a count), float (pitch), DSP ADPCM (context, resampled), a voice stopped and restarted, a submix
// chain two deep, aux (send / return rings) + delay on a submix, a 6-channel and a 2-channel reverb, a 5.1 device sink
// downmixed to stereo, parameter changes mid-stream; then an audout session of s16 buffers. Revisions 4, 8 and 10 (wave
// buffer v1 / v2, effect out-status stride 0x10 / 0x90, the 0xCAFEBABE mix header); then the same through splitters. The FNV-1a 64 of every submitted
// frame and of every response's out buffer is pinned below: the same table as the service library's copy of this test,
// taken on its main before the code moved here (AH2); a change here is a change of the audio. All inputs are synthetic. AUDIO_SYNTH_PRINT=1 prints the table instead of checking it.
#include <math.h>
#include "../th.h"
#include "../fake/fake.h"
#include "front_internal.h"
#include "../../src/front/nxglue_debug.h"

#define REVW(n) (0x00564552u | (uint32_t)('0' + (n)) << 24)
#define NV 4u
#define NFX 4u
#define NMIX 3u           // final + 2 submixes
#define UPDATES 160u
#define SAMPLES 240u

typedef struct Synth {
    FakeHost f;
    FakeClock clock;
    AudiohostOutHash sink;
    AudiohostInstance *inst;
    uint32_t svc, ren;
    uint64_t out_hash;    // FNV of every response out buffer and response word
    uint64_t wav_pcm16, wav_f32, wav_adpcm, adpcm_coefs, adpcm_ctx, wav_short, aux_send, aux_ret;
    uint32_t pcm16_frames, f32_frames, adpcm_bytes, short_frames;
    int split;            // 0 plain; 1 the same routes through splitters; 2 those plus fan-out destinations
} Synth;

static uint32_t lcg(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void putf(uint8_t *p, float v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void put16(uint8_t *p, int16_t v) { memcpy(p, &v, 2); }

static void request(Synth *s, uint32_t obj, AudiohostReq *q, AudiohostResp *r) {
    memset(r, 0, sizeof *r);
    r->size = sizeof *r;
    q->size = sizeof *q;
    CHECK_EQ(audiohost_object_request(s->inst, obj, q, r), AUDIOHOST_OK);
    s->out_hash = audiohost_out_fnv1a64(s->out_hash, &r->result, 4);
    s->out_hash = audiohost_out_fnv1a64(s->out_hash, r->data, r->data_size);
}

static void waves(Synth *s) {
    uint32_t seed = 12345;
    s->pcm16_frames = 2400;
    int16_t *a = (int16_t *)fake_guest_alloc(&s->f, s->pcm16_frames * 4, &s->wav_pcm16);
    for (uint32_t i = 0; i < s->pcm16_frames; i++) {
        a[2 * i] = (int16_t)(12000 * sin(i * 0.031) + (int)(lcg(&seed) % 600) - 300);
        a[2 * i + 1] = (int16_t)(((int)(i % 200) - 100) * 150);
    }
    s->f32_frames = 1000;
    float *b = (float *)fake_guest_alloc(&s->f, s->f32_frames * 4, &s->wav_f32);
    for (uint32_t i = 0; i < s->f32_frames; i++) b[i] = (float)(0.6 * sin(i * 0.11) * cos(i * 0.007));
    b[17] = 1.7f, b[18] = -1.9f;   // (clamped on decode)
    s->adpcm_bytes = 8 * 120;
    uint8_t *c = (uint8_t *)fake_guest_alloc(&s->f, s->adpcm_bytes, &s->wav_adpcm);
    for (uint32_t i = 0; i < s->adpcm_bytes; i++) c[i] = (uint8_t)lcg(&seed);
    for (uint32_t fr = 0; fr < s->adpcm_bytes / 8; fr++) c[fr * 8] = (uint8_t)((fr % 8) << 4 | (fr % 12));
    int16_t *k = (int16_t *)fake_guest_alloc(&s->f, 38, &s->adpcm_coefs);
    static const int16_t co[16] = { 2048, 0, 3072, -1024, 3840, -1792, 3264, -1600, 1024, 512, 2900, -1400, 4000, -2000, 1800, -300 };
    memcpy(k, co, sizeof co);
    int16_t *x = (int16_t *)fake_guest_alloc(&s->f, 6, &s->adpcm_ctx);
    x[0] = 0x33, x[1] = 120, x[2] = -80;
    s->short_frames = 300;
    int16_t *d = (int16_t *)fake_guest_alloc(&s->f, s->short_frames * 2, &s->wav_short);
    for (uint32_t i = 0; i < s->short_frames; i++) d[i] = (int16_t)((i & 16) ? 9000 : -9000);
    uint8_t *sr = (uint8_t *)fake_guest_alloc(&s->f, 0x80 + 4096 * 4, &s->aux_send);
    uint8_t *rr = (uint8_t *)fake_guest_alloc(&s->f, 0x80 + 4096 * 4, &s->aux_ret);
    memset(sr, 0, 0x80);
    memset(rr, 0, 0x80);
    int32_t *rd = (int32_t *)(rr + 0x80);
    for (uint32_t i = 0; i < 4096; i++) rd[i] = (int32_t)(lcg(&seed) % 4000) - 2000;
}

static void open_renderer(Synth *s, uint32_t rev) {
    s->svc = audiohost_service_open(s->inst, "audren:u");
    CHECK(s->svc != 0);
    uint32_t p[0x40 / 4] = { 0 };
    p[0] = 48000, p[1] = SAMPLES, p[2] = 6, p[3] = NMIX - 1, p[4] = NV, p[5] = 1, p[6] = NFX, p[7] = 0, p[9] = s->split ? 2 : 0, p[10] = s->split ? 8 : 0, p[12] = rev;
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 0, q.data = (const uint8_t *)p, q.data_size = sizeof p;
    q.copy_handles[0] = 0x20001u, q.copy_handles[1] = 0xFFFF8001u, q.ncopy = 2;
    request(s, s->svc, &q, &r);
    CHECK_EQ(r.nobjects, 1);
    s->ren = r.objects[0];
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 5;   // Start
    request(s, s->ren, &q, &r);
}

static void biquad(uint8_t *b, int on, const int16_t k[5]) {
    b[0] = (uint8_t)on;
    for (int i = 0; i < 5; i++) put16(b + 2 + 2 * i, k[i]);
}
static void wavebuf(uint8_t *w, uint64_t addr, uint64_t size, uint32_t start, uint32_t end, int loop, int eos, int sent,
                    int32_t loop_count, uint64_t ctx, uint32_t ls, uint32_t le) {
    put64(w, addr), put64(w + 8, size), put32(w + 16, start), put32(w + 20, end);
    w[24] = (uint8_t)loop, w[25] = (uint8_t)eos, w[26] = (uint8_t)sent;
    put32(w + 28, (uint32_t)loop_count), put64(w + 32, ctx), put32(w + 48, ls), put32(w + 52, le);
}

// One RequestUpdate at step u of the script.
static void update(Synth *s, uint32_t rev, uint32_t u) {
    const uint32_t rv = (rev >> 24) - '0';
    const uint32_t pools = 2 * 0x20, chans = NV * 0x70, voices = NV * 0x170, effects = NFX * 0xC0;
    const uint32_t mixhdr = rv >= 10 ? 0x20 : 0, mixes = mixhdr + NMIX * 0x930, sinks = 0x140, perf = 0;
    // splitters: state 0 = voice 0 (2 channels), state 1 = submix 2; mode 2 adds a third destination to each
    const uint32_t sd_stride = rv >= 12 ? 0x90 : 0x70, sd_used = rv >= 12 ? 0x84 : 0x6C;
    const uint32_t sdn0 = s->split == 2 ? 4 : 2, sdn1 = s->split == 2 ? 3 : 2, ndest = sdn0 + sdn1;
    const uint32_t splitters = !s->split ? 0 : 0x20 + (16 + 4 * sdn0 + 12) + (16 + 4 * sdn1 + 12) + ndest * sd_stride;
    const uint32_t total = 0x40 + pools + chans + voices + effects + splitters + mixes + sinks + perf;
    uint64_t in_ga, out_ga;
    uint32_t out_size = 0x40 + 2 * 0x10 + NV * 0x10 + NFX * 0x90 + 0x20 + 0x10 + 0xB0 + 0x10 + 0x40;
    uint8_t *in = (uint8_t *)fake_guest_alloc(&s->f, total, &in_ga);
    uint8_t *out = (uint8_t *)fake_guest_alloc(&s->f, out_size, &out_ga);
    CHECK(in && out);
    memset(in, 0, total);
    uint32_t *h = (uint32_t *)in;
    h[0] = rev, h[1] = 0, h[2] = pools, h[3] = voices, h[4] = chans, h[5] = effects, h[6] = mixes, h[7] = sinks, h[8] = perf;
    h[15] = total;
    uint8_t *pin = in + 0x40;
    put32(pin + 0x10, u == 0 ? 2 : 0), put32(pin + 0x20 + 0x10, u == 0 ? 4 : 0);
    // channel resources: id, mix volumes[24], used
    uint8_t *cin = pin + pools;
    static const float cv[NV][6] = { { 0.9f, 0.1f }, { 0.2f, 0.8f }, { 0.5f, 0.5f, 0.6f, 0, 0.3f, 0.3f }, { 0.7f, 0.2f, 0, 0.1f } };
    for (uint32_t i = 0; i < NV; i++) {
        uint8_t *c = cin + i * 0x70;
        put32(c, i);
        for (int b = 0; b < 6; b++) putf(c + 4 + 4 * b, cv[i][b] * (u >= 90 && i == 0 ? 0.5f : 1.0f));
        c[0x64] = 1;
    }
    // voices
    uint8_t *vin = cin + chans;
    static const int16_t lp[5] = { 4096, 8192, 4096, 9000, -4000 }, hp[5] = { 14000, -28000, 14000, 26000, -10400 };
    for (uint32_t i = 0; i < NV; i++) {
        uint8_t *v = vin + i * 0x170;
        v[8] = u == 0, v[9] = 1;
        uint8_t ps = 0;   // started
        if (i == 3 && u >= 40 && u < 60) ps = 1;   // stopped (then stopping), started again at 60
        if (i == 1 && u >= 140) ps = 2;            // paused
        v[10] = ps;
        uint32_t ch = i == 0 ? 2 : 1;
        put32(v + 24, ch);
        put32(v + 320, i), put32(v + 324, i == 0 ? 1 : 0);
        if (i == 0) {   // PCM16 stereo, 32 kHz, two biquads, to submix 1
            v[11] = 2, put32(v + 12, 32000), putf(v + 28, 1.0f), putf(v + 32, u < 70 ? 0.8f : 0.5f);
            put32(v + 320, 0), put32(v + 324, 1);
            biquad(v + 36, 1, lp), biquad(v + 48, u >= 20, hp);
            put32(v + 60, 2), put32(v + 88, s->split ? 0x7FFFFFFFu : 1);
            wavebuf(v + 96, s->wav_pcm16, s->pcm16_frames * 4, 0, s->pcm16_frames, 1, 0, u != 0, 2, 0, 200, 1800);
            wavebuf(v + 96 + 0x38, s->wav_pcm16, s->pcm16_frames * 4, 100, 900, 0, 1, u != 0, 0, 0, 0, 0);
            if (u == 80) wavebuf(v + 96 + 2 * 0x38, s->wav_pcm16, s->pcm16_frames * 4, 0, 1200, 0, 0, 0, 0, 0, 0, 0), put32(v + 60, 3);
            if (u > 80) wavebuf(v + 96 + 2 * 0x38, s->wav_pcm16, s->pcm16_frames * 4, 0, 1200, 0, 0, 1, 0, 0, 0, 0), put32(v + 60, 3);
            put16(v + 348, 1);   // played count reset when looping
        } else if (i == 1) {   // float mono, pitch 1.25, to the final mix
            v[11] = 3, put32(v + 12, 48000), putf(v + 28, 1.25f), putf(v + 32, 0.7f), put32(v + 60, 1), put32(v + 88, 0);
            put32(v + 320, 1);
            wavebuf(v + 96, s->wav_f32, s->f32_frames * 4, 0, s->f32_frames, 1, 0, u != 0, -1, 0, 0, 0);
        } else if (i == 2) {   // ADPCM mono, 24 kHz, to submix 2
            v[11] = 6, put32(v + 12, 24000), putf(v + 28, 1.0f), putf(v + 32, 0.9f), put32(v + 60, 1), put32(v + 88, 2);
            put32(v + 320, 2), put64(v + 72, s->adpcm_coefs);
            wavebuf(v + 96, s->wav_adpcm, s->adpcm_bytes, 0, s->adpcm_bytes / 8 * 14, 1, 0, u != 0, 3, s->adpcm_ctx, 0, 0);
            if (u == 100) v[345] = 1;   // flush one buffer
        } else {   // PCM16 mono at the mix rate (the copy path), to the final mix; stopped 40..59
            v[11] = 2, put32(v + 12, 48000), putf(v + 28, 1.0f), putf(v + 32, 1.0f), put32(v + 60, 1), put32(v + 88, 0);
            put32(v + 320, 3);
            wavebuf(v + 96, s->wav_short, s->short_frames * 2, 0, s->short_frames, 1, 0, u != 0 && u != 60, -1, 0, 0, 0);
        }
        put32(v + 92, i == 0 && s->split ? 0 : 0xFFFFFFFFu);
    }
    // effects: aux + delay on submix 1, 6-channel reverb on the final mix, 2-channel reverb on submix 2
    uint8_t *ein = vin + voices;
    for (uint32_t i = 0; i < NFX; i++) {
        uint8_t *e = ein + i * 0xC0, *d = e + 0x20;
        e[1] = u == 0;
        if (i == 0) {
            e[0] = 2, e[2] = 1, put32(e + 4, 1), put32(e + 0x18, 0);
            d[0] = 0, d[1] = 1, d[0x18] = 0, d[0x19] = 1;
            put32(d + 0x30, 2), put32(d + 0x38, 4096), put64(d + 0x40, s->aux_send), put64(d + 0x50, s->aux_ret);
        } else if (i == 1) {
            e[0] = 3, e[2] = u < 120, put32(e + 4, 1), put32(e + 0x18, 1);
            d[0] = 0, d[1] = 1, d[6] = 0, d[7] = 1;
            put16(d + 0xC, 2), put16(d + 0xE, 2), put32(d + 0x10, 200), put32(d + 0x14, u < 50 ? 60 : 110);
            put32(d + 0x18, 48000u << 14);
            uint32_t q[6] = { 12000, 9000, 14000, 10000, u < 50 ? 6000u : 3000u, 4000 };
            memcpy(d + 0x1C, q, sizeof q);
        } else {
            int six = i == 2;
            e[0] = 4, e[2] = !(six && u >= 110 && u < 130), put32(e + 4, six ? 0 : 2), put32(e + 0x18, 0);
            for (int c = 0; c < 6; c++) d[c] = (uint8_t)(six ? c : c % 2), d[6 + c] = (uint8_t)(six ? c : c % 2);
            put16(d + 12, six ? 6 : 2), put16(d + 14, six ? 6 : 2);
            int32_t rp[12] = { 48 << 14, 2, 12000, (int32_t)(u < 75 ? 40 << 14 : 25 << 14), 1, 11000, 3 << 14, 9000, 8000, 13000, 12000, 9000 };
            if (!six) rp[1] = 0, rp[4] = 3, rp[6] = 1 << 14;
            memcpy(d + 16, rp, sizeof rp);
        }
    }
    // splitters: voice 0's channel 0 / 1 to submix 1 with channel resource 0 / 1's volumes (destinations 0, 1); submix
    // 2's buffers 0 / 1 to submix 1 with its matrix rows (destinations 2, 3). Mode 1 renders what the plain script does.
    // Mode 2: channel 0 also to the final mix's FC from update 50 (destination 4: the previous volumes reset when it
    // becomes used), channel 1 to an unused mix id (destination 5: silent); submix 2's buffer 0 to the final LFE
    // (destination 6).
    uint8_t *spl = ein + effects;
    if (s->split) {
        put32(spl, 0x48444E53u), put32(spl + 4, 2), put32(spl + 8, ndest);
        uint8_t *q = spl + 0x20;
        for (uint32_t st = 0; st < 2; st++) {
            uint32_t n = st == 0 ? sdn0 : sdn1;
            put32(q, 0x49444E53u), put32(q + 4, st), put32(q + 8, 48000), put32(q + 12, n);
            for (uint32_t k = 0; k < n; k++) put32(q + 16 + 4 * k, st == 0 ? (k < 2 ? k : 2 + k) : (k < 2 ? 2 + k : 6));
            q += 16 + 4 * n + 12;
        }
        for (uint32_t d = 0; d < ndest; d++, q += sd_stride) {
            float vol[24] = { 0 };
            int32_t mix = 1;
            uint8_t used = 1;
            if (d < 2) for (int b = 0; b < 2; b++) vol[b] = cv[d][b] * (u >= 90 && d == 0 ? 0.5f : 1.0f);
            else if (d == 2) vol[0] = 0.8f, vol[1] = 0.1f;
            else if (d == 3) vol[1] = 0.6f;
            else if (d == 4) mix = 0, vol[2] = u < 120 ? 0.3f : 0.15f, used = u >= 50;
            else if (d == 5) mix = 0x7FFFFFFF, vol[0] = 1.0f;
            else mix = 0, vol[3] = 0.25f;
            put32(q, 0x44444E53u), put32(q + 4, d);
            memcpy(q + 8, vol, sizeof vol);
            put32(q + 0x68, (uint32_t)mix);
            q[sd_used] = used;
            q[sd_used + 1] = (uint8_t)(rv >= 13 && (u == 0 || (d == 4 && u == 50)));   // REV13: the reset, said
        }
    }
    // mixes: final (6 buffers), submix 1 -> final, submix 2 -> submix 1
    uint8_t *min = spl + splitters;
    if (mixhdr) put32(min, 0xCAFEBABEu), put32(min + 4, NMIX);
    for (uint32_t i = 0; i < NMIX; i++) {
        uint8_t *m = min + mixhdr + i * 0x930;
        putf(m, i == 0 ? 0.9f : 1.0f);
        put32(m + 8, i == 0 ? 6 : 2);
        m[12] = 1;
        put32(m + 16, i);
        put32(m + 0x924, i == 0 ? 0xFFFFFFFFu : i == 2 && s->split ? 0x7FFFFFFFu : i - 1);
        put32(m + 0x928, i == 2 && s->split ? 1 : 0xFFFFFFFFu);
        if (i == 1) {   // 2 -> FL FR, some to FC and the rears
            putf(m + 0x24 + 4 * (0 * 24 + 0), 1.0f), putf(m + 0x24 + 4 * (1 * 24 + 1), 1.0f);
            putf(m + 0x24 + 4 * (0 * 24 + 2), 0.3f), putf(m + 0x24 + 4 * (1 * 24 + 5), 0.4f), putf(m + 0x24 + 4 * (0 * 24 + 4), 0.2f);
        } else if (i == 2 && !s->split) {
            putf(m + 0x24 + 4 * (0 * 24 + 0), 0.8f), putf(m + 0x24 + 4 * (1 * 24 + 1), 0.6f), putf(m + 0x24 + 4 * (0 * 24 + 1), 0.1f);
        }
    }
    // device sink, 6 inputs
    uint8_t *sk = min + mixes;
    sk[0] = 1, sk[1] = 1;
    put32(sk + 0x120, 6);
    for (int c = 0; c < 6; c++) sk[0x124 + c] = (uint8_t)c;
    memset(out, 0xEE, out_size);
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 4;
    q.a[0].addr = in_ga, q.a[0].size = total, q.na = 1;
    q.b[0].addr = out_ga, q.b[0].size = out_size, q.nb = 1;
    request(s, s->ren, &q, &r);
    s->out_hash = audiohost_out_fnv1a64(s->out_hash, out, out_size);
}

// audout: three s16 stereo buffers played through the timer, then the released tags
static void audout(Synth *s) {
    uint32_t svc = audiohost_service_open(s->inst, "audout:u");
    CHECK(svc != 0);
    AudiohostReq q;
    AudiohostResp r;
    uint8_t prm[8] = { 0 };
    uint32_t rate = 48000;
    uint16_t ch = 2;
    memcpy(prm, &rate, 4), memcpy(prm + 4, &ch, 2);
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 1, q.data = prm, q.data_size = 8;
    request(s, svc, &q, &r);
    CHECK_EQ(r.nobjects, 1);
    uint32_t ao = r.objects[0];
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 1;   // Start
    request(s, ao, &q, &r);
    uint32_t seed = 777;
    for (uint64_t tag = 1; tag <= 3; tag++) {
        uint64_t pcm_ga, ab_ga;
        uint32_t frames = 480 * (uint32_t)tag;
        int16_t *pcm = (int16_t *)fake_guest_alloc(&s->f, frames * 4, &pcm_ga);
        for (uint32_t i = 0; i < frames * 2; i++) pcm[i] = (int16_t)(lcg(&seed) % 20000) - 10000;
        uint64_t *ab = (uint64_t *)fake_guest_alloc(&s->f, 0x28, &ab_ga);
        ab[0] = 0, ab[1] = pcm_ga, ab[2] = frames * 4, ab[3] = frames * 4, ab[4] = 0;
        memset(&q, 0, sizeof q);
        q.type = 4, q.cmd = 3, q.data = (const uint8_t *)&tag, q.data_size = 8;
        q.a[0].addr = ab_ga, q.a[0].size = 0x28, q.na = 1;
        request(s, ao, &q, &r);
    }
    for (int i = 0; i < 200; i++) fake_clock_advance(&s->clock, 1000000);
    uint64_t rel_ga;
    uint64_t *rel = (uint64_t *)fake_guest_alloc(&s->f, 64, &rel_ga);
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 5;
    q.b[0].addr = rel_ga, q.b[0].size = 64, q.nb = 1;
    request(s, ao, &q, &r);
    s->out_hash = audiohost_out_fnv1a64(s->out_hash, rel, 64);
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 10;   // GetAudioOutPlayedSampleCount
    request(s, ao, &q, &r);
    audiohost_object_release(s->inst, ao);
}

typedef struct Expect { uint32_t rev; uint64_t pcm[5], out, frames, nonzero; } Expect;
// pinned on main 77dc747b (before the move), x86-64; the service library's t_audio_synth holds the same
static const Expect expect[] = {
    { 4, { 0xdca1e79c9618656full, 0x7ceba7007fbb3456ull, 0xec4f29eca78aaf45ull, 0x57dfbc6a96b294f6ull, 0x21b6b4e18ba3e6d8ull }, 0xa43a413c89f1d5baull, 41280, 41280 },
    { 8, { 0x0295828adf2b7c9eull, 0x25081e85d5cffac0ull, 0x23fb962ba1703f71ull, 0xae327e57e04faeb7ull, 0x491a388192046c5dull }, 0x6191b50f9de5adf1ull, 41280, 41280 },
    { 10, { 0x0295828adf2b7c9eull, 0x25081e85d5cffac0ull, 0x23fb962ba1703f71ull, 0xae327e57e04faeb7ull, 0x491a388192046c5dull }, 0x0791f80e6b230a3dull, 41280, 41280 },
};

static void run(uint32_t rv, int split, Expect *got) {
    Synth *s = (Synth *)calloc(1, sizeof *s);
    CHECK(s);
    s->split = split;
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:audio_lockstep", "1");
    fake_host_init(&s->f, 16u << 20);
    fake_clock_init(&s->clock, 0, 1700000000);
    audiohost_out_hash_init(&s->sink);
    s->inst = fake_instance(&s->f, &s->sink.out, &s->clock.clock, NULL);
    s->out_hash = AUDIOHOST_OUT_FNV_SEED;
    waves(s);
    open_renderer(s, REVW(rv));
    memset(got, 0, sizeof *got);
    got->rev = rv;
    for (uint32_t u = 0; u < UPDATES; u++) {
        update(s, REVW(rv), u);
        if (u % 40 == 39) got->pcm[u / 40] = s->sink.hash;
    }
    audout(s);
    got->pcm[4] = s->sink.hash;
    got->out = s->out_hash, got->frames = s->sink.frames, got->nonzero = s->sink.nonzero_frames;
    audiohost_object_release(s->inst, s->ren);
    audiohost_destroy(s->inst);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:audio_lockstep", NULL);
    fake_host_free(&s->f);
    free(s);
}

static void t_audio_synth_hashes(void) {
    int print = getenv("AUDIO_SYNTH_PRINT") != NULL;
    for (size_t i = 0; i < sizeof expect / sizeof expect[0]; i++) {
        Expect g;
        run(expect[i].rev, 0, &g);
        if (print) {
            printf("    { %u, { 0x%016llxull, 0x%016llxull, 0x%016llxull, 0x%016llxull, 0x%016llxull }, 0x%016llxull, %llu, %llu },\n", g.rev,
                   (unsigned long long)g.pcm[0], (unsigned long long)g.pcm[1], (unsigned long long)g.pcm[2],
                   (unsigned long long)g.pcm[3], (unsigned long long)g.pcm[4], (unsigned long long)g.out,
                   (unsigned long long)g.frames, (unsigned long long)g.nonzero);
            continue;
        }
        CHECK(g.nonzero > g.frames / 2);   // (the script is audible, not silence)
        for (int k = 0; k < 5; k++) CHECK_EQ(g.pcm[k], expect[i].pcm[k]);
        CHECK_EQ(g.out, expect[i].out);
        CHECK_EQ(g.frames, expect[i].frames);
        CHECK_EQ(g.nonzero, expect[i].nonzero);
    }
}

// Splitters (REV2+; destination layout 0x70, 0x90 from REV12; explicit previous-volume reset from REV13). Mode 1 is
// the plain script routed through splitters: its PCM must be the plain row's (same arithmetic, same order). Mode 2 adds
// fan-out destinations: pinned here (taken on prop/audio-host/splitters, x86-64), and REV13 (the reset said by the
// client) must render what REV11 (the reset implied) does.
typedef struct SplitCase { uint32_t rev; int mode; uint32_t same_pcm_as; uint64_t pcm[5], out; } SplitCase;
static const SplitCase split_cases[] = {
    { 4, 1, 4, { 0 }, 0xa43a413c89f1d5baull },
    { 11, 1, 10, { 0 }, 0x1fb10b950454c5d1ull },
    { 12, 1, 10, { 0 }, 0x439eff02e75b4151ull },
    { 11, 2, 0, { 0x31ff05c3f0b45145ull, 0x087fa833ac634071ull, 0x838de4666672cb2full, 0x802755d137645f58ull, 0x2932a610c6f7f992ull }, 0x1fb10b950454c5d1ull },
    { 13, 2, 0, { 0x31ff05c3f0b45145ull, 0x087fa833ac634071ull, 0x838de4666672cb2full, 0x802755d137645f58ull, 0x2932a610c6f7f992ull }, 0xe23787ed46a6e3bdull },
};

static void t_audio_synth_splitters(void) {
    int print = getenv("AUDIO_SYNTH_PRINT") != NULL;
    Expect fan11 = { 0 };
    for (size_t i = 0; i < sizeof split_cases / sizeof split_cases[0]; i++) {
        const SplitCase *c = &split_cases[i];
        Expect g;
        run(c->rev, c->mode, &g);
        if (print) {
            printf("    split { %u, %d, { 0x%016llxull, 0x%016llxull, 0x%016llxull, 0x%016llxull, 0x%016llxull }, 0x%016llxull, %llu, %llu },\n",
                   g.rev, c->mode, (unsigned long long)g.pcm[0], (unsigned long long)g.pcm[1], (unsigned long long)g.pcm[2],
                   (unsigned long long)g.pcm[3], (unsigned long long)g.pcm[4], (unsigned long long)g.out,
                   (unsigned long long)g.frames, (unsigned long long)g.nonzero);
            continue;
        }
        CHECK(g.nonzero > g.frames / 2);
        if (c->same_pcm_as) {
            const Expect *e = NULL;
            for (size_t k = 0; k < sizeof expect / sizeof expect[0]; k++) if (expect[k].rev == c->same_pcm_as) e = &expect[k];
            CHECK(e != NULL);
            if (!e) continue;
            for (int k = 0; k < 5; k++) CHECK_EQ(g.pcm[k], e->pcm[k]);
            CHECK_EQ(g.frames, e->frames);
            CHECK_EQ(g.nonzero, e->nonzero);
        } else {
            for (int k = 0; k < 5; k++) CHECK_EQ(g.pcm[k], c->pcm[k]);
            for (int k = 0; k < 5; k++) CHECK(g.pcm[k] != expect[2].pcm[k]);   // (the fan-out is heard)
            if (c->rev == 11) fan11 = g;
            else for (int k = 0; k < 5; k++) CHECK_EQ(g.pcm[k], fan11.pcm[k]);
        }
        CHECK_EQ(g.out, c->out);
    }
}

static const th_case cases[] = {
    TH_CASE(t_audio_synth_hashes, "audio-host design 8.2 (the move gate)"),
    TH_CASE(t_audio_synth_splitters, "splitters: the plain routes through splitters render the same; fan-out pinned"),
};
TH_MAIN(cases)
