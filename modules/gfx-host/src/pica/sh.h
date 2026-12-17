// SPDX-License-Identifier: MIT
// gfx-host PICA200 shaders (G2): instruction decode (sh_dec.c), the C reference interpreter (sh_ref.c: the test
// oracle and the CPU geometry-shader path) and the PICA program -> Vulkan GLSL translation (sh_glsl.c, compiled by
// the library's shaderc path, src/api/xlat.c gfxhost__xlat_glsl). Library-internal: nothing here is public ABI.
// Design after UprisingRecompiled zakuro-gpu shader/{isa,mod,glsl}.rs (MIT, (c) 2026 fearkov), re-implemented in C.
#ifndef GFXHOST_PICA_SH_H
#define GFXHOST_PICA_SH_H

#include "pica.h"

// ---- decode (sh_dec.c) ------------------------------------------------------------------------------------------
// opcodes as the top six bits name them; the multi-value encodings fold onto one value (CMP 0x2E..0x2F -> 0x2E,
// MADI 0x30..0x37 -> 0x30, MAD 0x38..0x3F -> 0x38). Values not listed do nothing.
enum {
    PICA_SH_ADD = 0x00, PICA_SH_DP3 = 0x01, PICA_SH_DP4 = 0x02, PICA_SH_DPH = 0x03, PICA_SH_DST = 0x04,
    PICA_SH_EX2 = 0x05, PICA_SH_LG2 = 0x06, PICA_SH_LITP = 0x07, PICA_SH_MUL = 0x08, PICA_SH_SGE = 0x09,
    PICA_SH_SLT = 0x0A, PICA_SH_FLR = 0x0B, PICA_SH_MAX = 0x0C, PICA_SH_MIN = 0x0D, PICA_SH_RCP = 0x0E,
    PICA_SH_RSQ = 0x0F, PICA_SH_MOVA = 0x12, PICA_SH_MOV = 0x13, PICA_SH_DPHI = 0x18, PICA_SH_DSTI = 0x19,
    PICA_SH_SGEI = 0x1A, PICA_SH_SLTI = 0x1B, PICA_SH_BREAK = 0x20, PICA_SH_NOP = 0x21, PICA_SH_END = 0x22,
    PICA_SH_BREAKC = 0x23, PICA_SH_CALL = 0x24, PICA_SH_CALLC = 0x25, PICA_SH_CALLU = 0x26, PICA_SH_IFU = 0x27,
    PICA_SH_IFC = 0x28, PICA_SH_LOOP = 0x29, PICA_SH_EMIT = 0x2A, PICA_SH_SETEMIT = 0x2B, PICA_SH_JMPC = 0x2C,
    PICA_SH_JMPU = 0x2D, PICA_SH_CMP = 0x2E, PICA_SH_MADI = 0x30, PICA_SH_MAD = 0x38,
};

typedef struct pica_sh_src {
    uint8_t reg;      // 0x00..0x0F input, 0x10..0x1F temporary, 0x20..0x7F float uniform
    uint8_t idx;      // address register offsetting it: 0 none, 1 a0.x, 2 a0.y, 3 aL (the loop counter)
    uint8_t neg;
    uint8_t swz[4];   // the component each result component takes
} pica_sh_src;

typedef struct pica_sh_op {
    uint32_t word;
    uint8_t op;       // PICA_SH_* (folded)
    uint8_t dst;      // 0x00..0x0F output, 0x10..0x1F temporary (others write nothing)
    uint8_t mask;     // destination components, bit 3 = x
    uint8_t nsrc;     // sources the operation reads (0 for flow and the no-ops)
    pica_sh_src src[3];
} pica_sh_op;

typedef struct pica_sh_prog {
    pica_sh_op ops[PICA_PROGRAM_WORDS];
    uint16_t inputs, outputs, temps;   // registers any word reads / writes, one bit each
    uint64_t hash;                     // of the program and descriptor words
} pica_sh_prog;

PICA_HIDDEN uint32_t pica_sh_opcode(uint32_t word);    // the folded opcode of a word
PICA_HIDDEN int pica_sh_is_flow(uint32_t op);          // CALL*, IF*, JMP*, LOOP, BREAK* (END and the emits are not)
PICA_HIDDEN int pica_sh_writes(uint32_t op);           // arithmetic that writes its destination (not MOVA, CMP)
static inline uint32_t pica_sh_flow_dst(uint32_t w) { return (w >> 10) & 0xFFF; }
static inline uint32_t pica_sh_flow_num(uint32_t w) { return w & 0xFF; }
PICA_HIDDEN void pica_sh_decode(const uint32_t code[PICA_PROGRAM_WORDS], const uint32_t desc[PICA_DESC_WORDS],
                                pica_sh_prog *out);
