// tests/unit/t_core.c: the core's existing kernels against closed forms (design 8.1; AH2: the kernels as they are).
// SPDX-License-Identifier: MIT
#include <math.h>
#include "../th.h"
#include "core_internal.h"

static uint8_t mem[1 << 16];
static void *resolve(void *user, uint64_t addr, uint64_t size, int write) {
    (void)user, (void)write;
    return addr >= 0x1000 && addr + size <= 0x1000 + sizeof mem ? mem + (addr - 0x1000) : NULL;
}

// a graph of one voice into a final mix of 2 buffers, a device sink of 2 (or 6) inputs
static void graph_one(Graph *g, uint32_t n, uint8_t sink_inputs) {
    memset(g, 0, sizeof *g);
    g->sample_rate = 48000, g->sample_count = n, g->voices = 1, g->effects = 1, g->nmix = 1, g->solo = -1;
    CHECK_EQ(graph_alloc(g), 0);
    g->resolve = resolve;
    g->mix[0].used = 1, g->mix[0].volume = 1.0f, g->mix[0].bufs = sink_inputs, g->mix[0].dest = -1;
    g->mix[0].buf = (float *)calloc(MIXBUF_MAX * n, sizeof(float));
    g->sink_used = 1, g->sink_inputs = sink_inputs;
    for (int c = 0; c < 6; c++) g->sink_input[c] = (uint8_t)c;
    Voice *v = &g->voice[0];
    v->in_use = 1, v->play_state = 0, v->chans = 1, v->rate = 48000, v->pitch = 1.0f, v->volume = 1.0f, v->prev_volume = 1.0f;
    v->wb_count = 1, v->mix_id = 0;
    for (int i = 0; i < WB_COUNT; i++) v->wb[i].sent = 1;
    v->wb[0].sent = 0;
    g->chres[0].mix[0] = 1.0f, g->chres[0].prev[0] = 1.0f;
}

static void t_adpcm_closed_form(void) {
    // zero coefficients: each sample is the nibble scaled by 2^scale (rounded), saturated to s16
    uint8_t frame[8] = { 0x03, 0x12, 0x7F, 0x80, 0xF0, 0, 0, 0 };   // scale 3, predictor 0
    int16_t coefs[16] = { 0 };
    ChanState cs;
    memset(&cs, 0, sizeof cs);
    const int want[6] = { 8, 16, 56, -8, -64, 0 };   // (n << 3, rounded down)
    for (int s = 0; s < 6; s++) CHECK_EQ((int64_t)adpcm_next(frame, sizeof frame, (uint32_t)s, coefs, &cs), (int64_t)want[s]);
    uint8_t loud[8] = { 0x0B, 0x77, 0, 0, 0, 0, 0, 0 };   // scale 11: 7 << 11 = 14336, then the predictor saturates
    int16_t c2[16] = { 4096, 0 };
    memset(&cs, 0, sizeof cs);
    CHECK_EQ(adpcm_next(loud, 8, 0, c2, &cs), 14336);
    CHECK_EQ(adpcm_next(loud, 8, 1, c2, &cs), 32767);
    CHECK_EQ(adpcm_next(loud, 8, 99, c2, &cs), 0);   // past the data
}

static void t_copy_path_and_gain(void) {
    Graph g;
    graph_one(&g, 240, 2);
    int16_t *pcm = (int16_t *)mem;
    for (int i = 0; i < 480; i++) pcm[i] = (int16_t)(i * 50 - 12000);
    Voice *v = &g.voice[0];
    v->fmt = 2, v->wb[0].addr = 0x1000, v->wb[0].size = 960, v->wb[0].end = 480;
    float out[2 * 240];
    render_frame(&g, out);
    // ratio 1, no fraction: the samples themselves, behind the HIST - 1 = 3 history samples (zero at first), through
    // gain 1, sink to L only (channel 0), / 32768
    for (int i = 0; i < 240; i++) {
        CHECK(out[2 * i] == (i < 3 ? 0.0f : clampf(pcm[i - 3] / 32768.f, -1, 1)));
        CHECK(out[2 * i + 1] == 0.0f);
    }
    CHECK_EQ(g.chst[0].offset, 240);
    graph_free(&g);
}

static void t_hermite_keeps_a_constant(void) {
    Graph g;
    graph_one(&g, 240, 2);
    int16_t *pcm = (int16_t *)mem;
    for (int i = 0; i < 2000; i++) pcm[i] = 10000;
    Voice *v = &g.voice[0];
    v->fmt = 2, v->rate = 32000, v->wb[0].addr = 0x1000, v->wb[0].size = 4000, v->wb[0].end = 2000;
    float out[2 * 240];
    render_frame(&g, out);   // (the first HIST samples come from the zeroed history: skip them)
    render_frame(&g, out);
    for (int i = 0; i < 240; i++) CHECK(fabsf(out[2 * i] - 10000 / 32768.f) < 1e-6f);
    graph_free(&g);
}

