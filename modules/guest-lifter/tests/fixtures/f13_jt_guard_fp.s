// jump-table guard with FP loads between the cmp and its b.hi (as one game function has: cmp w23, #6 ; ldr s1 ;
// ldr s2 ; b.hi ; byte table off an adr base, with an fmov and a vector mov before the br whose Vd number equals the
// br register's). With --simd asm the two loads are native asm instructions: the table must resolve to the same
// switch as with --simd c, never to a tail call out of the function. Our own code.
.include "nso.inc"
NSO_HEAD
sw_guard_fp:
    cmp w0, #2
    ldr s1, [x1]
    ldr s2, [x2]
    b.hi 29f
    mov w8, w0
    adrp x11, tbl_guard_fp
    add x11, x11, :lo12:tbl_guard_fp
    adr x9, 20f
    ldrb w10, [x11, x8]
    add x9, x9, x10, lsl #2
    fmov s8, w3
    mov v9.16b, v16.16b
    br x9
20: fadd s0, s1, s2
    ret
21: fsub s0, s1, s2
    ret
22: fmul s0, s1, s2
    ret
29: fmov s0, s8
    ret
NSO_RO
    .balign 4
tbl_guard_fp:
    .byte (20b - 20b) / 4, (21b - 20b) / 4, (22b - 20b) / 4
NSO_EH_BEGIN
EH sw_guard_fp
NSO_END
