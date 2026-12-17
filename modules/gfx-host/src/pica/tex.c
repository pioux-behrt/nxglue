// SPDX-License-Identifier: MIT
// gfx-host PICA200: colour buffer and texture formats, 8x8 Morton tiling, ETC1 / ETC1A4.
// Design after zakuro-gpu format.rs and texture.rs (MIT, (c) 2026 fearkov). The ETC1 block layout is the public
// Khronos ETC1 format, stored little-endian as the PICA reads it.
#include "pica.h"

static inline uint8_t x4(uint32_t v) { return (uint8_t)((v << 4) | v); }
static inline uint8_t x5(uint32_t v) { return (uint8_t)((v << 3) | (v >> 2)); }
static inline uint8_t x6(uint32_t v) { return (uint8_t)((v << 2) | (v >> 4)); }
static inline uint16_t le16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }

// ---- colour formats -----------------------------------------------------------------------------------------------
uint32_t pica_cf_from_raw(uint32_t raw)
{
    raw &= 7;
    return raw > PICA_CF_RGBA4 ? PICA_CF_RGBA4 : raw;
}

uint32_t pica_cf_from_color_buffer(uint32_t raw)
{
    switch (raw & 7) {
    case 2: return PICA_CF_RGB5A1;
    case 3: return PICA_CF_RGB565;
    default: return pica_cf_from_raw(raw);
    }
}

uint32_t pica_cf_bpp(uint32_t cf) { return cf == PICA_CF_RGBA8 ? 4 : cf == PICA_CF_RGB8 ? 3 : 2; }

void pica_cf_decode(uint32_t cf, const uint8_t *b, uint8_t o[4])
{
    uint32_t v;
    switch (cf) {
    case PICA_CF_RGBA8: o[0] = b[3]; o[1] = b[2]; o[2] = b[1]; o[3] = b[0]; return;
    case PICA_CF_RGB8: o[0] = b[2]; o[1] = b[1]; o[2] = b[0]; o[3] = 0xFF; return;
    case PICA_CF_RGB565:
        v = le16(b);
        o[0] = x5((v >> 11) & 31); o[1] = x6((v >> 5) & 63); o[2] = x5(v & 31); o[3] = 0xFF;
        return;
    case PICA_CF_RGB5A1:
        v = le16(b);
        o[0] = x5((v >> 11) & 31); o[1] = x5((v >> 6) & 31); o[2] = x5((v >> 1) & 31); o[3] = v & 1 ? 0xFF : 0;
        return;
    default:
        v = le16(b);
        o[0] = x4((v >> 12) & 15); o[1] = x4((v >> 8) & 15); o[2] = x4((v >> 4) & 15); o[3] = x4(v & 15);
        return;
    }
}

void pica_cf_encode(uint32_t cf, const uint8_t c[4], uint8_t *o)
{
    uint32_t v;
    switch (cf) {
    case PICA_CF_RGBA8: o[0] = c[3]; o[1] = c[2]; o[2] = c[1]; o[3] = c[0]; return;
    case PICA_CF_RGB8: o[0] = c[2]; o[1] = c[1]; o[2] = c[0]; return;
    case PICA_CF_RGB565: v = (uint32_t)(c[0] >> 3) << 11 | (uint32_t)(c[1] >> 2) << 5 | (c[2] >> 3); break;
    case PICA_CF_RGB5A1:
        v = (uint32_t)(c[0] >> 3) << 11 | (uint32_t)(c[1] >> 3) << 6 | (uint32_t)(c[2] >> 3) << 1 | (c[3] >= 0x80);
        break;
    default: v = (uint32_t)(c[0] >> 4) << 12 | (uint32_t)(c[1] >> 4) << 8 | (uint32_t)(c[2] >> 4) << 4 | (c[3] >> 4); break;
    }
    o[0] = (uint8_t)v;
    o[1] = (uint8_t)(v >> 8);
}

// ---- texture formats ----------------------------------------------------------------------------------------------
uint32_t pica_tf_bits(uint32_t tf)
{
    static const uint8_t bits[PICA_TF_COUNT] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    return tf < PICA_TF_COUNT ? bits[tf] : 0;
}

uint32_t pica_tf_size(uint32_t tf, uint32_t w, uint32_t h)
{
    uint32_t bits = pica_tf_bits(tf);
    w = (w + 7) & ~7u;
    h = (h + 7) & ~7u;
    return (uint32_t)((uint64_t)w * h * bits / 8);
}