static void t_biquad_difference_equation(void) {
    Graph g;
    graph_one(&g, 64, 2);
    int16_t *pcm = (int16_t *)mem;
    memset(pcm, 0, 256);
    pcm[0] = 16384;
    Voice *v = &g.voice[0];
    v->fmt = 2, v->wb[0].addr = 0x1000, v->wb[0].size = 256, v->wb[0].end = 128;
    v->bq_on[0] = 1, v->bq_reset[0] = 1;
    const float k[5] = { 0.25f, 0.5f, 0.25f, 0.6f, -0.2f };   // a0 a1 a2 b1 b2 (transposed direct form II)
    memcpy(v->bq[0], k, sizeof k);
    float out[2 * 64];
    render_frame(&g, out);
    float x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (int i = 0; i < 64; i++) {
        float x = i == 3 ? 16384.f : 0.f;   // (behind the 3 history samples)
        float y = k[0] * x + k[1] * x1 + k[2] * x2 + k[3] * y1 + k[4] * y2;
        x2 = x1, x1 = x, y2 = y1, y1 = y;
        CHECK(fabsf(out[2 * i] * 32768.f - y) < 0.05f);
    }
    graph_free(&g);
}

static void t_downmix_5_1(void) {
    Graph g;
    graph_one(&g, 16, 6);
    int16_t *pcm = (int16_t *)mem;
    for (int i = 0; i < 64; i++) pcm[i] = 8000;
    Voice *v = &g.voice[0];
    v->fmt = 2, v->wb[0].addr = 0x1000, v->wb[0].size = 128, v->wb[0].end = 64;
    g.chres[0].mix[0] = g.chres[0].prev[0] = 0, g.chres[0].mix[2] = g.chres[0].prev[2] = 1.0f;   // to the centre only
    float out[2 * 16];
    render_frame(&g, out);
    for (int i = 3; i < 16; i++) CHECK(out[2 * i] == clampf(0.707f * 8000.f / 32768.f, -1, 1) && out[2 * i + 1] == out[2 * i]);
    graph_free(&g);
}

// NXGLUE_AUDIO_SURROUND 5.1 / 7.1: the centre stays the centre (no downmix); 7.1 copies the surround pair to the sides
static void t_surround_out(void) {
    for (int oc = 6; oc <= 8; oc += 2) {
        Graph g;
        graph_one(&g, 16, 6);
        g.out_ch = oc;
        int16_t *pcm = (int16_t *)mem;
        for (int i = 0; i < 64; i++) pcm[i] = 8000;
        Voice *v = &g.voice[0];
        v->fmt = 2, v->wb[0].addr = 0x1000, v->wb[0].size = 128, v->wb[0].end = 64;
        g.chres[0].mix[0] = g.chres[0].prev[0] = 0, g.chres[0].mix[2] = g.chres[0].prev[2] = 1.0f;   // to the centre only
        g.chres[0].mix[4] = g.chres[0].prev[4] = 1.0f;                                                // and the left surround
        float out[8 * 16];
        render_frame(&g, out);
        float s = 8000.f / 32768.f, b = oc == 8 ? 0.707f * 8000.f / 32768.f : s;
        for (int i = 3; i < 16; i++) {
            const float *o = out + i * oc;
            CHECK(o[0] == 0.0f && o[1] == 0.0f && o[2] == s && o[3] == 0.0f && o[4] == b && o[5] == 0.0f);
            if (oc == 8) CHECK(o[6] == b && o[7] == 0.0f);
        }
        graph_free(&g);
    }
}

static void t_delay_line_period(void) {
    DelayLine d = { 0 };
    dl_init(&d, 48, 10.0f);   // 480 samples
    CHECK_EQ(d.count, 480u);
    dl_update(&d, 1.0f);
    int back = -1;
    for (int i = 1; i < 1000 && back < 0; i++) if (dl_update(&d, 0.0f) == 1.0f) back = i;
    CHECK_EQ(back, (int)d.last);   // (the line wraps at count - 1)
    free(d.buf);
}

static void t_reverb_impulse_decays(void) {
    Reverb rv;
    memset(&rv, 0, sizeof rv);
    rv.p.ch = 2, rv.p.sample_rate = 48 << 14, rv.p.early_mode = 1, rv.p.early_gain = 12000, rv.p.pre_delay = 20 << 14;
    rv.p.late_mode = 1, rv.p.late_gain = 11000, rv.p.decay_time = 1 << 14, rv.p.hf_decay_ratio = 9000, rv.p.coloration = 8000;
    rv.p.reverb_gain = 13000, rv.p.out_gain = 12000, rv.p.dry_gain = 0;
    reverb_init(&rv);
    enum { N = 48000 };
    static float in0[N], in1[N], o0[N], o1[N];
    in0[0] = in1[0] = 10000;
    float *in[2] = { in0, in1 }, *out[2] = { o0, o1 };
    reverb_process(&rv, in, out, N);
    double first = 0, last = 0;
    for (int i = 0; i < N / 10; i++) first += (double)o0[i] * o0[i];
    for (int i = N - N / 10; i < N; i++) last += (double)o0[i] * o0[i];
    CHECK(first > 0);
    CHECK(last < first * 1e-3);   // (decay time 1 s: the last tenth of a second is at least 30 dB down)
    for (int i = 0; i < 4; i++) free(rv.fdn[i].buf), free(rv.decay[i].dl.buf);
    free(rv.pre.buf), free(rv.fc.buf);
}

