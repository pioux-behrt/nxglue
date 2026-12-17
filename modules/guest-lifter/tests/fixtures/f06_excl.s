// exclusives and atomics: ldxr/stxr loop, acquire/release forms, barriers; pair exclusives and CAS
// (r0 lifted the pair and CAS forms to rt_udf traps; LH1 lifts them: ldx128/stx128, ldx64/stx64, cas*, cas128)
.include "nso.inc"
NSO_HEAD
atomic_add:
1:  ldaxr w2, [x0]
    add w2, w2, w1
    stlxr w3, w2, [x0]
    cbnz w3, 1b
    dmb ish
    mov w0, w2
    ret
excl64:
    ldxr x2, [x0]
    stxr w3, x1, [x0]
    clrex
    ldar x4, [x0]
    stlr x1, [x0]
    ret
pair_cas:
    ldxp x2, x3, [x0]
    stxp w4, x2, x3, [x0]
    .arch_extension lse
    cas x1, x2, [x0]
    ldaxp w2, w3, [x0]
    stlxp w4, w2, w3, [x0]
    casp x2, x3, x4, x5, [x0]
    caspal w6, w7, w8, w9, [x0]
    casal w1, w2, [x0]
    casb w1, w2, [x0]
    ret
NSO_RO
NSO_EH_BEGIN
EH atomic_add
EH excl64
EH pair_cas
NSO_END
