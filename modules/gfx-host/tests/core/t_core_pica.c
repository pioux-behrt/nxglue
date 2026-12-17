// SPDX-License-Identifier: MIT
// t_core_pica: the gfx-host PICA200 front end core (G1) on synthetic data only: float24, colour and texture
// formats (incl. ETC1 / ETC1A4), command lists (masks, bursts, padding, jumps), shader unit uploads, lookup tables,
// fixed and immediate-mode attributes, vertex input, indices, assembly, clipping, the GX engines, and the shaders
// (G2: decode, the reference interpreter on hand-assembled programs of every opcode family, the GLSL text). No GPU,
// no game. (The GLSL on a Vulkan device against the interpreter: tests/core/pica_sh_gpu.c, make test-pica-sh-gpu.)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/pica/pica.h"
#include "pica_sh_asm.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define FEQ(a, b) (fabsf((a) - (b)) <= 1e-6f * (fabsf(b) > 1 ? fabsf(b) : 1))

// ---- a flat guest memory at 0x20000000 (FCRAM), with or without span -------------------------------------------
enum { MEM_BASE = 0x20000000u, MEM_SIZE = 1u << 20 };
typedef struct { uint8_t *b; int spans; } flat;
static uint8_t *m_span(void *u, uint32_t a, uint32_t len)
{
    flat *f = u;
    if (!f->spans || a < MEM_BASE || (uint64_t)a - MEM_BASE + len > MEM_SIZE)
        return NULL;
    return f->b + (a - MEM_BASE);
}
static void m_read(void *u, uint32_t a, void *d, uint32_t len)
{
    flat *f = u;
    for (uint32_t i = 0; i < len; i++) {
        uint64_t o = (uint64_t)a + i;
        ((uint8_t *)d)[i] = o >= MEM_BASE && o - MEM_BASE < MEM_SIZE ? f->b[o - MEM_BASE] : 0;
    }
}
static void m_write(void *u, uint32_t a, const void *s, uint32_t len)
{
    flat *f = u;
    for (uint32_t i = 0; i < len; i++) {
        uint64_t o = (uint64_t)a + i;
        if (o >= MEM_BASE && o - MEM_BASE < MEM_SIZE)
            f->b[o - MEM_BASE] = ((const uint8_t *)s)[i];
    }
}
static uint8_t *G(flat *f, uint32_t a) { return f->b + (a - MEM_BASE); }
static void put32(flat *f, uint32_t a, uint32_t v) { memcpy(G(f, a), &v, 4); }

static gfxhost_pica *make(flat *f, int spans)
{
    f->b = calloc(1, MEM_SIZE);
    f->spans = spans;
    gfxhost_pica_desc d = {.size = sizeof d, .mem = {.size = sizeof(gfxhost_pica_mem), .user = f, .read = m_read, .write = m_write}};
    if (spans)
        d.mem.span = m_span;
    return gfxhost_pica_create(&d);
}
static void unmake(gfxhost_pica *p, flat *f) { gfxhost_pica_destroy(p); free(f->b); }

// ---- a recording sink ---------------------------------------------------------------------------------------------
typedef struct { int n; uint32_t kind[16], count[16], topo[16]; pica_vec4 inputs[16][8][PICA_INPUTS]; } rec;
static void rec_draw(void *u, gfxhost_pica *p, const pica_draw *d)
{
    rec *r = u;
    if (r->n >= 16)
        return;
    int k = r->n++;
    r->kind[k] = d->kind; r->count[k] = d->count; r->topo[k] = d->topology;
    if (d->kind == PICA_DRAW_IMMEDIATE) {
        for (uint32_t v = 0; v < d->count && v < 8; v++)
            pica_vtx_map_inputs(d->regs, d->imm[v], r->inputs[k][v]);
        return;
    }
    pica_vtx_plan plan;
    pica_vtx_plan_build(&plan, d->regs, d->fixed);
    uint32_t idx[64];
    uint32_t n = pica_vtx_indices(d->regs, &p->mem, d->kind == PICA_DRAW_ELEMENTS, idx);
    for (uint32_t v = 0; v < n && v < 8; v++)
        pica_vtx_fetch(&plan, &p->mem, idx[v], r->inputs[k][v]);
}

// ---- command list builder -----------------------------------------------------------------------------------------
typedef struct { uint32_t w[4096]; uint32_t n; } list;
static void cmd(list *l, uint32_t reg, uint32_t mask, int consecutive, const uint32_t *v, uint32_t nv)
{
    uint32_t extra = nv - 1;
    l->w[l->n++] = v[0];
    l->w[l->n++] = reg | mask << 16 | extra << 20 | (uint32_t)consecutive << 31;
    for (uint32_t i = 1; i < nv; i++)
        l->w[l->n++] = v[i];
    if (extra & 1)
        l->w[l->n++] = 0;
}
static void cmd1(list *l, uint32_t reg, uint32_t v) { cmd(l, reg, 0xF, 0, &v, 1); }
static void run(gfxhost_pica *p, flat *f, list *l, uint32_t at)
{
    memcpy(G(f, at), l->w, l->n * 4);
    gfxhost_pica_run_list(p, at, l->n * 4);
}

// ---- tests --------------------------------------------------------------------------------------------------------
static void t_float24(void)
{
    CHECK(pica_f24(0x3F0000) == 1.0f);
    CHECK(pica_f24(0xBF0000) == -1.0f);
    CHECK(pica_f24(0x400000) == 2.0f);
    CHECK(pica_f24(0x3E8000) == 0.75f);
    CHECK(pica_f24(0) == 0.0f);
    CHECK(pica_f24(0x00FFFF) == 0.0f);  // subnormal reads as zero
    CHECK(isinf(pica_f24(0x7F0000)) && pica_f24(0x7F0000) > 0);
    const float vals[] = {1.0f, -3.5f, 0.125f, 1234.5f, -0.0078125f, 65504.0f};
    for (unsigned i = 0; i < sizeof vals / sizeof *vals; i++)
        CHECK(pica_f24(pica_to_f24(vals[i])) == vals[i]);
    float v[4] = {1.0f, -2.0f, 0.5f, 4.0f}, o[4];
    uint32_t w[3];
    pica_pack_f24x4(v, w);
    pica_unpack_f24x4(w, o);
    CHECK(!memcmp(v, o, sizeof v));
}

static void t_formats(void)
{
    uint32_t row[8], col[8];
    for (uint32_t i = 0; i < 8; i++) { row[i] = pica_morton(i, 0); col[i] = pica_morton(0, i); }
    const uint32_t er[8] = {0, 1, 4, 5, 16, 17, 20, 21}, ec[8] = {0, 2, 8, 10, 32, 34, 40, 42};
    CHECK(!memcmp(row, er, sizeof er) && !memcmp(col, ec, sizeof ec));
    int seen[64] = {0}, dup = 0;
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 8; x++)
            dup |= seen[pica_morton(x, y)]++;
    CHECK(!dup);
    CHECK(pica_tiled_offset(8, 0, 16, 4) == 256 && pica_tiled_offset(0, 8, 16, 4) == 512);
    CHECK(pica_cf_from_color_buffer(3) == PICA_CF_RGB565 && pica_cf_from_raw(3) == PICA_CF_RGB5A1);
    CHECK(pica_cf_from_color_buffer(2) == PICA_CF_RGB5A1 && pica_cf_from_raw(7) == PICA_CF_RGBA4);
    for (uint32_t cf = 0; cf <= PICA_CF_RGBA4; cf++) {
        const uint8_t px[4] = {0xFF, 0x00, 0xFF, 0xFF};
        uint8_t b[4] = {0}, o[4];
        pica_cf_encode(cf, px, b);
        pica_cf_decode(cf, b, o);
        CHECK(!memcmp(px, o, 4));
    }
    uint8_t b[4] = {0x44, 0x33, 0x22, 0x11}, o[4];  // RGBA8 is stored A B G R
    pica_cf_decode(PICA_CF_RGBA8, b, o);
    CHECK(o[0] == 0x11 && o[1] == 0x22 && o[2] == 0x33 && o[3] == 0x44);
    CHECK(pica_tf_size(PICA_TF_ETC1, 16, 16) == 128 && pica_tf_size(PICA_TF_ETC1A4, 8, 8) == 64);
    CHECK(pica_tf_size(PICA_TF_RGB8, 8, 8) == 192 && pica_tf_bits(99) == 0);
}

