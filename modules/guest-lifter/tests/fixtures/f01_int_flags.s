// integer ALU, flags, conditional select, a counted loop (backward branch)
.include "nso.inc"
NSO_HEAD
sum_to:                     // x0 = 1 + 2 + ... + w0
    mov x1, #0
1:  cbz w0, 2f
    add x1, x1, w0, uxtw
    sub w0, w0, #1
    b 1b
2:  mov x0, x1
    ret
flags:
    adds x2, x0, x1
    cset w3, cs
    subs w4, w0, w1
    csel x0, x2, x4, gt
    csinc x1, x0, x1, eq
    ccmp x0, #5, #4, ne
    cneg x0, x0, mi
    adc x0, x0, x3
    sbcs w1, w1, w4
    tst x0, #0xff00
    b.ne 3f
    neg x0, x0
3:  ret
NSO_RO
NSO_EH_BEGIN
EH sum_to
EH flags
NSO_END
