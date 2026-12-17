// fn-difftest fixture (our own code): the call path of L2 (lifter-L2 plan 2.5). The return address a callee reads
// in x30 (direct and through BLR), a BLR whose target is not a function entry of the module (the dispatch miss path)
// and then one that is, a leaf called in a loop (no entry check in the leaf: the caller's back edge checks), a tail
// jump between leaves, and code reached only by BR after an undefined data word (dead-tail removal must keep it).
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
get_lr:                     // leaf: x0 = the return address
    mov x0, x30
    ret
lr_direct:                  // x0 = return address seen by the callee - our own return point (0 if they agree)
    stp x29, x30, [sp, #-16]!   // (return points from the function entry + offset: an ADR to a mid-function label
    mov x29, sp                 //  makes that label a function entry, which the harness then calls on its own)
    bl get_lr
    adr x1, lr_direct
    add x1, x1, #12             // lr_direct+12: the word after the BL
    sub x0, x0, x1
    ldp x29, x30, [sp], #16
    ret
lr_blr:                     // the same through BLR, twice (a cold then a warm dispatch)
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x19, [sp, #16]
    adr x9, get_lr
    blr x9
    adr x1, lr_blr
    add x1, x1, #0x14           // lr_blr+0x14: after the first BLR
    sub x19, x0, x1
    adr x9, get_lr
    blr x9
    adr x1, lr_blr
    add x1, x1, #0x28           // lr_blr+0x28: after the second BLR
    sub x0, x0, x1
    orr x0, x0, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
blr_inner:                  // BLR to an address inside a function (not an entry: the miss path), then to an entry
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x19, [sp, #16]
    and x0, x0, #0xff
    adr x9, add7
    add x9, x9, #4              // add7_inner, computed (an ADR to it would make it an entry)
    blr x9
    mov x19, x0
    adr x9, add7
    blr x9
    add x0, x0, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
add7:                       // leaf: x0 += 7 (add7_inner: x0 += 4)
    add x0, x0, #3
add7_inner:
    add x0, x0, #4
    ret
leaf_loop:                  // sum of add7(i) for i = (x0 & 15) .. 1: a leaf called in a loop
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    and x19, x0, #15
    mov x20, #0
1:  cbz x19, 2f
    mov x0, x19
    bl add7
    add x20, x20, x0
    sub x19, x19, #1
    b 1b
2:  mov x0, x20
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
tail_leaf:                  // a leaf that tail-jumps into another leaf
    eor x0, x0, x1
    b add7
br_after_udf:               // the code after the BR is reached only through it, past an undefined word
    and x0, x0, #0xffff
    adr x9, br_after_udf
    add x9, x9, #0x14           // the add after the data word, computed (an ADR to it would make it an entry)
    br x9
    .word 0x00000000        // udf #0: never executed
    add x0, x0, #5
    lsl x0, x0, #1
    ret
NSO_RO
NSO_EH_BEGIN
EH get_lr
EH lr_direct
EH lr_blr
EH blr_inner
EH add7
EH leaf_loop
EH tail_leaf
EH br_after_udf
NSO_END