static void t_textures(void)
{
    // RGBA8 16x8: texel (x, y) holds R = x, G = y, B = 7, A = 255, written through the tiled layout
    uint8_t src[16 * 8 * 4], out[16 * 8 * 4];
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 16; x++) {
            uint8_t *t = src + pica_tiled_offset(x, y, 16, 4);
            t[0] = 255; t[1] = 7; t[2] = (uint8_t)y; t[3] = (uint8_t)x;
        }
    CHECK(pica_tf_decode(PICA_TF_RGBA8, src, sizeof src, 16, 8, out) == 0);
    int ok = 1;
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 16; x++) {
            const uint8_t *o = out + (y * 16 + x) * 4;
            ok &= o[0] == x && o[1] == y && o[2] == 7 && o[3] == 255;
            uint8_t t[4];
            pica_tf_texel(PICA_TF_RGBA8, src, sizeof src, 16, x, y, t);
            ok &= !memcmp(t, o, 4);
        }
    CHECK(ok);
    CHECK(pica_tf_decode(PICA_TF_RGBA8, src, 100, 16, 8, out) == -1);  // short data
    // L4: two texels a byte, the lower nibble first
    uint8_t l4[32];
    for (int i = 0; i < 32; i++)
        l4[i] = (uint8_t)((((2 * i + 1) & 15) << 4) | ((2 * i) & 15));
    uint8_t lo[8 * 8 * 4];
    CHECK(pica_tf_decode(PICA_TF_L4, l4, sizeof l4, 8, 8, lo) == 0);
    ok = 1;
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 8; x++) {
            uint32_t i = pica_morton(x, y), l = (i & 15) * 17;
            ok &= lo[(y * 8 + x) * 4] == l && lo[(y * 8 + x) * 4 + 3] == 255;
        }
    CHECK(ok);
    // ETC1, individual mode: base0 R=0xA G=0x5 B=0x3 (x 17), table0 = 2; base1 all 0, table1 = 0; no flip.
    // every texel index 0 (+a): left half = base0 + 9, right half = 0 + 2.
    uint32_t hi = 0xAu << 28 | 0x5u << 20 | 0x3u << 12 | 2u << 5 | 0u << 2, lo32 = 0;
    // texel (3, 1) gets index 3 (msb 1 lsb 1 => -b): right half, -8 -> clamps to 0
    uint32_t i31 = 3 * 4 + 1;
    lo32 |= 1u << i31 | 1u << (i31 + 16);
    uint8_t etc[8 * 4];  // one 8x8 tile = 4 blocks; fill all four the same
    for (int k = 0; k < 4; k++) {
        uint64_t word = (uint64_t)hi << 32 | lo32;
        memcpy(etc + k * 8, &word, 8);
    }
    uint8_t e[8 * 8 * 4];
    CHECK(pica_tf_decode(PICA_TF_ETC1, etc, sizeof etc, 8, 8, e) == 0);
    CHECK(e[0] == 0xAA + 9 && e[1] == 0x55 + 9 && e[2] == 0x33 + 9 && e[3] == 255);
    const uint8_t *r = e + (0 * 8 + 2) * 4;
    CHECK(r[0] == 2 && r[1] == 2 && r[2] == 2);
    const uint8_t *q = e + (1 * 8 + 3) * 4;
    CHECK(q[0] == 0 && q[1] == 0 && q[2] == 0);
    uint8_t t[4];
    pica_tf_texel(PICA_TF_ETC1, etc, sizeof etc, 8, 7, 5, t);  // block 3, local (3, 1)
    CHECK(!memcmp(t, e + (5 * 8 + 7) * 4, 4) && t[0] == 0);
    // ETC1A4: alpha nibble per texel (column-major index), the colour block after it
    uint8_t ea[16 * 4];
    for (int k = 0; k < 4; k++) {
        uint64_t aw = 0, word = (uint64_t)hi << 32 | lo32;
        for (int i = 0; i < 16; i++)
            aw |= (uint64_t)(i & 15) << (i * 4);
        memcpy(ea + k * 16, &aw, 8);
        memcpy(ea + k * 16 + 8, &word, 8);
    }
    uint8_t a[8 * 8 * 4];
    CHECK(pica_tf_decode(PICA_TF_ETC1A4, ea, sizeof ea, 8, 8, a) == 0);
    CHECK(a[(1 * 8 + 2) * 4 + 3] == (2 * 4 + 1) * 17);  // texel (2, 1): index x*4+y = 9
    CHECK(a[(1 * 8 + 3) * 4 + 0] == 0 && a[0] == 0xAA + 9);
    // differential mode: base 5-bit R=16 dR=-1 -> base1 R=15; table 0 both; all index 0 (+2)
    uint32_t hd = 16u << 27 | 7u << 24 | 2u;  // diff bit, dR = 0b111 = -1
    uint64_t wd = (uint64_t)hd << 32;
    uint8_t ed[32], eo[8 * 8 * 4];
    for (int k = 0; k < 4; k++)
        memcpy(ed + k * 8, &wd, 8);
    CHECK(pica_tf_decode(PICA_TF_ETC1, ed, sizeof ed, 8, 8, eo) == 0);
    CHECK(eo[0] == ((16 << 3) | (16 >> 2)) + 2 && eo[3 * 4] == ((15 << 3) | (15 >> 2)) + 2);
}

static void t_lists(void)
{
    flat f;
    gfxhost_pica *p = make(&f, 1);
    CHECK(p);
    list l = {.n = 0};
    cmd1(&l, 0x100, 0x11223344);
    uint32_t m = 0xAABBCCDD;
    cmd(&l, 0x100, 0x5, 0, &m, 1);  // bytes 0 and 2 only
    const uint32_t burst[4] = {1, 2, 3, 4};
    cmd(&l, 0x110, 0xF, 1, burst, 4);  // consecutive: 0x110..0x113, odd extra (3) -> padded
    const uint32_t same[3] = {7, 8, 9};
    cmd(&l, 0x120, 0xF, 0, same, 3);   // non-consecutive: all to 0x120, the last stays
    cmd1(&l, 0x121, 0x55);
    run(p, &f, &l, 0x20001000);
    CHECK(p->regs[0x100] == 0x11BB33DD);
    CHECK(p->regs[0x110] == 1 && p->regs[0x111] == 2 && p->regs[0x112] == 3 && p->regs[0x113] == 4);
    CHECK(p->regs[0x120] == 9 && p->regs[0x121] == 0x55);
    // an out-of-range register stops the list
    l.n = 0;
    cmd1(&l, 0x130, 1);
    cmd1(&l, 0x400, 1);
    cmd1(&l, 0x131, 1);
    run(p, &f, &l, 0x20001000);
    CHECK(p->regs[0x130] == 1 && p->regs[0x131] == 0);
    // jumps: main -> sub, sub jumps back to the return list
    const uint32_t MAIN = 0x20002000, SUB = 0x20003000, RET = 0x20004000;
    list s = {.n = 0}, r = {.n = 0};
    cmd1(&r, 0x142, 3);
    memcpy(G(&f, RET), r.w, r.n * 4);
    cmd1(&s, 0x141, 2);
    cmd1(&s, PICA_REG_CMDBUF_SIZE0 + 1, r.n * 4 / 8);
    cmd1(&s, PICA_REG_CMDBUF_ADDR0 + 1, RET / 8);
    cmd1(&s, PICA_REG_CMDBUF_JUMP1, 1);
    cmd1(&s, 0x143, 99);  // after the jump: never runs
    memcpy(G(&f, SUB), s.w, s.n * 4);
    l.n = 0;
    cmd1(&l, 0x140, 1);
    cmd1(&l, PICA_REG_CMDBUF_SIZE0, s.n * 4 / 8);
    cmd1(&l, PICA_REG_CMDBUF_ADDR0, SUB / 8);
    cmd1(&l, PICA_REG_CMDBUF_JUMP0, 1);
    cmd1(&l, 0x144, 99);
    memcpy(G(&f, MAIN), l.w, l.n * 4);
    gfxhost_pica_run_list(p, MAIN, l.n * 4);
    CHECK(p->regs[0x140] == 1 && p->regs[0x141] == 2 && p->regs[0x142] == 3 && p->regs[0x143] == 0 && p->regs[0x144] == 0);
    // a list jumping to itself ends
    l.n = 0;
    cmd1(&l, PICA_REG_CMDBUF_SIZE0, 2);
    cmd1(&l, PICA_REG_CMDBUF_ADDR0, 0x20005000 / 8);
    l.n = 0;
    cmd1(&l, PICA_REG_CMDBUF_JUMP0, 1);
    p->regs[PICA_REG_CMDBUF_SIZE0] = 1;
    p->regs[PICA_REG_CMDBUF_ADDR0] = 0x20005000 / 8;
    run(p, &f, &l, 0x20005000);
    CHECK(1);
    // a list cut anywhere and random words never read out of bounds (run under ASan in development)
    uint32_t seed = 1;
    for (int round = 0; round < 200; round++) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < 256; i++) {
            seed = seed * 1103515245u + 12345u;
            uint32_t w = seed;
            if (i & 1)  // headers: registers in range, skip draws and jumps to keep it short
                w = (w & 0xFFF00000u) | (w % 0x200);
            put32(&f, 0x20010000 + i * 4, w);
            n++;
        }
        gfxhost_pica_run_list(p, 0x20010000, (n * 4) - (round % 8) * 4);
    }
    gfxhost_pica_stats st = {.size = sizeof st};
    gfxhost_pica_get_stats(p, &st);
    CHECK(st.lists == 204);
    unmake(p, &f);
}

