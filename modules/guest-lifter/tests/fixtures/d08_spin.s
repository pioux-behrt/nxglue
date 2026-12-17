// fn-difftest fixture (our own code): long loops with no calls and no SVC, integer, vector and flag state live in
// every register (NCE M17 step 2b: the kick arm interrupts them with a signal and must resume them exactly).
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
spin_int:                   // 20000 rounds over x0-x15, x18 and the flags
    movz x9, #20000
1:  adds x0, x0, x1
    eor x1, x1, x2, ror #7
    adc x2, x2, x3
    sub x3, x3, x4, lsl #3
    eor x4, x4, x5
    add x5, x5, x6
    csel x6, x7, x8, cs
    add x7, x7, x10
    eor x8, x8, x11, lsr #5
    add x10, x10, x12
    add x11, x11, x13
    eor x12, x12, x14
    add x13, x13, x15
    add x14, x14, x18
    eor x15, x15, x0
    add x18, x18, #3
    subs x9, x9, #1
    b.ne 1b
    ret
spin_vec:                   // 20000 rounds over v0-v7, v16-v31 and v8-v9 (low halves saved and restored)
    stp d8, d9, [sp, #-16]!
    mov v8.16b, v5.16b      // (v8/v9 are written before they are read: they are no arguments)
    mov v9.16b, v6.16b
    movz x9, #20000
1:  add v0.2d, v0.2d, v1.2d
    eor v1.16b, v1.16b, v2.16b
    add v2.4s, v2.4s, v3.4s
    eor v3.16b, v3.16b, v16.16b
    add v8.2d, v8.2d, v0.2d
    eor v9.16b, v9.16b, v8.16b
    add v16.2d, v16.2d, v17.2d
    eor v17.16b, v17.16b, v31.16b
    add v24.4s, v24.4s, v25.4s
    eor v31.16b, v31.16b, v24.16b
    add v4.2d, v4.2d, v9.2d
    eor v7.16b, v7.16b, v4.16b
    subs x9, x9, #1
    b.ne 1b
    mov x0, v9.d[0]
    mov x1, v8.d[1]
    eor x0, x0, x1
    ldp d8, d9, [sp], #16
    ret
NSO_RO
NSO_EH_BEGIN
EH spin_int
EH spin_vec
NSO_END
