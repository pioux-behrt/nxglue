// The HDR calibration screen's pure part (stage 2; src/nvn/hdr_cal.h; research/hdr-design-20261128.md section 2):
// the steps in PQ codes, the input rules, the result, the card placement and the state shared with the present path.
// Sources: SMPTE ST 2084 (the PQ codes, through gfxhost__pq_encode / _decode). No code from any other project.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "hdr_cal.h"
#include "host.h"
#include "gfxhost_menu.h"

int gfxhost__hdr_cal_code(double nits) {
    int c = (int)lround(gfxhost__pq_encode(nits) * 1023.0);
    return c < 0 ? 0 : c > 1023 ? 1023 : c;
}
double gfxhost__hdr_cal_nits(int code) { return gfxhost__pq_decode((double)code / 1023.0); }

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int peak_code(double nits) {   // on the two-code grid from 668 (923, the top, also reachable)
    int c = clampi(gfxhost__hdr_cal_code(nits), HDR_CAL_PEAK_MIN, HDR_CAL_PEAK_MAX);
    return clampi(HDR_CAL_PEAK_MIN + (int)lround((c - HDR_CAL_PEAK_MIN) / (double)HDR_CAL_PEAK_STEP) * HDR_CAL_PEAK_STEP, HDR_CAL_PEAK_MIN, HDR_CAL_PEAK_MAX);
}
static int paper_round(int p) { return clampi((p + HDR_CAL_PAPER_STEP / 2) / HDR_CAL_PAPER_STEP * HDR_CAL_PAPER_STEP, HDR_CAL_PAPER_MIN, HDR_CAL_PAPER_MAX); }

void gfxhost__hdr_cal_begin(GfxhostHdrCalState *s, const char *display, const GfxhostHdrCal *saved, float os_peak, float os_paper) {
    gfxhost__hdr_cal_begin_os(s, display, saved, os_peak, 0, os_paper, NULL);
}
void gfxhost__hdr_cal_begin_os(GfxhostHdrCalState *s, const char *display, const GfxhostHdrCal *saved, float os_peak,
                               float os_black, float os_paper, const char *os_src) {
    memset(s, 0, sizeof *s);
    s->screen = HDR_CAL_RANGE, s->sel = HDR_CAL_SEL_BLACK;
    snprintf(s->display, sizeof s->display, "%s", display && *display ? display : "default");
    s->def_black_code = os_black > 0 ? clampi(gfxhost__hdr_cal_code(os_black), 0, HDR_CAL_BLACK_MAX) : 0;   // (no OS black level: 0 nits)
    s->def_peak_code = peak_code(os_peak > 0 ? os_peak : GFXHOST_HDR_PEAK_DEFAULT);
    s->def_paper = paper_round(os_paper > 0 ? (int)lroundf(os_paper) : (int)GFXHOST_HDR_PAPER_DEFAULT);
    s->black_code = s->def_black_code, s->peak_code = s->def_peak_code, s->paper = s->def_paper;
    // (a literal: the caller's os_src may not outlive this call)
    s->src = os_peak > 0 || os_black > 0 || os_paper > 0 ? (os_src && !strcmp(os_src, "edid") ? "edid" : "os") : "default";
    if (saved && saved->have && strcmp(saved->state, "skipped")) {   // (a skipped entry holds the OS values only)
        if (saved->black_mnits >= 0) s->black_code = clampi(gfxhost__hdr_cal_code(saved->black_mnits / 1000.0), 0, HDR_CAL_BLACK_MAX);
        if (saved->peak_nits > 0) s->peak_code = peak_code(saved->peak_nits);
        if (saved->paper_white > 0) s->paper = paper_round(saved->paper_white);
        s->src = "cal";
    }
}

