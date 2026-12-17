// tests/unit/t_ctr.c: the CTR voice engine and mixer (CONTRACTS 4.1) on synthetic buffers: decode through a voice,
// the queue, loops and context reload, interpolation (none / linear exact against hand-computed samples, polyphase
// against a float reference), the filters, gains and their fade, the AUX buses, frame size and rate.
// SPDX-License-Identifier: MIT
#include <math.h>
#include "../th.h"
#include "ctr_internal.h"

#define BASE 0x10000u
static uint8_t mem[1 << 17];
static int mem_calls;
static const uint8_t *mem_fn(void *user, uint32_t addr, uint32_t len) {
    (void)user;
    mem_calls++;
    return addr >= BASE && (uint64_t)addr + len <= BASE + sizeof mem ? mem + (addr - BASE) : NULL;
}
static int hook_calls;
static void aux_hook(void *user, uint32_t bus, const int32_t *send, int32_t *ret) {
    (void)user;
    hook_calls++;
    for (int i = 0; i < 4 * AUDIOHOST_CTR_FRAME; i++) ret[i] = send[i] * (int32_t)(bus + 2);   // A doubles, B triples
}

static AudiohostCtr *make(void) {
    AudiohostCtrConfig cfg = {.size = sizeof cfg, .mem = mem_fn, .aux = aux_hook};
    AudiohostCtr *c = NULL;
    CHECK_EQ(audiohost_ctr_create(&cfg, &c), 0);
    CHECK(c != NULL);
    audiohost_ctr_mix_volume(c, 0, 1.0f);
    return c;
}
// voice 0 on, rate 1, the given interpolation and format, gain 1 on mix 0 channel 0 (left) and 1 (right)
static void voice0(AudiohostCtr *c, uint32_t interp, uint32_t fmt, int stereo, float rate) {
    audiohost_ctr_voice_enable(c, 0, 1);
    audiohost_ctr_voice_rate(c, 0, rate);
    audiohost_ctr_voice_interp(c, 0, interp);
    const float g[4] = {1, 1, 0, 0};
    audiohost_ctr_voice_gain(c, 0, 0, g);
    audiohost_ctr_voice_format(c, 0, fmt, stereo);
}
static void queue(AudiohostCtr *c, uint32_t addr, uint32_t len, uint16_t id, int loop) {
    AudiohostCtrBuffer b = {.addr = addr, .length = len, .id = id, .looping = (uint8_t)loop, .from_queue = 1};
    CHECK_EQ(audiohost_ctr_voice_queue(c, 0, &b), 0);
}
static void put16(uint32_t addr, uint32_t i, int16_t v) { memcpy(mem + (addr - BASE) + 2 * i, &v, 2); }

static void t_ctr_frame_rate_abi(void) {
    CHECK_EQ(AUDIOHOST_CTR_FRAME, 160);
    CHECK_EQ(AUDIOHOST_CTR_RATE, 32728);
    CHECK_EQ(AUDIOHOST_CTR_VOICES, 24);
    AudiohostCtr *c = NULL;
    AudiohostCtrConfig bad = {.size = sizeof bad};
    CHECK_EQ(audiohost_ctr_create(&bad, &c), -1);
    CHECK_EQ(audiohost_ctr_create(NULL, &c), -1);
    c = make();
    for (int i = 0; i < 100; i++) put16(BASE, (uint32_t)i, (int16_t)(i * 300 - 15000));
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    queue(c, BASE, 100, 1, 1);
    int16_t s[2 * 160];
    float f[2 * 160];
    audiohost_ctr_frame(c, s, f);
    audiohost_ctr_frame(c, s, f);
    for (int i = 0; i < 320; i++) CHECK(f[i] == s[i] / 32768.0f);   // f32 = s16 / 32768, 160 stereo frames
    CHECK(s[0] == -15000 && s[1] == -15000);
    audiohost_ctr_destroy(c);
}

