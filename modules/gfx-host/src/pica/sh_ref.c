// SPDX-License-Identifier: MIT
// gfx-host PICA200 shaders: the C reference interpreter. It is the test oracle for the GLSL translation and the
// geometry-shader path on devices without geometryShader. Design after zakuro-gpu shader/mod.rs execute (MIT,
// (c) 2026 fearkov), re-implemented in C. The block stack holds PICA_SH_BLOCKS entries and drops pushes past them,
// as the GLSL form does, so both agree on every program.
#include <math.h>

#include "sh.h"

static const float k_zero[4] = {0, 0, 0, 0};

static const float *reg_value(const pica_unit *u, const pica_sh_state *s, uint32_t r)
{
    if (r < 0x10)
        return s->in[r];
    if (r < 0x20)
        return s->tmp[r - 0x10];
    r -= 0x20;
    return r < PICA_FLOAT_UNIFORMS ? u->f[r] : k_zero;
}

static void operand(const pica_unit *u, const pica_sh_state *s, const pica_sh_src *src, float v[4])
{
    uint32_t r = src->reg;
    if (r >= 0x20 && src->idx) {
        // only uniforms are indexed; a read out of range reads zero
        int64_t i = (int64_t)(int32_t)((uint32_t)(r - 0x20) + (uint32_t)s->a[(src->idx - 1) % 3]);
        r = i >= 0 && i < PICA_FLOAT_UNIFORMS ? (uint32_t)i + 0x20 : 0xFFFFFFFFu;
    }
    const float *x = reg_value(u, s, r);
    for (int c = 0; c < 4; c++)
        v[c] = src->neg ? -x[src->swz[c]] : x[src->swz[c]];
}

static void write_masked(pica_sh_state *s, uint32_t dst, uint32_t mask, const float v[4])
{
    float *d;
    if (dst < 0x10)
        d = s->out[dst];
    else if (dst < 0x20)
        d = s->tmp[dst - 0x10];
    else
        return;
    for (int c = 0; c < 4; c++)
        if (mask & (8u >> c))
            d[c] = v[c];
}

static int compare(uint32_t mode, float a, float b)
{
    switch (mode) {
    case 0: return a == b;
    case 1: return a != b;
    case 2: return a < b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a >= b;
    default: return 1;
    }
}

static float dot3(const float *a, const float *b)
{
    return pica_sh_mul(a[0], b[0]) + pica_sh_mul(a[1], b[1]) + pica_sh_mul(a[2], b[2]);
}

