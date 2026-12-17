// R6 (glgen --excl idiom): exclusive retry loops on a stack slot. Matched shapes (one host atomic) and near misses
// that keep the exact ldx/stx path. Each returns the loaded value, the stored value, the status and the slot after.
.include "nso.inc"
NSO_HEAD
add_imm_w:                  // LDAXR/ADD #imm/STLXR, 32 bits, Rd != Rt
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldaxr w0, [x3]
    add w2, w0, #0x123
    stlxr w4, w2, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
sub_reg_x:                  // LDXR/SUB shifted register/STXR, 64 bits
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldxr x0, [x3]
    sub x2, x0, x6, lsl #3
    stxr w4, x2, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
orr_imm_sp:                 // ORR #imm in place (Rd == Rt), base register sp
    sub sp, sp, #16
    str x1, [sp]
1:  ldaxr x0, [sp]
    orr x0, x0, #0xff00
    stlxr w4, x0, [sp]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
and_reg_w:                  // AND register, 32 bits
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldxr w0, [x3]
    and w2, w0, w6
    stlxr w4, w2, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
eor_ror_x:                  // EOR register with ROR, 64 bits
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldaxr x0, [x3]
    eor x2, x0, x7, ror #5
    stlxr w4, x2, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
swap_x:                     // swap: LDAXR/STLXR of an independent register
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldaxr x0, [x3]
    stlxr w4, x6, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
byte_add:                   // LDXRB/ADD/STXRB: a 32-bit add, the low byte stored (Rd keeps the carry out)
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldxrb w0, [x3]
    add w2, w0, w6
    stxrb w4, w2, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
half_eor:                   // LDAXRH/EOR #imm/STLXRH
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldaxrh w0, [x3]
    eor w2, w0, #0xf0f0f0f0
    stlxrh w4, w2, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
miss_twice:                 // near miss: the operand is Rt itself (exact path)
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldxr x0, [x3]
    add x2, x0, x0
    stxr w4, x2, [x3]
    cbnz w4, 1b
    ldr x5, [sp]
    add sp, sp, #16
    ret
miss_flags:                 // near miss: ADDS sets flags (exact path)
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldxr w0, [x3]
    adds w2, w0, #1
    stxr w4, w2, [x3]
    cbnz w4, 1b
    cset w7, eq
    ldr x5, [sp]
    add sp, sp, #16
    ret
miss_cas:                   // near miss: a compare-and-swap loop with an early exit (exact path)
    sub sp, sp, #16
    str x1, [sp]
    mov x3, sp
1:  ldaxr x0, [x3]
    cmp x0, x6
    b.ne 2f
    stlxr w4, x7, [x3]
    cbnz w4, 1b
2:  clrex
    ldr x5, [sp]
    add sp, sp, #16
    ret
NSO_RO
NSO_EH_BEGIN
EH add_imm_w
EH sub_reg_x
EH orr_imm_sp
EH and_reg_w
EH eor_ror_x
EH swap_x
EH byte_add
EH half_eor
EH miss_twice
EH miss_flags
EH miss_cas
NSO_END