static void t_units(void)
{
    flat f;
    gfxhost_pica *p = make(&f, 0);
    list l = {.n = 0};
    // float24 uniforms: index 5, two vectors in one burst at the index register (consecutive into data)
    float a[4] = {1, 2, 3, 4}, b[4] = {-1, 0.5f, 8, 16};
    uint32_t wa[3], wb[3];
    pica_pack_f24x4(a, wa);
    pica_pack_f24x4(b, wb);
    uint32_t up[4] = {5, wa[0], wa[1], wa[2]};
    cmd(&l, PICA_REG_VS_BLOCK + PICA_SH_UNIFORM_INDEX, 0xF, 1, up, 4);
    cmd(&l, PICA_REG_VS_BLOCK + PICA_SH_UNIFORM_DATA, 0xF, 0, wb, 3);
    // float32 uniforms: index 9 | wide, words w z y x
    uint32_t wide[5] = {9u | 1u << 31};
    float c[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    for (int k = 0; k < 4; k++)
        memcpy(&wide[1 + k], &c[3 - k], 4);
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_UNIFORM_INDEX, wide[0]);
    cmd(&l, PICA_REG_VS_BLOCK + PICA_SH_UNIFORM_DATA, 0xF, 0, wide + 1, 4);
    // program: mirrored to the geometry unit while COM_MODE bit 0 is clear
    uint32_t code[3] = {0x11111111, 0x22222222, 0x33333333};
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_PROGRAM_INDEX, 10);
    cmd(&l, PICA_REG_VS_BLOCK + PICA_SH_PROGRAM_DATA, 0xF, 0, code, 3);
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_DESC_INDEX, 2);
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_DESC_DATA, 0xABC);
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_BOOL, 0x8001);
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_INT + 2, 0x04030201);
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_ENTRY, 0x12345);
    cmd1(&l, PICA_REG_VS_COM_MODE, 1);  // geometry unit on its own from here
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_PROGRAM_INDEX, 0);
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_PROGRAM_DATA, 0x44444444);
    cmd1(&l, PICA_REG_GS_BLOCK + PICA_SH_PROGRAM_INDEX, 100);
    cmd1(&l, PICA_REG_GS_BLOCK + PICA_SH_PROGRAM_DATA, 0x55555555);
    run(p, &f, &l, 0x20001000);
    CHECK(!memcmp(p->vs.f[5], a, 16) && !memcmp(p->vs.f[6], b, 16) && !memcmp(p->vs.f[9], c, 16));
    CHECK(p->vs.code[10] == 0x11111111 && p->vs.code[12] == 0x33333333 && p->gs.code[11] == 0x22222222);
    CHECK(p->vs.desc[2] == 0xABC && p->gs.desc[2] == 0xABC);
    CHECK(p->vs.code[0] == 0x44444444 && p->gs.code[0] == 0 && p->gs.code[100] == 0x55555555);
    CHECK(p->vs.b == 0x8001 && p->vs.i[2][0] == 1 && p->vs.i[2][3] == 4 && p->vs.entry == 0x345);
    CHECK(p->gs.f[5][0] == 0.0f);  // uniforms are not mirrored
    CHECK(p->vs.code_gen > 0 && p->vs.uniform_gen > 0);
    // the same burst as single writes gives the same unit
    unmake(p, &f);
    p = make(&f, 0);
    l.n = 0;
    cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_UNIFORM_INDEX, 5);
    for (int k = 0; k < 3; k++)
        cmd1(&l, PICA_REG_VS_BLOCK + PICA_SH_UNIFORM_DATA + k, wa[k]);
    run(p, &f, &l, 0x20001000);
    CHECK(!memcmp(p->vs.f[5], a, 16));
    unmake(p, &f);
}

static void t_tables(void)
{
    flat f;
    gfxhost_pica *p = make(&f, 1);
    list l = {.n = 0};
    cmd1(&l, PICA_REG_LIGHT_INDEX, 3u << 8 | 254);
    uint32_t lw[3] = {0x111, 0x222, 0x333};
    cmd(&l, PICA_REG_LIGHT_DATA, 0xF, 0, lw, 3);
    cmd1(&l, PICA_REG_FOG_INDEX, 127);
    cmd1(&l, PICA_REG_FOG_DATA, 0xF0);
    cmd1(&l, PICA_REG_FOG_DATA + 3, 0xF1);
    cmd1(&l, PICA_REG_PROCTEX_INDEX, 4u << 8 | 10);
    cmd1(&l, PICA_REG_PROCTEX_DATA, 0xC0FFEE);
    run(p, &f, &l, 0x20001000);
    CHECK(p->light[3][254] == 0x111 && p->light[3][255] == 0x222 && p->light[3][0] == 0x333);
    CHECK((p->regs[PICA_REG_LIGHT_INDEX] & 0xFF) == 1 && (p->regs[PICA_REG_LIGHT_INDEX] >> 8) == 3);
    CHECK(p->fog[127] == 0xF0 && p->fog[0] == 0xF1 && p->proctex[4][10] == 0xC0FFEE);
    CHECK(p->light_gen == 3 && p->fog_gen == 2 && p->proctex_gen == 1);
    unmake(p, &f);
}

static void setup_input(list *l, uint32_t nattr, uint64_t map)
{
    cmd1(l, PICA_REG_VS_BLOCK + PICA_SH_INPUT_CONFIG, nattr - 1);
    cmd1(l, PICA_REG_VS_NUM_ATTR, nattr - 1);
    cmd1(l, PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_LO, (uint32_t)map);
    cmd1(l, PICA_REG_VS_BLOCK + PICA_SH_INPUT_MAP_HI, (uint32_t)(map >> 32));
}

