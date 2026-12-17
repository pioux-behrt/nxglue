// f16_int_misc: integer lowering paths no other fixture reached (coverage of 12-16): multiply long / high,
// byte reverse, variable shifts, PC-relative literal loads (general and FP/SIMD), NZCV / FPSR writes, prefetch.
// Our own code; no game bytes. SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
mul_long:
    smaddl x0, w1, w2, x3
    umaddl x4, w5, w6, x7
    smsubl x8, w9, w10, x11
    umsubl x12, w13, w14, x15
    smull x19, w20, w21
    umull x22, w23, w24
    smulh x25, x1, x2
    umulh x26, x3, x4
    ret
rev_shiftv:
    rev16 w0, w1
    rev16 x2, x3
    rev32 x4, x5
    rev w6, w7
    lsl w8, w9, w10
    lsl x11, x12, x13
    lsr w14, w15, w19
    lsr x20, x21, x22
    asr w23, w24, w25
    asr x26, x27, x28
    ret
lit_int:
    ldr w0, lit_w
    ldr x1, lit_x
    ldrsw x2, lit_neg
    add x0, x0, x1
    ret
lit_simd:
    ldr s0, lit_w
    ldr d1, lit_x
    ldr q2, lit_q
    add v3.4s, v2.4s, v1.4s
    ret
sys_flags:
    msr nzcv, x0
    csel x1, x2, x3, ge
    cset x4, hi
    msr fpsr, x5
    mrs x6, fpsr
    prfm pldl1keep, [x7]
    prfm pstl2strm, [x8, #64]
    mrs x9, nzcv
    ret
NSO_RO
    .balign 16
lit_q:
    .quad 0x0123456789abcdef, 0xfedcba9876543210
lit_x:
    .quad 0x8000000080000001
lit_w:
    .word 0x7fff0001
lit_neg:
    .word 0x80000003
NSO_EH_BEGIN
EH mul_long
EH rev_shiftv
EH lit_int
EH lit_simd
EH sys_flags
NSO_END
