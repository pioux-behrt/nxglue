// a01_core: one small AArch32 (A32) module for the a32 frontend goldens (tests/test_golden32.py). Our own code; no
// game bytes. Layout: NSO header words at 0 (b, MOD0 offset), the functions, then rodata with MOD0, an ELF32 dynamic
// table (DT_HASH / DT_SYMTAB / DT_STRTAB / DT_REL) and one R_ARM_RELATIVE code pointer. tests/mknso32.py links it at 0.
// SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .fpu neon-vfpv4
    .text
    .globl _start
_start:
    b fx_main
    .word __mod0 - _start

fx_main:                        // calls, an adr code pointer through blx, setjmp, svc, TLS
    push {r4, r5, r11, lr}
    add r11, sp, #8
    mov r4, r0
    bl fx_flags
    bl fx_mem
    mov r0, r4
    bl fx_switch
    bl fx_vfp
    bl fx_neon
    bl fx_excl
    bl fx_named
    bl fx_hle
    adr r3, fx_indirect
    blx r3
    mov r0, sp
    bl setjmp
    svc #0x26
    mrc p15, 0, r0, c13, c0, 3
    pop {r4, r5, r11, pc}

fx_flags:                       // data processing, flags, conditions, multiply, bit fields, a loop
    adds r0, r0, r1
    adcs r2, r2, r3
    movs r1, r1, lsl #3
    subne r0, r0, #1
    rsbs r2, r0, #0
    cmp r0, r1
    movgt r0, r1
    mvnle r0, r2
    mul r2, r0, r1
    umull r0, r1, r2, r3
    clz r3, r0
    ubfx r1, r0, #4, #8
    bfi r0, r1, #8, #4
    sxtb r2, r1
    uxth r3, r0
    rev r0, r0
    qadd r1, r0, r2
    uadd8 r2, r0, r1
    sel r3, r0, r1
1:  subs r2, r2, #1
    bne 1b
    bx lr

fx_mem:                         // addressing modes, ldrd, ldm / stm, a literal-pool load
    push {r4-r7, lr}
    ldr r4, [r0, #4]
    ldr r5, [r0, #8]!
    ldrb r6, [r0], #1
    strh r6, [r0, #2]
    ldrsb r7, [r0, r1]
    str r4, [r0, r1, lsl #2]
    ldrd r4, r5, [r0]
    stmia r0!, {r4-r7}
    ldmdb r0, {r4, r5}
    ldr r1, .Lmem_lit
    add r0, r0, r1
    pop {r4-r7, pc}
.Lmem_lit:
    .word 0x12345678

fx_switch:                      // a jump table: add pc, pc, rM, lsl #2 over a run of b, bound by the cmp
    cmp r0, #3
    addls pc, pc, r0, lsl #2
    b .Lsw_def
    b .Lsw0
    b .Lsw1
    b .Lsw2
    b .Lsw3
.Lsw0:
    mov r0, #10
    bx lr
.Lsw1:
    mov r0, #11
    bx lr
.Lsw2:
    mov r0, #12
    bx lr
.Lsw3:
    mov r0, #13
    bx lr
.Lsw_def:
    mov r0, #0
    bx lr

fx_vfp:                         // VFP scalar: convert, arithmetic, compare into APSR, a pc-relative vldr
    vmov s0, r0
    vcvt.f32.s32 s0, s0
    vldr s1, .Lvfp_lit
    vadd.f32 s2, s0, s1
    vmul.f32 s3, s2, s2
    vcvt.f64.f32 d2, s3
    vsqrt.f64 d3, d2
    vcmp.f64 d3, d2
    vmrs APSR_nzcv, fpscr
    vmovgt.f64 d3, d2
    vcvt.s32.f64 s0, d3
    vmov r0, s0
    vpush {d8}
    vpop {d8}
    bx lr
.Lvfp_lit:
    .float 1.5

fx_neon:                        // NEON: structure load / store, integer and float lanes, dup, ext, immediate
    vld1.32 {d0, d1}, [r0]
    vadd.i32 q1, q0, q0
    vmul.f32 q2, q1, q0
    vdup.32 q3, r1
    vext.8 q1, q2, q3, #4
    vst1.32 {d2, d3}, [r0]!
    vmov.i32 q0, #0
    bx lr

fx_excl:                        // exclusive monitor loop + barrier
1:  ldrex r2, [r0]
    add r2, r2, #1
    strex r3, r2, [r0]
    cmp r3, #0
    bne 1b
    dmb ish
    mov r0, r2
    bx lr

fx_named:                       // a FUNC symbol: f_fx_named__<addr> with guest_syms on
    mov r0, #7
    bx lr

fx_hle:                         // a FUNC symbol listed in hle32.txt: its body becomes hle_fx_hle(c)
    mov r0, #8
    bx lr

fx_indirect:                    // reached only through adr + blx (rt32_dispatch)
    bx lr

fx_via_reloc:                   // reached only through the R_ARM_RELATIVE pointer below (a function seed)
    mov r0, #9
    bx lr

fx_thumb:                       // a FUNC symbol whose blx imm (Thumb interworking) is not supported: rt32_udf trap
    .word 0xfa000000
    bx lr

setjmp:                         // the name gen32.py turns a call to into RT32_SETJMP
    mov r0, #0
    bx lr

    .balign 4
__text_end:
    .balign 0x1000
__ro_start:
__ptr_slot:
    .word fx_via_reloc - _start
    .balign 8
__mod0:
    .ascii "MOD0"
    .word __dynamic - __mod0, __bss - __mod0, __bss - __mod0, 0, 0, 0
__dynamic:
    .word 4, __hash - _start
    .word 6, __symtab - _start
    .word 5, __strtab - _start
    .word 17, __rel - _start
    .word 18, __rel_end - __rel
    .word 0, 0
__hash:
    .word 1, 6, 0, 0, 0, 0, 0, 0, 0, 0
__symtab:
    .word 0, 0, 0
    .byte 0, 0
    .short 0
    .word __s_named - __strtab, fx_named - _start, 8
    .byte 0x12, 0
    .short 1
    .word __s_hle - __strtab, fx_hle - _start, 8
    .byte 0x12, 0
    .short 1
    .word __s_thumb - __strtab, fx_thumb - _start, 8
    .byte 0x12, 0
    .short 1
    .word __s_setjmp - __strtab, setjmp - _start, 8
    .byte 0x12, 0
    .short 1
    .word __s_main - __strtab, fx_main - _start, 4
    .byte 0x12, 0
    .short 1
__strtab:
    .byte 0
__s_named:
    .asciz "fx_named"
__s_hle:
    .asciz "fx_hle"
__s_thumb:
    .asciz "fx_thumb"
__s_setjmp:
    .asciz "setjmp"
__s_main:
    .asciz "fx_main"
    .balign 4
__rel:
    .word __ptr_slot - _start, 23
__rel_end:
    .balign 4
__ro_end:
__bss:
