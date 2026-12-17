// a function that calls and returns (no tail jump), and a call-free loop: --preempt lean drops the entry check of
// the first only (its back edges would carry LOOP_EDGE; the loop keeps its entry check)
.include "nso.inc"
NSO_HEAD
leaf:
    add x0, x0, #1
    ret
caller:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl leaf
    bl leaf
    ldp x29, x30, [sp], #16
    ret
count:
    mov x1, #0
1:  add x1, x1, #1
    cmp x1, x0
    b.lt 1b
    mov x0, x1
    ret
NSO_RO
NSO_EH_BEGIN
EH leaf
EH caller
EH count
NSO_END
