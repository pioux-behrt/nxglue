// tests/unit/t_fx_delay.c: the delay effect (src/core/fx_delay.c, Ryujinx DelayCommand / DelayState, MIT) on closed
// forms through apply_effects: gains from the Q14 parameters, the mono path (raw feedback, one-pole low pass), the
// feedback matrices of 4 and 6 channels (which lines feed which), bypass and refused buffer indexes.
// SPDX-License-Identifier: MIT
#include <math.h>
#include "../th.h"
#include "core_internal.h"

enum { N = 40, P = 8 };   // (lines of 9 samples wrap at count - 1: an echo every 8 samples)

static void graph_n(Graph *g, uint8_t bufs) {
    memset(g, 0, sizeof *g);
    g->sample_rate = 48000, g->sample_count = N, g->voices = 1, g->effects = 1, g->nmix = 1, g->solo = -1;
    CHECK_EQ(graph_alloc(g), 0);
    g->mix[0].used = 1, g->mix[0].volume = 1.0f, g->mix[0].bufs = bufs, g->mix[0].dest = -1;
    g->mix[0].buf = (float *)calloc(MIXBUF_MAX * N, sizeof(float));
}
// in, feedback, out, dry, channel spread, low pass: Q14
static Effect *delay_fx(Graph *g, int ch, uint32_t in, uint32_t fb, uint32_t out, uint32_t dry, uint32_t spread, uint32_t lp) {
    Effect *fx = &g->fx[0];
    fx->type = 3, fx->enabled = 1, fx->mix_id = 0, fx->order = 0, fx->dl_ready = 1, fx->dl_ch = ch;
    uint32_t q[6] = {in, fb, out, dry, spread, lp};
    memcpy(fx->dl_raw + 0x1C, q, sizeof q);
    delay_gains(fx);
    for (int c = 0; c < ch; c++) {
        fx->dl_in[c] = fx->dl_out[c] = (uint8_t)c;
        dl_init(&fx->dl[c], 1, 9.0f);   // (1 sample per ms: 9 samples)
    }
    return fx;
}
static float *buf(Graph *g, int c) { return g->mix[0].buf + c * N; }
static int near(float a, float b) { return fabsf(a - b) < 1e-6f; }

static void t_delay_gains_q14(void) {
    Graph g;
    graph_n(&g, 6);
    Effect *fx = delay_fx(&g, 2, 16384, 8192, 12288, 4096, 8192, 8192);
    CHECK(near(fx->dl_in_gain, 1.0f) && near(fx->dl_out_gain, 0.75f) && near(fx->dl_dry, 0.25f));
    CHECK(near(fx->dl_fb_raw, 0.5f) && near(fx->dl_fb, 0.49f));                   // (the 0.98 of DelayState)
    CHECK(near(fx->dl_base, 0.245f) && near(fx->dl_cross, 0.245f));               // stereo: spread as given
    CHECK(near(fx->dl_lp_fb, 0.475f) && near(fx->dl_lp_base, 0.525f));
    fx = delay_fx(&g, 6, 16384, 8192, 12288, 4096, 8192, 0);
    CHECK(near(fx->dl_base, 0.245f) && near(fx->dl_cross, 0.1225f));              // 4 and 6 channels: half the spread
    fx = delay_fx(&g, 4, 16384, 8192, 12288, 4096, 8192, 0);
    CHECK(near(fx->dl_cross, 0.1225f));
    graph_free(&g);
}

// mono: the line takes in x in gain + delayed x the RAW feedback (no 0.98), through the low pass
static void t_delay_mono_closed_form(void) {
    Graph g;
    graph_n(&g, 1);
    delay_fx(&g, 1, 16384, 8192, 16384, 4096, 0, 0);
    buf(&g, 0)[0] = 1.0f;
    apply_effects(&g, 0, &g.mix[0]);
    float *o = buf(&g, 0);
    CHECK(near(o[0], 0.25f));        // dry
    CHECK(near(o[P], 1.0f));         // first echo: in gain x out gain
    CHECK(near(o[2 * P], 0.5f));     // second: x raw feedback 0.5 (not 0.49)
    CHECK(near(o[3 * P], 0.25f));
    for (int s = 1; s < N; s++) if (s % P) CHECKF(o[s] == 0.0f, "sample %d = %g", s, (double)o[s]);
    graph_free(&g);
    // the low pass: z = lp_fb z + x lp_base, written into the line each sample
    graph_n(&g, 1);
    delay_fx(&g, 1, 16384, 0, 16384, 0, 0, 8192);
    buf(&g, 0)[0] = 1.0f;
    apply_effects(&g, 0, &g.mix[0]);
    o = buf(&g, 0);
    CHECK(near(o[P], 0.525f));
    CHECK(near(o[P + 1], 0.525f * 0.475f));
    CHECK(near(o[P + 2], 0.525f * 0.475f * 0.475f));
    graph_free(&g);
}

