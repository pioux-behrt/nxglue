// compact ADR jump table with wide windows: 15 instructions between the ADR and the ADD, 17 between the ADD and the BR
// (SDK 10+ codegen reaches 19 and 47). With the old fixed window of 12 the ADR's label is taken as a function
// entry and the function splits; with --adr-window 48 (the default) it is one function. Our own code.
.include "nso.inc"
NSO_HEAD
sw_adrwide:
    cmp w0, #2
    b.hi 29f
    adr x10, 20f
    adrp x9, tbl_wide
    add x9, x9, :lo12:tbl_wide
    ldrb w11, [x9, w0, uxtw]
    .rept 7
    fadd d4, d4, d5
    fmul d5, d5, d6
    .endr
    nop
    add x10, x10, x11, lsl #2
    .rept 8
    fadd d4, d4, d5
    fmul d5, d5, d6
    .endr
    nop
    br x10
20: mov w0, #20
    ret
21: mov w0, #21
    ret
22: mov w0, #22
    ret
29: mov w0, #0
    ret
NSO_RO
    .balign 4
tbl_wide:
    .byte (20b - 20b) / 4, (21b - 20b) / 4, (22b - 20b) / 4
NSO_EH_BEGIN
EH sw_adrwide
NSO_END
