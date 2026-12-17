// f18_simd_vec_int: AdvSIMD vector integer forms (coverage of 12-16): three-same (accumulate, abs diff, test,
// multiply, polynomial, pairwise, saturating doubling, shifts, halving), three-different (long, wide, narrow
// high, multiply long, pmull), two-register misc (reverse, pairwise long, count, not/rbit, narrow, shll),
// shift by immediate (narrowing, long, accumulate, insert, saturating, fixed point), modified immediate and by
// element. Our own code; no game bytes. SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
v_3same_hi:
    saba v0.16b, v1.16b, v2.16b
    uaba v3.8h, v4.8h, v5.8h
    sabd v6.4s, v7.4s, v8.4s
    uabd v9.8b, v10.8b, v11.8b
    cmtst v12.4s, v13.4s, v14.4s
    cmeq v15.8h, v16.8h, v17.8h
    mla v18.4s, v19.4s, v20.4s
    mls v21.8h, v22.8h, v23.8h
    mul v24.16b, v25.16b, v26.16b
    pmul v27.16b, v28.16b, v29.16b
    ret
v_pairwise:
    smaxp v0.4s, v1.4s, v2.4s
    sminp v3.8h, v4.8h, v5.8h
    umaxp v6.16b, v7.16b, v8.16b
    uminp v9.2s, v10.2s, v11.2s
    addp v12.2d, v13.2d, v14.2d
    addp v15.8b, v16.8b, v17.8b
    sqdmulh v18.4s, v19.4s, v20.4s
    sqrdmulh v21.4h, v22.4h, v23.4h
    ret
v_3same_lo:
    srshl v0.4s, v1.4s, v2.4s
    uqshl v3.8h, v4.8h, v5.8h
    sqrshl v6.16b, v7.16b, v8.16b
    urshl v9.2d, v10.2d, v11.2d
    shadd v12.8h, v13.8h, v14.8h
    urhadd v15.16b, v16.16b, v17.16b
    uhsub v18.4s, v19.4s, v20.4s
    sqsub v21.2d, v22.2d, v23.2d
    cmhs v24.4s, v25.4s, v26.4s
    ret
v_3diff:
    saddl v0.8h, v1.8b, v2.8b
    uaddl2 v3.4s, v4.8h, v5.8h
    ssubl v6.2d, v7.2s, v8.2s
    usubl2 v9.8h, v10.16b, v11.16b
    saddw v12.4s, v13.4s, v14.4h
    uaddw2 v15.2d, v16.2d, v17.4s
    ssubw v18.8h, v19.8h, v20.8b
    usubw2 v21.4s, v22.4s, v23.8h
    ret
v_3diff_mul:
    sabal v0.8h, v1.8b, v2.8b
    uabdl2 v3.4s, v4.8h, v5.8h
    smlal v6.2d, v7.2s, v8.2s
    umlsl2 v9.8h, v10.16b, v11.16b
    smull v12.4s, v13.4h, v14.4h
    umull2 v15.2d, v16.4s, v17.4s
    sqdmull v18.4s, v19.4h, v20.4h
    sqdmlal2 v21.2d, v22.4s, v23.4s
    sqdmlsl v24.4s, v25.4h, v26.4h
    pmull v27.8h, v28.8b, v29.8b
    ret
v_3diff_narrow:
    addhn v0.8b, v1.8h, v2.8h
    raddhn2 v3.16b, v4.8h, v5.8h
    subhn v6.4h, v7.4s, v8.4s
    rsubhn2 v9.4s, v10.2d, v11.2d
    ret
v_misc:
    rev16 v0.16b, v1.16b
    rev32 v2.8h, v3.8h
    rev64 v4.4s, v5.4s
    saddlp v6.8h, v7.16b
    uadalp v8.2d, v9.4s
    cls v10.4s, v11.4s
    clz v12.8h, v13.8h
    cnt v14.16b, v15.16b
    not v16.16b, v17.16b
    rbit v18.8b, v19.8b
    ret
v_misc_narrow:
    cmlt v0.4s, v1.4s, #0
    abs v2.8h, v3.8h
    neg v4.2d, v5.2d
    xtn v6.8b, v7.8h
    xtn2 v8.8h, v9.4s
    sqxtn v10.4h, v11.4s
    uqxtn2 v12.4s, v13.2d
    sqxtun v14.8b, v15.8h
    shll v16.8h, v17.8b, #8
    shll2 v18.4s, v19.8h, #16
    sqabs v20.4s, v21.4s
    sqneg v22.16b, v23.16b
    ret
v_shift_narrow:
    shrn v0.8b, v1.8h, #3
    rshrn2 v2.16b, v3.8h, #5
    sqshrun v4.4h, v5.4s, #9
    sqrshrun2 v6.8h, v7.4s, #1
    sqshrn v8.2s, v9.2d, #17
    uqshrn v10.8b, v11.8h, #4
    sqrshrn2 v12.4s, v13.2d, #31
    uqrshrn v14.4h, v15.4s, #16
    ret
v_shift:
    sshll v0.8h, v1.8b, #3
    ushll2 v2.4s, v3.8h, #0
    sshr v4.4s, v5.4s, #31
    ursra v6.8h, v7.8h, #4
    srshr v8.2d, v9.2d, #40
    usra v10.16b, v11.16b, #8
    sri v12.4s, v13.4s, #7
    sli v14.2d, v15.2d, #33
    sqshlu v16.8h, v17.8h, #3
    sqshl v18.4s, v19.4s, #12
    uqshl v20.16b, v21.16b, #2
    ret
v_fixed:
    scvtf v0.4s, v1.4s, #4
    ucvtf v2.2d, v3.2d, #32
    fcvtzs v4.4s, v5.4s, #10
    fcvtzu v6.2d, v7.2d, #1
    ret
v_modimm:
    movi v0.4s, #0x55, lsl #8
    movi v1.2s, #0xaa, lsl #16
    movi v2.4s, #0x12, lsl #24
    movi v3.8h, #0x34
    movi v4.4h, #0x7f, lsl #8
    movi v5.4s, #0x3c, msl #8
    mvni v6.2s, #0x81, msl #16
    movi v7.16b, #0xe5
    movi v8.2d, #0xff00ff0000ff00ff
    movi d9, #0x00ffff0000ffff00
    fmov v10.4s, #-1.25
    fmov v11.2d, #0.5
    mvni v12.8h, #0x3, lsl #8
    orr v13.4s, #0x40, lsl #16
    bic v14.8h, #0x12
    orr v15.2s, #0x7
    mvni v16.4s, #0x10
    ret
v_indexed_int:
    mul v0.4s, v1.4s, v2.s[3]
    mla v3.8h, v4.8h, v5.h[6]
    mls v6.4h, v7.4h, v8.h[1]
    sqdmulh v9.4s, v10.4s, v11.s[0]
    sqrdmulh v12.8h, v13.8h, v14.h[7]
    smull v15.4s, v16.4h, v7.h[2]
    umlal2 v17.2d, v18.4s, v19.s[1]
    sqdmull2 v20.4s, v21.8h, v12.h[3]
    smlsl v22.2d, v23.2s, v24.s[2]
    ret
NSO_RO
NSO_EH_BEGIN
EH v_3same_hi
EH v_pairwise
EH v_3same_lo
EH v_3diff
EH v_3diff_mul
EH v_3diff_narrow
EH v_misc
EH v_misc_narrow
EH v_shift_narrow
EH v_shift
EH v_fixed
EH v_modimm
EH v_indexed_int
NSO_END
