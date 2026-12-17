// fn-difftest fixture (our own code): interprocedural register masks (gen.py --ipa-masks, perf roadmap M8).
// Callees that leave argument registers alone, write one only on some paths, read one only through a callee or a
// tail call, (mutual) recursion that reads a register at the bottom, a value left in x8 / v4 by a callee and read by
// its caller or a later callee (not AAPCS: the masks must not assume the call standard), x30 read after a bl.
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
nothing:                    // touches no register
    ret
keep_args:                  // x2, x4 dirty across a call that leaves them alone
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    add x2, x0, x1
    eor x4, x1, x0, lsl #5
    bl nothing
    add x0, x2, x4
    mov x3, x4
    ldp x29, x30, [sp], #16
    ret
maybe_w1:                   // writes x1 on one path only
    tbz x0, #0, 1f
    mov x1, #7
1:  ret
use_maybe:                  // x1 dirty across a callee that may write it
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    add x1, x2, #11
    bl maybe_w1
    add x0, x1, x0
    ldp x29, x30, [sp], #16
    ret
inner_r5:                   // reads x5
    lsl x0, x5, #1
    ret
mid_tail:                   // reads x5 only through a tail call
    b inner_r5
mid_call:                   // reads x5 only through a call
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl inner_r5
    ldp x29, x30, [sp], #16
    ret
outer_r5:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    add x5, x0, x1
    bl mid_tail
    mov x6, x0
    eor x5, x5, #0xff00
    bl mid_call
    add x0, x0, x6
    ldp x29, x30, [sp], #16
    ret
mr_a:                       // mutual tail recursion, x6 read only at the bottom
    and x0, x0, #15
    cbz x0, 1f
    sub x0, x0, #1
    b mr_b
1:  mov x0, x6
    ret
mr_b:
    and x0, x0, #15
    cbz x0, 1f
    sub x0, x0, #1
    b mr_a
1:  add x0, x6, #1
    ret
mr_top:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    and x0, x0, #7
    add x6, x1, #3
    bl mr_a
    ldp x29, x30, [sp], #16
    ret
rec7:                       // recursion, x7 read only in the base case
    and x0, x0, #15
    cbz x0, 1f
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub x0, x0, #1
    bl rec7
    add x0, x0, #1
    ldp x29, x30, [sp], #16
    ret
1:  mov x0, x7
    ret
rec7_top:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    and x0, x0, #7
    eor x7, x1, #0xf0
    bl rec7
    ldp x29, x30, [sp], #16
    ret
x8_set:                     // leaves a value in x8 across a call that does not touch it
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    add x8, x0, #5
    bl nothing
    ldp x29, x30, [sp], #16
    ret
x8_read:                    // reads the x8 its callee left (not AAPCS)
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl x8_set
    mov x0, x8
    ldp x29, x30, [sp], #16
    ret
v4_set:                     // leaves a value in v4 across a call that does not touch it
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    fmov d4, x0
    bl nothing
    ldp x29, x30, [sp], #16
    ret
v4_use:                     // reads v4
    fmov x0, d4
    ret
v4_chain:                   // v4 goes from one callee to the next through the struct
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl v4_set
    bl v4_use
    ldp x29, x30, [sp], #16
    ret
lr_read:                    // x30 after a bl to a leaf
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl nothing
    sub x0, x30, x0
    ldp x29, x30, [sp], #16
    ret
loop_calls:                 // dirty x1/x2 kept in locals across calls in a loop
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x19, [sp, #16]
    and x19, x0, #7
    mov x2, #0
1:  add x2, x2, x1
    eor x1, x1, x2, ror #3
    bl nothing
    subs x19, x19, #1
    b.pl 1b
    add x0, x1, x2
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
sp_leaf:                    // reads its stack: needs sp
    ldr x0, [sp]
    ret
sp_user:                    // sp dirty across calls with and without a use of sp
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x0, [sp, #16]
    bl nothing
    add x1, sp, #16
    sub sp, sp, #16
    str x1, [sp]
    bl sp_leaf
    ldr x0, [x0]
    add sp, sp, #16
    ldp x29, x30, [sp], #32
    ret
mw_x2:                      // always writes x0 (through a callee) and x1 without reading them
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x1, #9
    bl set_x3
    add x1, x1, x0
    ldp x29, x30, [sp], #16
    ret
set_x3:                     // always writes x0, reads x1
    tbz x1, #1, 1f
    mov x0, #1
    ret
1:  mov x0, #2
    ret
use_mw:                     // x0, x1, x4 dirty across a callee that always writes x0 and x1 (x4 untouched)
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    add x0, x2, #1
    add x1, x2, #2
    add x4, x2, #3
    bl mw_x2
    add x0, x0, x1
    add x0, x0, x4
    ldp x29, x30, [sp], #16
    ret
NSO_RO
NSO_EH_BEGIN
EH nothing
EH keep_args
EH maybe_w1
EH use_maybe
EH inner_r5
EH mid_tail
EH mid_call
EH outer_r5
EH mr_a
EH mr_b
EH mr_top
EH rec7
EH rec7_top
EH x8_set
EH x8_read
EH v4_set
EH v4_use
EH v4_chain
EH lr_read
EH loop_calls
EH sp_leaf
EH sp_user
EH mw_x2
EH set_x3
EH use_mw
NSO_END
