// fn-difftest fixture (our own code): counter reads whose values differ between forms (rt_ticks steps vs the real
// CNTVCT_EL0 of NCE's native counter form, M17 step 2b) but whose relations do not: each function leaves only
// "did not go back" flags and the (patched) frequency, and clears every register that held a raw counter value.
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
counter_mono:               // CNTVCT twice around a short loop, then CNTPCT: none goes back; x1 = the frequency
    mrs x2, cntvct_el0
    mov x3, #64
1:  subs x3, x3, #1
    b.ne 1b
    mrs x4, cntvct_el0
    cmp x4, x2
    cset x0, hs
    mrs x5, cntpct_el0
    cmp x5, x4
    cset x6, hs
    and x0, x0, x6
    mrs x1, cntfrq_el0
    mov x2, #0
    mov x4, #0
    mov x5, #0
    mov x6, #0
    cmp x0, #1
    ret
counter_svc:                // a host call between two reads; reads into x16, x17 and xzr (trampoline scratch cases)
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mrs x9, cntvct_el0
    svc #0x1e
    mrs x16, cntvct_el0
    mrs xzr, cntpct_el0
    mrs x17, cntpct_el0
    cmp x16, x9
    cset x10, hs
    cmp x17, x16
    cset x11, hs
    and x0, x10, x11
    eor x0, x0, x1
    mov x9, #0
    mov x16, #0
    mov x17, #0
    cmp x0, #0
    ldp x29, x30, [sp], #16
    ret
counter_callee:             // reads into callee-saved registers (the SDK's TimedWait: mrs x20, cntpct_el0): the
    stp x19, x20, [sp, #-32]!   // host-call form must hand the value back in x19-x29 too, not the stub's saved copy
    stp x29, x30, [sp, #16]
    mov x19, #0
    mov x20, #0
    mrs x20, cntpct_el0
    mrs x19, cntvct_el0
    cmp x20, #0
    cset x0, ne
    cmp x19, x20
    cset x6, hs
    and x0, x0, x6
    mov x6, #0
    cmp x0, #1
    ldp x29, x30, [sp, #16]
    ldp x19, x20, [sp], #32
    ret
NSO_RO
NSO_EH_BEGIN
EH counter_mono
EH counter_svc
EH counter_callee
NSO_END