static void t_vertices(int spans)
{
    flat f;
    gfxhost_pica *p = make(&f, spans);
    rec r = {0};
    pica_sink sink = {.user = &r, .draw = rec_draw};
    pica_set_sink(p, &sink);
    // attributes: 0 = float x3, 1 = ubyte x4, 2 = short x2, 3 = byte x1, 4 = fixed, 5 = not fed (0,0,0,1)
    // input map: attr 0 -> v0, 1 -> v3, 2 -> v1, 3 -> v2, 4 -> v4, 5 -> v5
    const uint32_t BASE = 0x20020000, ARR = 0x100;
    uint32_t fmt = (3u | 2u << 2) | (1u | 3u << 2) << 4 | (2u | 1u << 2) << 8 | (0u | 0u << 2) << 12;
    list l = {.n = 0};
    setup_input(&l, 6, 0x0 | 3u << 4 | 1u << 8 | 2u << 12 | 4u << 16 | 5u << 20);
    cmd1(&l, PICA_REG_ATTR_BASE, BASE >> 3);
    cmd1(&l, PICA_REG_ATTR_FORMAT_LO, fmt);
    cmd1(&l, PICA_REG_ATTR_FORMAT_HI, (1u << 4) << 16 | 5u << 28);  // attr 4 fixed; 6 attributes
    // loader 0: attrs 0, 1, padding (id 12 = 4 bytes), 2 ; loader 1: attr 3 (separate array)
    // layout loader 0: f32x3 @0 (12) | u8x4 @12 (16) | pad -> 20 | s16x2 @20 (24) ; stride 24
    uint32_t c0 = 0u | 1u << 4 | 12u << 8 | 2u << 12;
    uint32_t loader[6] = {ARR, c0, 24u << 16 | 4u << 28, ARR + 0x400, 3u, 2u << 16 | 1u << 28};
    cmd(&l, PICA_REG_ATTR_LOADER, 0xF, 1, loader, 6);
    // the fixed attribute 4 = (5, 6, 7, 8) through the fixed attribute registers
    float fx[4] = {5, 6, 7, 8};
    uint32_t fw[3];
    pica_pack_f24x4(fx, fw);
    cmd1(&l, PICA_REG_FIXED_ATTR_INDEX, 4);
    cmd(&l, PICA_REG_FIXED_ATTR_DATA, 0xF, 0, fw, 3);
    for (uint32_t v = 0; v < 4; v++) {
        uint8_t *b = G(&f, BASE + ARR + v * 24);
        float pos[3] = {(float)v, (float)v + 0.5f, -1.0f};
        memcpy(b, pos, 12);
        b[12] = (uint8_t)(10 + v); b[13] = 20; b[14] = 30; b[15] = 255;
        int16_t s[2] = {(int16_t)(-100 - (int)v), 300};
        memcpy(b + 20, s, 4);
        G(&f, BASE + ARR + 0x400 + v * 2)[0] = (uint8_t)(int8_t)(-5 - (int)v);
    }
    cmd1(&l, PICA_REG_VERTEX_OFFSET, 1);
    cmd1(&l, PICA_REG_VERTEX_COUNT, 3);
    cmd1(&l, PICA_REG_PRIMITIVE_CONFIG, 1u << 8);
    cmd1(&l, PICA_REG_DRAW_ARRAYS, 1);
    // indexed (u16): vertices 3, 0, 2
    const uint16_t idx[3] = {3, 0, 2};
    memcpy(G(&f, BASE + 0x800), idx, 6);
    cmd1(&l, PICA_REG_INDEX_ARRAY, 0x800u | 1u << 31);
    cmd1(&l, PICA_REG_DRAW_ELEMENTS, 1);
    // indexed (u8): vertex 1 then 2
    G(&f, BASE + 0x900)[0] = 1;
    G(&f, BASE + 0x900)[1] = 2;
    cmd1(&l, PICA_REG_INDEX_ARRAY, 0x900);
    cmd1(&l, PICA_REG_VERTEX_COUNT, 2);
    cmd1(&l, PICA_REG_DRAW_ELEMENTS, 1);
    run(p, &f, &l, 0x20001000);
    CHECK(r.n == 3);
    CHECK(r.kind[0] == PICA_DRAW_ARRAYS && r.count[0] == 3 && r.topo[0] == 1);
    int ok = 1;
    for (int d = 0; d < 3; d++) {
        static const uint32_t want[3][3] = {{1, 2, 3}, {3, 0, 2}, {1, 2, 0}};
        uint32_t n = d == 2 ? 2 : 3;
        for (uint32_t k = 0; k < n; k++) {
            uint32_t v = want[d][k];
            pica_vec4 *in = r.inputs[d][k];
            ok &= in[0][0] == (float)v && in[0][1] == v + 0.5f && in[0][2] == -1.0f && in[0][3] == 1.0f;
            ok &= in[3][0] == 10.0f + v && in[3][1] == 20 && in[3][2] == 30 && in[3][3] == 255;
            ok &= in[1][0] == -100.0f - v && in[1][1] == 300 && in[1][2] == 0 && in[1][3] == 1;
            ok &= in[2][0] == -5.0f - v && in[2][1] == 0 && in[2][3] == 1;
            ok &= in[4][0] == 5 && in[4][3] == 8;
            ok &= in[5][0] == 0 && in[5][3] == 1;
        }
    }
    CHECK(ok);
    CHECK((p->regs[PICA_REG_FIXED_ATTR_INDEX] & 0xF) == 5);
    // immediate mode: two attributes a vertex, mapped attr 0 -> v1, attr 1 -> v0; three vertices, then a state write
    r.n = 0;
    l.n = 0;
    setup_input(&l, 2, 1u | 0u << 4);
    cmd1(&l, PICA_REG_PRIMITIVE_CONFIG, 0);
    cmd1(&l, PICA_REG_FIXED_ATTR_INDEX, 0xF);
    for (int v = 0; v < 3; v++) {
        float x[4] = {(float)v, 0, 0, 1}, y[4] = {0, (float)v * 2, 0, 1};
        uint32_t w[6];
        pica_pack_f24x4(x, w);
        pica_pack_f24x4(y, w + 3);
        cmd(&l, PICA_REG_FIXED_ATTR_DATA, 0xF, 0, w, 6);
    }
    cmd1(&l, 0x100, 0);  // any other write draws them
    run(p, &f, &l, 0x20001000);
    CHECK(r.n == 1 && r.kind[0] == PICA_DRAW_IMMEDIATE && r.count[0] == 3);
    CHECK(r.inputs[0][2][1][0] == 2.0f && r.inputs[0][2][0][1] == 4.0f);
    gfxhost_pica_stats st = {.size = sizeof st};
    gfxhost_pica_get_stats(p, &st);
    CHECK(st.draws == 4 && st.vertices == 3 + 3 + 2 + 3);
    unmake(p, &f);
}

static void t_assembly(void)
{
    uint32_t o[64];
    CHECK(pica_assemble(0, 7, o) == 6 && o[5] == 5);
    CHECK(pica_assemble(1, 5, o) == 9);
    const uint32_t strip[9] = {0, 1, 2, 2, 1, 3, 2, 3, 4};
    CHECK(!memcmp(o, strip, sizeof strip));
    CHECK(pica_assemble(2, 4, o) == 6 && o[0] == 0 && o[1] == 1 && o[2] == 2 && o[3] == 0 && o[4] == 2 && o[5] == 3);
    CHECK(pica_assemble(1, 2, o) == 0);
    uint32_t regs[PICA_REGS] = {0};
    regs[PICA_REG_SH_OUTPUT_TOTAL] = 2;
    regs[PICA_REG_SH_OUTPUT_MAP] = 0x03020100;      // o0 = position
    regs[PICA_REG_SH_OUTPUT_MAP + 1] = 0x1F1F0D0C;  // o1.xy = texcoord 0
    pica_outmap om;
    pica_outmap_read(regs, &om);
    CHECK(om.slot[0] == 0 && om.slot[3] == 3 && om.slot[12] == 4 && om.slot[13] == 5 && om.slot[8] == 0xFF);
}

static void t_clip(void)
{
    // vertices: x y z w + one varying
    float a[5] = {0, 0, -0.5f, 1, 0}, b[5] = {1, 0, -0.5f, 1, 1}, c[5] = {0, 1, -0.5f, 1, 2}, out[9 * 5];
    CHECK(pica_clip_triangle(a, b, c, 5, out) == 3 && !memcmp(out, a, sizeof a));
    // c behind the near plane (z > 0): a quad is left
    float c2[5] = {0, 1, 1.5f, 1, 2};
    uint32_t n = pica_clip_triangle(a, b, c2, 5, out);
    CHECK(n == 4);
    int ok = 1;
    for (uint32_t i = 0; i < n; i++)
        ok &= out[i * 5 + 2] <= 1e-6f && out[i * 5 + 2] + out[i * 5 + 3] >= -1e-6f;
    CHECK(ok);
    // the new vertex on a->c2 sits at t = 0.25: varying 0.5
    int found = 0;
    for (uint32_t i = 0; i < n; i++)
        found |= FEQ(out[i * 5 + 4], 0.5f) && FEQ(out[i * 5 + 1], 0.25f);
    CHECK(found);
    // everything behind w
    float d[5] = {0, 0, -0.5f, -1, 0};
    CHECK(pica_clip_triangle(d, d, d, 5, out) == 0);
    // z a rounding error past 0 is held on the plane, not clipped
    float e[5] = {0, 0, 1e-10f, 1, 0};
    CHECK(pica_clip_triangle(e, b, a, 5, out) == 3 && out[2] == 0.0f);
}

