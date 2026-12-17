// f19_simd_vec_fp: AdvSIMD floating-point forms (coverage of 12-16): narrow / long / round-to-odd converts,
// abs / neg, compare with zero, square root, frecpx, round to integral, to / from integer, estimates, across
// lanes, three-same (maxnm, mulx, div, abd, pairwise, fused, compares, steps) and by element.
// Our own code; no game bytes. SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
vf_cvt:
    fcvtn v0.4h, v1.4s
    fcvtn2 v2.4s, v3.2d
    fcvtl v4.4s, v5.4h
    fcvtl2 v6.2d, v7.4s
    fcvtxn v8.2s, v9.2d
    fcvtxn2 v10.4s, v11.2d
    fcvtxn s12, d13
    ret
vf_misc:
    fabs v0.4s, v1.4s
    fneg v2.2d, v3.2d
    fcmeq v4.4s, v5.4s, #0.0
    fcmgt v6.2d, v7.2d, #0.0
    fcmge v8.2s, v9.2s, #0.0
    fcmle v10.4s, v11.4s, #0.0
    fcmlt v12.2d, v13.2d, #0.0
    fcmeq s14, s15, #0.0
    fcmlt d16, d17, #0.0
    fsqrt v18.4s, v19.4s
    frecpx s20, s21
    frecpx d22, d23
    ret
vf_round:
    frintn v0.4s, v1.4s
    frintm v2.2d, v3.2d
    frintp v4.2s, v5.2s
    frintz v6.4s, v7.4s
    frinta v8.2d, v9.2d
    frintx v10.4s, v11.4s
    frinti v12.2d, v13.2d
    ret
vf_toint:
    fcvtns v0.4s, v1.4s
    fcvtmu v2.2d, v3.2d
    fcvtps v4.2s, v5.2s
    fcvtzu v6.4s, v7.4s
    fcvtas v8.2d, v9.2d
    fcvtnu s10, s11
    fcvtzs d12, d13
    fcvtau s14, s15
    ret
vf_fromint:
    scvtf v0.4s, v1.4s
    ucvtf v2.2d, v3.2d
    scvtf s4, s5
    ucvtf d6, d7
    urecpe v8.4s, v9.4s
    ursqrte v10.2s, v11.2s
    frecpe v12.4s, v13.4s
    frsqrte v14.2d, v15.2d
    frecpe s16, s17
    frsqrte d18, d19
    ret
vf_across:
    fmaxv s0, v1.4s
    fminv s2, v3.4s
    fmaxnmv s4, v5.4s
    fminnmv s6, v7.4s
    ret
vf_3same:
    fmaxnm v0.4s, v1.4s, v2.4s
    fminnm v3.2d, v4.2d, v5.2d
    fmulx v6.4s, v7.4s, v8.4s
    fdiv v9.2d, v10.2d, v11.2d
    fabd v12.4s, v13.4s, v14.4s
    faddp v15.4s, v16.4s, v17.4s
    fmaxp v18.2d, v19.2d, v20.2d
    fminnmp v21.4s, v22.4s, v23.4s
    fmla v24.2d, v25.2d, v26.2d
    fmls v27.4s, v28.4s, v29.4s
    ret
vf_cmp:
    fcmeq v0.4s, v1.4s, v2.4s
    fcmge v3.2d, v4.2d, v5.2d
    fcmgt v6.4s, v7.4s, v8.4s
    facge v9.2d, v10.2d, v11.2d
    facgt v12.4s, v13.4s, v14.4s
    frecps v15.4s, v16.4s, v17.4s
    frsqrts v18.2d, v19.2d, v20.2d
    ret
vf_indexed:
    fmla v0.4s, v1.4s, v2.s[3]
    fmls v3.2d, v4.2d, v5.d[1]
    fmul v6.2d, v7.2d, v8.d[0]
    fmulx v9.4s, v10.4s, v11.s[2]
    ret
NSO_RO
NSO_EH_BEGIN
EH vf_cvt
EH vf_misc
EH vf_round
EH vf_toint
EH vf_fromint
EH vf_across
EH vf_3same
EH vf_cmp
EH vf_indexed
NSO_END
