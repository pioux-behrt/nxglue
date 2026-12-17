// SPDX-License-Identifier: MIT
// tests/core/pica_sh_asm.h: a small PICA200 shader assembler and a seeded random program maker for the shader tests
// (t_core_pica: the reference interpreter on hand-assembled programs; pica_sh_gpu: the GLSL translation on a Vulkan
// device against the interpreter). Synthetic programs only.
#ifndef PICA_SH_ASM_H
#define PICA_SH_ASM_H

#include <stdint.h>

#include "../../src/pica/sh.h"

// swizzle patterns (x in the top pair)
#define SW(a, b, c, d) ((uint32_t)((a) << 6 | (b) << 4 | (c) << 2 | (d)))
#define SW_XYZW SW(0, 1, 2, 3)
// an operand descriptor: write mask (bit 3 = x), then each source's swizzle and negate
static inline uint32_t sh_desc(uint32_t mask, uint32_t sw1, uint32_t n1, uint32_t sw2, uint32_t n2, uint32_t sw3,
                               uint32_t n3)
{
    return (mask & 0xF) | (n1 & 1) << 4 | (sw1 & 0xFF) << 5 | (n2 & 1) << 13 | (sw2 & 0xFF) << 14 | (n3 & 1) << 22 |
           (sw3 & 0xFF) << 23;
}
// the common format: src1 wide (7 bits), src2 narrow (5 bits); idx offsets src1
static inline uint32_t sh_op(uint32_t op, uint32_t dst, uint32_t s1, uint32_t s2, uint32_t idx, uint32_t desc)
{
    return op << 26 | (dst & 0x1F) << 21 | (idx & 3) << 19 | (s1 & 0x7F) << 12 | (s2 & 0x1F) << 7 | (desc & 0x7F);
}
// the inverted format (DPHI DSTI SGEI SLTI): src1 narrow, src2 wide; idx offsets src2
static inline uint32_t sh_opi(uint32_t op, uint32_t dst, uint32_t s1, uint32_t s2, uint32_t idx, uint32_t desc)
{
    return op << 26 | (dst & 0x1F) << 21 | (idx & 3) << 19 | (s1 & 0x1F) << 14 | (s2 & 0x7F) << 7 | (desc & 0x7F);
}
// MAD (s2 wide) and MADI (s3 wide)
static inline uint32_t sh_mad(int inv, uint32_t dst, uint32_t s1, uint32_t s2, uint32_t s3, uint32_t idx, uint32_t desc)
{
    uint32_t w = (inv ? 6u : 7u) << 29 | (dst & 0x1F) << 24 | (idx & 3) << 22 | (s1 & 0x1F) << 17 | (desc & 0x1F);
    if (inv)
        return w | (s2 & 0x1F) << 12 | (s3 & 0x7F) << 5;
    return w | (s2 & 0x7F) << 10 | (s3 & 0x1F) << 5;
}
// CMP: modes 0 ==, 1 !=, 2 <, 3 <=, 4 >, 5 >=
static inline uint32_t sh_cmp(uint32_t mx, uint32_t my, uint32_t s1, uint32_t s2, uint32_t idx, uint32_t desc)
{
    return 0x2Eu << 26 | (mx & 7) << 24 | (my & 7) << 21 | (idx & 3) << 19 | (s1 & 0x7F) << 12 | (s2 & 0x1F) << 7 |
           (desc & 0x7F);
}
// flow: the field at bits 22..25 is the bool index (U forms), the int index (LOOP) or refx<<3|refy<<2|condop (C forms)
static inline uint32_t sh_flow(uint32_t op, uint32_t field, uint32_t dst, uint32_t num)
{
    return op << 26 | (field & 0xF) << 22 | (dst & 0xFFF) << 10 | (num & 0xFF);
}
static inline uint32_t sh_cond(uint32_t refx, uint32_t refy, uint32_t condop)
{
    return (refx & 1) << 3 | (refy & 1) << 2 | (condop & 3);
}
static inline uint32_t sh_setemit(uint32_t slot, uint32_t completes)
{
    return (uint32_t)PICA_SH_SETEMIT << 26 | (slot & 3) << 24 | (completes & 1) << 23;
}
#define SH_END ((uint32_t)PICA_SH_END << 26)
#define SH_NOP ((uint32_t)PICA_SH_NOP << 26)
#define SH_EMIT ((uint32_t)PICA_SH_EMIT << 26)

// ---- seeded random programs -------------------------------------------------------------------------------------
typedef struct sh_rng { uint64_t s; } sh_rng;
static inline uint32_t sh_rand(sh_rng *r)
{
    r->s = r->s * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(r->s >> 33);
}
static inline uint32_t sh_below(sh_rng *r, uint32_t n) { return sh_rand(r) % n; }
static inline float sh_unit(sh_rng *r) { return (float)(sh_rand(r) & 0xFFFFFF) / (float)0x1000000; }

// a random value: mostly in -4..4 (quarters often, so floors and compares meet exact values), sometimes 0 or -0
static inline float sh_value(sh_rng *r)
{
    uint32_t k = sh_below(r, 16);
    if (k == 0) return 0.0f;
    if (k == 1) return -0.0f;
    if (k < 6) return (float)((int32_t)sh_below(r, 33) - 16) * 0.25f;
    return sh_unit(r) * 8.0f - 4.0f;
}