static void t_gx(int spans)
{
    flat f;
    gfxhost_pica *p = make(&f, spans);
    // fills: 2, 3 and 4-byte patterns
    gfxhost_pica_memory_fill(p, 0x20030000, 0x20030010, 0xAABB, 2);
    gfxhost_pica_memory_fill(p, 0x20030010, 0x20030020, 0x112233, 3);
    gfxhost_pica_memory_fill(p, 0x20030020, 0x20030030, 0xDEADBEEF, 0);
    CHECK(G(&f, 0x20030000)[0] == 0xBB && G(&f, 0x2003000F)[0] == 0xAA);
    CHECK(G(&f, 0x20030010)[0] == 0x33 && G(&f, 0x20030012)[0] == 0x11 && G(&f, 0x20030013)[0] == 0x33);
    CHECK(G(&f, 0x2003002C)[0] == 0xEF && G(&f, 0x2003002F)[0] == 0xDE && G(&f, 0x20030030)[0] == 0);
    // display transfer: 16x8 tiled RGBA8 -> linear RGB565, unscaled; pixel (x, y): R = x*16, G = y*32, B = 0
    const uint32_t IN = 0x20040000, OUT = 0x20050000;
    for (uint32_t y = 0; y < 8; y++)
        for (uint32_t x = 0; x < 16; x++) {
            uint8_t px[4] = {(uint8_t)(x * 16), (uint8_t)(y * 32), 0, 255};
            pica_cf_encode(PICA_CF_RGBA8, px, G(&f, IN + pica_tiled_offset(x, y, 16, 4)));
        }
    gfxhost_pica_display_transfer(p, IN, OUT, 16 | 8 << 16, 16 | 8 << 16, PICA_CF_RGB565 << 12);
    uint8_t o[4];
    pica_cf_decode(PICA_CF_RGB565, G(&f, OUT + (3 * 16 + 5) * 2), o);
    CHECK(o[0] == (((5 * 16) >> 3) << 3 | ((5 * 16) >> 3) >> 2) && o[1] == (((3 * 32) >> 2) << 2 | ((3 * 32) >> 2) >> 4));
    // flipped: row 0 of the input lands in the output's last row
    gfxhost_pica_display_transfer(p, IN, OUT, 16 | 8 << 16, 16 | 8 << 16, 1 | PICA_CF_RGBA8 << 12);
    pica_cf_decode(PICA_CF_RGBA8, G(&f, OUT + (7 * 16 + 2) * 4), o);
    CHECK(o[0] == 32 && o[1] == 0);
    // 2x2 downscale averages each block (rounded); tiled -> linear RGBA8
    gfxhost_pica_display_transfer(p, IN, OUT, 16 | 8 << 16, 16 | 8 << 16, 2u << 24);
    pica_cf_decode(PICA_CF_RGBA8, G(&f, OUT + (1 * 8 + 3) * 4), o);
    CHECK(o[0] == (96 + 112 + 1) / 2 && o[1] == (64 + 96 + 1) / 2 && o[3] == 255);
    // linear -> tiled round trip
    gfxhost_pica_display_transfer(p, OUT, 0x20060000, 8 | 4 << 16, 8 | 4 << 16, 1u << 1);
    pica_cf_decode(PICA_CF_RGBA8, G(&f, 0x20060000 + pica_tiled_offset(3, 1, 8, 4)), o);
    CHECK(o[0] == (96 + 112 + 1) / 2);
    // texture copy: input lines of 32 bytes with a 16-byte gap, output lines of 48 bytes with a 32-byte gap
    for (uint32_t i = 0; i < 256; i++)
        G(&f, 0x20070000)[i] = (uint8_t)i;
    memset(G(&f, 0x20080000), 0xEE, 256);
    gfxhost_pica_texture_copy(p, 0x20070000, 0x20080000, 96, 2 | 1 << 16, 3 | 2 << 16);
    // input bytes taken: 0-31, 48-79, 96-127; output: 0-47 | gap 32 | 80-127
    CHECK(G(&f, 0x20080000)[0] == 0 && G(&f, 0x20080000)[31] == 31 && G(&f, 0x20080000)[32] == 48);
    CHECK(G(&f, 0x20080000)[47] == 63 && G(&f, 0x20080000)[48] == 0xEE && G(&f, 0x20080000)[79] == 0xEE);
    CHECK(G(&f, 0x20080000)[80] == 64 && G(&f, 0x20080000)[127] == 127 && G(&f, 0x20080000)[128] == 0xEE);
    gfxhost_pica_texture_copy(p, 0x20070000, 0x20090000, 64, 0, 0);
    CHECK(!memcmp(G(&f, 0x20090000), G(&f, 0x20070000), 64));
    // LCD registers
    gfxhost_pica_set_framebuffer(p, 1, 1, 0x18100000, 0, 480, 0x80302);
    gfxhost_pica_fb fb;
    CHECK(gfxhost_pica_framebuffer(p, 1, &fb) == 0 && fb.left == 0x18100000 && fb.active == 1 && fb.stride == 480);
    gfxhost_pica_write_ext(p, 0x400000 + 0x400 + 0x68, 0x18000000);
    gfxhost_pica_write_ext(p, 0x400000 + 0x400 + 0x78, 0);
    CHECK(gfxhost_pica_framebuffer(p, 0, &fb) == 0 && fb.left == 0x18000000);
    CHECK(gfxhost_pica_read_ext(p, 0x400000 + 0x400 + 0x68) == 0x18000000 && gfxhost_pica_read_ext(p, 0x100) == 0);
    CHECK(gfxhost_pica_framebuffer(p, 2, &fb) == -1);
    gfxhost_pica_stats st = {.size = sizeof st};
    gfxhost_pica_get_stats(p, &st);
    CHECK(st.fills == 3 && st.transfers == 4 && st.copies == 2);
    unmake(p, &f);
}

static void t_tex_unit(void)
{
    uint32_t regs[PICA_REGS] = {0};
    regs[PICA_REG_TEXTURE_CONFIG] = 0x5;
    regs[0x082] = 64 | 128u << 16;
    regs[0x085] = 0x18200000 >> 3;
    regs[0x08E] = PICA_TF_ETC1;
    regs[0x084] = 3u << 16;
    regs[0x09A] = 8 | 8u << 16;
    regs[0x09E] = PICA_TF_LA4;
    pica_tex_unit t;
    pica_tex_unit_read(regs, 0, &t);
    CHECK(t.enabled && t.width == 128 && t.height == 64 && t.addr == 0x18200000 && t.format == PICA_TF_ETC1 && t.levels == 4);
    pica_tex_unit_read(regs, 2, &t);
    CHECK(t.enabled && t.width == 8 && t.format == PICA_TF_LA4);
    pica_tex_unit_read(regs, 1, &t);
    CHECK(!t.enabled);
}

// ---- shaders (G2) -----------------------------------------------------------------------------------------------
static pica_unit g_u;
static pica_sh_prog *g_p;
static pica_sh_state g_s;
#define D0 sh_desc(0xF, SW_XYZW, 0, SW_XYZW, 0, SW_XYZW, 0)

static void sh_load(const uint32_t *code, uint32_t n)
{
    for (uint32_t i = 0; i < PICA_PROGRAM_WORDS; i++)
        g_u.code[i] = i < n ? code[i] : SH_END;
    pica_sh_decode(g_u.code, g_u.desc, g_p);
}
static void sh_go(void) { pica_sh_run(&g_u, g_p, &g_s); }
static void set4(float *v, float x, float y, float z, float w) { v[0] = x, v[1] = y, v[2] = z, v[3] = w; }
static int is4(const float *v, float x, float y, float z, float w)
{
    return FEQ(v[0], x) && FEQ(v[1], y) && FEQ(v[2], z) && FEQ(v[3], w);
}

static void t_sh_decode(void)
{
    // mov o0, v0 as an assembler writes it
    pica_sh_prog *p = g_p;
    uint32_t code[PICA_PROGRAM_WORDS] = {0}, desc[PICA_DESC_WORDS] = {0};
    for (uint32_t i = 0; i < PICA_PROGRAM_WORDS; i++) code[i] = SH_END;
    code[0] = 0x13u << 26;
    code[1] = 0x2Fu << 26;                                    // CMP with the first mode's low bit set
    code[2] = sh_mad(1, 3, 1, 2, 0x25, 2, 5);                 // madi o3, v1, v2, c5[a0.y]
    code[3] = sh_mad(0, 0x12, 1, 0x30, 4, 1, 6);              // mad r2, v1, c16[a0.x], v4
    code[4] = sh_opi(PICA_SH_DPHI, 0x11, 7, 0x22, 3, 9);      // dphi r1, v7, c2[aL]
    code[5] = sh_flow(PICA_SH_LOOP, 2, 0x123, 0);
    desc[5] = sh_desc(0x9, SW(3, 2, 1, 0), 1, SW(0, 0, 0, 0), 0, SW(1, 1, 2, 2), 1);
    pica_sh_decode(code, desc, p);
    CHECK(p->ops[0].op == PICA_SH_MOV && p->ops[0].dst == 0 && p->ops[0].src[0].reg == 0 && p->ops[0].nsrc == 1);
    CHECK(p->ops[1].op == PICA_SH_CMP && p->ops[1].nsrc == 2);
    const pica_sh_op *m = &p->ops[2];
    CHECK(m->op == PICA_SH_MADI && m->dst == 3 && m->src[0].reg == 1 && m->src[1].reg == 2 && m->src[2].reg == 0x25);
    CHECK(m->src[2].idx == 2 && m->src[1].idx == 0 && m->mask == 0x9 && m->src[0].neg && !m->src[1].neg && m->src[2].neg);
    CHECK(m->src[0].swz[0] == 3 && m->src[0].swz[3] == 0 && m->src[2].swz[0] == 1 && m->src[2].swz[3] == 2);
    CHECK(p->ops[3].op == PICA_SH_MAD && p->ops[3].dst == 0x12 && p->ops[3].src[1].reg == 0x30 && p->ops[3].src[1].idx == 1);
    CHECK(p->ops[4].op == PICA_SH_DPHI && p->ops[4].src[0].reg == 7 && p->ops[4].src[1].reg == 0x22 && p->ops[4].src[1].idx == 3);
    CHECK(pica_sh_is_flow(p->ops[5].op) && pica_sh_flow_dst(p->ops[5].word) == 0x123 && !pica_sh_is_flow(PICA_SH_END));
    CHECK((p->inputs & 0x97) == 0x97 && (p->outputs & 0x9) == 0x9 && (p->temps & 0x6) == 0x6);
    uint64_t h = p->hash;
    desc[127] ^= 1;
    CHECK(pica_sh_hash(code, desc) != h);
}

