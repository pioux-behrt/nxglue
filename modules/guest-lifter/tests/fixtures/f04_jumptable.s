// jump tables: word offsets in rodata (adrp+add, ldrsw) and the compact byte form (adr base, ldrb, lsl #2)
.include "nso.inc"
NSO_HEAD
sw_word:
    cmp w0, #3
    b.hi 9f
    adrp x8, tbl_word
    add x8, x8, :lo12:tbl_word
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
sw_byte:
    cmp w0, #2
    b.hi 29f
    adrp x9, tbl_byte
    add x9, x9, :lo12:tbl_byte
    adr x10, 20f
    ldrb w11, [x9, w0, uxtw]
    add x10, x10, x11, lsl #2
    br x10
20: mov w0, #20
    ret
21: mov w0, #21
    ret
22: mov w0, #22
    ret
29: mov w0, #0
    ret
NSO_RO
    .balign 4
tbl_word:
    .word 10b - tbl_word, 11b - tbl_word, 12b - tbl_word, 13b - tbl_word
tbl_byte:
    .byte (20b - 20b) / 4, (21b - 20b) / 4, (22b - 20b) / 4
NSO_EH_BEGIN
EH sw_word
EH sw_byte
NSO_END