static void t_effect_bypass_is_identity(void) {
    Graph g;
    graph_one(&g, 32, 2);
    Effect *fx = &g.fx[0];
    fx->type = 4, fx->enabled = 0, fx->mix_id = 0, fx->rv.ready = 1, fx->rv.p.ch = 2;
    fx->rv.p.input[0] = 0, fx->rv.p.input[1] = 1, fx->rv.p.output[0] = 1, fx->rv.p.output[1] = 0;   // (swapped: visible)
    for (int i = 0; i < 32; i++) g.mix[0].buf[i] = (float)i, g.mix[0].buf[32 + i] = (float)-i;
    apply_effects(&g, 0, &g.mix[0]);
    for (int i = 0; i < 32; i++) CHECK(g.mix[0].buf[32 + i] == (float)i);
    graph_free(&g);
}

// review F8 (11-21): a voice routed to sub mix 65 (renderers accept 256) reaches the final mix (the pass stopped at 63)
static void t_submix_above_63(void) {
    Graph g;
    memset(&g, 0, sizeof g);
    enum { N = 16, M = 65 };
    g.sample_rate = 48000, g.sample_count = N, g.voices = 1, g.effects = 1, g.nmix = 70, g.solo = -1;
    CHECK_EQ(graph_alloc(&g), 0);
    g.resolve = resolve;
    g.mix[0].used = 1, g.mix[0].volume = 1.0f, g.mix[0].bufs = 2, g.mix[0].dest = -1;
    g.mix[0].buf = (float *)calloc(MIXBUF_MAX * N, sizeof(float));
    Mix *s = &g.mix[M];
    s->used = 1, s->volume = 1.0f, s->bufs = 2, s->dest = 0, s->dest_splitter = AUDIOHOST_SPLITTER_NONE;
    s->vol[0 * MIXBUF_MAX + 0] = 1.0f, s->vol[1 * MIXBUF_MAX + 1] = 1.0f;
    s->buf = (float *)calloc(MIXBUF_MAX * N, sizeof(float));
    g.sink_used = 1, g.sink_inputs = 2;
    for (int c = 0; c < 6; c++) g.sink_input[c] = (uint8_t)c;
    int16_t *pcm = (int16_t *)mem;
    for (int i = 0; i < 64; i++) pcm[i] = 8000;
    Voice *v = &g.voice[0];
    v->in_use = 1, v->play_state = 0, v->chans = 1, v->rate = 48000, v->pitch = 1.0f, v->volume = 1.0f, v->prev_volume = 1.0f;
    v->wb_count = 1, v->mix_id = M;
    for (int i = 0; i < WB_COUNT; i++) v->wb[i].sent = 1;
    v->wb[0].sent = 0;
    v->fmt = 2, v->wb[0].addr = 0x1000, v->wb[0].size = 128, v->wb[0].end = 64;
    g.chres[0].mix[0] = 1.0f, g.chres[0].prev[0] = 1.0f;
    float out[2 * N];
    render_frame(&g, out);
    CHECK(out[2 * (N - 1)] > 0.1f);   // (8000 / 32768 through mix 65 into the final mix: not silent)
    graph_free(&g);
}

static const th_case cases[] = {
    TH_CASE(t_submix_above_63, "design 8.1 core: sub mixes; review F8"),
    TH_CASE(t_adpcm_closed_form, "design 8.1 core: ADPCM"),
    TH_CASE(t_copy_path_and_gain, "design 8.1 core: voice copy path"),
    TH_CASE(t_hermite_keeps_a_constant, "design 8.1 core: resampler"),
    TH_CASE(t_biquad_difference_equation, "design 8.1 core: biquad"),
    TH_CASE(t_downmix_5_1, "design 8.1 core: downmix matrix"),
    TH_CASE(t_surround_out, "surround: 5.1 / 7.1 output channels"),
    TH_CASE(t_delay_line_period, "design 8.1 core: delay line"),
    TH_CASE(t_reverb_impulse_decays, "design 8.1 core: reverb"),
    TH_CASE(t_effect_bypass_is_identity, "design 8.1 core: bypass = identity"),
};
TH_MAIN(cases)
