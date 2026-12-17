// gfx-host: 3D display output, the packing math (stereo_pack.h; VR V1 step S1). Pure: no Vulkan, no settings.
// SPDX-License-Identifier: MIT
#include "stereo_pack.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

void stereo_half(int mode, int W, int H, int slot, int *x, int *y, int *w, int *h) {
    int hx = 0, hy = 0, hw = W, hh = H;
    if (mode == STEREO_SBS) hw = slot ? W - W / 2 : W / 2, hx = slot ? W / 2 : 0;
    else if (mode == STEREO_TB) hh = slot ? H - H / 2 : H / 2, hy = slot ? H / 2 : 0;
    if (x) *x = hx;
    if (y) *y = hy;
    if (w) *w = hw;
    if (h) *h = hh;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

float stereo_parallax(const StereoCfg *c, float inv_z) {
    if (!c) return 0;
    float s = (float)clampi(c->sep, 0, STEREO_SEP_MAX) * STEREO_SEP_UNIT;
    float conv = (float)clampi(c->conv, 0, STEREO_CONV_MAX) / (float)STEREO_CONV_MAX;
    return s * (inv_z - conv);
}

int stereo_seq_eye(const StereoCfg *c, uint64_t n) { return (int)(n & 1u) ^ (c && c->swap ? 1 : 0); }

StereoRect stereo_to_half(int mode, int W, int H, int slot, StereoRect r) {
    if ((mode != STEREO_SBS && mode != STEREO_TB) || W <= 0 || H <= 0) return r;
    int hx, hy, hw, hh;
    stereo_half(mode, W, H, slot, &hx, &hy, &hw, &hh);
    float fx = (float)hw / (float)W, fy = (float)hh / (float)H;
    return (StereoRect){(float)hx + r.x * fx, (float)hy + r.y * fy, r.w * fx, r.h * fy};
}

int stereo_plan(const StereoCfg *c, int W, int H, float vx, float vy, float vw, float vh, uint64_t n_seq, StereoPlan *out) {
    memset(out, 0, sizeof *out);
    StereoRect r = {vx, vy, vw, vh};
    if (!stereo_on(c) || W <= 0 || H <= 0) {
        out->n = 1, out->vp[0] = r;
        return 1;
    }
    float p = stereo_parallax(c, STEREO_TEST_INV_Z);
    if (c->mode == STEREO_SEQ) {
        int e = stereo_seq_eye(c, n_seq);
        out->n = 1, out->vp[0] = r, out->eye[0] = e, out->du[0] = e ? p * 0.5f : -p * 0.5f;
        return 1;
    }
    for (int slot = 0; slot < 2; slot++) {
        int e = slot ^ (c->swap ? 1 : 0);
        out->vp[slot] = stereo_to_half(c->mode, W, H, slot, r);
        out->eye[slot] = e;
        out->du[slot] = e ? p * 0.5f : -p * 0.5f;   // (left eye's image right by p/2: it samples p/2 to the left)
    }
    out->n = 2;
    return 2;
}

float stereo_expected_shift(const StereoCfg *c, int half_w, float inv_z) {
    float s = stereo_parallax(c, inv_z) * (float)half_w;
    return c && c->swap ? -s : s;
}

void stereo_pack_cpu(const StereoCfg *c, const uint8_t *src, int sw, int sh, uint8_t *dst, int W, int H, uint64_t n_seq) {
    StereoPlan pl;
    stereo_plan(c, W, H, 0, 0, (float)W, (float)H, n_seq, &pl);
    for (int Y = 0; Y < H; Y++)
        for (int X = 0; X < W; X++) {
            uint8_t *o = dst + ((size_t)Y * W + X) * 4;
            o[0] = o[1] = o[2] = 0, o[3] = 255;
            float px = (float)X + 0.5f, py = (float)Y + 0.5f;
            for (int i = 0; i < pl.n; i++) {
                const StereoRect *v = &pl.vp[i];
                if (px < v->x || px >= v->x + v->w || py < v->y || py >= v->y + v->h) continue;
                float u = (px - v->x) / v->w + pl.du[i], t = (py - v->y) / v->h;
                int sx = clampi((int)floorf(u * (float)sw), 0, sw - 1), sy = clampi((int)floorf(t * (float)sh), 0, sh - 1);
                memcpy(o, src + ((size_t)sy * sw + sx) * 4, 4);
                break;
            }
        }
}

bool stereo_measure(const uint8_t *rgba, int W, int H, int mode, int max_shift, int step, StereoMeasure *m) {
    memset(m, 0, sizeof *m);
    if (!rgba || W < 4 || H < 4 || (mode != STEREO_SBS && mode != STEREO_TB) || max_shift < 0) return false;
    if (step < 1) step = 1;
    int ax, ay, aw, ah, bx, by, bw, bh;
    stereo_half(mode, W, H, 0, &ax, &ay, &aw, &ah);
    stereo_half(mode, W, H, 1, &bx, &by, &bw, &bh);
    int hw = aw < bw ? aw : bw, hh = ah < bh ? ah : bh;
    m->size_w = W, m->size_h = H, m->half_w = hw, m->half_h = hh;
    if (hw <= 2 * max_shift + 1) return false;
    for (int y = 0; y < hh && !m->differ; y++)
        m->differ = memcmp(rgba + ((size_t)(ay + y) * W + ax) * 4, rgba + ((size_t)(by + y) * W + bx) * 4, (size_t)hw * 4) != 0;
    double best = -1;
    for (int s = -max_shift; s <= max_shift; s++) {
        uint64_t sum = 0, n = 0;
        for (int y = 0; y < hh; y += step) {
            const uint8_t *a = rgba + ((size_t)(ay + y) * W + ax) * 4, *b = rgba + ((size_t)(by + y) * W + bx) * 4;
            for (int x = max_shift; x < hw - max_shift; x++) {   // (right x = left x - s)
                const uint8_t *pa = a + (size_t)x * 4, *pb = b + (size_t)(x - s) * 4;
                sum += (uint64_t)abs(pa[0] - pb[0]) + (uint64_t)abs(pa[1] - pb[1]) + (uint64_t)abs(pa[2] - pb[2]);
                n += 3;
            }
        }
        double e = n ? (double)sum / (double)n : 0;
        if (s == 0) m->err0 = e;
        if (best < 0 || e < best) best = e, m->shift = s;
    }
    m->err = best;
    return true;
}

bool stereo_format_size(int format, int *w, int *h, int *hz) {
    static const int t[][3] = {{0, 0, 0}, {1920, 1080, 60}, {1280, 720, 60}, {1280, 720, 120}, {1280, 800, 120}};
    if (format <= STEREO_FMT_AUTO || format > STEREO_FMT_800P120) return false;
    if (w) *w = t[format][0];
    if (h) *h = t[format][1];
    if (hz) *hz = t[format][2];
    return true;
}

int stereo_pick_mode(const StereoMode *m, int n, int w, int h, int hz) {
    int best = -1;
    float bd = 0;
    for (int i = 0; m && i < n; i++) {
        if (m[i].w != w || m[i].h != h || fabsf(m[i].density - 1.0f) > 1e-3f) continue;
        float d = fabsf(m[i].hz - (float)hz);
        if (d > STEREO_HZ_TOL) continue;
        if (best < 0 || d < bd) best = i, bd = d;
    }
    return best;
}

void stereo_logical_size(int w, int h, float d, int *lw, int *lh) {
    if (!(d > 0.0f)) d = 1.0f;
    *lw = (int)lroundf((float)w / d), *lh = (int)lroundf((float)h / d);
}

int stereo_output_format(StereoOutput o) {
    for (int f = STEREO_FMT_1080P60; f <= STEREO_FMT_800P120; f++) {
        int w, h, hz;
        stereo_format_size(f, &w, &h, &hz);
        if (o.w == w && o.h == h && fabsf(o.hz - (float)hz) <= STEREO_HZ_TOL) return f;
    }
    return STEREO_FMT_AUTO;
}
int stereo_output_mode(StereoOutput o) {
    switch (stereo_output_format(o)) {
    case STEREO_FMT_1080P60: return STEREO_SBS;
    case STEREO_FMT_720P60: return STEREO_TB;
    case STEREO_FMT_720P120: case STEREO_FMT_800P120: return STEREO_SEQ;
    default: return STEREO_OFF;
    }
}
bool stereo_offers_mode(StereoOutput o, int mode) {
    if (mode == STEREO_OFF || mode == stereo_output_mode(o)) return true;
    return mode == STEREO_TB && stereo_output_format(o) == STEREO_FMT_1080P60;   // (owner 12-03 vr-s3-wayland-720-fu1)
}
bool stereo_offers_format(StereoOutput o, int format) {
    return format == STEREO_FMT_AUTO || (format == stereo_output_format(o) && format != STEREO_FMT_AUTO);
}
bool stereo_output_fallback(StereoOutput o, int *mode, int *format) {
    bool ch = false;
    if (mode && !stereo_offers_mode(o, *mode)) *mode = stereo_output_mode(o), ch = true;
    if (format && !stereo_offers_format(o, *format)) *format = stereo_output_format(o), ch = true;
    return ch;
}

static float lit_share(const uint8_t *p, int W, int x0, int y0, int x1, int y1) {
    long n = 0, lit = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++, n++) {
            const uint8_t *q = p + ((size_t)y * (size_t)W + (size_t)x) * 4;
            lit += q[0] > 8 || q[1] > 8 || q[2] > 8;
        }
    return n ? (float)lit / (float)n : 0.0f;
}
bool stereo_fill(const uint8_t *rgba, int W, int H, int mode, float *min_share) {
    if (!rgba || (mode != STEREO_SBS && mode != STEREO_TB) || W < 6 || H < 6) return false;
    float mn = 1.0f;
    for (int s = 0; s < 2; s++) {
        int x, y, w, h;
        stereo_half(mode, W, H, s, &x, &y, &w, &h);
        if (w < 3 || h < 3) return false;
        float r = lit_share(rgba, W, x + w - w / 3, y, x + w, y + h);   // (the right third)
        float b = lit_share(rgba, W, x, y + h - h / 3, x + w, y + h);   // (the bottom third)
        mn = fminf(mn, fminf(r, b));
    }
    if (min_share) *min_share = mn;
    return true;
}

