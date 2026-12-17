// fn-difftest fixture (our own code): a machine-outliner body that hands a value back in a callee-saved register
// (`mov x23, x0; b memcpy` in a retail game). The caller keeps x23 live across the call and reads the new value.
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
leaf_add:                   // leaf: x0 = x0 + x1
    add x0, x0, x1
    ret
outl_x23:                   // outlined body: x23 = x0, then tail call (no frame, no save of x23)
    mov x23, x0
    b leaf_add
outl_x19_x20:               // outlined body: two callee-saved results, plain return
    add x19, x0, #3
    eor x20, x1, x0
    ret
outl_d8:                    // outlined body: an FP callee-saved result (d8 = d0 * d1)
    fmul d8, d0, d1
    ret
use_outl_d8:                // d8 live across the call, read after it
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str d8, [sp, #16]
    fmov d8, xzr
    bl outl_d8
    fadd d0, d8, d8
    fmov x0, d8
    ldr d8, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
outl_x8:                    // outlined body: a value handed back in x8 (a temporary)
    add x8, x0, x1, lsl #2
    ret
outl_flags:                 // outlined body: the flags handed back
    cmp x0, x1
    ret
use_outl_tmp:               // reads x8 and the flags the callees set
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x8, xzr
    bl outl_x8
    mov x2, x8
    cmn x0, #1
    bl outl_flags
    csel x0, x2, x1, hi
    cset x1, eq
    ldp x29, x30, [sp], #16
    ret
use_outl:                   // x23 live across the call, read after it
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x23, [sp, #16]
    mov x23, xzr
    add x0, x0, #5
    bl outl_x23
    add x0, x0, x23, lsl #1
    ldr x23, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
use_outl2:                  // x19 / x20 written by the callee
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x2
    mov x20, x3
    bl outl_x19_x20
    add x0, x19, x20
    eor x1, x19, x2
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
NSO_RO
NSO_EH_BEGIN
EH leaf_add
EH use_outl
EH use_outl2
EH use_outl_d8
EH use_outl_tmp
NSO_END