static void t_sh_arith(void)
{
    memset(&g_u, 0, sizeof g_u);
    memset(&g_s, 0, sizeof g_s);
    g_u.desc[0] = D0;
    g_u.desc[1] = sh_desc(0xF, SW(3, 2, 1, 0), 1, SW_XYZW, 0, SW_XYZW, 0);   // src1 .wzyx negated
    g_u.desc[2] = sh_desc(0x4, SW_XYZW, 0, SW_XYZW, 0, SW_XYZW, 0);          // writes y only
    g_u.desc[3] = sh_desc(0x8, SW_XYZW, 0, SW_XYZW, 0, SW_XYZW, 0);          // writes x only
    set4(g_s.in[0], 1, 2, 3, 4);
    set4(g_s.in[1], 5, 6, 7, 8);
    set4(g_s.in[2], 1, -10, 0, 0);
    set4(g_s.in[3], 0, 0, 0, 0);
    set4(g_s.in[4], 4, 0, 0, 0);
    set4(g_s.in[5], 1.5f, -1.5f, 2, -0.25f);
    set4(g_s.in[6], -1, 200, 0, 2);
    set4(g_u.f[4], 3, 3, 3, 3);
    set4(g_u.f[5], 9, 9, 9, 9);
    set4(g_u.f[7], INFINITY, INFINITY, 1, 1);
    const uint32_t code[] = {
        sh_op(PICA_SH_ADD, 0, 0, 1, 0, 0),                 // o0 = v0 + v1
        sh_op(PICA_SH_MUL, 1, 0, 1, 0, 0),                 // o1 = v0 * v1
        sh_op(PICA_SH_DP3, 2, 0, 1, 0, 0),                 // o2 = 38
        sh_op(PICA_SH_DP4, 3, 0, 1, 0, 0),                 // o3 = 70
        sh_op(PICA_SH_DPH, 4, 0, 1, 0, 0),                 // o4 = 38 + 8
        sh_op(PICA_SH_DST, 5, 0, 1, 0, 0),                 // o5 = (1, 12, 3, 8)
        sh_op(PICA_SH_MOV, 6, 0, 0, 0, 1),                 // o6 = -v0.wzyx
        sh_op(PICA_SH_MOV, 7, 0, 0, 0, 2),                 // o7.y = 2
        sh_op(PICA_SH_MOV, 8, 0x1F, 0, 0, 0),              // o8 = r15 = (0, 0, 0, 1) unwritten
        sh_op(PICA_SH_MOVA, 0, 2, 0, 0, 0),                // a0.x = 1, a0.y = -10
        sh_op(PICA_SH_MOV, 9, 0x24, 0, 1, 0),              // o9 = c[4 + a0.x] = c5
        sh_op(PICA_SH_MOV, 10, 0x24, 0, 2, 0),             // o10 = c[4 - 10]: out of range, 0
        sh_op(PICA_SH_MUL, 11, 0x27, 3, 0, 0),             // o11 = c7 * 0: inf * 0 = 0
        sh_op(PICA_SH_FLR, 12, 5, 0, 0, 0),                // o12 = (1, -2, 2, -1)
        sh_op(PICA_SH_RCP, 13, 4, 0, 0, 3),                // o13.x = 1/4
        sh_op(PICA_SH_RSQ, 13, 4, 0, 0, 2),                // o13.y = 1/2
        sh_op(PICA_SH_LITP, 14, 6, 0, 0, 0),               // o14 = (0, 127.9961, 0, 2), cond = (0, 1)
        sh_op(PICA_SH_EX2, 15, 0x24, 0, 0, 3),             // o15.x = 2^3
        sh_op(PICA_SH_LG2, 15, 1, 0, 0, 2),                // o15.y = log2 5
        SH_END,
    };
    sh_load(code, sizeof code / 4);
    sh_go();
    CHECK(is4(g_s.out[0], 6, 8, 10, 12) && is4(g_s.out[1], 5, 12, 21, 32));
    CHECK(is4(g_s.out[2], 38, 38, 38, 38) && is4(g_s.out[3], 70, 70, 70, 70) && is4(g_s.out[4], 46, 46, 46, 46));
    CHECK(is4(g_s.out[5], 1, 12, 3, 8) && is4(g_s.out[6], -4, -3, -2, -1) && is4(g_s.out[7], 0, 2, 0, 0));
    CHECK(is4(g_s.out[8], 0, 0, 0, 1) && g_s.a[0] == 1 && g_s.a[1] == -10);
    CHECK(is4(g_s.out[9], 9, 9, 9, 9) && is4(g_s.out[10], 0, 0, 0, 0) && is4(g_s.out[11], 0, 0, 0, 0));
    CHECK(is4(g_s.out[12], 1, -2, 2, -1) && FEQ(g_s.out[13][0], 0.25f) && FEQ(g_s.out[13][1], 0.5f));
    CHECK(is4(g_s.out[14], 0, 127.9961f, 0, 2) && g_s.cond[0] == 0 && g_s.cond[1] == 1);
    CHECK(FEQ(g_s.out[15][0], 8.0f) && FEQ(g_s.out[15][1], log2f(5)));

    // the inverted forms, multiply-add, compares, min / max and NaN
    set4(g_s.in[7], NAN, 0, 1, 2);
    set4(g_u.f[0], 1, 1, 5, 5);
    set4(g_u.f[1], 0, 0, 0, NAN);
    set4(g_u.f[2], 10, 20, 30, 40);
    const uint32_t code2[] = {
        sh_opi(PICA_SH_DPHI, 0, 0, 0x21, 0, 0),            // o0 = dot3(v0, c1) + c1.w = NaN
        sh_opi(PICA_SH_SGEI, 1, 0, 0x20, 0, 0),            // o1 = v0 >= c0 = (1, 1, 0, 0)
        sh_opi(PICA_SH_SLTI, 2, 0, 0x20, 0, 0),            // o2 = (0, 0, 1, 1)
        sh_opi(PICA_SH_DSTI, 3, 0, 0x22, 0, 0),            // o3 = (1, 2 * 20, 3, 40)
        sh_mad(0, 4, 0, 0x22, 1, 0, 0),                    // o4 = v0 * c2 + v1
        sh_mad(1, 5, 0, 1, 0x22, 0, 0),                    // o5 = v0 * v1 + c2
        sh_op(PICA_SH_MAX, 6, 7, 3, 0, 0),                 // o6 = max(NaN, 0) = 0, ...
        sh_op(PICA_SH_MAX, 7, 3, 7, 0, 0),                 // o7 = max(0, NaN) = NaN
        sh_op(PICA_SH_MIN, 8, 0, 1, 0, 0),                 // o8 = v0
        sh_cmp(0, 5, 0, 1, 0, 0),                          // cond.x = 1 == 5, cond.y = 2 >= 6
        SH_END,
    };
    sh_load(code2, sizeof code2 / 4);
    sh_go();
    CHECK(isnan(g_s.out[0][0]) && is4(g_s.out[1], 1, 1, 0, 0) && is4(g_s.out[2], 0, 0, 1, 1));
    CHECK(is4(g_s.out[3], 1, 40, 3, 40) && is4(g_s.out[4], 15, 46, 97, 168) && is4(g_s.out[5], 15, 32, 51, 72));
    CHECK(g_s.out[6][0] == 0 && isnan(g_s.out[7][0]) && is4(g_s.out[8], 1, 2, 3, 4));
    CHECK(g_s.cond[0] == 0 && g_s.cond[1] == 0);
}

