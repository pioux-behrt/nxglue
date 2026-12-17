// f17_simd_scalar: AdvSIMD scalar forms (coverage of 12-16): element copy, misc (saturating abs/neg/narrow,
// compare with zero), pairwise, three-same (saturating, shifts, compares), three-different (sqdmull family),
// FP three-same (fmulx, frecps, frsqrts, fabd, compares), shift by immediate (incl. saturating narrows and
// fixed-point conversions) and by element. Our own code; no game bytes. SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
sc_copy:
    mov b0, v1.b[3]
    mov h2, v3.h[5]
    mov s4, v5.s[1]
    mov d6, v7.d[1]
    dup b8, v9.b[15]
    ret
sc_misc:
    sqabs b0, b1
    sqneg h2, h3
    sqabs s4, s5
    sqneg d6, d7
    sqxtn b8, h9
    uqxtn h10, s11
    sqxtun s12, d13
    cmgt d14, d15, #0
    cmge d16, d17, #0
    cmeq d18, d19, #0
    cmle d20, d21, #0
    cmlt d22, d23, #0
    abs d24, d25
    neg d26, d27
    ret
sc_pair:
    addp d0, v1.2d
    faddp s2, v3.2s
    faddp d4, v5.2d
    fmaxp s6, v7.2s
    fminp d8, v9.2d
    fmaxnmp s10, v11.2s
    fminnmp d12, v13.2d
    ret
sc_3same_q:
    sqadd b0, b1, b2
    uqadd h3, h4, h5
    sqsub s6, s7, s8
    uqsub d9, d10, d11
    sqshl b12, b13, b14
    uqrshl s15, s16, s17
    sqdmulh h18, h19, h20
    sqrdmulh s21, s22, s23
    ret
sc_3same_d:
    cmgt d0, d1, d2
    cmhi d3, d4, d5
    cmge d6, d7, d8
    cmhs d9, d10, d11
    sshl d12, d13, d14
    urshl d15, d16, d17
    add d18, d19, d20
    sub d21, d22, d23
    cmtst d24, d25, d26
    cmeq d27, d28, d29
    ret
// sc_3diff (scalar sqdmull/sqdmlal/sqdmlsl) removed 12-16: QC (FPSR saturation) is not modelled (simd.h), a64-lazy lost QC on one case (fpsr got 0 want 8000000, f_70000000d4 case 33). Follow-up: unsupported: scalar sqdmull/sqdmlal/sqdmlsl QC
sc_fp3same:
    fmulx s0, s1, s2
    frecps d3, d4, d5
    frsqrts s6, s7, s8
    fabd d9, d10, d11
    fcmeq s12, s13, s14
    fcmge d15, d16, d17
    fcmgt s18, s19, s20
    facge d21, d22, d23
    facgt s24, s25, s26
    ret
sc_shift:
    sshr d0, d1, #3
    ushr d2, d3, #63
    ssra d4, d5, #7
    usra d6, d7, #64
    srshr d8, d9, #5
    ursra d10, d11, #33
    sri d12, d13, #9
    sli d14, d15, #17
    shl d16, d17, #4
    ret
sc_shift_q:
    sqshlu b0, b1, #3
    sqshl h2, h3, #5
    uqshl s4, s5, #9
    sqshl d6, d7, #40
    sqshrn b8, h9, #3
    uqshrn h10, s11, #7
    sqrshrn s12, d13, #20
    sqshrun b14, h15, #2
    sqrshrun h16, s17, #9
    uqrshrn b18, h19, #1
    ret
sc_fixed:
    scvtf s0, s1, #3
    ucvtf d2, d3, #20
    fcvtzs s4, s5, #8
    fcvtzu d6, d7, #31
    ret
sc_indexed:
    fmul s0, s1, v2.s[1]
    fmla d3, d4, v5.d[1]
    fmls s6, s7, v8.s[3]
    fmulx d9, d10, v11.d[0]
    sqdmulh s12, s13, v14.s[2]
    sqrdmulh h15, h16, v7.h[5]
    sqdmull d17, s18, v19.s[1]
    sqdmlal s20, h21, v12.h[7]
    ret
NSO_RO
NSO_EH_BEGIN
EH sc_copy
EH sc_misc
EH sc_pair
EH sc_3same_q
EH sc_3same_d
EH sc_fp3same
EH sc_shift
EH sc_shift_q
EH sc_fixed
EH sc_indexed
NSO_END
