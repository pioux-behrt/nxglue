// fn-difftest fixture (our own code): the guest's setjmp / longjmp across lifted frames (CONTRACTS r20). glgen gives
// calls of the exported names setjmp and _setjmp the returns-twice lowering: setjmp is a veneer that tail-branches to
// _setjmp (as a PLT veneer does: its callers keep their registers in locals, the snapshot path), _setjmp breaks AAPCS64
// as libc's does (glgen lifts it in the Cpu struct; its callers store and reload every local around the call).
// setjmp / longjmp keep the AArch64 libc layout (x19-x30, sp, d8-d15) plus a magic word at +176 that longjmp checks, so
// that a case calling longjmp alone with a random buffer returns instead of branching to a random address. A longjmp's
// BR x30 is a branch to no function entry: the harness gives it the event and the caller-saved clobber of its BR model
// in every arm (native: branch_trap; lifted: rt_dispatch before the runtime's jump), so x0 after the second return is
// the clobber's value, the same in every arm.
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
sj_main:                    // x19-x29, d8-d9 live across setjmp, changed after it; the longjmp comes from two frames down
    stp x29, x30, [sp, #-112]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    stp d8, d9, [sp, #96]
    sub sp, sp, #192        // the jmp_buf (176 bytes) + the magic word
    mov x19, x0
    eor x20, x0, x1
    add x21, x1, #7
    lsl x22, x0, #3
    sub x23, x1, x0
    orr x24, x0, x1
    and x25, x0, x1
    lsr x26, x1, #5
    add x27, x0, #11
    mul x28, x0, x1
    fmov d8, x0
    fmov d9, x1
    movz x9, #0x5a17
    str x9, [sp, #176]
    mov x0, sp
    bl setjmp
    cbnz x0, 1f
    add x19, x19, #1        // first return: everything the longjmp must undo
    add x20, x20, #2
    add x21, x21, #3
    add x22, x22, #4
    add x23, x23, #5
    add x24, x24, #6
    add x25, x25, #7
    add x26, x26, #8
    add x27, x27, #9
    add x28, x28, #10
    add x29, x29, #8
    fmov d8, x21
    fmov d9, x22
    mov x0, sp
    and x1, x20, #1         // the longjmp value: 0 half the time (setjmp then returns 1)
    adr x16, sj_thrower
    blr x16
    mov x0, #0xdead         // (not reached: the thrower always longjmps here)
    b 2f
1:  add x0, x0, x19         // second return
    eor x0, x0, x20
    add x0, x0, x21
    eor x0, x0, x22
    add x0, x0, x23
    eor x0, x0, x24
    add x0, x0, x25
    eor x0, x0, x26
    add x0, x0, x27
    eor x0, x0, x28
    mov x10, sp
    sub x9, x29, x10        // 192 when x29 came back
    add x0, x0, x9
    fmov x9, d8
    add x0, x0, x9
    fmov x9, d9
    eor x0, x0, x9
2:  add sp, sp, #192
    ldp d8, d9, [sp, #96]
    ldp x27, x28, [sp, #80]
    ldp x25, x26, [sp, #64]
    ldp x23, x24, [sp, #48]
    ldp x21, x22, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #112
    ret
sj_two:                     // two live setjmp sites in one frame: longjmp to the newer (B), then to the older (A)
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    sub sp, sp, #384        // A at sp, B at sp + 192
    mov x19, x0
    mov x20, x1
    movz x9, #0x5a17
    str x9, [sp, #176]
    str x9, [sp, #368]
    mov x0, sp
    bl _setjmp              // A (the non-AAPCS64 body itself)
    cbnz x0, 3f
    add x19, x19, #3
    add x0, sp, #192
    bl setjmp               // B
    cbnz x0, 4f
    add x19, x19, #5
    add x0, sp, #192
    mov x1, #1
    bl sj_thrower           // longjmp(B)
    mov x0, #0xdead
    b 5f
4:  add x20, x20, x19       // back at B: x19 = x0 + 3
    add x19, x19, #7
    mov x0, sp
    mov x1, #9
    bl sj_thrower           // longjmp(A)
    mov x0, #0xbeef
    b 5f
3:  eor x0, x0, x19         // back at A: x19 = x0
    add x0, x0, x20
5:  add sp, sp, #384
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
sj_twice:                   // one setjmp site called twice at one guest sp: directly, then through a BR veneer (a deeper
    stp x29, x30, [sp, #-32]!   // host frame in the lifted arms); the second longjmp must not take the first call's record
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x0
    bl sj_inner
    mov x20, x0
    mov x0, x19
    bl sj_hop
    add x0, x0, x20
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
sj_hop:                     // a veneer: BR through x16 to sj_inner (the lifted arms dispatch it: a deeper host frame)
    adr x16, sj_inner
    br x16
sj_inner:                   // setjmp, then a longjmp to it from two frames down; returns the second return's x0 + x19
    stp x29, x30, [sp, #-224]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x0
    movz x9, #0x5a17
    str x9, [sp, #208]      // the magic word of the jmp_buf at sp + 32
    add x0, sp, #32
    bl setjmp
    cbnz x0, 1f
    add x19, x19, #1
    add x0, sp, #32
    mov x1, #3
    bl sj_thrower
    mov x0, #0xdead
    b 2f
1:  add x0, x0, x19
2:  ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #224
    ret
sj_thrower:                 // x0 = jmp_buf, x1 = value: one frame with its own callee-saved state, then sj_deeper
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x0
    add x20, x1, #0
    mov x0, x19
    mov x1, x20
    bl sj_deeper
    add x0, x0, x19
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
sj_deeper:                  // the frame that calls longjmp
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl longjmp
    ldp x29, x30, [sp], #16
    ret
setjmp:                     // the veneer
    b _setjmp
_setjmp:                    // the AArch64 libc layout: x19-x30 at 0, sp at 104, d8-d15 at 112
    stp x19, x20, [x0, #0]
    stp x21, x22, [x0, #16]
    stp x23, x24, [x0, #32]
    stp x25, x26, [x0, #48]
    stp x27, x28, [x0, #64]
    stp x29, x30, [x0, #80]
    mov x2, sp
    str x2, [x0, #104]
    stp d8, d9, [x0, #112]
    stp d10, d11, [x0, #128]
    stp d12, d13, [x0, #144]
    stp d14, d15, [x0, #160]
    mov x0, #0
    ret
longjmp:                    // the magic word first (a random buffer returns), then the libc longjmp
    ldr x9, [x0, #176]
    movz x10, #0x5a17
    cmp x9, x10
    b.ne 1f
    ldp x19, x20, [x0, #0]
    ldp x21, x22, [x0, #16]
    ldp x23, x24, [x0, #32]
    ldp x25, x26, [x0, #48]
    ldp x27, x28, [x0, #64]
    ldp x29, x30, [x0, #80]
    ldr x2, [x0, #104]
    mov sp, x2
    ldp d8, d9, [x0, #112]
    ldp d10, d11, [x0, #128]
    ldp d12, d13, [x0, #144]
    ldp d14, d15, [x0, #160]
    cmp x1, #0
    csinc x0, x1, xzr, ne
    br x30
1:  ret
NSO_RO
    .balign 8               // NSO_EH_BEGIN_SYM with two exported names (setjmp, _setjmp)
__mod0:
    .ascii "MOD0"
    .word __dynamic - __mod0, __bss - __mod0, __bss - __mod0, __eh_hdr - __mod0, __eh_end - __mod0, 0
__dynamic:
    .quad 4, __dyn_hash, 6, __dyn_sym, 5, __dyn_str, 0, 0
__dyn_hash:
    .word 1, 3, 1, 0, 2, 0
    .balign 8
__dyn_sym:
    .quad 0, 0, 0
    .word __s_setjmp - __dyn_str
    .byte 0x12, 0
    .hword 1
    .quad setjmp, 0
    .word __s__setjmp - __dyn_str
    .byte 0x12, 0
    .hword 1
    .quad _setjmp, 0
__dyn_str:
    .byte 0
__s_setjmp:
    .asciz "setjmp"
__s__setjmp:
    .asciz "_setjmp"
    .balign 4
__eh_hdr:
    .byte 1, 0x1b, 0x03, 0x3b
    .word 0
    .word (__eh_tab_end - __eh_tab) / 8
__eh_tab:
EH sj_main
EH sj_two
EH sj_twice
EH sj_hop
EH sj_inner
EH sj_thrower
EH sj_deeper
EH setjmp
EH _setjmp
EH longjmp
NSO_END
