// SPDX-License-Identifier: MIT
// CPU decode on upload (texdec.h): ASTC LDR through astc.c, BC1-BC7 through bcdec (third_party/bcdec, MIT).
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "texdec.h"
#include "astc.h"

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#define BCDEC_BC4BC5_PRECISE  // (signed BC4 / BC5, and rounded rather than truncated interpolation)
#include "../../third_party/bcdec/bcdec.h"

TexDecStat texdec_stats[TEXDEC_BC7 + 1];

bool texdec_bc_for(uint32_t f, bool bc5_unorm, TexDec *o) {
    TexDec d = {.bw = 4, .bh = 4, .bpb = 16, .out_bpp = 4};
    switch (f) {
    case 0x41: case 0x42: d.kind = TEXDEC_BC1, d.bpb = 8; break;
    case 0x45: case 0x46: d.kind = TEXDEC_BC1, d.bpb = 8, d.srgb = true; break;
    case 0x43: d.kind = TEXDEC_BC2; break;
    case 0x47: d.kind = TEXDEC_BC2, d.srgb = true; break;
    case 0x44: d.kind = TEXDEC_BC3; break;
    case 0x48: d.kind = TEXDEC_BC3, d.srgb = true; break;
    case 0x49: d.kind = TEXDEC_BC4, d.bpb = 8, d.out_bpp = 1; break;
    case 0x4A: d.kind = TEXDEC_BC4, d.bpb = 8, d.out_bpp = 1, d.sgn = true; break;
    case 0x4B: d.kind = TEXDEC_BC5, d.out_bpp = 2; break;
    case 0x4C: d.kind = TEXDEC_BC5, d.out_bpp = 2, d.sgn = !bc5_unorm; break;
    case 0x4D: d.kind = TEXDEC_BC7; break;
    case 0x4E: d.kind = TEXDEC_BC7, d.srgb = true; break;
    case 0x4F: d.kind = TEXDEC_BC6H, d.out_bpp = 8, d.sgn = true; break;
    case 0x50: d.kind = TEXDEC_BC6H, d.out_bpp = 8; break;
    default: return false;
    }
    *o = d;
    return true;
}

TexDec texdec_astc(uint32_t bw, uint32_t bh, bool srgb) {
    return (TexDec){.kind = TEXDEC_ASTC, .bw = (uint8_t)bw, .bh = (uint8_t)bh, .bpb = 16, .out_bpp = 4, .srgb = srgb};
}

// ---- BC1 / BC3 -> ASTC 4x4 (texdec_set_astc4): one ASTC block per BC block, no search. The layouts (research
// texture-transcode-strategy-20261118 §2.1): one partition, block mode 4x4, 8-bit endpoints where they fit.
//   BC1 4-colour: RGB direct (CEM 8), 2-bit weights (0, 21, 43, 64 of 64 against thirds: within 2 of 255)
//   BC1 3-colour, no index 3: RGB direct, 3-level weights (the half point exact)
//   BC1 with index 3 (transparent black): RGBA (CEM 12), two planes (alpha its own), 3-level weights, 7-bit endpoints;
//     colour under alpha 0 is endpoint 0's, not black
//   BC3 alpha constant in the block: RGB / RGBA direct, 2-bit weights (as BC1)
//   BC3 alpha varies: RGBA, two planes with 2-bit weights each, 48-level endpoints (alpha from 8 levels to 4)
// Every path is checked against bcdec by decoding the blocks with astc.c (tests/core/t_core_texdec.c).
uint64_t texdec_astc4_paths[5];

static uint8_t trit_enc[3][3][3][3][3];             // 5 trits -> the 8-bit packed value (ASTC integer sequence)
static uint8_t q48_t[256], q48_m[256], q48_v[256];  // nearest 48-level endpoint for a value: trit, 4 bits, its value

