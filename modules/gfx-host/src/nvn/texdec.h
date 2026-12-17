// SPDX-License-Identifier: MIT
// CPU decode on upload for block formats the GPU can't sample: ASTC LDR (astc.c) and BC1-BC7 (bcdec, MIT,
// third_party/bcdec). One mechanism for both fallbacks: textures.c picks a TexDec when it makes the image, the
// upload paths deswizzle the guest's blocks and call texdec_decode; the image holds the decoded texels.
// BC1 / BC3 on a GPU that samples ASTC LDR but not BC (texdec_set_astc4, NXGLUE_DEBUG_TUNE=tex_direct): the same call writes
// ASTC 4x4 blocks transcoded block by block (no search: each BC block maps to one ASTC block, a quarter of RGBA8's size).
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { TEXDEC_NONE = 0, TEXDEC_ASTC, TEXDEC_BC1, TEXDEC_BC2, TEXDEC_BC3, TEXDEC_BC4, TEXDEC_BC5, TEXDEC_BC6H, TEXDEC_BC7 };

typedef struct {
    uint8_t kind;     // TEXDEC_*; NONE: the image holds the guest's own format
    uint8_t bw, bh;   // block size in texels (BC: 4 x 4)
    uint8_t bpb;      // bytes per block (8 or 16)
    uint8_t out_bpp;  // bytes per decoded texel: 4 RGBA8, 1 R8 (BC4), 2 RG8 (BC5), 8 RGBA16F (BC6H)
    bool srgb;        // BC1-3 / BC7 / ASTC: the decoded image is RGBA8 sRGB
    bool sgn;         // BC4 / BC5: SNORM; BC6H: SFLOAT
    bool astc4;       // BC1 / BC3: the image holds ASTC 4x4 blocks (UNORM / SRGB), not texels (texdec_set_astc4)
} TexDec;

// The decode for an NVN BC format (0x41-0x50): false for any other format. bc5_unorm: the signed RGTC2 format
// (0x4C) as unsigned (NXGLUE_DEBUG_TEST=bc5_unorm), as the native path does.
bool texdec_bc_for(uint32_t nvn_format, bool bc5_unorm, TexDec *out);
// The ASTC LDR decode (2D blocks bw x bh, 16 bytes).
TexDec texdec_astc(uint32_t bw, uint32_t bh, bool srgb);

// BC1 / BC3 only: true when d can be transcoded to ASTC 4x4. texdec_set_astc4 makes d write ASTC 4x4 blocks.
bool texdec_can_astc4(const TexDec *d);
void texdec_set_astc4(TexDec *d);

// The output's layout. Decoded texels: w x h, tight rows of w * out_bpp bytes. ASTC 4x4 blocks (astc4): ceil(w/4) x
// ceil(h/4) blocks of 16 bytes, row-major. out_size: bytes for a w x h slice; out_offset: where texel row y0 (a
// multiple of bh) starts; row_len / img_h: VkBufferImageCopy bufferRowLength / bufferImageHeight in texels (block
// formats need whole blocks).
static inline uint64_t texdec_out_size(const TexDec *d, uint32_t w, uint32_t h) {
    return d->astc4 ? (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * 16 : (uint64_t)w * h * d->out_bpp;
}
static inline uint64_t texdec_out_offset(const TexDec *d, uint32_t w, uint32_t y0) {
    return d->astc4 ? (uint64_t)(y0 / 4) * ((w + 3) / 4) * 16 : (uint64_t)y0 * w * d->out_bpp;
}
static inline uint32_t texdec_row_len(const TexDec *d, uint32_t w) { return d->astc4 ? (w + 3) & ~3u : w; }
static inline uint32_t texdec_img_h(const TexDec *d, uint32_t h) { return d->astc4 ? (h + 3) & ~3u : h; }
// Two decoded images whose texels a plain image copy can move between (the same decoded texel size; ASTC 4x4 blocks
// only with ASTC 4x4 blocks)
static inline bool texdec_copy_compatible(const TexDec *a, const TexDec *b) {
    return a->astc4 == b->astc4 && a->out_bpp == b->out_bpp;
}

// blocks: row-major blocks covering ceil(w/bw) x ceil(h/bh) (rows of ceil(w/bw) * bpb bytes).
// out: the layout above (texdec_out_size). BC1 punch-through texels decode to alpha 0; signed
// BC4 / BC5 to two's-complement bytes (R8 / RG8 SNORM); BC6H to RGB half floats with alpha 1.0.
void texdec_decode(const TexDec *d, const uint8_t *blocks, uint32_t w, uint32_t h, uint8_t *out);

// The same decode without the statistics (texdec_pool.c: a horizontal strip of block rows, h a multiple of bh except
// for the image's last strip; every block decodes alone, so strips put together are bit-identical to one call).
void texdec_decode_part(const TexDec *d, const uint8_t *blocks, uint32_t w, uint32_t h, uint8_t *out);
// one decoded upload into the statistics (texdec_decode does it itself); and the clock they use
void texdec_stat_add(uint8_t kind, uint64_t texels, uint64_t ns);
uint64_t texdec_now_ns(void);

const char *texdec_name(const TexDec *d);

// statistics (textures.c logs them with the renderer's stats): decoded uploads, texels and time, per kind
typedef struct { uint64_t uploads, texels, ns; } TexDecStat;
extern TexDecStat texdec_stats[TEXDEC_BC7 + 1];
// BC1 / BC3 blocks transcoded to ASTC 4x4 (astc4), and how: [0] BC1 4-colour, [1] BC1 3-colour, [2] BC1 punch-through
// (two planes), [3] BC3 constant alpha, [4] BC3 two planes (alpha to 4 levels)
extern uint64_t texdec_astc4_paths[5];