// PCM16 mono, no interpolation: the first frame starts the buffer (silent), the next plays it sample for sample
static void t_ctr_pcm16_through_a_voice(void) {
    AudiohostCtr *c = make();
    for (int i = 0; i < 400; i++) put16(BASE, (uint32_t)i, (int16_t)((i * 977) % 60000 - 30000));
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    queue(c, BASE, 400, 7, 0);
    int16_t s[320];
    AudiohostCtrStatus st;
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 320; i++) CHECK_EQ(s[i], 0);
    audiohost_ctr_voice_status(c, 0, &st);
    CHECK(st.enabled && st.buffer_update && st.current_buffer_id == 7 && st.position == 0);
    audiohost_ctr_voice_status(c, 0, &st);
    CHECK_EQ(st.buffer_update, 0);   // (read clears it)
    for (int fr = 0; fr < 2; fr++) {
        audiohost_ctr_frame(c, s, NULL);
        for (int i = 0; i < 160; i++) {
            int16_t want = (int16_t)(((fr * 160 + i) * 977) % 60000 - 30000);
            CHECK_EQ(s[2 * i], want);
            CHECK_EQ(s[2 * i + 1], want);
        }
        audiohost_ctr_voice_status(c, 0, &st);
        CHECK_EQ(st.position, (uint32_t)(fr * 160));
    }
    audiohost_ctr_destroy(c);
}

static void t_ctr_pcm8_stereo(void) {
    AudiohostCtr *c = make();
    for (int i = 0; i < 200; i++) mem[2 * i] = (uint8_t)(int8_t)(i % 100 - 50), mem[2 * i + 1] = (uint8_t)(int8_t)(-(i % 90));
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM8, 1, 1.0f);
    queue(c, BASE, 200, 1, 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) {
        CHECK_EQ(s[2 * i], (int16_t)((i % 100 - 50) * 256));
        CHECK_EQ(s[2 * i + 1], (int16_t)(-(i % 90) * 256));
    }
    audiohost_ctr_destroy(c);
}

// the reference DSP-ADPCM decoder, written out (frames of 8 bytes: header, 14 nibbles high first)
static void adpcm_ref(const uint8_t *d, uint32_t n, const int16_t *coefs, int32_t *y1, int32_t *y2, int16_t *out) {
    for (uint32_t s = 0; s < n; s++) {
        const uint8_t *f = d + s / 14 * 8;
        uint32_t k = s % 14;
        int scale = 1 << (f[0] & 15), p = (f[0] >> 4) & 7;
        int nib = (k & 1) ? (f[1 + k / 2] & 15) : (f[1 + k / 2] >> 4);
        if (nib >= 8) nib -= 16;
        int32_t v = ((nib * scale) * 2048 + 1024 + coefs[2 * p] * *y1 + coefs[2 * p + 1] * *y2) >> 11;
        v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
        *y2 = *y1, *y1 = v;
        out[s] = (int16_t)v;
    }
}

static void t_ctr_adpcm_through_a_voice(void) {
    AudiohostCtr *c = make();
    const int16_t coefs[16] = {1800, -900, 3000, -1500, 2048, 0, 1024, 512, 0, 0, 4000, -2000, 100, 200, -300, 400};
    uint32_t n = 300, frames = (n + 13) / 14;
    uint32_t seed = 12345;
    for (uint32_t f = 0; f < frames; f++) {
        seed = seed * 1103515245u + 12345u;
        mem[f * 8] = (uint8_t)(((seed >> 16) % 8) << 4 | ((seed >> 20) % 12));
        for (int k = 1; k < 8; k++) seed = seed * 1103515245u + 12345u, mem[f * 8 + k] = (uint8_t)(seed >> 16);
    }
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_ADPCM, 0, 1.0f);
    audiohost_ctr_voice_adpcm_coefs(c, 0, coefs);
    AudiohostCtrBuffer b = {.addr = BASE + 2, .length = n, .id = 1, .from_queue = 1, .has_adpcm = 1, .adpcm_yn = {300, -200}};
    CHECK_EQ(audiohost_ctr_voice_queue(c, 0, &b), 0);   // (the address' low 2 bits are dropped)
    int16_t want[300];
    int32_t y1 = 300, y2 = -200;
    adpcm_ref(mem, n, coefs, &y1, &y2, want);
    int16_t s[320], got[320];
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) got[i] = s[2 * i];
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) got[160 + i] = s[2 * i];
    for (uint32_t i = 0; i < n; i++) CHECK_EQ(got[i], want[i]);
    for (uint32_t i = n; i < 320; i++) CHECK_EQ(got[i], 0);
    // the voice's history equals the reference's at the end
    CHECK_EQ(c->v[0].hist[0], (int16_t)y1);
    CHECK_EQ(c->v[0].hist[1], (int16_t)y2);
    audiohost_ctr_destroy(c);
}