PICA_HIDDEN uint64_t pica_sh_hash(const uint32_t code[PICA_PROGRAM_WORDS], const uint32_t desc[PICA_DESC_WORDS]);

// ---- the reference interpreter (sh_ref.c) -----------------------------------------------------------------------
enum {
    PICA_SH_BUDGET = 0x10000,  // instructions a run executes at most (a program that never ends stops here)
    PICA_SH_BLOCKS = 16,       // open calls / ifs / loops; a push past them is dropped (as the GPU form)
};

typedef struct pica_sh_block {
    uint32_t end, ret, repeat, start;
    int32_t inc;
    uint32_t loop;
} pica_sh_block;

typedef struct pica_sh_state {
    pica_vec4 in[PICA_INPUTS];   // set by the caller; the rest is reset by each run
    pica_vec4 out[PICA_OUTPUTS];
    pica_vec4 tmp[16];           // start as (0, 0, 0, 1): titles read r15.w before writing it
    int32_t a[3];                // a0.x, a0.y, aL
    uint8_t cond[2];
    uint32_t nblocks;
    pica_sh_block blocks[PICA_SH_BLOCKS];
    uint32_t steps;              // instructions executed
    // geometry shaders: SETEMIT / EMIT fill three vertex slots; a completing EMIT hands them to emit (NULL: ignored)
    pica_vec4 slots[3][PICA_OUTPUTS];
    uint32_t slot, completes;
    void (*emit)(void *user, const pica_vec4 tri[3][PICA_OUTPUTS]);
    void *emit_user;
} pica_sh_state;

// runs u's program (p = its decode) from u->entry on s->in; outputs in s->out
PICA_HIDDEN void pica_sh_run(const pica_unit *u, const pica_sh_prog *p, pica_sh_state *s);
// the shader's multiply: 0 * inf is 0, not NaN
static inline float pica_sh_mul(float a, float b)
{
    float r = a * b;
    return (r != r && a == a && b == b) ? 0.0f : r;
}
// MOVA's float -> int: NaN is 0, the rest clamped and truncated (as the GLSL's to_int)
static inline int32_t pica_sh_to_int(float v)
{
    if (v != v)
        return 0;
    if (v < -2147483648.0f)
        v = -2147483648.0f;
    if (v > 2147483520.0f)
        v = 2147483520.0f;
    return (int32_t)v;
}

// ---- GLSL (sh_glsl.c) -------------------------------------------------------------------------------------------
enum {
    PICA_SH_GLSL_VS = 0,   // a vertex shader: input register r at location r, the 24 output semantics in 6 vec4
                           // varyings (locations 0..5, semantic s = varying s/4 component s%4), gl_Position from 0..3
                           // placed on the 1/16-pixel grid of the UBO's viewport, the mapped depth noperspective at
                           // location 6 (pica-vk: fs_gen.c reads them)
    PICA_SH_GLSL_CS = 1,   // a compute shader for tests: 64 invocations a group, flags.y vertices, inputs
                           // vec4[16] each at binding+1, all 16 outputs vec4[16] each at binding+2
    PICA_SH_GLSL_LONGEST = 1024,   // reachable instructions past which a program is not translated (CPU path)
    PICA_SH_GLSL_STATES = 1 << 16, // (pc, open blocks) states the reachability walk follows at most
    PICA_SH_UBO_SIZE = 96 * 16 + 4 * 16 + 16 + 32,   // std140: vec4 floats[96]; ivec4 integers[4]; uvec4 flags;
                                                // vec4 viewport; vec4 depth map (VS form, at PICA_SH_UBO_VP)
    PICA_SH_UBO_VP = 96 * 16 + 4 * 16 + 16,
};

typedef struct pica_sh_glsl_cfg {
    uint32_t mode;           // PICA_SH_GLSL_*
    uint32_t set, binding;   // the uniform block (CS: buffers at binding + 1, + 2)
    const pica_outmap *outmap;   // VS: which output component carries each semantic (NULL: none, defaults)
} pica_sh_glsl_cfg;

// translates p from entry. Returns 0 and *out (malloc'd text), or -1 with err (too long, flow too tangled, no memory)
PICA_HIDDEN int pica_sh_glsl(const pica_sh_prog *p, uint32_t entry, const pica_sh_glsl_cfg *cfg, char **out,
                             uint32_t *insts, char *err, size_t errn);
// the uniform block's bytes for u (PICA_SH_UBO_SIZE); flags.y = extra (the vertex count in CS mode)
PICA_HIDDEN void pica_sh_ubo(const pica_unit *u, uint32_t extra, uint8_t out[PICA_SH_UBO_SIZE]);

#endif