int gfxhost__hdr_cal_input(GfxhostHdrCalState *s, uint32_t press, uint32_t fire) {
    if (s->screen == HDR_CAL_CLOSED) return HDR_CAL_CANCEL;
    const uint32_t UP = GFXHOST_PAD_DPAD_UP, DN = GFXHOST_PAD_DPAD_DOWN;
    // a held Up / Down speeds up: 1 step for the first 6 repeats, then 3, after 16 repeats 8
    uint32_t vd = fire & (UP | DN);
    int mul = 1;
    if (vd) {
        if ((press & vd) || vd != s->run_dir) s->run_dir = vd, s->run_n = 0;
        else s->run_n++;
        mul = s->run_n >= 16 ? 8 : s->run_n >= 6 ? 3 : 1;
    } else if (fire) s->run_dir = 0, s->run_n = 0;
    int d = (vd & UP ? mul : 0) - (vd & DN ? mul : 0);
    if (press & GFXHOST_PAD_RSHOULDER) d += HDR_CAL_COARSE;
    if (press & GFXHOST_PAD_LSHOULDER) d -= HDR_CAL_COARSE;
    if (s->screen == HDR_CAL_RANGE) {
        if (press & GFXHOST_PAD_EAST) { s->screen = HDR_CAL_PAPER; return HDR_CAL_STAY; }
        if (press & GFXHOST_PAD_SOUTH) { s->screen = HDR_CAL_CLOSED; return HDR_CAL_CANCEL; }
        if (press & GFXHOST_PAD_NORTH) { s->black_code = s->def_black_code, s->peak_code = s->def_peak_code; return HDR_CAL_STAY; }
        if (fire & GFXHOST_PAD_DPAD_LEFT) s->sel = HDR_CAL_SEL_BLACK;
        if (fire & GFXHOST_PAD_DPAD_RIGHT) s->sel = HDR_CAL_SEL_PEAK;
        if (s->sel == HDR_CAL_SEL_BLACK) s->black_code = clampi(s->black_code + d, 0, HDR_CAL_BLACK_MAX);
        else s->peak_code = clampi(s->peak_code + d * HDR_CAL_PEAK_STEP, HDR_CAL_PEAK_MIN, HDR_CAL_PEAK_MAX);
        return HDR_CAL_STAY;
    }
    if (press & GFXHOST_PAD_EAST) { s->screen = HDR_CAL_CLOSED; return HDR_CAL_SAVE; }
    if (press & GFXHOST_PAD_SOUTH) { s->screen = HDR_CAL_RANGE; return HDR_CAL_STAY; }
    if (press & GFXHOST_PAD_NORTH) { s->paper = s->def_paper; return HDR_CAL_STAY; }
    s->paper = clampi(s->paper + d * HDR_CAL_PAPER_STEP, HDR_CAL_PAPER_MIN, HDR_CAL_PAPER_MAX);
    return HDR_CAL_STAY;
}

void gfxhost__hdr_cal_result(const GfxhostHdrCalState *s, GfxhostHdrCal *out) {
    memset(out, 0, sizeof *out);
    out->have = true;
    out->peak_nits = (int32_t)lround(gfxhost__hdr_cal_nits(s->peak_code));
    out->black_mnits = (int32_t)lround(gfxhost__hdr_cal_nits(s->black_code) * 1000.0);
    out->paper_white = s->paper;
    snprintf(out->state, sizeof out->state, "calibrated");
}

int gfxhost__hdr_cal_store(const GfxhostHdrCalState *s) {
    char path[1024];
    if (!gfxhost__hdr_cal_path(gfxhost__getenv("NXGLUE_DEBUG_FACT:hdr_displays_file"), gfxhost__getenv("XDG_CONFIG_HOME"),
                               gfxhost__getenv("HOME"), gfxhost__getenv("APPDATA"), path, sizeof path))
        return -1;
    GfxhostHdrCal c;
    gfxhost__hdr_cal_result(s, &c);
    int r = gfxhost__hdr_cal_save(path, s->display, &c);
    LOG("[hdr-cal] saved [%s] peak_nits=%d black_mnits=%d paper_white=%d to %s: %s\n", s->display, (int)c.peak_nits,
        (int)c.black_mnits, (int)c.paper_white, path, r ? "FAILED" : "ok");
    return r;
}

