// HDR output, stage 1: the swapchain pick, the encode maths, the values in effect, the metadata (hdr_out.h).
// SPDX-License-Identifier: MIT
#include <math.h>
#include <string.h>
#include "hdr_out.h"

const char *gfxhost__hdr_kind_name(int kind) {
    return kind == GFXHOST_HDR_OUT_HDR10 ? "hdr10" : kind == GFXHOST_HDR_OUT_SCRGB ? "scrgb" : "sdr";
}

// ---- ST 2084 / BT.2100 PQ
#define PQ_M1 (2610.0 / 16384.0)
#define PQ_M2 (2523.0 / 4096.0 * 128.0)
#define PQ_C1 (3424.0 / 4096.0)
#define PQ_C2 (2413.0 / 4096.0 * 32.0)
#define PQ_C3 (2392.0 / 4096.0 * 32.0)
double gfxhost__pq_encode(double nits) {
    double y = nits / 10000.0;
    if (y < 0) y = 0;
    if (y > 1) y = 1;
    double p = pow(y, PQ_M1);
    return pow((PQ_C1 + PQ_C2 * p) / (1.0 + PQ_C3 * p), PQ_M2);
}
double gfxhost__pq_decode(double e) {
    if (e < 0) e = 0;
    if (e > 1) e = 1;
    double p = pow(e, 1.0 / PQ_M2), num = p - PQ_C1;
    if (num < 0) num = 0;
    return 10000.0 * pow(num / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1);
}

double gfxhost__sdr_decode(double v, int eotf) {
    if (v <= 0) return 0;
    if (eotf == GFXHOST_HDR_EOTF_SRGB) return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    return pow(v, 2.2);
}

// BT.2087 (linear BT.709 RGB to linear BT.2020 RGB, both D65)
static const double M709_2020[3][3] = {{0.627404, 0.329283, 0.043313}, {0.069097, 0.919540, 0.011362}, {0.016391, 0.088013, 0.895595}};
void gfxhost__bt709_to_bt2020(const double in[3], double out[3]) {
    for (int r = 0; r < 3; r++) out[r] = M709_2020[r][0] * in[0] + M709_2020[r][1] * in[1] + M709_2020[r][2] * in[2];
}

double gfxhost__hdr_eetf(double nits, double black, double peak, double src_max) {
    if (src_max <= 0) return 0;
    double s = gfxhost__pq_encode(src_max);
    double e1 = gfxhost__pq_encode(nits) / s;
    if (e1 > 1) e1 = 1;
    // (black 0: no lift at all; PQ(0) is c1^m2, about 7e-7, not 0)
    double minl = black > 0 ? gfxhost__pq_encode(black) / s : 0, maxl = gfxhost__pq_encode(peak) / s, e2 = e1;
    if (maxl < 1.0) {   // (peak below the source's top: BT.2390's knee and Hermite spline)
        double ks = 1.5 * maxl - 0.5;
        if (ks < 0) ks = 0;
        if (e1 > ks) {
            double t = (e1 - ks) / (1.0 - ks), t2 = t * t, t3 = t2 * t;
            e2 = (2 * t3 - 3 * t2 + 1) * ks + (t3 - 2 * t2 + t) * (1 - ks) + (-2 * t3 + 3 * t2) * maxl;
        }
    }
    double om = 1.0 - e2;
    if (om < 0) om = 0;
    double e3 = e2 + minl * om * om * om * om;
    return gfxhost__pq_decode(e3 * s);
}

void gfxhost__hdr_encode_px(const GfxhostHdrEncode *p, const double in[3], double out[3]) {
    double l[3];
    for (int c = 0; c < 3; c++) l[c] = gfxhost__sdr_decode(in[c], p->eotf) * p->paper_nits;
    double src = p->src_nits > 0 ? p->src_nits : p->paper_nits;
    if (p->kind == GFXHOST_HDR_OUT_HDR10) {
        double r[3];
        gfxhost__bt709_to_bt2020(l, r);
        for (int c = 0; c < 3; c++)
            out[c] = gfxhost__pq_encode(gfxhost__hdr_eetf(r[c] > 0 ? r[c] : 0, p->black_nits, p->peak_nits, src));
    } else {
        for (int c = 0; c < 3; c++) out[c] = gfxhost__hdr_eetf(l[c], p->black_nits, p->peak_nits, src) / 80.0;
    }
}

