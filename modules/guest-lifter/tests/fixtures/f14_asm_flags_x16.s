// asm batches whose NZCV temp sits next to 7, 8 and 9 scratch registers (glgen asm_flags_reg): one run of FP moves
// from general registers, then fccmp (reads and writes NZCV) and fcsel (reads it), and moves back to general registers.
// With 8 or 9 operands the 8th is mapped to x16, so the flags temp must be x8; with 7 it stays x16.
.include "nso.inc"
NSO_HEAD
batch7:
    fmov d0, x1
    fmov d1, x2
    fmov d2, x3
    fmov d3, x4
    fmov d4, x5
    fmov d5, x6
    fmov d6, x7
    fccmp d5, d6, #4, ne
    fcsel d0, d6, d5, gt
    fmov x7, d0
    ret
batch8:
    fmov d0, x1
    fmov d1, x2
    fmov d2, x3
    fmov d3, x4
    fmov d4, x5
    fmov d5, x6
    fmov d6, x7
    fmov d7, x8
    fccmp d6, d7, #4, ne
    fcsel d0, d7, d6, gt
    fmov x8, d0
    ret
batch9:
    fmov d0, x1
    fmov d1, x2
    fmov d2, x3
    fmov d3, x4
    fmov d4, x5
    fmov d5, x6
    fmov d6, x7
    fmov d7, x8
    fccmp d6, d7, #8, eq
    fcsel d0, d7, d6, lt
    fmov x9, d0
    fmov x8, d6
    ret
NSO_RO
NSO_EH_BEGIN
EH batch7
EH batch8
EH batch9
NSO_END