static void arithmetic(const pica_unit *u, pica_sh_state *s, const pica_sh_op *o)
{
    float a[4], b[4], c[4], r[4];
    operand(u, s, &o->src[0], a);
    operand(u, s, &o->src[1], b);
    switch (o->op) {
    case PICA_SH_ADD:
        for (int i = 0; i < 4; i++) r[i] = a[i] + b[i];
        break;
    case PICA_SH_MUL:
        for (int i = 0; i < 4; i++) r[i] = pica_sh_mul(a[i], b[i]);
        break;
    case PICA_SH_MAX:  // NaN as the hardware: max(0, NaN) is NaN, max(NaN, 0) is 0
        for (int i = 0; i < 4; i++) r[i] = a[i] > b[i] ? a[i] : b[i];
        break;
    case PICA_SH_MIN:
        for (int i = 0; i < 4; i++) r[i] = a[i] < b[i] ? a[i] : b[i];
        break;
    case PICA_SH_DP3:
        r[0] = r[1] = r[2] = r[3] = dot3(a, b);
        break;
    case PICA_SH_DP4:
        r[0] = r[1] = r[2] = r[3] = dot3(a, b) + pica_sh_mul(a[3], b[3]);
        break;
    case PICA_SH_DPH: case PICA_SH_DPHI:  // the first source's w taken as one
        r[0] = r[1] = r[2] = r[3] = dot3(a, b) + b[3];
        break;
    case PICA_SH_MOV:
        memcpy(r, a, sizeof r);
        break;
    case PICA_SH_FLR:
        for (int i = 0; i < 4; i++) r[i] = floorf(a[i]);
        break;
    case PICA_SH_RCP:
        r[0] = r[1] = r[2] = r[3] = 1.0f / a[0];
        break;
    case PICA_SH_RSQ:
        r[0] = r[1] = r[2] = r[3] = 1.0f / sqrtf(a[0]);
        break;
    case PICA_SH_EX2:
        r[0] = r[1] = r[2] = r[3] = exp2f(a[0]);
        break;
    case PICA_SH_LG2:
        r[0] = r[1] = r[2] = r[3] = log2f(a[0]);
        break;
    case PICA_SH_SGE: case PICA_SH_SGEI:
        for (int i = 0; i < 4; i++) r[i] = a[i] >= b[i] ? 1.0f : 0.0f;
        break;
    case PICA_SH_SLT: case PICA_SH_SLTI:
        for (int i = 0; i < 4; i++) r[i] = a[i] < b[i] ? 1.0f : 0.0f;
        break;
    case PICA_SH_DST: case PICA_SH_DSTI:  // (1, d, d^2, 1/d) from its two halves
        r[0] = 1.0f, r[1] = pica_sh_mul(a[1], b[1]), r[2] = a[2], r[3] = b[3];
        break;
    case PICA_SH_LITP:
        s->cond[0] = a[0] >= 0.0f, s->cond[1] = a[3] >= 0.0f;
        r[0] = a[0] > 0.0f ? a[0] : 0.0f;   // (Rust f32::max: NaN gives the other operand)
        if (a[0] != a[0]) r[0] = 0.0f;
        r[1] = a[1] < -127.9961f ? -127.9961f : a[1] > 127.9961f ? 127.9961f : a[1];
        r[2] = 0.0f;
        r[3] = a[3] > 0.0f ? a[3] : 0.0f;
        if (a[3] != a[3]) r[3] = 0.0f;
        break;
    case PICA_SH_MOVA:
        if (o->mask & 8) s->a[0] = pica_sh_to_int(a[0]);
        if (o->mask & 4) s->a[1] = pica_sh_to_int(a[1]);
        return;
    case PICA_SH_CMP:
        s->cond[0] = (uint8_t)compare((o->word >> 24) & 7, a[0], b[0]);
        s->cond[1] = (uint8_t)compare((o->word >> 21) & 7, a[1], b[1]);
        return;
    case PICA_SH_MAD: case PICA_SH_MADI:
        operand(u, s, &o->src[2], c);
        for (int i = 0; i < 4; i++) r[i] = pica_sh_mul(a[i], b[i]) + c[i];
        break;
    default:
        return;   // encodings that do nothing
    }
    write_masked(s, o->dst, o->mask, r);
}

static int flow_taken(const pica_unit *u, const pica_sh_state *s, const pica_sh_op *o)
{
    uint32_t w = o->word;
    switch (o->op) {
    case PICA_SH_CALL: case PICA_SH_BREAK:
        return 1;
    case PICA_SH_CALLU: case PICA_SH_IFU:
        return (u->b >> ((w >> 22) & 0xF)) & 1;
    case PICA_SH_JMPU:  // the low bit of its count turns the test around
        return (int)((u->b >> ((w >> 22) & 0xF)) & 1) == (int)((w & 1) == 0);
    default: {
        int x = s->cond[0] == ((w >> 25) & 1), y = s->cond[1] == ((w >> 24) & 1);
        switch ((w >> 22) & 3) {
        case 0: return x || y;
        case 1: return x && y;
        case 2: return x;
        default: return y;
        }
    }
    }
}

static void push(pica_sh_state *s, uint32_t start, uint32_t count, uint32_t ret, uint32_t repeat, int32_t inc,
                 uint32_t loop)
{
    if (s->nblocks >= PICA_SH_BLOCKS)
        return;
    pica_sh_block *b = &s->blocks[s->nblocks++];
    b->end = start + count, b->ret = ret, b->repeat = repeat, b->start = start, b->inc = inc, b->loop = loop;
}