double gfxhost__sdr_encode(double l, int eotf) {
    if (l <= 0) return 0;
    if (eotf == GFXHOST_HDR_EOTF_SRGB) return l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055;
    return pow(l, 1.0 / 2.2);
}

// the inverse of BT.2087's matrix (linear BT.2020 RGB to linear BT.709 RGB, both D65)
static const double M2020_709[3][3] = {{1.660491, -0.587641, -0.072850}, {-0.124550, 1.132900, -0.008349}, {-0.018151, -0.100579, 1.118730}};
void gfxhost__bt2020_to_bt709(const double in[3], double out[3]) {
    for (int r = 0; r < 3; r++) out[r] = M2020_709[r][0] * in[0] + M2020_709[r][1] * in[1] + M2020_709[r][2] * in[2];
}

void gfxhost__hdr_ext_px(int cs, const double in[3], double paper_nits, int eotf, bool wide, double out[3]) {
    double n[3];
    if (cs == 2) {
        double e[3] = {gfxhost__pq_decode(in[0]), gfxhost__pq_decode(in[1]), gfxhost__pq_decode(in[2])};
        gfxhost__bt2020_to_bt709(e, n);
    } else {
        for (int c = 0; c < 3; c++) n[c] = in[c] * 80.0;
    }
    for (int c = 0; c < 3; c++) {
        double v = n[c] > 0 ? n[c] : 0;
        if (!wide) v = gfxhost__hdr_eetf(v, 0, paper_nits, GFXHOST_HDR_EXT_SDR_SRC);
        v /= paper_nits;
        if (!wide && v > 1) v = 1;
        out[c] = gfxhost__sdr_encode(v, eotf);
    }
}

void gfxhost__hdr_resolve(int32_t row_peak, int32_t row_black, int32_t row_paper, const GfxhostHdrCal *cal,
                          float os_peak, float os_paper, GfxhostHdrValues *out) {
    gfxhost__hdr_resolve_os(row_peak, row_black, row_paper, cal, os_peak, os_paper, NULL, out);
}
void gfxhost__hdr_resolve_os(int32_t row_peak, int32_t row_black, int32_t row_paper, const GfxhostHdrCal *cal,
                             float os_peak, float os_paper, const char *os_src, GfxhostHdrValues *out) {
    bool c = cal && cal->have;
    const char *os = os_src && *os_src ? os_src : "os";
    const char *src = "set";
    // peak
    if (row_peak > 0) out->peak = (float)row_peak;
    else if (c && cal->peak_nits > 0) out->peak = (float)cal->peak_nits, src = "cal";
    else if (os_peak > 0) out->peak = os_peak, src = os;
    else out->peak = GFXHOST_HDR_PEAK_DEFAULT, src = "default";
    // black (no OS source)
    const char *sb = "set";
    if (row_black >= 0) out->black = (float)row_black / 1000.0f;
    else if (c && cal->black_mnits >= 0) out->black = (float)cal->black_mnits / 1000.0f, sb = "cal";
    else out->black = 0, sb = "default";
    // paper white
    const char *sp = "set";
    if (row_paper > 0) out->paper = (float)row_paper;
    else if (c && cal->paper_white > 0) out->paper = (float)cal->paper_white, sp = "cal";
    else if (os_paper > 0) out->paper = os_paper, sp = os;
    else out->paper = GFXHOST_HDR_PAPER_DEFAULT, sp = "default";
    out->src_peak = src, out->src_black = sb, out->src_paper = sp;
    // the line names the lowest source in use: default < os < cal < set
    const char *rank[] = {"default", os, "cal", "set"};
    int lo = 3;
    for (int k = 0; k < 4; k++) if (!strcmp(src, rank[k]) || !strcmp(sb, rank[k]) || !strcmp(sp, rank[k])) { lo = k; break; }
    out->src = rank[lo];
    if (out->black > out->peak) out->black = 0;   // (a nonsense pair: no lift)
}