__attribute__((constructor)) static void astc4_tables(void) {
    for (int T = 255; T >= 0; T--) {  // (decode every 8-bit value; keep the lowest that gives each trit tuple)
        int t[5], C;
        if (((T >> 2) & 7) == 7) { C = ((T >> 5) << 2) | (T & 3); t[4] = t[3] = 2; }
        else {
            C = T & 31;
            if (((T >> 5) & 3) == 3) { t[4] = 2; t[3] = T >> 7; }
            else { t[4] = T >> 7; t[3] = (T >> 5) & 3; }
        }
        if ((C & 3) == 3) { t[2] = 2; t[1] = (C >> 4) & 1; t[0] = (((C >> 3) & 1) << 1) | (((C >> 2) & 1) & ~((C >> 3) & 1)); }
        else if (((C >> 2) & 3) == 3) { t[2] = 2; t[1] = 2; t[0] = C & 3; }
        else { t[2] = (C >> 4) & 1; t[1] = (C >> 2) & 3; t[0] = (((C >> 1) & 1) << 1) | ((C & 1) & ~((C >> 1) & 1)); }
        if (t[0] <= 2 && t[1] <= 2 && t[2] <= 2 && t[3] <= 2 && t[4] <= 2) trit_enc[t[0]][t[1]][t[2]][t[3]][t[4]] = (uint8_t)T;
    }
    int val[48], vt[48], vm[48], n = 0;  // the 48-level endpoint unquantisation (trit + 4 bits)
    for (int t = 0; t < 3; t++)
        for (int m = 0; m < 16; m++) {
            int a = m & 1, b = (m >> 1) & 1, c = (m >> 2) & 1, d = (m >> 3) & 1;
            int A = a ? 0x1FF : 0, B = (d << 8) | (c << 7) | (b << 6) | (d << 2) | (c << 1) | b;
            int T = (t * 22 + B) ^ A;
            val[n] = (A & 0x80) | (T >> 2), vt[n] = t, vm[n] = m, n++;
        }
    for (int v = 0; v < 256; v++) {
        int best = 0;
        for (int i = 1; i < 48; i++) if (abs(val[i] - v) < abs(val[best] - v)) best = i;
        q48_t[v] = (uint8_t)vt[best], q48_m[v] = (uint8_t)vm[best], q48_v[v] = (uint8_t)val[best];
    }
}

