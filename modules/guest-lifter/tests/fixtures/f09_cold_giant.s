// one function longer than the cold-giant rule (gencold 3000 lines): marked optnone; one small function stays hot
.include "nso.inc"
NSO_HEAD
giant:
    .rept 3100
    add x0, x0, x1
    .endr
    ret
small:
    add x0, x0, x1
    ret
NSO_RO
NSO_EH_BEGIN
EH giant
EH small
NSO_END