// ADPCM context reload: c1 = 1.0 and all-zero nibbles hold the history's yn1; a looping buffer without a context keeps
// going on from where it ended, one with a context starts again from it (and is not decoded again)
static void t_ctr_adpcm_context_reload(void) {
    AudiohostCtr *c = make();
    const int16_t coefs[16] = {2048, 0};
    memset(mem, 0, 64);
    for (int f = 0; f < 4; f++) mem[f * 8] = 0x00;
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_ADPCM, 0, 1.0f);
    audiohost_ctr_voice_adpcm_coefs(c, 0, coefs);
    // a ramp: c1 = 1.0, nibble +1 at scale 0 adds 1 a sample
    for (int f = 0; f < 4; f++) for (int k = 1; k < 8; k++) mem[f * 8 + k] = 0x11;
    AudiohostCtrBuffer b = {.addr = BASE, .length = 56, .id = 1, .from_queue = 1, .looping = 1, .has_adpcm = 1, .adpcm_yn = {1000, 0}};
    CHECK_EQ(audiohost_ctr_voice_queue(c, 0, &b), 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) CHECK_EQ(s[2 * i], 1001 + i % 56);   // each pass starts again from yn1 = 1000
    int calls = mem_calls;
    audiohost_ctr_frame(c, s, NULL);
    CHECK(mem_calls - calls <= 3);   // (one fetch per pass, the decode itself reused)
    audiohost_ctr_voice_reset(c, 0);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_ADPCM, 0, 1.0f);
    audiohost_ctr_voice_adpcm_coefs(c, 0, coefs);
    b.has_adpcm = 0;
    CHECK_EQ(audiohost_ctr_voice_queue(c, 0, &b), 0);
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) CHECK_EQ(s[2 * i], 1 + i);   // no context: the history runs on through the loop
    audiohost_ctr_destroy(c);
}

// the queue plays the lowest id first, buffers follow on without a gap, the voice switches off at the end
static void t_ctr_queue_order(void) {
    AudiohostCtr *c = make();
    for (int b = 0; b < 3; b++) for (int i = 0; i < 100; i++) put16(BASE + (uint32_t)b * 0x1000, (uint32_t)i, (int16_t)((b + 1) * 1000 + i));
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    queue(c, BASE + 0x2000, 100, 3, 0);
    queue(c, BASE, 100, 1, 0);
    queue(c, BASE + 0x1000, 100, 2, 0);
    int16_t s[320], got[480];
    AudiohostCtrStatus st;
    audiohost_ctr_frame(c, s, NULL);   // starts id 1
    for (int fr = 0; fr < 3; fr++) {
        audiohost_ctr_frame(c, s, NULL);
        for (int i = 0; i < 160; i++) got[fr * 160 + i] = s[2 * i];
        audiohost_ctr_voice_status(c, 0, &st);
        if (fr == 0) CHECK(st.current_buffer_id == 2 && st.buffer_update && st.enabled);
        if (fr == 1) CHECK(st.current_buffer_id == 3 && st.enabled);
        if (fr == 2) CHECK(!st.enabled && st.buffer_update && st.last_buffer_id == 3 && st.current_buffer_id == 0);
    }
    for (int i = 0; i < 300; i++) CHECK_EQ(got[i], (1 + i / 100) * 1000 + i % 100);
    for (int i = 300; i < 480; i++) CHECK_EQ(got[i], 0);
    audiohost_ctr_destroy(c);
}

