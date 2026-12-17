// tools/sdkbind/sb_jpegw.h: a small baseline JPEG writer of our own, for synthetic inputs of the image.jpegdec row
// (the mode-F harness sdkdiff_rt.c, which sdkbind embeds with this file in front of it, and the fndiff spec
// generator in tools/guest-lifter/tests/fndiff/fndiff.h). No pixels and no DCT: it writes random quantized
// coefficients (decaying with frequency, sometimes far out of range) under random quantization tables and random
// but valid Huffman tables, so every stream it makes is a legal JPEG whose decode exercises the decoder's whole
// sequential path: grayscale or three components (JFIF YCbCr or Adobe RGB / YCbCr), sampling factors 1-2, SOF0 or
// SOF1 (8- or 16-bit tables), interleaved or one scan per component (the buffered-image path), restart intervals,
// COM / APPn noise. Not produced: progressive, arithmetic coding, 12-bit samples (real streams cover the first; a
// decoder built without the others answers both sides the same way). Deterministic and integer-only (x86 and
// aarch64 builds agree). SPDX-License-Identifier: MIT
#ifndef SB_JPEGW_H
#define SB_JPEGW_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#define SBJ_FN static __attribute__((unused))   /* (a user may need only some of these) */

typedef struct { uint64_t s; } SbjRng;
SBJ_FN uint64_t sbj_rnd(SbjRng *r) {   // xorshift64* (the seed must not be 0: sbj_write fixes it)
    r->s ^= r->s >> 12, r->s ^= r->s << 25, r->s ^= r->s >> 27;
    return r->s * 0x2545F4914F6CDD1Dull;
}
SBJ_FN uint32_t sbj_below(SbjRng *r, uint32_t n) { return n ? (uint32_t)(sbj_rnd(r) >> 33) % n : 0; }

typedef struct { uint8_t *p; size_t n, cap; uint32_t acc; int nb; } SbjOut;
SBJ_FN void sbj_b(SbjOut *o, uint8_t v) { if (o->n < o->cap) o->p[o->n] = v; o->n++; }
SBJ_FN void sbj_w16(SbjOut *o, uint32_t v) { sbj_b(o, (uint8_t)(v >> 8)), sbj_b(o, (uint8_t)v); }
SBJ_FN void sbj_bits(SbjOut *o, uint32_t v, int n) {   // entropy-coded bits, most significant first, FF stuffed
    for (int i = n - 1; i >= 0; i--) {
        o->acc = o->acc << 1 | ((v >> i) & 1u);
        if (++o->nb == 8) {
            sbj_b(o, (uint8_t)o->acc);
            if ((uint8_t)o->acc == 0xFF) sbj_b(o, 0);
            o->acc = 0, o->nb = 0;
        }
    }
}
SBJ_FN void sbj_pad(SbjOut *o) { while (o->nb) sbj_bits(o, 1, 1); }

// A Huffman table over nsym symbols: random code lengths with Kraft sum < 1, canonical codes (JPEG annex C).
typedef struct { uint8_t bits[17], val[256]; int nval; uint16_t code[256]; uint8_t len[256]; } SbjHuff;
SBJ_FN void sbj_huff(SbjHuff *t, const uint8_t *sym, int nsym, int base, SbjRng *r) {
    int L[256];
    uint32_t kraft = 0;   // (units of 2^-16)
    for (int i = 0; i < nsym; i++) {
        L[i] = base + (int)sbj_below(r, 5);
        if (L[i] > 16) L[i] = 16;
        kraft += 1u << (16 - L[i]);
    }
    for (int k = 0, tries = (int)sbj_below(r, 4 * (uint32_t)nsym + 1); k < tries; k++) {   // shorten some codes
        int i = (int)sbj_below(r, (uint32_t)nsym);
        if (L[i] > 1 && kraft + (1u << (16 - L[i])) < 65536u) kraft += 1u << (16 - L[i]), L[i]--;
    }
    int ord[256];   // HUFFVAL order: by length, a random order within one length
    for (int i = 0; i < nsym; i++) ord[i] = i;
    for (int i = nsym - 1; i > 0; i--) { int j = (int)sbj_below(r, (uint32_t)i + 1), x = ord[i]; ord[i] = ord[j], ord[j] = x; }
    memset(t->bits, 0, sizeof t->bits);
    t->nval = 0;
    uint32_t code = 0;
    for (int l = 1; l <= 16; l++) {
        for (int k = 0; k < nsym; k++) {
            int i = ord[k];
            if (L[i] != l) continue;
            t->bits[l]++, t->val[t->nval++] = sym[i];
            t->code[sym[i]] = (uint16_t)code++, t->len[sym[i]] = (uint8_t)l;
        }
        code <<= 1;
    }
}
SBJ_FN void sbj_put_huff(SbjOut *o, const SbjHuff *t, int cls, int id) {
    sbj_w16(o, 0xFFC4), sbj_w16(o, (uint32_t)(2 + 1 + 16 + t->nval)), sbj_b(o, (uint8_t)(cls << 4 | id));
    for (int l = 1; l <= 16; l++) sbj_b(o, t->bits[l]);
    for (int i = 0; i < t->nval; i++) sbj_b(o, t->val[i]);
}
SBJ_FN int sbj_cat(int v) { int a = v < 0 ? -v : v, s = 0; while (a) s++, a >>= 1; return s; }
SBJ_FN void sbj_val(SbjOut *o, int v, int s) { if (s) sbj_bits(o, (uint32_t)(v < 0 ? v - 1 : v) & ((1u << s) - 1u), s); }


