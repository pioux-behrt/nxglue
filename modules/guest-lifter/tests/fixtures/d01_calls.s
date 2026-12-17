// fn-difftest fixture (our own code): AAPCS64 call shapes. Direct calls and recursion, callee-saved registers kept
// across calls, a 128-bit result in x0:x1, mono- and polymorphic BLR into the module, calls and tail jumps that
// leave the module (harness stub), a stack argument, an escaping stack local, a call inside a loop, an SVC.
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
sum3:                       // leaf: x0 = x0 + x1 + x2
    add x0, x0, x1
    add x0, x0, x2
    ret
pair_mul:                   // x0:x1 = 128-bit x0 * x1
    mul x2, x0, x1
    umulh x1, x0, x1
    mov x0, x2
    ret
chain:                      // x19/x20 live across two calls
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x0
    mov x20, x1
    bl sum3
    mov x2, x19
    mov x1, x20
    bl sum3
    eor x0, x0, x19, lsl #3
    add x0, x0, x20
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
use_pair:                   // both halves of a 128-bit result
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl pair_mul
    eor x0, x0, x1, ror #7
    ldp x29, x30, [sp], #16
    ret
fact:                       // x0 = (x0 & 15)!
    and x0, x0, #15
    cmp x0, #1
    b.ls 1f
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x19, [sp, #16]
    mov x19, x0
    sub x0, x0, #1
    bl fact
    mul x0, x0, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
1:  mov x0, #1
    ret
fib:                        // double recursion, x0 = fib(x0 & 15)
    and x0, x0, #15
    cmp x0, #2
    b.lo 1f
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x0
    sub x0, x0, #1
    bl fib
    mov x20, x0
    sub x0, x19, #2
    bl fib
    add x0, x0, x20
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
1:  ret
call_mono:                  // BLR to one lifted function
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    adr x9, sum3
    blr x9
    add x0, x0, #5
    ldp x29, x30, [sp], #16
    ret
call_poly:                  // BLR to one of two lifted functions (bit 0 of x3)
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    adr x9, sum3
    adr x10, pair_mul
    tst x3, #1
    csel x9, x9, x10, eq
    blr x9
    eor x0, x0, x1
    ldp x29, x30, [sp], #16
    ret
call_ext:                   // BLR out of the module; result and x19 used after it
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x19, [sp, #16]
    add x19, x0, x1
    blr x4
    add x0, x0, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
call_ext_pair:              // x0 and x1 results of an outside call
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    blr x5
    ldr x2, [x1]
    add x0, x0, x2
    ldp x29, x30, [sp], #16
    ret
tail_ext:                   // tail jump out of the module
    add x0, x0, #1
    br x5
tail_in:                    // tail call into the module after a frame pop
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    lsl x0, x0, #1
    ldp x29, x30, [sp], #16
    b pair_mul
stackarg:                   // ninth argument on the stack
    ldr x9, [sp]
    add x0, x0, x9
    ldr x10, [sp, #8]
    eor x0, x0, x10
    ret
pass_stack:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #16
    stp x2, x3, [sp]
    bl stackarg
    add sp, sp, #16
    ldp x29, x30, [sp], #16
    ret
bump:                       // *x0 += x1, returns the old value
    ldr x2, [x0]
    add x3, x2, x1
    str x3, [x0]
    mov x0, x2
    ret
escape:                     // a stack local whose address a callee writes through
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x0, [sp, #16]
    add x0, sp, #16
    bl bump
    ldr x1, [sp, #16]
    add x0, x0, x1
    ldp x29, x30, [sp], #32
    ret
loop_call:                  // sum of sum3(i, x1, x2) for i = (x0 & 7) .. 1
    stp x29, x30, [sp, #-48]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    and x19, x0, #7
    mov x20, #0
    mov x21, x1
    mov x22, x2
1:  cbz x19, 2f
    mov x0, x19
    mov x1, x21
    mov x2, x22
    bl sum3
    add x20, x20, x0
    sub x19, x19, #1
    b 1b
2:  mov x0, x20
    ldp x21, x22, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #48
    ret
svc_user:                   // SVC results combined with a callee-saved value
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    str x19, [sp, #16]
    mov x19, x2
    svc #0x1f
    add x0, x0, x19
    eor x1, x1, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
NSO_RO
NSO_EH_BEGIN
EH sum3
EH pair_mul
EH chain
EH use_pair
EH fact
EH fib
EH call_mono
EH call_poly
EH call_ext
EH call_ext_pair
EH tail_ext
EH tail_in
EH stackarg
EH pass_stack
EH bump
EH escape
EH loop_call
EH svc_user
NSO_END