// a looping buffer plays on; the embedded buffer starts at its play position and reports no update; clear_queue
// stops the loop at the buffer's end; extend lengthens the buffer at hand
static void t_ctr_loop_position_extend(void) {
    AudiohostCtr *c = make();
    for (int i = 0; i < 300; i++) put16(BASE, (uint32_t)i, (int16_t)(i * 10));
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    queue(c, BASE, 50, 1, 1);
    int16_t s[320];
    AudiohostCtrStatus st;
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_voice_status(c, 0, &st);
    CHECK(st.buffer_update);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) CHECK_EQ(s[2 * i], (i % 50) * 10);
    audiohost_ctr_voice_status(c, 0, &st);
    CHECK(!st.buffer_update && st.current_buffer_id == 1);   // (a loop's later passes report nothing)
    audiohost_ctr_voice_clear_queue(c, 0);
    audiohost_ctr_frame(c, s, NULL);   // the 40 samples left of the pass at hand, then out
    for (int i = 0; i < 160; i++) CHECK_EQ(s[2 * i], i < 40 ? ((160 + i) % 50) * 10 : 0);
    audiohost_ctr_voice_reset(c, 0);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    AudiohostCtrBuffer e = {.addr = BASE, .length = 100, .play_position = 10, .id = 9};
    CHECK_EQ(audiohost_ctr_voice_queue(c, 0, &e), 0);
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_voice_status(c, 0, &st);
    CHECK(!st.buffer_update && st.current_buffer_id == 9 && st.position == 10);
    audiohost_ctr_voice_extend(c, 0, 250);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) CHECK_EQ(s[2 * i], (10 + i) * 10);
    audiohost_ctr_voice_extend(c, 0, 5);   // (never below what it played)
    CHECK_EQ(c->v[0].length, 170u);
    audiohost_ctr_destroy(c);
}

// none: rate 1.5 takes input floor(1.5 n); linear at rate 0.5: the samples and the truncated midpoints between them
static int16_t xin(int i) { return (int16_t)((i * i * 37 + i * 1001) % 52000 - 26000); }
static void t_ctr_interp_none_linear_exact(void) {
    AudiohostCtr *c = make();
    for (int i = 0; i < 1000; i++) put16(BASE, (uint32_t)i, xin(i));
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.5f);
    queue(c, BASE, 1000, 1, 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    for (int fr = 0; fr < 2; fr++) {
        audiohost_ctr_frame(c, s, NULL);
        for (int i = 0; i < 160; i++) CHECK_EQ(s[2 * i], xin((fr * 160 + i) * 3 / 2));
    }
    audiohost_ctr_voice_reset(c, 0);
    voice0(c, AUDIOHOST_CTR_INTERP_LINEAR, AUDIOHOST_CTR_PCM16, 0, 0.5f);
    queue(c, BASE, 1000, 1, 0);
    audiohost_ctr_frame(c, s, NULL);
    for (int fr = 0; fr < 2; fr++) {
        audiohost_ctr_frame(c, s, NULL);
        for (int i = 0; i < 160; i++) {
            int n = fr * 160 + i, k = n / 2;
            int want = n % 2 ? (int)((double)xin(k) + ((double)xin(k + 1) - xin(k)) * 0.5) : xin(k);
            CHECK_EQ(s[2 * i], (int16_t)want);
        }
    }
    // linear at rate 0.25: a quarter of the way, truncated toward zero
    audiohost_ctr_voice_reset(c, 0);
    voice0(c, AUDIOHOST_CTR_INTERP_LINEAR, AUDIOHOST_CTR_PCM16, 0, 0.25f);
    queue(c, BASE, 1000, 1, 0);
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    for (int n = 0; n < 160; n++) {
        int k = n / 4;
        double f = (n % 4) * 0.25;
        CHECK_EQ(s[2 * n], (int16_t)(int)((double)xin(k) + ((double)xin(k + 1) - xin(k)) * f));
    }
    audiohost_ctr_destroy(c);
}