typedef struct { int dens, wild; } SbjStyle;
// One block: a DC difference and the AC coefficients in zigzag order, through tables dc / ac.
SBJ_FN void sbj_block(SbjOut *o, int *pred, const SbjHuff *dc, const SbjHuff *ac, const SbjStyle *st, SbjRng *r) {
    int dcv = *pred + (int)sbj_below(r, 81) - 40;
    if (st->wild && !sbj_below(r, 8)) dcv = (int)sbj_below(r, 4095) - 2047;
    if (dcv > 2047) dcv = 2047;
    if (dcv < -2047) dcv = -2047;
    int diff = dcv - *pred;
    if (diff > 2047 || diff < -2047) diff = diff > 0 ? 2047 : -2047, dcv = *pred + diff;
    *pred = dcv;
    int s = sbj_cat(diff);
    sbj_bits(o, dc->code[s], dc->len[s]), sbj_val(o, diff, s);
    int coef[64] = {0};
    int nnz = (int)sbj_below(r, (uint32_t)st->dens + 1);
    for (int k = 0; k < nnz; k++) {
        int z = 1 + (int)(sbj_below(r, 63) * sbj_below(r, 64) / 63);   // (low frequencies more often)
        int mag = 1 + (int)sbj_below(r, (uint32_t)(z < 8 ? 60 : z < 24 ? 12 : 3));
        if (st->wild && !sbj_below(r, 6)) mag = 1 + (int)sbj_below(r, 1023);
        coef[z] = sbj_below(r, 2) ? mag : -mag;
    }
    int run = 0;
    for (int z = 1; z < 64; z++) {
        if (!coef[z]) { run++; continue; }
        while (run > 15) sbj_bits(o, ac->code[0xF0], ac->len[0xF0]), run -= 16;
        int c = sbj_cat(coef[z]), sym = run << 4 | c;
        sbj_bits(o, ac->code[sym], ac->len[sym]), sbj_val(o, coef[z], c);
        run = 0;
    }
    if (run) sbj_bits(o, ac->code[0], ac->len[0]);
}