static void decode_bytes(uint32_t tf, const uint8_t *b, uint8_t o[4])
{
    switch (tf) {
    case PICA_TF_RGBA8: pica_cf_decode(PICA_CF_RGBA8, b, o); return;
    case PICA_TF_RGB8: pica_cf_decode(PICA_CF_RGB8, b, o); return;
    case PICA_TF_RGBA5551: pica_cf_decode(PICA_CF_RGB5A1, b, o); return;
    case PICA_TF_RGB565: pica_cf_decode(PICA_CF_RGB565, b, o); return;
    case PICA_TF_RGBA4: pica_cf_decode(PICA_CF_RGBA4, b, o); return;
    case PICA_TF_LA8: o[0] = o[1] = o[2] = b[1]; o[3] = b[0]; return;
    case PICA_TF_HILO8: o[0] = 0; o[1] = b[1]; o[2] = b[0]; o[3] = 0xFF; return;  // as the reference reads it
    case PICA_TF_L8: o[0] = o[1] = o[2] = b[0]; o[3] = 0xFF; return;
    case PICA_TF_A8: o[0] = o[1] = o[2] = 0; o[3] = b[0]; return;
    case PICA_TF_LA4: o[0] = o[1] = o[2] = x4(b[0] >> 4); o[3] = x4(b[0] & 15); return;
    default: o[0] = o[1] = o[2] = o[3] = 0; return;
    }
}

static void decode_nibble(uint32_t tf, uint32_t n, uint8_t o[4])
{
    if (tf == PICA_TF_L4) {
        o[0] = o[1] = o[2] = x4(n); o[3] = 0xFF;
    } else {  // A4: alpha alone reads with black colour
        o[0] = o[1] = o[2] = 0; o[3] = x4(n);
    }
}

static const int etc1_mod[8][4] = {
    {2, 8, -2, -8}, {5, 17, -5, -17}, {9, 29, -9, -29}, {13, 42, -13, -42},
    {18, 60, -18, -60}, {24, 80, -24, -80}, {33, 106, -33, -106}, {47, 183, -47, -183},
};

static inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static inline int sx3(uint32_t v) { return (int)(v << 29) >> 29; }
static inline int clamp31(int v) { return v < 0 ? 0 : v > 31 ? 31 : v; }

// a 4x4 block: colour (8 bytes) and the optional ETC1A4 alpha (8 bytes, 4 bits a texel); out row-major RGBA8
static void etc1_block(const uint8_t *color, const uint8_t *alpha, uint8_t out[16][4])
{
    uint64_t word = 0, aw = 0;
    for (int k = 7; k >= 0; k--)
        word = word << 8 | color[k];
    if (alpha)
        for (int k = 7; k >= 0; k--)
            aw = aw << 8 | alpha[k];
    uint32_t lo = (uint32_t)word, hi = (uint32_t)(word >> 32);
    int flip = hi & 1, diff = (hi >> 1) & 1;
    int b0[3], b1[3];
    if (diff) {
        int r = (hi >> 27) & 31, g = (hi >> 19) & 31, b = (hi >> 11) & 31;
        b0[0] = x5(r); b0[1] = x5(g); b0[2] = x5(b);
        b1[0] = x5(clamp31(r + sx3(hi >> 24))); b1[1] = x5(clamp31(g + sx3(hi >> 16))); b1[2] = x5(clamp31(b + sx3(hi >> 8)));
    } else {
        b0[0] = x4((hi >> 28) & 15); b0[1] = x4((hi >> 20) & 15); b0[2] = x4((hi >> 12) & 15);
        b1[0] = x4((hi >> 24) & 15); b1[1] = x4((hi >> 16) & 15); b1[2] = x4((hi >> 8) & 15);
    }
    const int *t0 = etc1_mod[(hi >> 5) & 7], *t1 = etc1_mod[(hi >> 2) & 7];
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) {
            int first = flip ? y < 2 : x < 2;
            const int *base = first ? b0 : b1, *tab = first ? t0 : t1;
            uint32_t i = x * 4 + y;  // the index planes are column-major
            int d = tab[((lo >> (i + 16)) & 1) << 1 | ((lo >> i) & 1)];
            uint8_t *o = out[y * 4 + x];
            o[0] = (uint8_t)clamp255(base[0] + d);
            o[1] = (uint8_t)clamp255(base[1] + d);
            o[2] = (uint8_t)clamp255(base[2] + d);
            o[3] = alpha ? x4((uint32_t)(aw >> (i * 4)) & 15) : 0xFF;
        }
}