typedef struct { uint64_t lo, hi; int pos; } Bits;
static inline void bits_put(Bits *b, int n, uint64_t v) {  // n <= 32 bits at b->pos
    v &= (1ull << n) - 1;
    int p = b->pos;
    if (p < 64) {
        b->lo |= v << p;
        if (p + n > 64) b->hi |= v >> (64 - p);
    } else b->hi |= v << (p - 64);
    b->pos = p + n;
}
static inline uint64_t rev64(uint64_t x) {
    x = ((x >> 1) & 0x5555555555555555ull) | ((x & 0x5555555555555555ull) << 1);
    x = ((x >> 2) & 0x3333333333333333ull) | ((x & 0x3333333333333333ull) << 2);
    x = ((x >> 4) & 0x0F0F0F0F0F0F0F0Full) | ((x & 0x0F0F0F0F0F0F0F0Full) << 4);
    x = ((x >> 8) & 0x00FF00FF00FF00FFull) | ((x & 0x00FF00FF00FF00FFull) << 8);
    x = ((x >> 16) & 0x0000FFFF0000FFFFull) | ((x & 0x0000FFFF0000FFFFull) << 16);
    return (x >> 32) | (x << 32);
}
// integer sequence: count values of nb plain bits each, plus a trit each when trits
static void ise(Bits *b, bool trits, int nb, const uint8_t *dig, const uint8_t *low, int count) {
    if (!trits) { for (int i = 0; i < count; i++) bits_put(b, nb, low[i]); return; }
    static const int tb[5] = {2, 2, 1, 2, 1}, ts[5] = {0, 2, 4, 5, 7};
    for (int i = 0; i < count; i += 5) {
        int t[5] = {0, 0, 0, 0, 0}, k = count - i < 5 ? count - i : 5;
        for (int j = 0; j < k; j++) t[j] = dig[i + j];
        int T = trit_enc[t[0]][t[1]][t[2]][t[3]][t[4]];
        for (int j = 0; j < k; j++) {
            if (nb) bits_put(b, nb, low ? low[i + j] : 0);
            bits_put(b, tb[j], (unsigned)(T >> ts[j]) & ((1u << tb[j]) - 1));
        }
    }
}
// One ASTC 4x4 block, one partition. cem: 8 RGB direct, 12 RGBA direct. wq3: 3-level (trit) weights, else 2-bit.
// Endpoints: nep values, plain nb-bit (edig NULL) or trit + nb bits. wts: 16 weights, or 32 interleaved (dual: plane 2
// = alpha).
static void astc_pack(uint8_t out[16], int cem, bool wq3, bool dual, const uint8_t *edig, const uint8_t *ebits, int enb,
                      int nep, const uint8_t *wts) {
    int R = wq3 ? 3 : 4;  // weight range: 3 = 3 levels (trits), 4 = 4 levels (2 bits); H = 0
    Bits b = {0, 0, 0};
    bits_put(&b, 11, (dual ? 1u << 10 : 0) | (2u << 5) | ((R & 1u) << 4) | (((R >> 2) & 1u) << 1) | ((R >> 1) & 1u));
    bits_put(&b, 2, 0);  // one partition
    bits_put(&b, 4, (unsigned)cem);
    ise(&b, edig != NULL, enb, edig, ebits, nep);
    Bits w = {0, 0, 0};
    int nw = dual ? 32 : 16;
    if (wq3) ise(&w, true, 0, wts, NULL, nw);
    else ise(&w, false, 2, NULL, wts, nw);
    // weights fill the block from bit 127 down (bit-reversed); at most 64 bits here, so w.hi is 0
    uint64_t lo = b.lo, hi = b.hi | rev64(w.lo);
    if (dual) {  // colour component selector 3 (alpha is plane 2), right below the weights
        int p = 128 - w.pos - 2;
        if (p < 64) { lo |= 3ull << p; if (p == 63) hi |= 1; }
        else hi |= 3ull << (p - 64);
    }
    memcpy(out, &lo, 8);
    memcpy(out + 8, &hi, 8);
}
static inline void c565(uint16_t c, uint8_t o[4]) {
    int r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    o[0] = (uint8_t)((r << 3) | (r >> 2)), o[1] = (uint8_t)((g << 2) | (g >> 4)), o[2] = (uint8_t)((b << 3) | (b >> 2));
}
// single plane RGB(A), 8-bit endpoints; wts in 0..wmax. ASTC swaps endpoints (and applies blue contraction) when the
// second sums lower than the first: order them so, mirroring the weights.
static void pack_rgb8(uint8_t out[16], uint8_t e0[4], uint8_t e1[4], bool alpha, bool wq3, uint8_t wts[16]) {
    int wmax = wq3 ? 2 : 3;
    if (e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2]) {
        for (int c = 0; c < 4; c++) { uint8_t t = e0[c]; e0[c] = e1[c], e1[c] = t; }
        for (int i = 0; i < 16; i++) wts[i] = (uint8_t)(wmax - wts[i]);
    }
    uint8_t ep[8] = {e0[0], e1[0], e0[1], e1[1], e0[2], e1[2], e0[3], e1[3]};
    astc_pack(out, alpha ? 12 : 8, wq3, false, NULL, ep, 8, alpha ? 8 : 6, wts);
}
static int bc1_astc4(const uint8_t *s, uint8_t out[16]) {  // returns the path (texdec_astc4_paths)
    uint16_t c0 = (uint16_t)(s[0] | s[1] << 8), c1 = (uint16_t)(s[2] | s[3] << 8);
    uint32_t idx = s[4] | s[5] << 8 | s[6] << 16 | (uint32_t)s[7] << 24;
    uint8_t e0[4], e1[4], w[32];
    c565(c0, e0), c565(c1, e1);
    e0[3] = e1[3] = 255;
    if (c0 > c1) {  // 4-colour: index 0, 1, 2 (2/3 e0), 3 (1/3 e0) -> weights 0, 3, 1, 2 of 3
        static const uint8_t m[4] = {0, 3, 1, 2};
        for (int i = 0; i < 16; i++) w[i] = m[(idx >> (2 * i)) & 3];
        pack_rgb8(out, e0, e1, false, false, w);
        return 0;
    }
    bool any3 = false;
    for (int i = 0; i < 16; i++) any3 |= ((idx >> (2 * i)) & 3) == 3;
    static const uint8_t m3[4] = {0, 2, 1, 0};  // 3-colour: index 0, 1, 2 (half) -> weights 0, 2, 1 of 2
    if (!any3) {
        for (int i = 0; i < 16; i++) w[i] = m3[(idx >> (2 * i)) & 3];
        pack_rgb8(out, e0, e1, false, true, w);
        return 1;
    }
    // punch-through (index 3: alpha 0): two planes, 7-bit endpoints, alpha endpoints 0 and 127
    uint8_t q0[3], q1[3];
    int s0 = 0, s1 = 0;
    for (int c = 0; c < 3; c++) {
        q0[c] = e0[c] >> 1, q1[c] = e1[c] >> 1;
        s0 += (q0[c] << 1) | (q0[c] >> 6), s1 += (q1[c] << 1) | (q1[c] >> 6);
    }
    bool sw = s1 < s0;
    for (int i = 0; i < 16; i++) {
        int k = (idx >> (2 * i)) & 3, cw = m3[k];
        w[2 * i] = (uint8_t)(sw ? 2 - cw : cw);
        w[2 * i + 1] = k == 3 ? 0 : 2;
    }
    if (sw) for (int c = 0; c < 3; c++) { uint8_t t = q0[c]; q0[c] = q1[c], q1[c] = t; }
    uint8_t ep[8] = {q0[0], q1[0], q0[1], q1[1], q0[2], q1[2], 0, 127};
    astc_pack(out, 12, true, true, NULL, ep, 7, 8, w);
    return 2;
}
static int bc3_astc4(const uint8_t *s, uint8_t out[16]) {
    int a0 = s[0], a1 = s[1];
    uint8_t pal[8] = {(uint8_t)a0, (uint8_t)a1}, av[16];
    if (a0 > a1) for (int i = 1; i < 7; i++) pal[i + 1] = (uint8_t)(((7 - i) * a0 + i * a1 + 3) / 7);
    else { for (int i = 1; i < 5; i++) pal[i + 1] = (uint8_t)(((5 - i) * a0 + i * a1 + 2) / 5); pal[6] = 0, pal[7] = 255; }
    uint64_t ab = 0;
    for (int i = 0; i < 6; i++) ab |= (uint64_t)s[2 + i] << (8 * i);
    int alo = 255, ahi = 0;
    for (int i = 0; i < 16; i++) {
        av[i] = pal[(ab >> (3 * i)) & 7];
        if (av[i] < alo) alo = av[i];
        if (av[i] > ahi) ahi = av[i];
    }
    uint16_t c0 = (uint16_t)(s[8] | s[9] << 8), c1 = (uint16_t)(s[10] | s[11] << 8);
    uint32_t idx = s[12] | s[13] << 8 | s[14] << 16 | (uint32_t)s[15] << 24;
    uint8_t e0[4], e1[4], w[32];
    c565(c0, e0), c565(c1, e1);
    static const uint8_t m[4] = {0, 3, 1, 2};  // (BC3's colour block is always 4-colour)
    if (alo == ahi) {
        for (int i = 0; i < 16; i++) w[i] = m[(idx >> (2 * i)) & 3];
        e0[3] = e1[3] = (uint8_t)alo;
        pack_rgb8(out, e0, e1, alo != 255, false, w);
        return 3;
    }
    // two planes, 2-bit weights on both, 48-level endpoints; alpha weights: the nearest of the 4 levels per texel
    int s0 = 0, s1 = 0;
    for (int c = 0; c < 3; c++) s0 += q48_v[e0[c]], s1 += q48_v[e1[c]];
    bool sw = s1 < s0;
    int qa0 = q48_v[alo], qa1 = q48_v[ahi];
    static const int wv[4] = {0, 21, 43, 64};
    for (int i = 0; i < 16; i++) {
        int cw = m[(idx >> (2 * i)) & 3];
        w[2 * i] = (uint8_t)(sw ? 3 - cw : cw);
        int best = 0, be = 1 << 30;
        for (int k = 0; k < 4; k++) {
            int a = (qa0 * (64 - wv[k]) + qa1 * wv[k] + 32) >> 6, e = abs(a - av[i]);
            if (e < be) be = e, best = k;
        }
        w[2 * i + 1] = (uint8_t)best;
    }
    if (sw) for (int c = 0; c < 3; c++) { uint8_t t = e0[c]; e0[c] = e1[c], e1[c] = t; }
    uint8_t src[8] = {e0[0], e1[0], e0[1], e1[1], e0[2], e1[2], (uint8_t)alo, (uint8_t)ahi}, dg[8], bt[8];
    for (int i = 0; i < 8; i++) dg[i] = q48_t[src[i]], bt[i] = q48_m[src[i]];
    astc_pack(out, 12, false, true, dg, bt, 4, 8, w);
    return 4;
}

