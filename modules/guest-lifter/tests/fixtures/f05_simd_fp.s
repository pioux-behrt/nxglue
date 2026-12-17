// FP and SIMD: scalar fp, conversions, vector integer and fp, loads/stores of q/d/s registers
.include "nso.inc"
NSO_HEAD
fp_scalar:
    fadd s0, s0, s1
    fmul d2, d0, d1
    fmadd s3, s0, s1, s2
    fcmp s0, #0.0
    fcsel s0, s0, s3, gt
    fcvtzs w0, s0
    scvtf d1, x1
    fcvt s4, d1
    fsqrt d5, d1
    fmov x2, d5
    fmov s6, #1.0
    fminnm s0, s0, s6
    ret
vec:
    ld1 {v0.4s, v1.4s}, [x0]
    add v2.4s, v0.4s, v1.4s
    fmul v3.4s, v0.4s, v1.s[2]
    dup v4.8h, w1
    ext v5.16b, v0.16b, v1.16b, #4
    umaxv s6, v2.4s
    zip1 v7.4s, v0.4s, v1.4s
    tbl v8.16b, {v0.16b}, v1.16b
    cmeq v9.4s, v0.4s, #0
    st1 {v2.4s}, [x1], #16
    str q3, [x1]
    ldr d10, [x0, #8]
    ins v10.d[1], x2
    umov w0, v10.b[3]
    ret
NSO_RO
NSO_EH_BEGIN
EH fp_scalar
EH vec
NSO_END
