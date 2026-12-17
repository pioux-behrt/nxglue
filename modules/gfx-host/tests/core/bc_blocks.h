// SPDX-License-Identifier: MIT
// Synthetic BC test blocks (no game data): a fixed PRNG per case, shared by tools/bc_ref_gen.c (which records a
// BC-capable GPU's decode of them in tests/data/bc_ref.bin) and tests/core/t_core_texdec.c (which checks texdec).
#pragma once
#include <stdint.h>
#include <string.h>

typedef struct { uint32_t nvn, bpb, out_bpp, seed; const char *name; } BcCase;
// 32 x 32 texels = 8 x 8 blocks per case; sRGB formats decode to the same bytes as their UNORM twins
static const BcCase bc_cases[] = {
    {0x42, 8, 4, 11, "BC1"},       {0x43, 16, 4, 12, "BC2"},       {0x44, 16, 4, 13, "BC3"},
    {0x49, 8, 1, 14, "BC4"},       {0x4A, 8, 1, 15, "BC4_SNORM"},  {0x4B, 16, 2, 16, "BC5"},
    {0x4C, 16, 2, 17, "BC5_SNORM"}, {0x4D, 16, 4, 18, "BC7"},      {0x50, 16, 8, 19, "BC6H_UF"},
    {0x4F, 16, 8, 20, "BC6H_SF"},
};
#define BC_NCASES (sizeof bc_cases / sizeof bc_cases[0])
#define BC_REF_W 32
#define BC_REF_H 32

static inline uint64_t bc_rng(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }

// the blocks of a case: random bytes, plus a few fixed ones at the start (all zero, all 0xFF, equal BC1 endpoints)
static inline void bc_make_blocks(const BcCase *c, uint8_t *out) {
    uint32_t n = (BC_REF_W / 4) * (BC_REF_H / 4);
    uint64_t s = 0x9E3779B97F4A7C15ull * c->seed;
    for (uint32_t i = 0; i < n * c->bpb; i += 8) { uint64_t v = bc_rng(&s); memcpy(out + i, &v, 8); }
    memset(out, 0, c->bpb);                 // block 0: zeros (BC7 / BC6H: a reserved mode)
    memset(out + c->bpb, 0xFF, c->bpb);     // block 1: ones
    if (c->bpb == 8) { out[16] = out[18] = 0x34; out[17] = out[19] = 0x12; }  // block 2: c0 == c1 (BC1 punch-through mode)
}
