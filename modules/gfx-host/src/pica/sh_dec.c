// SPDX-License-Identifier: MIT
// gfx-host PICA200 shaders: instruction and operand-descriptor decode. Design after zakuro-gpu shader/isa.rs and
// mod.rs Op::decode (MIT, (c) 2026 fearkov), re-implemented in C.
#include "sh.h"

uint32_t pica_sh_opcode(uint32_t word)
{
    uint32_t op = word >> 26;
    if (op == 0x2F)
        return PICA_SH_CMP;         // the low bit is the first comparison mode's
    if (op >= 0x30 && op < 0x38)
        return PICA_SH_MADI;        // MAD keeps only three opcode bits; the rest is the destination
    if (op >= 0x38)
        return PICA_SH_MAD;
    return op;
}

int pica_sh_is_flow(uint32_t op)
{
    switch (op) {
    case PICA_SH_BREAK: case PICA_SH_BREAKC: case PICA_SH_CALL: case PICA_SH_CALLC: case PICA_SH_CALLU:
    case PICA_SH_IFU: case PICA_SH_IFC: case PICA_SH_LOOP: case PICA_SH_JMPC: case PICA_SH_JMPU:
        return 1;
    default:
        return 0;
    }
}

int pica_sh_writes(uint32_t op)
{
    switch (op) {
    case PICA_SH_ADD: case PICA_SH_DP3: case PICA_SH_DP4: case PICA_SH_DPH: case PICA_SH_DST: case PICA_SH_EX2:
    case PICA_SH_LG2: case PICA_SH_LITP: case PICA_SH_MUL: case PICA_SH_SGE: case PICA_SH_SLT: case PICA_SH_FLR:
    case PICA_SH_MAX: case PICA_SH_MIN: case PICA_SH_RCP: case PICA_SH_RSQ: case PICA_SH_MOV: case PICA_SH_DPHI:
    case PICA_SH_DSTI: case PICA_SH_SGEI: case PICA_SH_SLTI: case PICA_SH_MAD: case PICA_SH_MADI:
        return 1;
    default:
        return 0;
    }
}

static int inverted(uint32_t op)
{
    return op == PICA_SH_DPHI || op == PICA_SH_DSTI || op == PICA_SH_SGEI || op == PICA_SH_SLTI;
}

// sources each operation reads
static uint32_t nsrc_of(uint32_t op)
{
    switch (op) {
    case PICA_SH_MAD: case PICA_SH_MADI:
        return 3;
    case PICA_SH_ADD: case PICA_SH_DP3: case PICA_SH_DP4: case PICA_SH_DPH: case PICA_SH_DPHI: case PICA_SH_DST:
    case PICA_SH_DSTI: case PICA_SH_MUL: case PICA_SH_SGE: case PICA_SH_SGEI: case PICA_SH_SLT: case PICA_SH_SLTI:
    case PICA_SH_MAX: case PICA_SH_MIN: case PICA_SH_CMP:
        return 2;
    case PICA_SH_EX2: case PICA_SH_LG2: case PICA_SH_LITP: case PICA_SH_FLR: case PICA_SH_RCP: case PICA_SH_RSQ:
    case PICA_SH_MOV: case PICA_SH_MOVA:
        return 1;
    default:
        return 0;
    }
}

// source n (1..3) of a descriptor: swizzle pattern 8 bits (x in the top pair) after a negate bit
static void src_of(uint32_t desc, uint32_t n, uint32_t reg, uint32_t idx, pica_sh_src *s)
{
    static const uint8_t shift[3] = {5, 14, 23};
    uint32_t sh = shift[n - 1], pat = (desc >> sh) & 0xFF;
    s->reg = (uint8_t)reg;
    s->idx = (uint8_t)idx;
    s->neg = (desc >> (sh - 1)) & 1;
    for (uint32_t c = 0; c < 4; c++)
        s->swz[c] = (pat >> (6 - c * 2)) & 3;
}

