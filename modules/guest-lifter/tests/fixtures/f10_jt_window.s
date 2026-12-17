// jump-table guard window: 24 FP instructions between the b.hi guard and the br (as one game f_70009b1380 has
// 34). With jt_window 16 the backward scan stops before the guard and the br goes to the in-function dispatch;
// with 48 (the default) the switch is resolved. Our own code.
.include "nso.inc"
NSO_HEAD
sw_far:
    cmp w0, #3
    b.hi 9f
    adrp x8, tbl_far
    add x8, x8, :lo12:tbl_far
    .rept 12
    fadd d0, d0, d1
    fmul d1, d1, d2
    .endr
    ldrsw x9, [x8, w0, uxtw #2]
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
tbl_far:
    .word 10b - tbl_far, 11b - tbl_far, 12b - tbl_far, 13b - tbl_far
NSO_EH_BEGIN
EH sw_far
NSO_END
