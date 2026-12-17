// GC-roots fixture (our own code): a pointer held in callee-saved x19 across a call into a spinning callee that saves
// and reuses x19 (the shape a stop-the-world collector meets in compiled code). SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
gc_outer:                   // x0 = object pointer, x1 = flag word address; returns the object pointer
    stp x29, x30, [sp, #-32]!
    stp x19, x20, [sp, #16]
    mov x29, sp
    mov x19, x0
    mov x0, x1
    bl gc_spin
    mov x0, x19
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
gc_spin:                    // x0 = flag word address: call a leaf until the word is non-zero; reuses x19
    stp x29, x30, [sp, #-32]!
    stp x19, x20, [sp, #16]
    mov x29, sp
    mov x19, x0
    mov x20, #0
1:  mov x0, x20
    bl gc_leaf
    mov x20, x0
    ldr w8, [x19]
    cbz w8, 1b
    mov x0, x20
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
gc_leaf:
    add x0, x0, #1
    ret
NSO_RO
NSO_EH_BEGIN
EH gc_outer
EH gc_spin
EH gc_leaf
NSO_END