// 6 channels: an impulse on channel 0 echoes back on 0 (base) and its ring neighbours 2 and 4 (cross), never on 1 3 5
static void t_delay_surround_matrix(void) {
    Graph g;
    graph_n(&g, 6);
    delay_fx(&g, 6, 16384, 8192, 16384, 0, 8192, 0);
    buf(&g, 0)[0] = 1.0f;
    apply_effects(&g, 0, &g.mix[0]);
    CHECK(near(buf(&g, 0)[P], 1.0f));
    for (int c = 1; c < 6; c++) CHECK(buf(&g, c)[P] == 0.0f);
    CHECK(near(buf(&g, 0)[2 * P], 0.245f));
    CHECK(near(buf(&g, 2)[2 * P], 0.1225f));
    CHECK(near(buf(&g, 4)[2 * P], 0.1225f));
    CHECK(buf(&g, 1)[2 * P] == 0.0f && buf(&g, 3)[2 * P] == 0.0f && buf(&g, 5)[2 * P] == 0.0f);
    graph_free(&g);
    // channel 5 (LFE) only feeds itself
    graph_n(&g, 6);
    delay_fx(&g, 6, 16384, 8192, 16384, 0, 8192, 0);
    buf(&g, 5)[0] = 1.0f;
    apply_effects(&g, 0, &g.mix[0]);
    CHECK(near(buf(&g, 5)[2 * P], 0.245f));
    for (int c = 0; c < 5; c++) CHECK(buf(&g, c)[2 * P] == 0.0f);
    graph_free(&g);
}

// 4 channels: front left feeds itself, front right and rear left; not rear right
static void t_delay_quad_matrix(void) {
    Graph g;
    graph_n(&g, 4);
    delay_fx(&g, 4, 16384, 8192, 16384, 0, 8192, 0);
    buf(&g, 0)[0] = 1.0f;
    apply_effects(&g, 0, &g.mix[0]);
    CHECK(near(buf(&g, 0)[2 * P], 0.245f));
    CHECK(near(buf(&g, 1)[2 * P], 0.1225f));
    CHECK(near(buf(&g, 2)[2 * P], 0.1225f));
    CHECK(buf(&g, 3)[2 * P] == 0.0f);
    graph_free(&g);
}

// disabled or the no_delay test switch: input to output (other buffers); a buffer index past the mix: untouched
static void t_delay_bypass_and_bad_index(void) {
    Graph g;
    graph_n(&g, 4);
    Effect *fx = delay_fx(&g, 2, 16384, 8192, 16384, 0, 0, 0);
    fx->dl_out[0] = 2, fx->dl_out[1] = 3;
    for (int s = 0; s < N; s++) buf(&g, 0)[s] = (float)s, buf(&g, 1)[s] = (float)-s;
    fx->enabled = 0;
    apply_effects(&g, 0, &g.mix[0]);
    for (int s = 0; s < N; s++) CHECK(buf(&g, 2)[s] == (float)s && buf(&g, 3)[s] == (float)-s);
    memset(buf(&g, 2), 0, 2 * N * sizeof(float));
    fx->enabled = 1, g.no_delay = 1;
    apply_effects(&g, 0, &g.mix[0]);
    for (int s = 0; s < N; s++) CHECK(buf(&g, 2)[s] == (float)s);
    memset(buf(&g, 2), 0, 2 * N * sizeof(float));
    g.no_delay = 0, fx->dl_out[1] = 4;   // (the mix has 4 buffers)
    apply_effects(&g, 0, &g.mix[0]);
    for (int s = 0; s < N; s++) CHECK(buf(&g, 2)[s] == 0.0f && buf(&g, 3)[s] == 0.0f && buf(&g, 0)[s] == (float)s);
    fx->dl_out[1] = 3, fx->dl_ready = 0;   // (not initialised: skipped)
    apply_effects(&g, 0, &g.mix[0]);
    for (int s = 0; s < N; s++) CHECK(buf(&g, 2)[s] == 0.0f);
    graph_free(&g);
}

// taps (Ryujinx' reverb line: slot cursor - (index + offset), wrapped by the count; dl_tap uses offset -1 and clamps
// the index to the line)
static void t_delay_taps(void) {
    DelayLine d = {0};
    dl_init(&d, 1, 9.0f);
    for (int i = 0; i < 5; i++) dl_update(&d, (float)(i + 1));   // (cursor at 5; 1..5 written at slots 0..4)
    CHECK(dl_tap(&d, 2) == 5.0f);            // slot 4: the newest
    CHECK(dl_tap(&d, 6) == 1.0f);            // slot 0
    CHECK(dl_tap(&d, 1) == 0.0f);            // slot 5: the cursor's own, not written yet
    CHECK(dl_tap(&d, 100) == dl_tap(&d, d.count - 1));
    CHECK(dl_tap_unsafe(&d, 4, 0) == 2.0f);  // slot 1
    CHECK(dl_tap_unsafe(&d, 7, 0) == 0.0f);  // slot -2 + 9 = 7: wrapped, not written
    dl_set(&d, 4.0f);
    CHECK_EQ(d.count, 4u);
    CHECK_EQ(d.cur, 0u);
    dl_set(&d, 50.0f);
    CHECK_EQ(d.count, d.max);                // (clamped to the line's size)
    DecayDelay dd = {{0}, 0.5f};
    dl_init(&dd.dl, 1, 3.0f);
    float y0 = dd_update(&dd, 1.0f);         // p = 1, out = old 0 + 0.5
    CHECK(near(y0, 0.5f));
    free(d.buf), free(dd.dl.buf);
}

static const th_case cases[] = {
    TH_CASE(t_delay_gains_q14, "design 8.1 delay"),
    TH_CASE(t_delay_mono_closed_form, "design 8.1 delay"),
    TH_CASE(t_delay_surround_matrix, "design 8.1 delay"),
    TH_CASE(t_delay_quad_matrix, "design 8.1 delay"),
    TH_CASE(t_delay_bypass_and_bad_index, "design 8.1 delay"),
    TH_CASE(t_delay_taps, "design 8.1 delay"),
};
TH_MAIN(cases)
