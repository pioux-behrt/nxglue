// loads/stores: sizes, sign extension, pre/post index, pairs, register offsets
.include "nso.inc"
NSO_HEAD
ldst:
    ldr x2, [x0]
    ldr w3, [x0, #8]
    ldrb w4, [x0, #1]!
    ldrsh x5, [x0], #2
    ldrsw x6, [x0, x1, lsl #2]
    ldrsb w7, [x0, w1, sxtw]
    ldur x8, [x0, #-3]
    str x2, [x1, #16]
    strh w3, [x1], #-2
    strb w4, [x1, x6]
    stp x2, x3, [sp, #-32]!
    ldp w9, w10, [sp, #8]
    ldpsw x11, x12, [x0]
    ldp x2, x3, [sp], #32
    prfm pldl1keep, [x0]
    ret
NSO_RO
NSO_EH_BEGIN
EH ldst
NSO_END