// an arithmetic word without the transcendental operations (RCP RSQ EX2 LG2), so the GPU must agree bit for bit
static inline uint32_t sh_rand_arith(sh_rng *r)
{
    static const uint8_t ops[] = {PICA_SH_ADD, PICA_SH_DP3, PICA_SH_DP4, PICA_SH_DPH, PICA_SH_DST, PICA_SH_LITP,
                                  PICA_SH_MUL, PICA_SH_SGE, PICA_SH_SLT, PICA_SH_FLR, PICA_SH_MAX, PICA_SH_MIN,
                                  PICA_SH_MOVA, PICA_SH_MOV, PICA_SH_DPHI, PICA_SH_DSTI, PICA_SH_SGEI, PICA_SH_SLTI,
                                  PICA_SH_CMP, PICA_SH_MAD, PICA_SH_MADI, PICA_SH_NOP, 0x10 /* does nothing */};
    uint32_t op = ops[sh_below(r, sizeof ops)];
    // destinations: outputs 0..7 and temporaries; sources: inputs, temporaries, uniforms (some indexed)
    uint32_t dst = sh_below(r, 3) ? 0x10 + sh_below(r, 16) : sh_below(r, 8);
    uint32_t wide = sh_below(r, 3) == 0 ? sh_below(r, 16) : sh_below(r, 2) ? 0x10 + sh_below(r, 16) : 0x20 + sh_below(r, 96);
    uint32_t narrow = sh_below(r, 2) ? sh_below(r, 16) : 0x10 + sh_below(r, 16);
    uint32_t narrow2 = sh_below(r, 2) ? sh_below(r, 16) : 0x10 + sh_below(r, 16);
    uint32_t idx = wide >= 0x20 && sh_below(r, 3) == 0 ? 1 + sh_below(r, 3) : 0;
    switch (op) {
    case PICA_SH_MAD: case PICA_SH_MADI:
        return sh_mad(op == PICA_SH_MADI, dst, narrow, op == PICA_SH_MAD ? wide : narrow2,
                      op == PICA_SH_MADI ? wide : narrow2, idx, sh_below(r, 32));
    case PICA_SH_DPHI: case PICA_SH_DSTI: case PICA_SH_SGEI: case PICA_SH_SLTI:
        return sh_opi(op, dst, narrow, wide, idx, sh_below(r, 128));
    case PICA_SH_CMP:
        return sh_cmp(sh_below(r, 8), sh_below(r, 8), wide, narrow, idx, sh_below(r, 128));
    case PICA_SH_NOP:
        return SH_NOP;
    default:
        return sh_op(op, dst, wide, narrow, idx, sh_below(r, 128));
    }
}

// a random flow word at address at of a program n words long: forward targets mostly, a few backward
static inline uint32_t sh_rand_flow(sh_rng *r, uint32_t at, uint32_t n)
{
    static const uint8_t ops[] = {PICA_SH_CALL, PICA_SH_CALLC, PICA_SH_CALLU, PICA_SH_IFU, PICA_SH_IFC, PICA_SH_LOOP,
                                  PICA_SH_JMPC, PICA_SH_JMPU, PICA_SH_BREAK, PICA_SH_BREAKC, PICA_SH_END};
    uint32_t op = ops[sh_below(r, sizeof ops)];
    uint32_t dst = sh_below(r, 8) == 0 ? sh_below(r, n) : at + 1 + sh_below(r, n - at);
    uint32_t num = sh_below(r, 6);
    if (op == PICA_SH_END)
        return SH_END;
    return sh_flow(op, sh_below(r, 16), dst, num);
}

// a random program of n words (n < PICA_PROGRAM_WORDS), the word at n an END; descriptors random; flow when asked
static inline void sh_rand_program(sh_rng *r, uint32_t n, int flow, uint32_t *code, uint32_t *desc)
{
    for (uint32_t i = 0; i < PICA_PROGRAM_WORDS; i++)
        code[i] = SH_END;
    for (uint32_t i = 0; i < n; i++)
        code[i] = flow && sh_below(r, 5) == 0 ? sh_rand_flow(r, i, n) : sh_rand_arith(r);
    for (uint32_t i = 0; i < PICA_DESC_WORDS; i++) {
        uint32_t d = sh_rand(r) << 1 ^ sh_rand(r);
        if (sh_below(r, 4) == 0) d = (d & ~0xFu) | 0xF;   // whole writes are common
        desc[i] = d & 0x7FFFFFFF;
    }
}

// random uniforms (floats, ints small enough that loops stay short, bools)
static inline void sh_rand_uniforms(sh_rng *r, pica_unit *u)
{
    for (uint32_t i = 0; i < PICA_FLOAT_UNIFORMS; i++)
        for (int c = 0; c < 4; c++)
            u->f[i][c] = sh_value(r);
    for (int i = 0; i < 4; i++) {
        u->i[i][0] = (uint8_t)sh_below(r, 4);                  // repeats
        u->i[i][1] = (uint8_t)sh_below(r, 8);                  // aL start
        u->i[i][2] = (uint8_t)(int8_t)((int)sh_below(r, 5) - 2); // aL step
        u->i[i][3] = (uint8_t)sh_below(r, 256);
    }
    u->b = (uint16_t)sh_rand(r);
}

#endif