// ---- EDID 3D hints (stereo_pack.h): CTA-861 data block collection -> video data block VICs + the HDMI VSDB 3D fields
static void edid_cta(const uint8_t *x, StereoEdid *e) {
    const int dtd = x[2];   // (data blocks from byte 4 up to the first detailed timing at byte d; 0 / < 4: none)
    if (dtd < 5 || dtd > 127) return;
    // the video data blocks first (the 3D entries index their VICs)
    for (int i = 4; i < dtd;) {
        const int tag = x[i] >> 5, len = x[i] & 31;
        if (i + 1 + len > dtd) break;
        if (tag == 2)
            for (int k = 0; k < len && e->nsvd < STEREO_EDID_MAX_SVD; k++) {
                const uint8_t b = x[i + 1 + k];
                e->vic[e->nsvd++] = (b >= 129 && b <= 192) ? (uint8_t)(b & 0x7F) : b;   // (bit 7 = native for VICs 1..64)
            }
        i += 1 + len;
    }
    for (int i = 4; i < dtd;) {
        const int tag = x[i] >> 5, len = x[i] & 31;
        if (i + 1 + len > dtd) break;
        const uint8_t *p = x + i;   // p[0] header, p[1..3] OUI little-endian
        if (tag == 3 && len >= 5 && p[1] == 0x03 && p[2] == 0x0C && p[3] == 0x00) {
            e->hdmi = true;
            int j = 8;   // (p[4..5] physical address, p[6] flags, p[7] max TMDS clock, p[8] latency / video flags)
            if (len < j) break;
            const uint8_t f = p[8];
            j = 9;
            if (f & 0x80) j += 2;   // (video + audio latency)
            if (f & 0x40) j += 2;   // (interlaced latencies)
            if (!(f & 0x20) || j > len) break;   // (no HDMI_Video_present: no 3D fields)
            e->present3d = (p[j] & 0x80) != 0;
            e->multi = (p[j] >> 5) & 3;
            if (j + 1 > len) break;
            const int vic_len = p[j + 1] >> 5, d3_len = p[j + 1] & 31;
            int k = j + 2 + vic_len;   // (HDMI VICs: 4K 2D timings, no 3D here)
            const int end = j + 2 + vic_len + d3_len;
            if (end - 1 > len) break;
            if ((e->multi == 1 || e->multi == 2) && k + 1 < end) e->all = (uint16_t)(p[k] << 8 | p[k + 1]), k += 2;
            if (e->multi == 2 && k + 1 < end) e->mask = (uint16_t)(p[k] << 8 | p[k + 1]), k += 2;
            for (int s = 0; s < e->nsvd && s < 16; s++)
                if (e->multi == 1 || (e->multi == 2 && (e->mask >> s & 1))) e->st[s] |= e->all;
            while (k < end) {   // 2D_VIC_order_X (4 bits) | 3D_Structure_X (4 bits) [+ 3D_Detail_X byte for structures >= 8]
                const int ord = p[k] >> 4, s3 = p[k] & 15;
                if (ord < e->nsvd) e->st[ord] |= (uint16_t)(1u << s3);
                k += s3 >= 8 ? 2 : 1;
            }
            if (e->present3d)   // (the mandatory set, for the listed timings: 720p50/60 and 1080p24 FP + TB, 1080i SBS)
                for (int s = 0; s < e->nsvd; s++) {
                    const int v = e->vic[s];
                    if (v == 4 || v == 19 || v == 32) e->st[s] |= STEREO_EDID_FP | STEREO_EDID_TB;
                    if (v == 5 || v == 20) e->st[s] |= STEREO_EDID_SBS;
                }
            break;
        }
        i += 1 + len;
    }
}
bool stereo_edid_parse(const uint8_t *edid, size_t n, StereoEdid *e) {
    static const uint8_t hdr[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    memset(e, 0, sizeof *e);
    if (!edid || n < 128 || memcmp(edid, hdr, 8)) return false;
    const size_t next = edid[126];
    for (size_t b = 1; b <= next && (b + 1) * 128 <= n; b++) {
        const uint8_t *x = edid + b * 128;
        if (x[0] != 0x02) continue;   // (CTA-861 extension tag)
        e->cta = true;
        edid_cta(x, e);
        break;
    }
    return e->cta;
}
unsigned stereo_edid_vic_3d(const StereoEdid *e, int vic) {
    unsigned s = 0;
    for (int i = 0; e && i < e->nsvd; i++)
        if (e->vic[i] == vic) s |= e->st[i];
    return s;
}
bool stereo_edid_lists(const StereoEdid *e, int mode, int format) {
    if (format == STEREO_FMT_1080P60) return stereo_edid_vic_3d(e, 16) & (mode == STEREO_SBS ? STEREO_EDID_SBS : mode == STEREO_TB ? STEREO_EDID_TB : 0);
    if (format == STEREO_FMT_720P60) return stereo_edid_vic_3d(e, 4) & (mode == STEREO_SBS ? STEREO_EDID_SBS : mode == STEREO_TB ? STEREO_EDID_TB : 0);
    return false;
}
