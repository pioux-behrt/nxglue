// fn-difftest fixture (our own code): every condition after every flag-setting shape (CMP/CMN/TST/ANDS, 32 and
// 64 bit, immediates, ADCS/SBCS with an incoming carry, CCMP chains), through CSET, B.cond and CSEL-family ops,
// plus CBZ/CBNZ/TBZ/TBNZ. Each function returns a bit mask of the conditions that held.
// SPDX-License-Identifier: MIT
.include "nso.inc"
.macro CONDMASK dst
    mov \dst, #0
    .irp cc, eq, ne, cs, cc, mi, pl, vs, vc, hi, ls, ge, lt, gt, le
    cset x9, \cc
    orr \dst, x9, \dst, lsl #1
    .endr
.endm
.macro BRMASK dst
    mov \dst, #0
    .irp cc, eq, ne, cs, cc, mi, pl, vs, vc, hi, ls, ge, lt, gt, le
    lsl \dst, \dst, #1
    b.\cc 1f
    b 2f
1:  orr \dst, \dst, #1
2:
    .endr
.endm
NSO_HEAD
cmp64:
    cmp x0, x1
    CONDMASK x0
    ret
cmp32:
    cmp w0, w1
    CONDMASK x0
    ret
cmn64:
    cmn x0, x1
    CONDMASK x0
    ret
cmn32:
    cmn w0, w1
    CONDMASK x0
    ret
tst64:
    tst x0, x1
    CONDMASK x0
    ret
ands32:
    ands w2, w0, w1
    CONDMASK x0
    eor x0, x0, x2, lsl #20
    ret
subs_imm:
    subs x2, x0, #0x123
    CONDMASK x0
    eor x0, x0, x2, lsl #16
    ret
cmp_neg_imm32:
    cmp w0, #-1
    CONDMASK x0
    ret
adcs64:
    cmp x2, x3
    adcs x4, x0, x1
    CONDMASK x0
    eor x0, x0, x4, lsl #14
    ret
sbcs32:
    cmp x2, x3
    sbcs w4, w0, w1
    CONDMASK x0
    eor x0, x0, x4, lsl #14
    ret
ccmp_chain:
    cmp x0, x1
    ccmp x2, x3, #4, ge
    ccmp w0, #5, #2, lt
    ccmn x1, #3, #9, ne
    CONDMASK x0
    ret
br_cmp64:
    cmp x0, x1
    BRMASK x0
    ret
br_cmn32:
    cmn w0, w1
    BRMASK x0
    ret
br_ccmp:
    cmp w0, w1
    ccmp x2, x3, #0, hi
    BRMASK x0
    ret
csel_family:
    cmp x0, x1
    csel x4, x2, x3, ge
    csinc x5, x2, x3, lt
    csinv x6, x2, x3, hi
    csneg x7, x2, x3, le
    cmp w2, w3
    csel w8, w0, w1, mi
    cneg x10, x2, vs
    eor x0, x4, x5, ror #13
    eor x0, x0, x6, ror #29
    eor x0, x0, x7, ror #41
    eor x0, x0, x8, ror #3
    eor x0, x0, x10
    ret
cb_tb:
    mov x9, #0
    cbz x0, 1f
    orr x9, x9, #1
1:  cbnz w1, 2f
    orr x9, x9, #2
2:  tbz x2, #63, 3f
    orr x9, x9, #4
3:  tbnz w3, #5, 4f
    orr x9, x9, #8
4:  tbz x0, #0, 5f
    orr x9, x9, #16
5:  mov x0, x9
    ret
NSO_RO
NSO_EH_BEGIN
EH cmp64
EH cmp32
EH cmn64
EH cmn32
EH tst64
EH ands32
EH subs_imm
EH cmp_neg_imm32
EH adcs64
EH sbcs32
EH ccmp_chain
EH br_cmp64
EH br_cmn32
EH br_ccmp
EH csel_family
EH cb_tb
NSO_END
