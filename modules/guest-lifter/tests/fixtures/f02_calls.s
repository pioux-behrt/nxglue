// direct call, tail call, indirect call/branch, return with x30 handling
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
    b leaf                  // tail call
indirect:
    stp x29, x30, [sp, #-16]!
    blr x1
    ldp x29, x30, [sp], #16
    br x2
NSO_RO
NSO_EH_BEGIN
EH leaf
EH caller
EH indirect
NSO_END
