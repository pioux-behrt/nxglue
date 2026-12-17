// fn-difftest fixture (our own code): the instructions NCE patches (M17 step 2a). SVCs in a loop with live
// caller-saved integer, vector and flag state and x18 read after them; TPIDRRO/TPIDR reads and writes (x16/x17 as
// operands, the trampolines' scratch registers); the counter (monotonic) and its frequency; a counter read into x16
// and x30; an exclusive loop beside an SVC; DC ZVA; an F3 shape (SVC between LDXR and STXR) that never runs.
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
svc_loop:                   // 1-4 SVCs; x9-x15, x18, v0-v7, v16-v31 and NZCV live across each
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    and x9, x0, #3
    add x9, x9, #1
    mov x10, x1
    mov x11, x2
    mov x12, #0
1:  eor x12, x12, x10
    add x10, x10, x11
    adds x13, x10, x18
    mov x14, x9
    add v16.2d, v16.2d, v17.2d
    svc #0x1f
    csel x15, x0, x1, cs
    add x12, x12, x15
    eor x12, x12, x18
    add x12, x12, x13
    add v16.2d, v16.2d, v17.2d
    eor v18.16b, v18.16b, v1.16b
    orr v20.16b, v20.16b, v7.16b
    add v31.2d, v31.2d, v24.2d
    subs x9, x9, #1
    b.ne 1b
    add x0, x12, x14
    mov x1, v16.d[0]
    add x0, x0, x1
    mov x1, v18.d[1]
    eor x0, x0, x1
    ldp x29, x30, [sp], #16
    ret
svc_vec:                    // SVC results with v0-v7 and v8-v15 (low and high halves) live
    mov v8.d[1], x3
    add v9.2d, v9.2d, v10.2d
    svc #0x7
    add v0.2d, v0.2d, v8.2d
    eor v1.16b, v1.16b, v9.16b
    svc #0x24
    mov x2, v8.d[1]
    add x0, x0, x2
    mov x3, v15.d[1]
    eor x1, x1, x3
    ret
tls_rw:                     // the IPC-buffer pattern through TPIDRRO, a TPIDR round trip, x16/x17 operands
    mrs x8, tpidrro_el0
    ldr x2, [x8]
    str x0, [x8, #8]
    mrs x9, tpidr_el0
    msr tpidr_el0, x1
    mrs x16, tpidr_el0
    msr tpidr_el0, x16
    mrs x17, tpidrro_el0
    add x0, x2, x16
    eor x0, x0, x17
    sub x0, x0, x9
    msr tpidr_el0, x9
    ret
tls_set:                    // leaves TPIDR_EL0 changed (the harness prints it)
    mrs x3, tpidr_el0
    ldr x4, [x3]
    msr tpidr_el0, x0
    mrs x5, tpidr_el0
    eor x0, x4, x5
    ret
counter:                    // the counter rises; the frequency is the Switch's
    mrs x2, cntvct_el0
    mrs x3, cntpct_el0
    mrs x4, cntfrq_el0
    sub x0, x3, x2
    cmp x3, x2
    cset x1, hi
    add x0, x0, x4
    mrs x16, cntvct_el0
    add x0, x0, x16
    mov x5, x30
    mrs x30, cntvct_el0
    add x0, x0, x30
    mov x30, x5
    ret
excl_svc:                   // an exclusive add, then an SVC after the store-exclusive (not F3)
    and x0, x0, #~7
1:  ldaxr x2, [x0]
    add x2, x2, x1
    stlxr w3, x2, [x0]
    cbnz w3, 1b
    svc #0x1f
    add x0, x0, x2
    ret
zva:                        // DC ZVA of the 64-byte block at x0 (the lifter assumes DCZID 4)
    and x0, x0, #~63
    ldr x2, [x0, #8]
    dc zva, x0
    ldr x3, [x0, #8]
    ldr x4, [x0, #56]
    add x0, x2, x3
    add x0, x0, x4
    ret
f3_shape:                   // never runs (x0 == x0); the census must count its SVC as F3
    cmp x0, x0
    b.ne 1f
    add x0, x0, #1
    ret
1:  ldxr x2, [x0]
    svc #0x1f
    stxr w3, x2, [x0]
    ret
NSO_RO
NSO_EH_BEGIN
EH svc_loop
EH svc_vec
EH tls_rw
EH tls_set
EH counter
EH excl_svc
EH zva
EH f3_shape
NSO_END