static void decode_op(uint32_t w, const uint32_t desc[PICA_DESC_WORDS], pica_sh_op *o)
{
    memset(o, 0, sizeof *o);
    o->word = w;
    o->op = (uint8_t)pica_sh_opcode(w);
    o->nsrc = (uint8_t)nsrc_of(o->op);
    if (o->op == PICA_SH_MAD || o->op == PICA_SH_MADI) {
        uint32_t d = desc[w & 0x1F], idx = (w >> 22) & 3, s1 = (w >> 17) & 0x1F, s2, s3;
        if (o->op == PICA_SH_MADI)
            s2 = (w >> 12) & 0x1F, s3 = (w >> 5) & 0x7F;   // the third source is the wide one
        else
            s2 = (w >> 10) & 0x7F, s3 = (w >> 5) & 0x1F;
        o->dst = (w >> 24) & 0x1F;
        o->mask = d & 0xF;
        src_of(d, 1, s1, 0, &o->src[0]);
        src_of(d, 2, s2, o->op == PICA_SH_MAD ? idx : 0, &o->src[1]);
        src_of(d, 3, s3, o->op == PICA_SH_MADI ? idx : 0, &o->src[2]);
        return;
    }
    uint32_t d = desc[w & 0x7F], idx = (w >> 19) & 3, s1, s2;
    if (inverted(o->op))
        s1 = (w >> 14) & 0x1F, s2 = (w >> 7) & 0x7F;       // the second source is the wide one
    else
        s1 = (w >> 12) & 0x7F, s2 = (w >> 7) & 0x1F;
    o->dst = (w >> 21) & 0x1F;
    o->mask = d & 0xF;
    src_of(d, 1, s1, inverted(o->op) ? 0 : idx, &o->src[0]);
    src_of(d, 2, s2, inverted(o->op) ? idx : 0, &o->src[1]);
}

uint64_t pica_sh_hash(const uint32_t code[PICA_PROGRAM_WORDS], const uint32_t desc[PICA_DESC_WORDS])
{
    // four lanes side by side, then folded (FNV-style multiply-rotate mix)
    uint64_t lane[4] = {0, 0, 0, 0}, h = 0;
#define MIX(hh, w) ((((hh) << 5 | (hh) >> 59) ^ (uint64_t)(w)) * 0x517CC1B727220A95ull)
    for (uint32_t i = 0; i < PICA_PROGRAM_WORDS; i++)
        lane[i & 3] = MIX(lane[i & 3], code[i]);
    for (uint32_t i = 0; i < PICA_DESC_WORDS; i++)
        lane[i & 3] = MIX(lane[i & 3], desc[i]);
    for (uint32_t i = 0; i < 4; i++)
        h = MIX(h, lane[i]);
#undef MIX
    return h;
}

void pica_sh_decode(const uint32_t code[PICA_PROGRAM_WORDS], const uint32_t desc[PICA_DESC_WORDS], pica_sh_prog *out)
{
    uint16_t in = 0, outs = 0, tmp = 0;
    for (uint32_t pc = 0; pc < PICA_PROGRAM_WORDS; pc++) {
        pica_sh_op *o = &out->ops[pc];
        decode_op(code[pc], desc, o);
        for (uint32_t s = 0; s < o->nsrc; s++) {
            uint32_t r = o->src[s].reg;
            if (r < 0x10)
                in |= (uint16_t)(1u << r);
            else if (r < 0x20)
                tmp |= (uint16_t)(1u << (r - 0x10));
        }
        if (pica_sh_writes(o->op)) {
            if (o->dst < 0x10)
                outs |= (uint16_t)(1u << o->dst);
            else
                tmp |= (uint16_t)(1u << (o->dst - 0x10));
        }
    }
    out->inputs = in, out->outputs = outs, out->temps = tmp;
    out->hash = pica_sh_hash(code, desc);
}