void pica_tf_texel(uint32_t tf, const uint8_t *src, uint32_t len, uint32_t width, uint32_t x, uint32_t y,
                   uint8_t rgba[4])
{
    memset(rgba, 0, 4);
    uint32_t bits = pica_tf_bits(tf);
    if (!bits)
        return;
    if (tf == PICA_TF_ETC1 || tf == PICA_TF_ETC1A4) {
        uint32_t bs = tf == PICA_TF_ETC1A4 ? 16 : 8;
        uint32_t tile = (y / 8) * (width / 8 ? width / 8 : 1) + x / 8, sub = (x % 8) / 4 + 2 * ((y % 8) / 4);
        uint64_t at = ((uint64_t)tile * 4 + sub) * bs;
        if (at + bs > len)
            return;
        uint8_t blk[16][4];
        etc1_block(src + at + (bs == 16 ? 8 : 0), bs == 16 ? src + at : NULL, blk);
        memcpy(rgba, blk[(y % 4) * 4 + x % 4], 4);
        return;
    }
    if (bits >= 8) {
        uint32_t bpp = bits / 8, at = pica_tiled_offset(x, y, width, bpp);
        if ((uint64_t)at + bpp <= len)
            decode_bytes(tf, src + at, rgba);
        return;
    }
    // 4-bit formats: two texels a byte, the lower nibble first
    uint32_t nib = ((y / 8) * (width / 8) + x / 8) * 64 + pica_morton(x, y);
    if (nib / 2 < len)
        decode_nibble(tf, nib & 1 ? src[nib / 2] >> 4 : src[nib / 2] & 15, rgba);
}

int pica_tf_decode(uint32_t tf, const uint8_t *src, uint32_t len, uint32_t w, uint32_t h, uint8_t *out)
{
    uint32_t bits = pica_tf_bits(tf);
    if (!bits || (w & 7) || (h & 7) || len < pica_tf_size(tf, w, h)) {
        memset(out, 0, (size_t)w * h * 4);
        return -1;
    }
    uint32_t tile_bytes = 64 * bits / 8, across = w / 8;
    for (uint32_t t = 0; t < across * (h / 8); t++) {
        const uint8_t *tb = src + (size_t)t * tile_bytes;
        uint32_t tx = t % across * 8, ty = t / across * 8;
        if (tf == PICA_TF_ETC1 || tf == PICA_TF_ETC1A4) {
            uint32_t bs = tf == PICA_TF_ETC1A4 ? 16 : 8;
            for (uint32_t sub = 0; sub < 4; sub++) {
                const uint8_t *b = tb + sub * bs;
                uint8_t blk[16][4];
                etc1_block(b + (bs == 16 ? 8 : 0), bs == 16 ? b : NULL, blk);
                uint32_t bx = tx + (sub % 2) * 4, by = ty + (sub / 2) * 4;
                for (uint32_t y = 0; y < 4; y++)
                    memcpy(out + ((size_t)(by + y) * w + bx) * 4, blk[y * 4], 16);
            }
            continue;
        }
        for (uint32_t i = 0; i < 64; i++) {
            // the texel at Morton index i of the tile
            uint32_t x = (i & 1) | ((i >> 1) & 2) | ((i >> 2) & 4), y = ((i >> 1) & 1) | ((i >> 2) & 2) | ((i >> 3) & 4);
            uint8_t *o = out + ((size_t)(ty + y) * w + tx + x) * 4;
            if (bits >= 8)
                decode_bytes(tf, tb + i * (bits / 8), o);
            else
                decode_nibble(tf, i & 1 ? tb[i / 2] >> 4 : tb[i / 2] & 15, o);
        }
    }
    return 0;
}

void pica_tex_unit_read(const uint32_t *regs, uint32_t unit, pica_tex_unit *o)
{
    static const uint32_t base[3] = {0x081, 0x091, 0x099};
    memset(o, 0, sizeof *o);
    if (unit > 2)
        return;
    uint32_t b = base[unit];
    o->enabled = (regs[PICA_REG_TEXTURE_CONFIG] >> unit) & 1;
    o->border = regs[b];
    o->height = regs[b + 1] & 0x7FF;
    o->width = (regs[b + 1] >> 16) & 0x7FF;
    o->params = regs[b + 2];
    o->lod = regs[b + 3];
    o->addr = (regs[b + 4] & 0x0FFFFFFF) << 3;
    o->format = regs[unit == 0 ? 0x08E : b + 5] & 0xF;
    o->levels = ((o->lod >> 16) & 0xF) + 1;  // max level + 1
}