void gfxhost__hdr_cal_text(const GfxhostHdrCalState *s, int which, char *out, int n) {
    if (which == 0) {
        double b = gfxhost__hdr_cal_nits(s->black_code);
        snprintf(out, (size_t)n, b > 0 && b < 0.01 ? "%.4f nits" : "%.2f nits", b);
    } else if (which == 1) snprintf(out, (size_t)n, "%.0f nits", gfxhost__hdr_cal_nits(s->peak_code));
    else snprintf(out, (size_t)n, "%d nits", s->paper);
}
int gfxhost__hdr_cal_frac(const GfxhostHdrCalState *s, int which) {
    if (which == 0) return s->black_code * 1000 / HDR_CAL_BLACK_MAX;
    if (which == 1) return (s->peak_code - HDR_CAL_PEAK_MIN) * 1000 / (HDR_CAL_PEAK_MAX - HDR_CAL_PEAK_MIN);
    return (s->paper - HDR_CAL_PAPER_MIN) * 1000 / (HDR_CAL_PAPER_MAX - HDR_CAL_PAPER_MIN);
}

void gfxhost__hdr_cal_cards(int win_w, int win_h, HdrCalRect out[2]) {
    int cw = win_w, ch = win_h;
    if (cw * 9 > ch * 16) cw = ch * 16 / 9;   // (the 16:9 content, centred: wide windows keep the cards apart, not at the edges)
    int ox = (win_w - cw) / 2;
    double area = 0.08 * (double)win_w * (double)win_h;
    int w = (int)lround(sqrt(area * 4.0 / 3.0)), h = (int)lround(sqrt(area * 3.0 / 4.0));
    if (w > cw * 2 / 5) w = cw * 2 / 5, h = w * 3 / 4;   // (a tall window: the cards stay side by side)
    int y = win_h * 2 / 5 - h / 2;
    if (y < win_h / 8) y = win_h / 8;
    for (int i = 0; i < 2; i++) out[i] = (HdrCalRect){ox + cw * (1 + 2 * i) / 4 - w / 2, y, w, h};
}

void gfxhost__hdr_cal_pattern(const GfxhostHdrCalState *s, GfxhostHdrCalPattern *out) {
    memset(out, 0, sizeof *out);
    out->screen = s->screen;
    out->card[0] = 0.0f, out->logo[0] = (float)s->black_code / 1023.0f;
    out->card[1] = (float)s->peak_code / 1023.0f, out->logo[1] = (float)(s->peak_code - HDR_CAL_LOGO_CODES) / 1023.0f;
    out->black_nits = (float)gfxhost__hdr_cal_nits(s->black_code), out->peak_nits = (float)gfxhost__hdr_cal_nits(s->peak_code);
    out->paper_nits = (float)s->paper;
}

// ---- shared state (cold: the menu thread writes, the present path reads when the generation moves)
_Atomic int gfxhost__hdr_out_kind;
static pthread_mutex_t cal_mu = PTHREAD_MUTEX_INITIALIZER;
static GfxhostHdrNow now_v;
static GfxhostHdrCalPattern pat_v;
static _Atomic uint32_t pat_gen;
void gfxhost__hdr_now_set(const GfxhostHdrNow *n) {
    pthread_mutex_lock(&cal_mu);
    now_v = *n;
    pthread_mutex_unlock(&cal_mu);
    atomic_store_explicit(&gfxhost__hdr_out_kind, n->kind, memory_order_relaxed);
}
void gfxhost__hdr_now_get(GfxhostHdrNow *out) {
    pthread_mutex_lock(&cal_mu);
    *out = now_v;
    pthread_mutex_unlock(&cal_mu);
}
void gfxhost__hdr_cal_publish(const GfxhostHdrCalPattern *p) {
    pthread_mutex_lock(&cal_mu);
    pat_v = *p;
    pthread_mutex_unlock(&cal_mu);
    atomic_fetch_add_explicit(&pat_gen, 1, memory_order_release);
}
uint32_t gfxhost__hdr_cal_gen(void) { return atomic_load_explicit(&pat_gen, memory_order_acquire); }
void gfxhost__hdr_cal_get(GfxhostHdrCalPattern *out) {
    pthread_mutex_lock(&cal_mu);
    *out = pat_v;
    pthread_mutex_unlock(&cal_mu);
}
void gfxhost__hdr_cal_test_reset(void) {
    pthread_mutex_lock(&cal_mu);
    memset(&now_v, 0, sizeof now_v), memset(&pat_v, 0, sizeof pat_v);
    pthread_mutex_unlock(&cal_mu);
    gfxhost__hdr_out_kind = 0, pat_gen = 0;
}