typedef struct tri_rec { uint32_t n; float x[8][3]; } tri_rec;
static void on_tri(void *user, const pica_vec4 tri[3][PICA_OUTPUTS])
{
    tri_rec *r = user;
    if (r->n < 8)
        for (int v = 0; v < 3; v++) r->x[r->n][v] = tri[v][0][0];
    r->n++;
}

static void t_sh_flow(void)
{
    memset(&g_u, 0, sizeof g_u);
    memset(&g_s, 0, sizeof g_s);
    g_u.desc[0] = D0;
    set4(g_s.in[0], 1, 2, 3, 4);
    set4(g_s.in[1], 5, 6, 7, 8);
    // call: the subroutine's two words run, not the word after them, then on after the call
    {
        uint32_t code[16] = {0};
        for (int i = 0; i < 16; i++) code[i] = SH_END;
        code[0] = sh_flow(PICA_SH_CALL, 0, 10, 2);
        code[1] = sh_op(PICA_SH_MOV, 0, 0, 0, 0, 0);
        code[2] = SH_END;
        code[10] = sh_op(PICA_SH_ADD, 1, 0, 0, 0, 0);
        code[11] = sh_op(PICA_SH_MOV, 2, 1, 0, 0, 0);
        code[12] = sh_op(PICA_SH_MOV, 3, 0, 0, 0, 0);
        sh_load(code, 16);
        sh_go();
        CHECK(is4(g_s.out[0], 1, 2, 3, 4) && is4(g_s.out[1], 2, 4, 6, 8) && is4(g_s.out[2], 5, 6, 7, 8));
        CHECK(is4(g_s.out[3], 0, 0, 0, 0));
    }
    // ifu: the body when the bool is set, else the else block; then on after both
    for (int b = 0; b < 2; b++) {
        const uint32_t code[] = {
            sh_flow(PICA_SH_IFU, 3, 3, 2), sh_op(PICA_SH_MOV, 0, 0, 0, 0, 0), sh_op(PICA_SH_MOV, 1, 0, 0, 0, 0),
            sh_op(PICA_SH_MOV, 2, 0, 0, 0, 0), sh_op(PICA_SH_MOV, 3, 0, 0, 0, 0), sh_op(PICA_SH_MOV, 4, 1, 0, 0, 0),
            SH_END,
        };
        g_u.b = (uint16_t)(b << 3);
        sh_load(code, sizeof code / 4);
        sh_go();
        CHECK((g_s.out[0][0] == 1) == b && (g_s.out[1][0] == 1) == b && (g_s.out[2][0] == 1) == !b);
        CHECK((g_s.out[3][0] == 1) == !b && g_s.out[4][0] == 5);
    }
    // callu / callc / ifc / jmpc on conditions; jmpu both ways
    {
        const uint32_t code[] = {
            sh_cmp(0, 1, 0, 1, 0, 0),                                  // cond = (1 == 5, 2 != 6) = (0, 1)
            sh_flow(PICA_SH_CALLC, sh_cond(0, 1, 1), 20, 1),           // !x && y: taken
            sh_flow(PICA_SH_CALLC, sh_cond(1, 0, 0), 21, 1),           // x || !y: not taken
            sh_flow(PICA_SH_CALLU, 5, 22, 1),                          // b5 set: taken
            sh_flow(PICA_SH_CALLU, 6, 23, 1),                          // b6 clear: not taken
            sh_flow(PICA_SH_JMPU, 5, 7, 0),                            // b5 set, count bit 0 clear: jump to 7
            sh_op(PICA_SH_MOV, 5, 0, 0, 0, 0),                         // (skipped)
            sh_flow(PICA_SH_JMPU, 6, 9, 1),                            // b6 clear, count bit 0 set: jump to 9
            sh_op(PICA_SH_MOV, 6, 0, 0, 0, 0),                         // (skipped)
            sh_flow(PICA_SH_JMPC, sh_cond(1, 1, 2), 11, 0),            // x == 1? no: on
            sh_op(PICA_SH_MOV, 7, 0, 0, 0, 0),                         // runs
            sh_flow(PICA_SH_IFC, sh_cond(0, 0, 3), 13, 1),             // y == 0? no: the else block 13
            sh_op(PICA_SH_MOV, 8, 0, 0, 0, 0),                         // (the body: skipped)
            sh_op(PICA_SH_MOV, 9, 0, 0, 0, 0),                         // the else block
            SH_END,
        };
        uint32_t full[32];
        for (int i = 0; i < 32; i++) full[i] = SH_END;
        memcpy(full, code, sizeof code);
        full[20] = sh_op(PICA_SH_MOV, 0, 0, 0, 0, 0);
        full[21] = sh_op(PICA_SH_MOV, 1, 0, 0, 0, 0);
        full[22] = sh_op(PICA_SH_MOV, 2, 0, 0, 0, 0);
        full[23] = sh_op(PICA_SH_MOV, 3, 0, 0, 0, 0);
        g_u.b = 1 << 5;
        sh_load(full, 32);
        sh_go();
        CHECK(g_s.out[0][0] == 1 && g_s.out[1][0] == 0 && g_s.out[2][0] == 1 && g_s.out[3][0] == 0);
        CHECK(g_s.out[5][0] == 0 && g_s.out[6][0] == 0 && g_s.out[7][0] == 1 && g_s.out[8][0] == 0 && g_s.out[9][0] == 1);
    }
    // loop: i0 = (3 more times, aL from 1, step 2): r0 += c[aL] for aL = 1, 3, 5, 7
    {
        for (int i = 0; i < 8; i++) set4(g_u.f[i], (float)(1 << i), 0, 0, 0);
        g_u.i[0][0] = 3, g_u.i[0][1] = 1, g_u.i[0][2] = 2;
        const uint32_t code[] = {
            sh_flow(PICA_SH_LOOP, 0, 1, 0), sh_op(PICA_SH_ADD, 0x10, 0x20, 0x10, 3, 0), sh_op(PICA_SH_MOV, 0, 0x10, 0, 0, 0),
            SH_END,
        };
        sh_load(code, sizeof code / 4);
        sh_go();
        CHECK(g_s.out[0][0] == 2 + 8 + 32 + 128 && g_s.out[0][3] == 1 && g_s.a[2] == 9);
        // a negative step, and break: out of the loop after the first time round
        g_u.i[1][0] = 5, g_u.i[1][1] = 7, g_u.i[1][2] = (uint8_t)-1;
        const uint32_t code2[] = {
            sh_flow(PICA_SH_LOOP, 1, 2, 0), sh_op(PICA_SH_ADD, 0x10, 0x20, 0x10, 3, 0),
            sh_flow(PICA_SH_BREAKC, sh_cond(0, 0, 2), 0, 0),     // !cond.x: breaks
            sh_op(PICA_SH_MOV, 0, 0x10, 0, 0, 0), SH_END,
        };
        sh_load(code2, sizeof code2 / 4);
        sh_go();
        CHECK(g_s.out[0][0] == 128 && g_s.a[2] == 7);
        const uint32_t code3[] = {
            sh_flow(PICA_SH_LOOP, 1, 2, 0), sh_op(PICA_SH_ADD, 0x10, 0x20, 0x10, 3, 0),
            sh_flow(PICA_SH_BREAKC, sh_cond(1, 1, 2), 0, 0),     // cond.x: never
            sh_op(PICA_SH_MOV, 0, 0x10, 0, 0, 0), SH_END,
        };
        sh_load(code3, sizeof code3 / 4);
        sh_go();
        CHECK(g_s.out[0][0] == 128 + 64 + 32 + 16 + 8 + 4 && g_s.a[2] == 1);
    }
    // a program that never ends stops at the budget; one that calls itself drops calls past the block stack
    {
        const uint32_t code[] = {sh_flow(PICA_SH_JMPU, 0, 0, 1), SH_END};   // b0 clear, inverted: always back to 0
        g_u.b = 0;
        sh_load(code, 2);
        sh_go();
        CHECK(g_s.steps == PICA_SH_BUDGET);
        const uint32_t code2[] = {sh_flow(PICA_SH_CALL, 0, 0, 1), SH_END};
        sh_load(code2, 2);
        sh_go();
        CHECK(g_s.steps == PICA_SH_BUDGET && g_s.nblocks == PICA_SH_BLOCKS);
    }
    // geometry: three emits, the third completing a triangle; a NOP between
    {
        tri_rec rec = {0};
        set4(g_s.in[2], 9, 9, 9, 9);
        const uint32_t code[] = {
            sh_setemit(0, 0), sh_op(PICA_SH_MOV, 0, 0, 0, 0, 0), SH_EMIT, sh_setemit(1, 0),
            sh_op(PICA_SH_MOV, 0, 1, 0, 0, 0), SH_EMIT, SH_NOP, sh_setemit(2, 1), sh_op(PICA_SH_MOV, 0, 2, 0, 0, 0), SH_EMIT,
            sh_setemit(0, 1), sh_op(PICA_SH_MOV, 0, 1, 0, 0, 0), SH_EMIT, SH_END,
        };
        g_s.emit = on_tri, g_s.emit_user = &rec;
        sh_load(code, sizeof code / 4);
        sh_go();
        CHECK(rec.n == 2 && rec.x[0][0] == 1 && rec.x[0][1] == 5 && rec.x[0][2] == 9);
        CHECK(rec.x[1][0] == 5 && rec.x[1][1] == 5 && rec.x[1][2] == 9);
        g_s.emit = NULL;
    }
}