void pica_sh_run(const pica_unit *u, const pica_sh_prog *p, pica_sh_state *s)
{
    memset(s->out, 0, sizeof s->out);
    for (int i = 0; i < 16; i++)
        s->tmp[i][0] = s->tmp[i][1] = s->tmp[i][2] = 0.0f, s->tmp[i][3] = 1.0f;
    s->a[0] = s->a[1] = s->a[2] = 0;
    s->cond[0] = s->cond[1] = 0;
    s->nblocks = 0;
    s->steps = 0;
    s->slot = 0, s->completes = 0;
    uint32_t pc = u->entry;
    for (;;) {
        // the blocks that end here: a loop goes round again, anything else returns (innermost first)
        while (s->nblocks) {
            pica_sh_block *t = &s->blocks[s->nblocks - 1];
            if (pc != t->end)
                break;
            s->a[2] = (int32_t)((uint32_t)s->a[2] + (uint32_t)t->inc);
            if (t->repeat == 0) {
                pc = t->ret;
                s->nblocks--;
            } else {
                t->repeat--;
                pc = t->start;
            }
        }
        if (pc >= PICA_PROGRAM_WORDS || s->steps >= PICA_SH_BUDGET)
            break;
        s->steps++;
        const pica_sh_op *o = &p->ops[pc];
        uint32_t next = pc + 1, dst = pica_sh_flow_dst(o->word), num = pica_sh_flow_num(o->word);
        switch (o->op) {
        case PICA_SH_END:
            return;
        case PICA_SH_NOP:
            break;
        case PICA_SH_SETEMIT:
            s->slot = (o->word >> 24) & 3;
            if (s->slot > 2) s->slot = 2;
            s->completes = (o->word >> 23) & 1;
            break;
        case PICA_SH_EMIT:
            memcpy(s->slots[s->slot], s->out, sizeof s->out);
            if (s->completes && s->emit)
                s->emit(s->emit_user, (const pica_vec4(*)[PICA_OUTPUTS])s->slots);
            break;
        case PICA_SH_CALL: case PICA_SH_CALLC: case PICA_SH_CALLU:
            if (flow_taken(u, s, o)) {
                push(s, dst, num, pc + 1, 0, 0, 0);
                next = dst;
            }
            break;
        case PICA_SH_JMPC: case PICA_SH_JMPU:
            if (flow_taken(u, s, o))
                next = dst;
            break;
        case PICA_SH_IFC: case PICA_SH_IFU:
            if (flow_taken(u, s, o)) {   // the body, then past the else block
                push(s, pc + 1, dst - (pc + 1 < dst ? pc + 1 : dst), dst + num, 0, 0, 0);
                next = pc + 1;
            } else {                     // the else block, then on after it
                push(s, dst, num, dst + num, 0, 0, 0);
                next = dst;
            }
            break;
        case PICA_SH_LOOP: {
            const uint8_t *iv = u->i[(o->word >> 22) & 3];
            s->a[2] = iv[1];
            // a block from pc + 1 to dst inclusive, repeated iv[0] more times, aL += (int8) iv[2] each time
            if (s->nblocks < PICA_SH_BLOCKS) {
                pica_sh_block *b = &s->blocks[s->nblocks++];
                b->end = dst + 1, b->ret = dst + 1, b->repeat = iv[0], b->inc = (int8_t)iv[2], b->start = pc + 1;
                b->loop = 1;
            }
            break;
        }
        case PICA_SH_BREAK: case PICA_SH_BREAKC:
            if (flow_taken(u, s, o)) {   // out of the innermost loop and whatever is open inside it
                while (s->nblocks) {
                    pica_sh_block *b = &s->blocks[--s->nblocks];
                    if (b->loop) {
                        next = b->ret;
                        break;
                    }
                }
            }
            break;
        default:
            arithmetic(u, s, o);
            break;
        }
        pc = next;
    }
}
