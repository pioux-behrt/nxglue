// tests/util/mx.h: the few Maxwell (SM 5.x) words the capture tests and nvnscript need, hand-encoded to the field
// layout our translator decodes (src/nvn/maxwell/translate.c emit_insn: the masks and bit fields cited per
// helper). Test-only, no game code; the full emitter is CONTRACTS §7 (tests/util/mxemit, M1b). Moved here from
// tests/capture/ with C1: nvnscript's `shader` statement names its blobs (nvnscript.h).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <string.h>

#define MX_RZ 0xffull
#define MX_PT (7ull << 16)  // predicate PT, not negated (bits 16-19)
#define MX_CTRL 0x001f8000fc0007e0ull  // a scheduling word (every 4th word; the translator skips them)
// ALD / AST (LD / ST attribute, 0xefd8 / 0xeff0): reg bits 0-7, index reg 8-15 (RZ), addr 20-29, count-1 47-48
static inline uint64_t mx_ald(int d, uint32_t addr, int n) { return 0xefd8000000000000ull | (uint64_t)(n - 1) << 47 | (uint64_t)addr << 20 | MX_PT | MX_RZ << 8 | (uint64_t)d; }
static inline uint64_t mx_ast(int s, uint32_t addr, int n) { return 0xeff0000000000000ull | (uint64_t)(n - 1) << 47 | (uint64_t)addr << 20 | MX_PT | MX_RZ << 8 | (uint64_t)s; }
// IPA (0xe0.., mask 0xff0000400000ff00): d 0-7, RZ 8-15, multiplier reg 20-27, addr 28-37, mode 54-55 (3: plain)
static inline uint64_t mx_ipa(int d, uint32_t addr) { return 0xe000000000000000ull | 3ull << 54 | (uint64_t)addr << 28 | MX_RZ << 20 | MX_RZ << 8 | MX_PT | (uint64_t)d; }
// MOV32I (0x010..): d 0-7, imm 20-51
static inline uint64_t mx_mov32i(int d, uint32_t imm) { return 0x0100000000000000ull | (uint64_t)imm << 20 | 0xfull << 12 | MX_PT | (uint64_t)d; }
// TEXS (0xd.., mask 0xf6..; bit 59 set: 32-bit results, clear: .F16 pairs): d0 0-7, a 8-15, b 20-27, d1 28-35, index 36-48 (handle at c[index * 4]: slot
// (index * 4 - 0x20) / 8), mask select 50-52, info 53-56 (1: 2D, coordinates a, b). d1 != RZ, msel 4: rgba into
// d0, d0 + 1, d1, d1 + 1 (translate.c emit_texs)
static inline uint64_t mx_texs_2d(int d0, int d1, int a, int b, uint32_t index) {
    return 0xd000000000000000ull | 1ull << 59 | 1ull << 53 | 4ull << 50 | (uint64_t)index << 36 | (uint64_t)d1 << 28 | (uint64_t)b << 20 | MX_PT |
           (uint64_t)a << 8 | (uint64_t)d0;
}
// STG.E.32 (0xeed8.., mask 0xfff8; size 48-50: 4 = 32 bits, wide (64-bit address in a, a + 1) 45): value reg 0-7,
// address reg 8-15, signed offset 20-43
static inline uint64_t mx_stg32(int s, int a, int32_t off) {
    return 0xeed8000000000000ull | 4ull << 48 | 1ull << 45 | ((uint64_t)(uint32_t)off & 0xFFFFFF) << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)s;
}
// LOP32I (0x04.., mask 0xfc..): d 0-7, a 8-15, imm32 20-51, op 53-54 (0 AND), invert a 55 / imm 56 (clear)
static inline uint64_t mx_and32i(int d, int a, uint32_t imm) { return 0x0400000000000000ull | (uint64_t)imm << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
// SHL / SHR immediate (0x3848.. / 0x3828.., mask 0xfef8): d 0-7, a 8-15, imm 20-38, wrap 39 (clear), SHR signed 48
// (clear: logical)
static inline uint64_t mx_shl(int d, int a, uint32_t n) { return 0x3848000000000000ull | (uint64_t)n << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
static inline uint64_t mx_shr(int d, int a, uint32_t n) { return 0x3828000000000000ull | (uint64_t)n << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
// I2F register (0x5cb8.., mask 0xfff8): d 0-7, b 20-27, destination format 8-9 (2: F32), source size 10-11 (2: 32
// bits), signed 13 (clear: u32), byte select 41-42 (0)
static inline uint64_t mx_i2f_u32(int d, int b) { return 0x5cb8000000000000ull | 2ull << 10 | 2ull << 8 | (uint64_t)b << 20 | MX_PT | MX_RZ << 8 | (uint64_t)d; }
// FMUL32I (0x1e.., mask 0xff..): d 0-7, a 8-15, imm32 20-51 (the float's bits), saturate 55 (clear)
static inline uint64_t mx_fmul32i(int d, int a, uint32_t f) { return 0x1e00000000000000ull | (uint64_t)f << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
// FADD32I (0x08.., mask 0xfc..): d 0-7, a 8-15, imm32 20-51, the negate / abs bits 53, 54, 56, 57 (clear)
static inline uint64_t mx_fadd32i(int d, int a, uint32_t f) { return 0x0800000000000000ull | (uint64_t)f << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
static inline uint64_t mx_exit(void) { return 0xe30000000007000full; }
static inline uint64_t mx_bra_self(void) { return 0xe2400fffff87000full; }  // BRA -8: the padding the translator stops at

// code with a scheduling word before every three instructions, ended by BRA self; returns the words written
static inline int mx_code(uint64_t *w, const uint64_t *insn, int n) {
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (k % 4 == 0) w[k++] = MX_CTRL;
        w[k++] = insn[i];
    }
    if (k % 4 == 0) w[k++] = MX_CTRL;
    w[k++] = mx_bra_self();
    while (k % 4) w[k++] = 0;
    return k;
}
// a compute blob: no NVN header, no SPH, the code from the start; returns the blob size (the constants' offset)
static inline uint32_t mx_compute_blob(uint8_t *out, const uint64_t *insn, int n) {
    return ((uint32_t)mx_code((uint64_t *)out, insn, n) * 8 + 0xff) & ~0xffu;
}

// a graphics stage blob: the 0x30-byte NVN header (magic), the 0x50-byte SPH, the code (ctrl word every 4th);
// returns the blob size (the constants' offset)
enum { MX_VERTEX = 1, MX_FRAGMENT = 5 };
static inline uint32_t mx_stage_blob(uint8_t *out, int type, const uint64_t *insn, int n, uint32_t omap) {
    memset(out, 0, 0x80);
    *(uint32_t *)out = 0x12345678;
    // (fragment: MRT enable, bit 14, set as the guest compilers set it for explicit outputs; clear means colour 0
    // goes to every target: translate.c omap_bcast, mx_stage_blob_sph to build one)
    uint32_t sph0 = (type == MX_FRAGMENT ? 2u | 1u << 14 : 1u) | 3u << 5 | (uint32_t)type << 10;
    memcpy(out + 0x30, &sph0, 4);
    memcpy(out + 0x30 + 0x48, &omap, 4);
    int k = mx_code((uint64_t *)(out + 0x80), insn, n);
    return (0x80 + k * 8 + 0xff) & ~0xffu;
}

// mx_stage_blob, then the SPH's word 0 bits in clear_w0 cleared and set_w0 set, and sph_bytes (n, from SPH offset at)
// copied in: a test's own header fields (input maps, MRT enable, sample mask output)
static inline uint32_t mx_stage_blob_sph(uint8_t *out, int type, const uint64_t *insn, int n, uint32_t omap,
                                         uint32_t clear_w0, uint32_t set_w0, uint32_t at, const uint8_t *sph_bytes, uint32_t nb) {
    uint32_t sz = mx_stage_blob(out, type, insn, n, omap), w0;
    memcpy(&w0, out + 0x30, 4);
    w0 = (w0 & ~clear_w0) | set_w0;
    memcpy(out + 0x30, &w0, 4);
    if (nb) memcpy(out + 0x30 + at, sph_bytes, nb);
    return sz;
}

// CONTRACTS §8's emit-vs-fullscreen: one triangle over the whole target from the vertex index alone (no vertex
// input): uv = ((vid << 1) & 2, vid & 2) as floats, to generic 0's xy (0x80); position (uv * 2 - 1, 0, 1) (0x70).
// Vertices 0, 1, 2 land at (-1, -1), (3, -1), (-1, 3). Returns the blob size (the constants' offset).
static inline uint32_t mx_vs_fullscreen(uint8_t *out) {
    uint64_t i[] = {
        mx_ald(0, 0x2fc, 1),                 // r0 = the vertex index
        mx_shl(1, 0, 1), mx_and32i(1, 1, 2), // r1 = (vid << 1) & 2
        mx_and32i(2, 0, 2),                  // r2 = vid & 2
        mx_i2f_u32(4, 1), mx_i2f_u32(5, 2),  // r4, r5 = uv
        mx_ast(4, 0x80, 2),                  // generic 0.xy = uv
        mx_fmul32i(8, 4, 0x40000000u), mx_fadd32i(8, 8, 0xbf800000u),   // r8 = u * 2 - 1
        mx_fmul32i(9, 5, 0x40000000u), mx_fadd32i(9, 9, 0xbf800000u),   // r9 = v * 2 - 1
        mx_mov32i(10, 0), mx_mov32i(11, 0x3f800000u),                   // z 0, w 1
        mx_ast(8, 0x70, 4),                  // position
        mx_exit(),
    };
    return mx_stage_blob(out, MX_VERTEX, i, (int)(sizeof i / sizeof i[0]), 0);
}
// SHFL (0xef10): d 0-7, a 8-15, b 20-27 (register) or 20-24 (immediate, bit 28), c 39-46 (register) or 34-46
// (immediate, bit 29), mode 30-31 (IDX / UP / DOWN / BFLY), predicate output 48-50. b / c >= 0: immediates;
// b / c < 0: registers -b / -c.
static inline uint64_t mx_shfl(int d, int a, int mode, int b, int c, int pd) {
    uint64_t w = 0xef10000000000000ull | (uint64_t)pd << 48 | (uint64_t)mode << 30 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
    w |= b >= 0 ? 1ull << 28 | (uint64_t)(b & 31) << 20 : (uint64_t)(-b) << 20;
    w |= c >= 0 ? 1ull << 29 | (uint64_t)(c & 0x1fff) << 34 : (uint64_t)(-c) << 39;
    return w;
}
