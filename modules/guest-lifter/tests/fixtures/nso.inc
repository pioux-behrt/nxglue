// nso.inc: a minimal NSO image layout for guest-lifter test fixtures (our own code; no game bytes).
// SPDX-License-Identifier: MIT
// A fixture: NSO_HEAD, its functions, NSO_RO, optional rodata (jump tables), NSO_EH_BEGIN, one EH <fn> per
// function start (the .eh_frame_hdr table gen.py reads boundaries from), NSO_END. tests/mknso.py links it at 0
// and wraps text [0, __text_end) and rodata [__ro_start, __ro_end) as an uncompressed NSO.
.macro NSO_HEAD
    .text
    .globl _start
_start:
    b __fixture_first
    .word __mod0 - _start
    .balign 16
__fixture_first:
.endm
.macro NSO_RO
    .balign 4
__text_end:
    .balign 0x1000
__ro_start:
.endm
.macro NSO_EH_BEGIN
    .balign 8
__mod0:
    .ascii "MOD0"
    .word __dynamic - __mod0, __bss - __mod0, __bss - __mod0, __eh_hdr - __mod0, __eh_end - __mod0, 0
__dynamic:
    .quad 0, 0
__eh_hdr:
    .byte 1, 0x1b, 0x03, 0x3b
    .word 0
    .word (__eh_tab_end - __eh_tab) / 8
__eh_tab:
.endm
.macro NSO_EH_BEGIN_SYM sym
// NSO_EH_BEGIN with a dynamic symbol table of one exported function \sym (DT_HASH/DT_SYMTAB/DT_STRTAB), so that
// gen.py --hle can name it (difftest: replace hooks)
    .balign 8
__mod0:
    .ascii "MOD0"
    .word __dynamic - __mod0, __bss - __mod0, __bss - __mod0, __eh_hdr - __mod0, __eh_end - __mod0, 0
__dynamic:
    .quad 4, __dyn_hash, 6, __dyn_sym, 5, __dyn_str, 0, 0
__dyn_hash:
    .word 1, 2, 1, 0, 0
    .balign 8
__dyn_sym:
    .quad 0, 0, 0
    .word 1
    .byte 0x12, 0
    .hword 1
    .quad \sym, 0
__dyn_str:
    .byte 0
    .asciz "\sym"
    .balign 4
__eh_hdr:
    .byte 1, 0x1b, 0x03, 0x3b
    .word 0
    .word (__eh_tab_end - __eh_tab) / 8
__eh_tab:
.endm
.macro EH fn
    .word \fn - __eh_hdr, 0
.endm
.macro NSO_END
__eh_tab_end:
__eh_end:
    .balign 16
__ro_end:
__bss:
.endm