// polyphase against the float reference: the same windowed sinc in double at the exact fraction, normalized per output.
// A 1.6 kHz and a 9 kHz tone (at 32728 Hz) at rate 0.8 and 1.25: RMS error <= -60 dBFS over 4 frames.
static double poly_rms_db(float rate, double cyc1, double cyc2) {
    AudiohostCtr *c = make();
    enum { N = 4000 };
    static double x[N];
    for (int i = 0; i < N; i++) {
        double v = 9000 * sin(2 * M_PI * cyc1 * i) + 6000 * sin(2 * M_PI * cyc2 * i + 0.3);
        x[i] = (int16_t)lround(v);
        put16(BASE, (uint32_t)i, (int16_t)x[i]);
    }
    voice0(c, AUDIOHOST_CTR_INTERP_POLYPHASE, AUDIOHOST_CTR_PCM16, 0, rate);
    queue(c, BASE, N, 1, 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    double pos = 0, err = 0;
    int cnt = 0;
    for (int fr = 0; fr < 5; fr++) {
        audiohost_ctr_frame(c, s, NULL);
        for (int i = 0; i < 160; i++, pos += (double)rate) {
            if (fr == 0) continue;   // (the first frame's leading taps reach before the buffer: zeros)
            int at = (int)pos;
            double f = pos - at;
            if (f < 1e-12) { CHECK_EQ(s[2 * i], (int16_t)x[at]); continue; }
            double h[8], sum = 0, y = 0;
            for (int k = 0; k < 8; k++) sum += h[k] = ctr_poly_tap((double)(k - 3) - f);
            for (int k = 0; k < 8; k++) y += h[k] / sum * x[at + k - 3];
            err += (s[2 * i] - y) * (s[2 * i] - y);
            cnt++;
        }
    }
    audiohost_ctr_destroy(c);
    return 20 * log10(sqrt(err / cnt) / 32768.0);
}
static void t_ctr_polyphase_vs_float(void) {
    double a = poly_rms_db(0.8f, 1600.0 / 32728, 9000.0 / 32728), b = poly_rms_db(1.25f, 500.0 / 32728, 3000.0 / 32728);
    printf("polyphase RMS error: rate 0.8 %.1f dBFS, rate 1.25 %.1f dBFS\n", a, b);
    CHECK(a <= -60.0);
    CHECK(b <= -60.0);
    // the table: every phase sums to 32768, phase 0 is the input itself, phase 256 the next one
    AudiohostCtr *c = make();
    for (int p = 0; p <= CTR_PHASES; p++) {
        int32_t sum = 0;
        for (int k = 0; k < CTR_TAPS; k++) sum += c->poly[p][k];
        CHECK_EQ(sum, 32768);
    }
    CHECK_EQ(c->poly[0][3], 32768);
    CHECK_EQ(c->poly[CTR_PHASES][4], 32768);
    audiohost_ctr_destroy(c);
}

// the one-pole filter halves (b0 = 0.5), the biquad as a pure gain then a one-sample delay (b1 = 1.0)
static void t_ctr_filters(void) {
    AudiohostCtr *c = make();
    for (int i = 0; i < 400; i++) put16(BASE, (uint32_t)i, (int16_t)(i * 50 - 9000));
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    audiohost_ctr_voice_filters(c, 0, 1);
    audiohost_ctr_voice_simple(c, 0, 16384, 0);
    queue(c, BASE, 400, 1, 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 160; i++) CHECK_EQ(s[2 * i], (i * 50 - 9000) >> 1);
    audiohost_ctr_voice_filters(c, 0, 2);
    const int16_t b[3] = {0, 16384, 0}, a[2] = {0, 0};
    audiohost_ctr_voice_biquad(c, 0, b, a);
    audiohost_ctr_frame(c, s, NULL);
    CHECK_EQ(s[0], 0);   // (the biquad starts from silence)
    for (int i = 1; i < 160; i++) CHECK_EQ(s[2 * i], (160 + i - 1) * 50 - 9000);
    audiohost_ctr_destroy(c);
}

// gains: f32 x sample truncated into the i32 mix; a change fades over the frame (from at sample 0, to at 159); the
// master volume scales; mono = (sum of 4) / 2; the output clips
static void t_ctr_mixer_gains(void) {
    AudiohostCtr *c = make();
    for (int i = 0; i < 2000; i++) put16(BASE, (uint32_t)i, 1001);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    const float g[4] = {0.5f, 0.25f, 0.1f, 0.0f};
    audiohost_ctr_voice_gain(c, 0, 0, g);
    queue(c, BASE, 2000, 1, 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    CHECK_EQ(audiohost_ctr_mix_samples(c, 0, 0)[0], 500);   // trunc(0.5 * 1001)
    CHECK_EQ(audiohost_ctr_mix_samples(c, 0, 1)[0], 250);
    CHECK_EQ(audiohost_ctr_mix_samples(c, 0, 2)[0], 100);
    CHECK(audiohost_ctr_mix_samples(c, 3, 0) == NULL);
    CHECK(s[0] == 600 && s[1] == 250);   // left = 0 + 2, right = 1 + 3
    audiohost_ctr_mix_volume(c, 0, 0.5f);
    audiohost_ctr_frame(c, s, NULL);
    CHECK(s[0] == 300 && s[1] == 125);
    audiohost_ctr_mix_mono(c, 1);
    audiohost_ctr_frame(c, s, NULL);
    CHECK(s[0] == 212 && s[1] == 212);   // (250 + 125 + 50) / 2 = 212.5, truncated
    audiohost_ctr_mix_mono(c, 0);
    audiohost_ctr_mix_volume(c, 0, 1.0f);
    const float g2[4] = {1.5f, 0, 0, 0};
    audiohost_ctr_voice_gain(c, 0, 0, g2);
    audiohost_ctr_frame(c, s, NULL);
    const int32_t *m = audiohost_ctr_mix_samples(c, 0, 0);
    CHECK_EQ(m[0], 500);
    CHECK_EQ(m[159], 1501);
    CHECK_EQ(m[80], (int32_t)((0.5f + 1.0f * (80.0f / 159.0f)) * 1001.0f));
    audiohost_ctr_frame(c, s, NULL);
    CHECK_EQ(audiohost_ctr_mix_samples(c, 0, 0)[0], 1501);   // (the fade lasts one frame)
    const float loud[4] = {40, 0, 0, 0};
    audiohost_ctr_voice_gain(c, 0, 0, loud);
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    CHECK_EQ(s[0], 32767);
    audiohost_ctr_destroy(c);
}

// the AUX buses: off = straight through at the return volume; hook = the caller's (A x2, B x3); delay: the impulse
// returns delay_ms x 32 - 1 samples later at in x out gain, plus dry; reverb: a decaying tail; a bad mode = -1
static void t_ctr_aux_routing(void) {
    AudiohostCtr *c = make();
    for (int i = 0; i < 4000; i++) put16(BASE, (uint32_t)i, 1000);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    const float z[4] = {0, 0, 0, 0}, a[4] = {1, 0, 0, 0}, b[4] = {0, 1, 0, 0};
    audiohost_ctr_voice_gain(c, 0, 0, z);
    audiohost_ctr_voice_gain(c, 0, 1, a);
    audiohost_ctr_voice_gain(c, 0, 2, b);
    queue(c, BASE, 4000, 1, 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    CHECK(s[0] == 0 && s[1] == 0);   // (return volumes 0)
    audiohost_ctr_mix_volume(c, 1, 1.0f);
    audiohost_ctr_mix_volume(c, 2, 0.5f);
    audiohost_ctr_frame(c, s, NULL);
    CHECK(s[0] == 1000 && s[1] == 500);
    AudiohostCtrAux hook = {.size = sizeof hook, .mode = AUDIOHOST_CTR_AUX_HOOK};
    CHECK_EQ(audiohost_ctr_aux(c, 0, &hook), 0);
    CHECK_EQ(audiohost_ctr_aux(c, 1, &hook), 0);
    hook_calls = 0;
    audiohost_ctr_frame(c, s, NULL);
    CHECK_EQ(hook_calls, 2);
    CHECK(s[0] == 2000 && s[1] == 1500);
    AudiohostCtrAux bad = {.size = sizeof bad, .mode = 9};
    CHECK_EQ(audiohost_ctr_aux(c, 1, &bad), -1);
    CHECK_EQ(audiohost_ctr_aux(c, 2, &hook), -1);
    audiohost_ctr_frame(c, s, NULL);
    CHECK(s[0] == 2000 && s[1] == 500);   // (B fell back to off)
    audiohost_ctr_destroy(c);

    // delay on A: an impulse at sample 0
    c = make();
    memset(mem, 0, 8000);
    put16(BASE, 0, 1000);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    audiohost_ctr_voice_gain(c, 0, 0, z);
    audiohost_ctr_voice_gain(c, 0, 1, a);
    queue(c, BASE, 4000, 1, 0);
    audiohost_ctr_mix_volume(c, 1, 1.0f);
    AudiohostCtrAux d = {.size = sizeof d, .mode = AUDIOHOST_CTR_AUX_DELAY, .delay_ms = 2, .delay_max_ms = 4, .in_gain = 0.5f,
                         .delay_out_gain = 1.0f, .delay_dry_gain = 0.25f};
    CHECK_EQ(audiohost_ctr_aux(c, 0, &d), 0);
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    CHECK_EQ(s[0], 250);   // dry
    for (int i = 1; i < 160; i++) CHECK_EQ(s[2 * i], i == 63 ? 500 : 0);
    // reverb on A: finite, a tail after the impulse, and it decays
    AudiohostCtrAux r = {.size = sizeof r, .mode = AUDIOHOST_CTR_AUX_REVERB, .early_mode = 1, .late_mode = 1, .early_gain = 0.7f,
                         .late_gain = 0.7f, .pre_delay_ms = 10, .decay_time_s = 0.3f, .hf_decay_ratio = 0.5f, .coloration = 0.5f,
                         .reverb_gain = 0.8f, .out_gain = 1.0f, .dry_gain = 0.0f};
    CHECK_EQ(audiohost_ctr_aux(c, 0, &r), 0);
    audiohost_ctr_voice_reset(c, 0);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    audiohost_ctr_voice_gain(c, 0, 0, z);
    audiohost_ctr_voice_gain(c, 0, 1, a);
    for (int i = 0; i < 4000; i++) put16(BASE, (uint32_t)i, 0);
    put16(BASE, 0, 20000);
    queue(c, BASE, 4000, 1, 0);
    audiohost_ctr_frame(c, s, NULL);
    double early = 0, late = 0;
    for (int fr = 0; fr < 200; fr++) {   // ~1 s
        audiohost_ctr_frame(c, s, NULL);
        for (int i = 0; i < 160; i++) {
            double v = s[2 * i];
            if (fr < 20) early += v * v;
            if (fr >= 180) late += v * v;
        }
    }
    CHECK(early > 0);
    CHECK(late < early * 1e-3);
    AudiohostCtrAux rbad = r;
    rbad.early_mode = 7;
    CHECK_EQ(audiohost_ctr_aux(c, 0, &rbad), -1);
    AudiohostCtrAux dbad = d;
    dbad.delay_ms = 5;   // (past its maximum)
    CHECK_EQ(audiohost_ctr_aux(c, 1, &dbad), -1);
    audiohost_ctr_destroy(c);
}

// missing memory: a PCM buffer not all there is read a sample at a time (zeros where unmapped); an ADPCM one plays silence
static void t_ctr_missing_memory(void) {
    AudiohostCtr *c = make();
    uint32_t end = BASE + sizeof mem;
    put16(end - 4, 0, 1234), put16(end - 4, 1, -1234);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_PCM16, 0, 1.0f);
    queue(c, end - 4, 10, 1, 0);
    int16_t s[320];
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    CHECK(s[0] == 1234 && s[2] == -1234 && s[4] == 0 && s[18] == 0);
    audiohost_ctr_voice_reset(c, 0);
    voice0(c, AUDIOHOST_CTR_INTERP_NONE, AUDIOHOST_CTR_ADPCM, 0, 1.0f);
    queue(c, 0x100, 100, 1, 0);
    audiohost_ctr_frame(c, s, NULL);
    audiohost_ctr_frame(c, s, NULL);
    for (int i = 0; i < 320; i++) CHECK_EQ(s[i], 0);
    audiohost_ctr_destroy(c);
}

static const th_case cases[] = {
    TH_CASE(t_ctr_frame_rate_abi, "CONTRACTS 4.1: frame, rate, ABI 2"),
    TH_CASE(t_ctr_pcm16_through_a_voice, "CONTRACTS 4.1: PCM16"),
    TH_CASE(t_ctr_pcm8_stereo, "CONTRACTS 4.1: PCM8 stereo"),
    TH_CASE(t_ctr_adpcm_through_a_voice, "CONTRACTS 4.1: DSP-ADPCM"),
    TH_CASE(t_ctr_adpcm_context_reload, "CONTRACTS 4.1: ADPCM context reload"),
    TH_CASE(t_ctr_queue_order, "CONTRACTS 4.1: queue order"),
    TH_CASE(t_ctr_loop_position_extend, "CONTRACTS 4.1: loop, play position, extend"),
    TH_CASE(t_ctr_interp_none_linear_exact, "CONTRACTS 4.1: interpolation none / linear"),
    TH_CASE(t_ctr_polyphase_vs_float, "CONTRACTS 4.1: polyphase"),
    TH_CASE(t_ctr_filters, "CONTRACTS 4.1: filters"),
    TH_CASE(t_ctr_mixer_gains, "CONTRACTS 4.1: gains, fade, volume, mono"),
    TH_CASE(t_ctr_aux_routing, "CONTRACTS 4.1: AUX buses"),
    TH_CASE(t_ctr_missing_memory, "CONTRACTS 4.1: missing memory"),
};
TH_MAIN(cases)