bool texdec_can_astc4(const TexDec *d) { return d->kind == TEXDEC_BC1 || d->kind == TEXDEC_BC3; }
void texdec_set_astc4(TexDec *d) { if (texdec_can_astc4(d)) d->astc4 = true; }

const char *texdec_name(const TexDec *d) {
    static const char *n[] = {"none", "ASTC", "BC1", "BC2", "BC3", "BC4", "BC5", "BC6H", "BC7"};
    if (d->astc4) return d->kind == TEXDEC_BC1 ? "BC1>ASTC4x4" : "BC3>ASTC4x4";
    return d->kind <= TEXDEC_BC7 ? n[d->kind] : "?";
}

// one 4x4 block into dst (rows of pitch bytes)
static void bc_block(const TexDec *d, const uint8_t *src, uint8_t *dst, int pitch) {
    switch (d->kind) {
    case TEXDEC_BC1: bcdec_bc1(src, dst, pitch); break;
    case TEXDEC_BC2: bcdec_bc2(src, dst, pitch); break;
    case TEXDEC_BC3: bcdec_bc3(src, dst, pitch); break;
    case TEXDEC_BC4: bcdec_bc4(src, dst, pitch, d->sgn); break;
    case TEXDEC_BC5: bcdec_bc5(src, dst, pitch, d->sgn); break;
    case TEXDEC_BC7: bcdec_bc7(src, dst, pitch); break;
    case TEXDEC_BC6H: {  // RGB halves -> RGBA16F, alpha 1.0
        uint16_t rgb[16 * 3];
        bcdec_bc6h_half(src, rgb, 4 * 3, d->sgn);
        for (int y = 0; y < 4; y++) {
            uint16_t *o = (uint16_t *)(void *)(dst + (size_t)y * pitch);
            for (int x = 0; x < 4; x++) {
                const uint16_t *s = rgb + (y * 4 + x) * 3;
                o[x * 4] = s[0], o[x * 4 + 1] = s[1], o[x * 4 + 2] = s[2], o[x * 4 + 3] = 0x3C00;
            }
        }
        break;
    }
    default: break;
    }
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void texdec_decode(const TexDec *d, const uint8_t *blocks, uint32_t w, uint32_t h, uint8_t *out) {
    if (!d->kind || !w || !h) return;
    uint64_t t0 = now_ns();
    texdec_decode_part(d, blocks, w, h, out);
    texdec_stat_add(d->kind, (uint64_t)w * h, now_ns() - t0);
}

void texdec_stat_add(uint8_t kind, uint64_t texels, uint64_t ns) {
    if (!kind || kind > TEXDEC_BC7) return;
    TexDecStat *s = &texdec_stats[kind];
    __atomic_fetch_add(&s->uploads, 1, __ATOMIC_RELAXED);  // (uploads can run on more than one thread)
    __atomic_fetch_add(&s->texels, texels, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s->ns, ns, __ATOMIC_RELAXED);
}

uint64_t texdec_now_ns(void) { return now_ns(); }

void texdec_decode_part(const TexDec *d, const uint8_t *blocks, uint32_t w, uint32_t h, uint8_t *out) {
    if (!d->kind || !w || !h) return;
    if (d->kind == TEXDEC_ASTC) {
        astc_decode_ldr(blocks, w, h, d->bw, d->bh, d->srgb, out);
    } else if (d->astc4) {  // BC1 / BC3 -> ASTC 4x4: block for block, same order
        uint64_t n = (uint64_t)((w + 3) / 4) * ((h + 3) / 4), np[5] = {0};
        if (d->kind == TEXDEC_BC1) for (uint64_t i = 0; i < n; i++) np[bc1_astc4(blocks + i * 8, out + i * 16)]++;
        else for (uint64_t i = 0; i < n; i++) np[bc3_astc4(blocks + i * 16, out + i * 16)]++;
        for (int k = 0; k < 5; k++) if (np[k]) __atomic_fetch_add(&texdec_astc4_paths[k], np[k], __ATOMIC_RELAXED);
    } else {
        uint32_t wb = (w + 3) / 4, hb = (h + 3) / 4, bpp = d->out_bpp;
        uint64_t pitch = (uint64_t)w * bpp;
        uint8_t tmp[4 * 4 * 8];
        for (uint32_t j = 0; j < hb; j++)
            for (uint32_t i = 0; i < wb; i++) {
                const uint8_t *src = blocks + ((uint64_t)j * wb + i) * d->bpb;
                uint32_t x0 = i * 4, y0 = j * 4;
                uint32_t cw = w - x0 < 4 ? w - x0 : 4, ch = h - y0 < 4 ? h - y0 : 4;
                uint8_t *dst = out + (uint64_t)y0 * pitch + (uint64_t)x0 * bpp;
                if (cw == 4 && ch == 4) { bc_block(d, src, dst, (int)pitch); continue; }
                bc_block(d, src, tmp, 4 * (int)bpp);  // (an edge block: only its part inside the image)
                for (uint32_t y = 0; y < ch; y++) memcpy(dst + (uint64_t)y * pitch, tmp + y * 4 * bpp, (size_t)cw * bpp);
            }
    }
}
