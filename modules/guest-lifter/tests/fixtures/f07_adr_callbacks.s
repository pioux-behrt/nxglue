// code addresses materialized in registers: adr and adrp+add of a function that nothing calls directly
// (gen.py adds them as function starts); the callback has no EH entry of its own
.include "nso.inc"
NSO_HEAD
register_cb:
    adr x0, cb_one
    adrp x1, cb_two
    add x1, x1, :lo12:cb_two
    ret
cb_one:
    mov w0, #1
    ret
cb_two:
    mov w0, #2
    ret
NSO_RO
NSO_EH_BEGIN
EH register_cb
NSO_END