static void t_sh_glsl(void)
{
    memset(&g_u, 0, sizeof g_u);
    g_u.desc[0] = D0;
    char err[160], *text = NULL;
    uint32_t insts = 0;
    pica_outmap om;
    memset(&om, 0xFF, sizeof om);
    om.slot[0] = 0, om.slot[1] = 1, om.slot[2] = 2, om.slot[3] = 3, om.slot[8] = 4 << 2;
    pica_sh_glsl_cfg vs = {.mode = PICA_SH_GLSL_VS, .set = 0, .binding = 3, .outmap = &om};
    pica_sh_glsl_cfg cs = {.mode = PICA_SH_GLSL_CS, .set = 0, .binding = 0};
    // straight code: no dispatcher; reads v0 and v5
    const uint32_t straight[] = {sh_op(PICA_SH_ADD, 0, 0, 5, 0, 0), sh_op(PICA_SH_MOV, 4, 0x21, 0, 1, 0), SH_END};
    sh_load(straight, 3);
    CHECK(pica_sh_glsl(g_p, 0, &vs, &text, &insts, err, sizeof err) == 0 && text && insts == 3);
    if (text) {
        CHECK(!strstr(text, "switch (pc)") && strstr(text, "layout(location = 0) in vec4 pica_attr0;"));
        CHECK(strstr(text, "layout(location = 5) in vec4 pica_attr5;") && !strstr(text, "pica_attr1;"));
        CHECK(strstr(text, "binding = 3) uniform PicaShUniforms") && strstr(text, "uniform_at(1 + address.x)"));
        CHECK(strstr(text, "pica_sem[2] = vec4(outputs[4].x, 1.0, 1.0, 1.0);"));
        CHECK(strstr(text, "gl_Position = vec4(pica_pos.xy, -pica_pos.z, pica_pos.w);"));
        CHECK(strstr(text, "roundEven(win * 16.0) / 16.0") && strstr(text, "noperspective out float pica_depth"));
        free(text);
    }
    // flow: the dispatcher; the compute form
    const uint32_t flowing[] = {sh_flow(PICA_SH_CALL, 0, 3, 1), sh_op(PICA_SH_MOV, 0, 0, 0, 0, 0), SH_END,
                                sh_op(PICA_SH_MOV, 1, 0, 0, 0, 0), SH_END};
    sh_load(flowing, 5);
    CHECK(pica_sh_glsl(g_p, 0, &cs, &text, &insts, err, sizeof err) == 0 && text && insts == 4);
    if (text) {
        CHECK(strstr(text, "switch (pc)") && strstr(text, "pc = enter(3u, 1u, 1u);") && strstr(text, "local_size_x = 64"));
        CHECK(strstr(text, "vec4 v0 = sh_in[pica_base + 0u];") && strstr(text, "sh_out[pica_base + i] = outputs[i];"));
        free(text);
    }
    // a subroutine's end goes back to its caller: the words after it are not reached
    {
        uint32_t *code = calloc(PICA_PROGRAM_WORDS, 4);
        for (uint32_t i = 0; i < PICA_PROGRAM_WORDS; i++) code[i] = sh_op(PICA_SH_ADD, 0, 0, 0, 0, 0);
        code[0] = sh_flow(PICA_SH_CALL, 0, 100, 2), code[1] = SH_END;
        sh_load(code, PICA_PROGRAM_WORDS);
        CHECK(pica_sh_glsl(g_p, 0, &cs, &text, &insts, err, sizeof err) == 0 && insts == 4);
        free(text);
        // too long: no END in 4096 words of arithmetic
        code[0] = code[1] = sh_op(PICA_SH_ADD, 0, 0, 0, 0, 0);
        sh_load(code, PICA_PROGRAM_WORDS);
        CHECK(pica_sh_glsl(g_p, 0, &cs, &text, &insts, err, sizeof err) == -1 && !text && insts == PICA_PROGRAM_WORDS);
        CHECK(strstr(err, "reachable instructions") != NULL);
        free(code);
    }
    // random programs: the interpreter ends inside the budget, the translation is the same twice
    sh_rng r = {12345};
    pica_sh_state st;
    memset(&st, 0, sizeof st);
    uint32_t translated = 0;
    for (int n = 0; n < 200; n++) {
        sh_rand_program(&r, 8 + sh_below(&r, 56), 1, g_u.code, g_u.desc);
        sh_rand_uniforms(&r, &g_u);
        g_u.entry = sh_below(&r, 4);
        pica_sh_decode(g_u.code, g_u.desc, g_p);
        for (int k = 0; k < 16; k++) for (int c = 0; c < 4; c++) st.in[k][c] = sh_value(&r);
        pica_sh_run(&g_u, g_p, &st);
        CHECK(st.steps <= PICA_SH_BUDGET);
        char *a = NULL, *b = NULL;
        int ra = pica_sh_glsl(g_p, g_u.entry, &cs, &a, NULL, err, sizeof err);
        int rb = pica_sh_glsl(g_p, g_u.entry, &cs, &b, NULL, err, sizeof err);
        CHECK(ra == rb && (ra != 0 || (a && b && !strcmp(a, b))));
        translated += ra == 0;
        if (ra) fprintf(stderr, "random program %d: %s\n", n, err);
        free(a);
        free(b);
    }
    CHECK(translated == 200);
}

static void t_sh_ubo(void)
{
    memset(&g_u, 0, sizeof g_u);
    set4(g_u.f[95], 1, 2, 3, 4);
    g_u.i[3][0] = 7, g_u.i[3][1] = 200, g_u.i[3][2] = 0xFE;
    g_u.b = 0x8001;
    uint8_t ubo[PICA_SH_UBO_SIZE];
    pica_sh_ubo(&g_u, 33, ubo);
    float f[4];
    int32_t iv[4];
    uint32_t fl[4];
    memcpy(f, ubo + 95 * 16, 16);
    memcpy(iv, ubo + 96 * 16 + 3 * 16, 16);
    memcpy(fl, ubo + 96 * 16 + 64, 16);
    CHECK(is4(f, 1, 2, 3, 4) && iv[0] == 7 && iv[1] == 200 && iv[2] == -2 && fl[0] == 0x8001 && fl[1] == 33);
}

int main(void)
{
    gfxhost_pica_desc bad = {.size = sizeof bad};
    CHECK(gfxhost_pica_create(&bad) == NULL && gfxhost_pica_create(NULL) == NULL);
    t_float24();
    t_formats();
    t_textures();
    t_lists();
    t_units();
    t_tables();
    t_vertices(1);
    t_vertices(0);
    t_assembly();
    t_clip();
    t_gx(1);
    t_gx(0);
    t_tex_unit();
    g_p = malloc(sizeof *g_p);
    if (!g_p) {
        fprintf(stderr, "t_core_pica: no memory\n");
        return 1;
    }
    t_sh_decode();
    t_sh_arith();
    t_sh_flow();
    t_sh_glsl();
    t_sh_ubo();
    free(g_p);
    if (fails) {
        fprintf(stderr, "t_core_pica: %d failure(s)\n", fails);
        return 1;
    }
    printf("t_core_pica: PASS\n");
    return 0;
}
