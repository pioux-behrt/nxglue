// fn-difftest fixture (our own code): FP/SIMD under the call standard. An HFA result in s0-s3, d8/d9 kept across a
// call, FP compares feeding every condition, conversions, vector work in caller-saved registers only.
// SPDX-License-Identifier: MIT
.include "nso.inc"
.macro CONDMASK dst
    mov \dst, #0
    .irp cc, eq, ne, cs, cc, mi, pl, vs, vc, hi, ls, ge, lt, gt, le
    cset x9, \cc
    orr \dst, x9, \dst, lsl #1
    .endr
.endm
NSO_HEAD
hfa4:                       // {s0+s1, s0*s1, max(s0,s1), -s0}
    fadd s4, s0, s1
    fmul s5, s0, s1
    fmaxnm s2, s0, s1
    fneg s3, s0
    fmov s0, s4
    fmov s1, s5
    ret
hfa_user:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl hfa4
    fadd s0, s0, s1
    fadd s2, s2, s3
    fadd s0, s0, s2
    ldp x29, x30, [sp], #16
    ret
dmix:                       // d0 = d0 * d1 + d2, x0 = (int64) d0
    fmadd d0, d0, d1, d2
    fcvtzs x0, d0
    ret
keep_d8:                    // d8/d9 live across a call
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp d8, d9, [sp, #16]
    fmov d8, d0
    fmov d9, d1
    bl dmix
    fadd d0, d0, d8
    fmul d0, d0, d9
    add x0, x0, #3
    ldp d8, d9, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
fcmp_mask64:
    fcmp d0, d1
    CONDMASK x0
    ret
fcmp_mask32:
    fcmpe s0, #0.0
    fccmp s1, s2, #4, mi
    CONDMASK x0
    ret
fsel:
    fcmp s0, s1
    fcsel s0, s0, s1, gt
    fcsel d1, d2, d3, vs
    ret
conv:
    scvtf d0, x0
    ucvtf s1, w1
    fcvtzu w2, s2
    fcvtns x3, d3
    frintm d4, d4
    fcvt d5, s5
    fmov x0, d4
    eor x0, x0, x2
    eor x0, x0, x3, lsl #7
    fmov s2, w2
    ret
vec:
    add v0.4s, v0.4s, v1.4s
    fmul v2.4s, v2.4s, v3.4s
    umaxv s16, v0.4s
    zip1 v17.4s, v0.4s, v1.4s
    tbl v1.16b, {v17.16b}, v1.16b
    cmeq v3.4s, v2.4s, #0
    fadd v4.2d, v4.2d, v5.2d
    mov v0.s[3], v16.s[0]
    ret
NSO_RO
NSO_EH_BEGIN
EH hfa4
EH hfa_user
EH dmix
EH keep_d8
EH fcmp_mask64
EH fcmp_mask32
EH fsel
EH conv
EH vec
NSO_END
