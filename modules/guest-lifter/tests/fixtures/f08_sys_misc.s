// system registers, supervisor call, breakpoint, bitfield and multiply/divide ops
.include "nso.inc"
NSO_HEAD
sys:
    mrs x0, tpidrro_el0
    mrs x1, tpidr_el0
    msr tpidr_el0, x1
    mrs x2, cntvct_el0
    mrs x3, cntfrq_el0
    mrs x4, fpcr
    msr fpcr, x4
    svc #0x1f
    ret
bits:
    clz x0, x0
    rbit w1, w1
    rev x2, x2
    ubfx x3, x0, #4, #8
    bfi w1, w0, #8, #4
    sbfiz x4, x1, #2, #16
    extr x5, x0, x1, #12
    madd x6, x0, x1, x2
    umulh x7, x0, x1
    udiv w8, w0, w1
    sdiv x9, x0, x1
    ret
traps:
    cbz x0, 1f
    brk #0x10
1:  udf #0
NSO_RO
NSO_EH_BEGIN
EH sys
EH bits
EH traps
NSO_END