// Writes one stream (at most cap bytes; a longer one is cut at cap, still a valid test input) of a random W x H in
// 1..maxw x 1..maxh. Returns the size, and the image size in *W, *H.
SBJ_FN size_t sbj_write(uint8_t *out, size_t cap, uint64_t seed, uint32_t maxw, uint32_t maxh, uint32_t *W, uint32_t *H) {
    SbjRng rr = {seed ? seed : 0x9E3779B97F4A7C15ull}, *r = &rr;
    SbjOut o = {out, 0, cap, 0, 0};
    uint32_t w = 1 + (sbj_below(r, 3) ? sbj_below(r, maxw) : sbj_below(r, maxw < 17 ? maxw : 17));
    uint32_t h = 1 + (sbj_below(r, 3) ? sbj_below(r, maxh) : sbj_below(r, maxh < 17 ? maxh : 17));
    *W = w, *H = h;
    int nc = sbj_below(r, 4) ? 3 : 1, hs[3] = {1, 1, 1}, vs[3] = {1, 1, 1}, tq[3] = {0, 1, 1}, td[3] = {0, 1, 1};
    if (nc == 3) {
        hs[0] = 1 + (int)sbj_below(r, 2), vs[0] = 1 + (int)sbj_below(r, 2);
        if (!sbj_below(r, 6)) hs[1] = hs[2] = hs[0], vs[1] = vs[2] = vs[0];        // (all the same: 1x1 MCU scaled)
        if (!sbj_below(r, 8)) { int k = 1 + (int)sbj_below(r, 2); hs[k] = 2, vs[k] = 1 + (int)sbj_below(r, 2); }   // odd chroma
        if (!sbj_below(r, 3)) tq[1] = tq[2] = 0;
        if (!sbj_below(r, 3)) td[1] = td[2] = 0;
    } else if (!sbj_below(r, 4)) hs[0] = 1 + (int)sbj_below(r, 2), vs[0] = 1 + (int)sbj_below(r, 2);
    SbjStyle st = {(int)(sbj_below(r, 3) ? 1 + sbj_below(r, 6) : 2 + sbj_below(r, 40)), !sbj_below(r, 4)};
    int sof1 = !sbj_below(r, 5), q16 = sof1 && sbj_below(r, 2), dri = sbj_below(r, 4) ? 0 : 1 + (int)sbj_below(r, 5);
    int scans = nc == 3 && !sbj_below(r, 4) ? 3 : 1;
    sbj_w16(&o, 0xFFD8);
    int app = (int)sbj_below(r, 4);   // 0/1 JFIF, 2 Adobe, 3 none
    if (app <= 1) {
        static const uint8_t jfif[14] = {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
        sbj_w16(&o, 0xFFE0), sbj_w16(&o, 16);
        for (int i = 0; i < 14; i++) sbj_b(&o, jfif[i]);
    } else if (app == 2) {
        static const uint8_t adobe[11] = {'A', 'd', 'o', 'b', 'e', 0, 100, 0, 0, 0, 0};
        sbj_w16(&o, 0xFFEE), sbj_w16(&o, 14);
        for (int i = 0; i < 11; i++) sbj_b(&o, adobe[i]);
        sbj_b(&o, (uint8_t)sbj_below(r, 2));   // transform: 0 RGB / 1 YCbCr
    }
    if (!sbj_below(r, 4)) {   // a comment or an unknown APPn
        uint32_t n = sbj_below(r, 40);
        sbj_w16(&o, sbj_below(r, 2) ? 0xFFFE : 0xFFE0 + 1 + sbj_below(r, 14)), sbj_w16(&o, 2 + n);
        for (uint32_t i = 0; i < n; i++) sbj_b(&o, (uint8_t)sbj_rnd(r));
    }
    for (int t = 0; t < (nc == 3 && (tq[1] || tq[2]) ? 2 : 1); t++) {   // DQT
        int big = !sbj_below(r, 6);
        sbj_w16(&o, 0xFFDB), sbj_w16(&o, (uint32_t)(2 + 1 + 64 * (q16 ? 2 : 1))), sbj_b(&o, (uint8_t)((q16 ? 0x10 : 0) | t));
        for (int i = 0; i < 64; i++) {
            uint32_t q = big ? 1 + sbj_below(r, q16 ? 65535 : 255) : 1 + sbj_below(r, 1 + (uint32_t)i);
            if (q16) sbj_w16(&o, q); else sbj_b(&o, (uint8_t)q);
        }
    }
    uint8_t ids[3] = {1, 2, 3};
    if (app == 2 || !sbj_below(r, 8)) ids[0] = 'R', ids[1] = 'G', ids[2] = 'B';
    if (!sbj_below(r, 10)) ids[0] = 0, ids[1] = 1, ids[2] = 2;
    sbj_w16(&o, sof1 ? 0xFFC1 : 0xFFC0), sbj_w16(&o, (uint32_t)(8 + 3 * nc)), sbj_b(&o, 8), sbj_w16(&o, h), sbj_w16(&o, w), sbj_b(&o, (uint8_t)nc);
    for (int c = 0; c < nc; c++) sbj_b(&o, ids[c]), sbj_b(&o, (uint8_t)(hs[c] << 4 | vs[c])), sbj_b(&o, (uint8_t)tq[c]);
    static const uint8_t dcsym[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    uint8_t acsym[162];
    int na = 0;
    acsym[na++] = 0x00, acsym[na++] = 0xF0;
    for (int run = 0; run < 16; run++) for (int s = 1; s <= 10; s++) acsym[na++] = (uint8_t)(run << 4 | s);
    SbjHuff dc[2], ac[2];
    int nt = nc == 3 && (td[1] || td[2]) ? 2 : 1;
    for (int t = 0; t < nt; t++) {
        sbj_huff(&dc[t], dcsym, 12, 4, r), sbj_huff(&ac[t], acsym, 162, 8, r);
        sbj_put_huff(&o, &dc[t], 0, t), sbj_put_huff(&o, &ac[t], 1, t);
    }
    if (dri) sbj_w16(&o, 0xFFDD), sbj_w16(&o, 4), sbj_w16(&o, (uint32_t)dri);
    int hmax = 1, vmax = 1;
    for (int c = 0; c < nc; c++) { if (hs[c] > hmax) hmax = hs[c]; if (vs[c] > vmax) vmax = vs[c]; }
    for (int sc = 0; sc < scans; sc++) {
        int c0 = scans == 1 ? 0 : sc, c1 = scans == 1 ? nc : sc + 1, inter = c1 - c0 > 1;
        sbj_w16(&o, 0xFFDA), sbj_w16(&o, (uint32_t)(6 + 2 * (c1 - c0))), sbj_b(&o, (uint8_t)(c1 - c0));
        for (int c = c0; c < c1; c++) sbj_b(&o, ids[c]), sbj_b(&o, (uint8_t)(td[c] << 4 | td[c]));
        sbj_b(&o, 0), sbj_b(&o, 63), sbj_b(&o, 0);
        uint32_t mx, my;
        if (inter) mx = (w + 8u * (uint32_t)hmax - 1) / (8u * (uint32_t)hmax), my = (h + 8u * (uint32_t)vmax - 1) / (8u * (uint32_t)vmax);
        else {   // one component: its own block grid (a 1-block MCU)
            uint32_t cw = (w * (uint32_t)hs[c0] + (uint32_t)hmax - 1) / (uint32_t)hmax, ch = (h * (uint32_t)vs[c0] + (uint32_t)vmax - 1) / (uint32_t)vmax;
            mx = (cw + 7) / 8, my = (ch + 7) / 8;
        }
        int pred[3] = {0, 0, 0}, rst = 0;
        uint32_t nmcu = mx * my;
        for (uint32_t m = 0; m < nmcu && o.n < cap; m++) {
            if (dri && m && m % (uint32_t)dri == 0) {
                sbj_pad(&o), sbj_b(&o, 0xFF), sbj_b(&o, (uint8_t)(0xD0 + rst)), rst = (rst + 1) & 7;
                pred[0] = pred[1] = pred[2] = 0;
            }
            for (int c = c0; c < c1; c++) {
                int nb = inter ? hs[c] * vs[c] : 1;
                for (int b = 0; b < nb; b++) sbj_block(&o, &pred[c], &dc[td[c]], &ac[td[c]], &st, r);
            }
        }
        sbj_pad(&o);
    }
    sbj_w16(&o, 0xFFD9);
    return o.n < cap ? o.n : cap;
}

// The image size of a stream (the first SOFn), 0 = none found. For recorded streams (the corpus replay).
SBJ_FN int sbj_dims(const uint8_t *d, size_t n, uint32_t *W, uint32_t *H) {
    for (size_t i = 2; i + 9 < n;) {
        if (d[i] != 0xFF) { i++; continue; }
        uint8_t m = d[i + 1];
        if (m == 0xFF || m == 0 || (m >= 0xD0 && m <= 0xD8)) { i += m == 0xFF ? 1 : 2; continue; }
        size_t len = (size_t)d[i + 2] << 8 | d[i + 3];
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            *H = (uint32_t)d[i + 5] << 8 | d[i + 6], *W = (uint32_t)d[i + 7] << 8 | d[i + 8];
            return 1;
        }
        i += 2 + len;
    }
    return 0;
}

// ---- one synthetic nn::image::JpegDecoder::Decode call (the image.jpegdec generators: sdkdiff_rt.c, fndiff.h)
// The decoder object the row and the SDK read: +8 state (2 = analyzed), +0x10 data, +0x18 size, +0x20 denominator,
// +0x24 pixel format, +0x28 / +0x2C the analyzed width and height; 0x40 bytes, the rest zero.
SBJ_FN void sbj_obj(uint8_t *o, uint64_t data, uint64_t size, int32_t denom, int32_t fmt, int32_t w, int32_t h) {
    int32_t st = 2;
    memset(o, 0, 0x40);
    memcpy(o + 8, &st, 4), memcpy(o + 0x10, &data, 8), memcpy(o + 0x18, &size, 8);
    memcpy(o + 0x20, &denom, 4), memcpy(o + 0x24, &fmt, 4), memcpy(o + 0x28, &w, 4), memcpy(o + 0x2C, &h, 4);
}
// the RGBA strip at the end of the work buffer, as the SDK computes 24 * width (its abort bound: work size > strip)
SBJ_FN uint64_t sbj_strip(int32_t fmt, int32_t w) { return fmt == 0 ? (uint64_t)((int64_t)((int32_t)((uint32_t)w * 3u << 3) >> 3) * 8) : 0; }
// bytes from out the decode writes (w, h >= 1, alignment >= 0): rows at a pitch of w rounded up to the alignment
SBJ_FN uint64_t sbj_span(int32_t w, int32_t h, int32_t al, int32_t fmt) {
    int64_t rem = al ? w % al : w, px = rem ? (int64_t)w + al - rem : w, bpp = fmt ? 3 : 4;
    return (uint64_t)((int64_t)(h - 1) * px * bpp + (int64_t)w * bpp);
}
typedef struct { int32_t denom, fmt, align, w, h, data; uint64_t strip, pool, span, olen, mis; } SbjCall;
// The choices of one call on a W x H stream d[0..*n): damage (5 in 16: bit flips, a cut, a byte set to 0xFF, a garbage
// tail, empty / 1 byte), denominator 1/2/4/8, RGBA8 / RGB8, alignment 0/1/2/3/4/5/7/8/16/64, the analyzed size right
// or one off (1 in 5), a NULL data pointer for an empty stream (1 in 2), the output 1-15 bytes misaligned (1 in 4,
// mis), out_size the span or less (the SDK does not check it), and the libjpeg pool: from 4 KiB (below the need of
// most images: status -64; under what jpeg_create_decompress itself takes the SDK crashes, an abort case never made)
// to pool_max. Never an SDK abort case (state 2, format 0/1, work > the RGBA strip).
SBJ_FN void sbj_call(uint64_t seed, uint8_t *d, size_t *n, uint32_t W, uint32_t H, uint64_t pool_max, SbjCall *k) {
    SbjRng rr = {seed ? seed : 0x9E3779B97F4A7C15ull}, *r = &rr;
    switch (sbj_below(r, 16)) {
    case 0: for (int i = 1 + (int)sbj_below(r, 4); i-- > 0 && *n;) d[sbj_rnd(r) % *n] ^= (uint8_t)(1u << sbj_below(r, 8)); break;
    case 1: *n = (size_t)(sbj_rnd(r) % (*n + 1)); break;
    case 2: if (*n) d[sbj_rnd(r) % *n] = 0xFF; break;
    case 3: for (size_t i = *n ? (size_t)(sbj_rnd(r) % *n) : 0; i < *n; i++) d[i] = (uint8_t)sbj_rnd(r); break;
    case 4: *n = sbj_below(r, 2); break;
    default: break;
    }
    static const int32_t aligns[] = {1, 1, 1, 1, 4, 4, 8, 16, 64, 0, 2, 3, 5, 7};
    k->denom = 1 << sbj_below(r, 4), k->fmt = (int32_t)sbj_below(r, 2), k->align = aligns[sbj_below(r, sizeof aligns / sizeof aligns[0])];
    k->w = (int32_t)((W + (uint32_t)k->denom - 1) / (uint32_t)k->denom), k->h = (int32_t)((H + (uint32_t)k->denom - 1) / (uint32_t)k->denom);
    switch (sbj_below(r, 10)) {
    case 0: k->w += k->w > 1 && sbj_below(r, 2) ? -1 : 1; break;
    case 1: k->h += k->h > 1 && sbj_below(r, 2) ? -1 : 1; break;
    default: break;
    }
    k->data = *n || sbj_below(r, 2);
    k->strip = sbj_strip(k->fmt, k->w);
    uint64_t lo = 0x1000, mid = pool_max / 4 > lo ? pool_max / 4 : lo + 1;
    k->pool = sbj_below(r, 10) < 3 ? lo + sbj_rnd(r) % (mid - lo) : mid + sbj_rnd(r) % (pool_max - k->strip - mid);
    k->span = sbj_span(k->w, k->h, k->align, k->fmt);
    k->olen = sbj_below(r, 4) ? k->span : sbj_rnd(r) % (k->span + 1);
    k->mis = sbj_below(r, 4) ? 0 : sbj_below(r, 16);
}
#endif
