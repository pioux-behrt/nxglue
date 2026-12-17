// fn-difftest fixture (our own code): calls into the host (NCE M17 step 2b). Calls through fake HLE addresses
// (0x7080000000 + 16 * slot: BLR, a tail BR, from x16 and from other registers) with callee-saved integer and
// vector state live across them, and calls of d07_hook_target, which tests/difftest/hle_hook.txt names: under
// gen.py --hle its body is the host's hle_d07_hook_target (lifted) / a replace hook (native).
// SPDX-License-Identifier: MIT
.include "nso.inc"
NSO_HEAD
hle_calls:                  // three HLE calls; x19-x22, v8-v9 (low halves) and the results live across them
    stp x29, x30, [sp, #-48]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp d8, d9, [sp, #-16]!
    mov x19, x0
    mov x20, x1
    fmov d8, x2
    movz x16, #0x70, lsl #32
    movk x16, #0x8000, lsl #16
    add x21, x16, #0x30     // slot 3
    blr x16                 // slot 0
    add x22, x0, x19
    fmov d9, x0
    mov x0, x20
    blr x21
    eor x22, x22, x0
    add x22, x22, x16
    movz x8, #0x70, lsl #32
    movk x8, #0x8000, lsl #16
    add x8, x8, #0x110      // slot 17
    mov x1, x19
    blr x8
    add x0, x0, x22
    fmov x1, d8
    add x0, x0, x1
    fmov x1, d9
    eor x0, x0, x1
    ldp d8, d9, [sp], #16
    ldp x21, x22, [sp, #32]
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #48
    ret
hle_tail:                   // a tail call into the host: it returns to our caller
    add x0, x0, x1
    movz x17, #0x70, lsl #32
    movk x17, #0x8000, lsl #16
    add x17, x17, #0x50     // slot 5
    br x17
d07_hook_target:            // replaced by the host under --hle (this body never runs then)
    add x0, x0, x0, lsl #1
    add x0, x0, #1
    eor x1, x1, x0
    ret
hook_callers:               // two direct calls of the hooked function with state live across them
    stp x29, x30, [sp, #-32]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    mov x19, x0
    mov x20, x2
    bl d07_hook_target
    add x19, x19, x0
    mov x0, x20
    bl d07_hook_target
    eor x0, x0, x19
    add x0, x0, x1
    ldp x19, x20, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
hook_via_ptr:               // the hooked function through a register (a callback)
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    adr x9, d07_hook_target
    blr x9
    add x0, x0, #7
    ldp x29, x30, [sp], #16
    ret
NSO_RO
NSO_EH_BEGIN_SYM d07_hook_target
EH hle_calls
EH hle_tail
EH d07_hook_target
EH hook_callers
EH hook_via_ptr
NSO_END
