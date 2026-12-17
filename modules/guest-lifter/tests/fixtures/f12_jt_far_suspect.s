// far guard (more than 16 instructions back) that is not the table's guard: the b.hi on w0 is unrelated to the index w1,
// which is constant, so the emulated table has one target. The sanity rule labels the br `all` instead. Our own code.
.include "nso.inc"
NSO_HEAD
sw_farsus:
    cmp w0, #3
    b.hi 9f
    adrp x8, tbl_sus
    add x8, x8, :lo12:tbl_sus
    mov w1, #1
    .rept 10
    fadd d4, d4, d5
    fmul d5, d5, d6
    .endr
    ldrsw x9, [x8, w1, uxtw #2]
    add x9, x8, x9
    br x9
10: mov w0, #10
    ret
11: mov w0, #11
    ret
12: mov w0, #12
    ret
13: mov w0, #13
    ret
9:  mov w0, #0
    ret
NSO_RO
    .balign 4
tbl_sus:
    .word 10b - tbl_sus, 11b - tbl_sus, 12b - tbl_sus, 13b - tbl_sus
NSO_EH_BEGIN
EH sw_farsus
NSO_END
