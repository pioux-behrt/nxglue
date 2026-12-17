// gfx-host frame captures: the image digest (capfmt.h). An exact hash for the same device and build, and two coarse
// measures for real GPUs, whose rounding differs from lavapipe's: a 16 x 16 grid of block means and a 64-bit
// difference hash of the luma. Plain C on an RGBA8 image.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "capfmt.h"

void gfxhost__cap_digest(const uint8_t *rgba, uint32_t w, uint32_t h, CapDigest *out) {
    memset(out, 0, sizeof *out);
    out->w = w, out->h = h;
    size_t n = (size_t)w * h * 4;
    uint8_t *buf = malloc(n + 8);
    uint32_t wh[2] = {w, h};
    memcpy(buf, wh, 8);
    memcpy(buf + 8, rgba, n);
    out->exact = gfxhost__cap_hash128(buf, n + 8);
    free(buf);
    if (!w || !h) return;
    // block means: block (bx, by) covers columns [bx*w/16, (bx+1)*w/16), at least one pixel
    for (int by = 0; by < CAP_THUMB; by++)
        for (int bx = 0; bx < CAP_THUMB; bx++) {
            uint32_t x0 = bx * w / CAP_THUMB, x1 = (bx + 1) * w / CAP_THUMB;
            uint32_t y0 = by * h / CAP_THUMB, y1 = (by + 1) * h / CAP_THUMB;
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            if (x1 > w) x0 = w - 1, x1 = w;
            if (y1 > h) y0 = h - 1, y1 = h;
            uint64_t s[4] = {0}, cnt = (uint64_t)(x1 - x0) * (y1 - y0);
            for (uint32_t y = y0; y < y1; y++)
                for (uint32_t x = x0; x < x1; x++)
                    for (int k = 0; k < 4; k++) s[k] += rgba[((size_t)y * w + x) * 4 + k];
            for (int k = 0; k < 4; k++) out->thumb[by][bx][k] = (uint8_t)((s[k] + cnt / 2) / cnt);
        }
    // dHash: luma on a 9 x 8 grid (nearest sample of the block means' grid is too coarse at 16: sample the image)
    double lum[8][9];
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 9; x++) {
            uint32_t x0 = x * w / 9, x1 = (x + 1) * w / 9, y0 = y * h / 8, y1 = (y + 1) * h / 8;
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            if (x1 > w) x0 = w - 1, x1 = w;
            if (y1 > h) y0 = h - 1, y1 = h;
            double s = 0;
            for (uint32_t yy = y0; yy < y1; yy++)
                for (uint32_t xx = x0; xx < x1; xx++) {
                    const uint8_t *p = rgba + ((size_t)yy * w + xx) * 4;
                    s += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
                }
            lum[y][x] = s / ((double)(x1 - x0) * (y1 - y0));
        }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            if (lum[y][x + 1] > lum[y][x] + 0.5) out->dhash |= 1ull << (y * 8 + x);
}

CapCompare gfxhost__cap_digest_compare(const CapDigest *a, const CapDigest *b) {
    CapCompare c = {0};
    c.size_ok = a->w == b->w && a->h == b->h;
    c.exact = c.size_ok && !memcmp(a->exact.b, b->exact.b, 16);
    long sum = 0;
    for (int y = 0; y < CAP_THUMB; y++)
        for (int x = 0; x < CAP_THUMB; x++)
            for (int k = 0; k < 4; k++) {
                int d = abs((int)a->thumb[y][x][k] - (int)b->thumb[y][x][k]);
                sum += d;
                if (d > c.max_block) c.max_block = d;
            }
    c.mean = (double)sum / (CAP_THUMB * CAP_THUMB * 4);
    c.hamming = __builtin_popcountll(a->dhash ^ b->dhash);
    return c;
}
bool gfxhost__cap_digest_within(const CapCompare *c, const CapTolerance *t) {
    if (!c->size_ok) return false;
    if (!t) return c->exact;
    return c->exact || (c->max_block <= t->max_block && c->mean <= t->max_mean && c->hamming <= t->max_hamming);
}

void gfxhost__cap_digest_line(FILE *f, uint64_t frame, const CapDigest *d) {
    char ex[33];
    gfxhost__cap_hash_hex(&d->exact, ex);
    fprintf(f, "frame %llu w=%u h=%u exact=%s dhash=%016llx thumb=", (unsigned long long)frame, d->w, d->h, ex,
            (unsigned long long)d->dhash);
    const uint8_t *t = &d->thumb[0][0][0];
    for (size_t i = 0; i < sizeof d->thumb; i++) fprintf(f, "%02x", t[i]);
    fputc('\n', f);
}
static bool hexbytes(const char *s, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}
bool gfxhost__cap_digest_parse(const char *line, uint64_t *frame, CapDigest *d) {
    memset(d, 0, sizeof *d);
    unsigned long long fr, dh;
    char ex[33];
    if (sscanf(line, "frame %llu w=%u h=%u exact=%32s dhash=%llx", &fr, &d->w, &d->h, ex, &dh) != 5) return false;
    const char *th = strstr(line, "thumb=");
    if (!th || strlen(th + 6) < 2 * sizeof d->thumb) return false;
    if (!hexbytes(ex, d->exact.b, 16) || !hexbytes(th + 6, &d->thumb[0][0][0], sizeof d->thumb)) return false;
    *frame = fr;
    d->dhash = dh;
    return true;
}
