// a02_difftest: AArch32 (A32) functions for the A32 per-function difftest (tests/difftest/difftest32.py). Our own
// code; no game bytes. Every dt_* function is self-contained (no SVC, no TLS, no call out of the module), so it can
// run lifted and on a real AArch32 CPU from the same seeded state and leave the same registers, flags and memory.
// Pointer arguments: r0 (and r1 where noted) point into the harness's memory window, counts are masked first.
// tests/mknso32.py links it at 0. SPDX-License-Identifier: MIT
    .syntax unified
    .arm
    .fpu neon-vfpv4
    .text
    .globl _start
_start:
    b dt_entry
    .word __mod0 - _start

dt_entry:                       // not tested: makes every dt_* a bl target (a function start)
    push {r4, lr}
    bl dt_arith
    bl dt_loop
    bl dt_mem
    bl dt_call
    bl dt_switch
    bl dt_vfp
    bl dt_neon
    bl dt_neonf
    bl dt_bits
    bl dt_cond
    bl dt_rec
    bl dt_shift
    bl dt_ldm
    bl dt_sat
    pop {r4, pc}

dt_arith:                       // add/sub with carry, reverse subtract, multiply (long, accumulate), flags out
    adds r0, r0, r1
    adcs r1, r1, r2
    sbcs r2, r2, r3
    rsc r3, r3, r0
    mla r12, r0, r1, r2
    umull r4, r5, r0, r1
    smlal r4, r5, r2, r3
    smull r6, r7, r3, r12
    mvn r8, r6
    umlal r8, r9, r4, r7
    subs r10, r4, r6
    bx lr

dt_loop:                        // a bounded loop with GE / LT exits and conditional adds
    and r2, r2, #31
    mov r3, #0
1:  subs r2, r2, #1
    blt 2f
    add r3, r3, r0
    eorge r0, r0, r1, ror #7
    cmp r3, r1
    addlt r3, r3, #1
    b 1b
2:  mov r0, r3
    bx lr

dt_mem:                         // r0 = buffer: addressing modes, sign extension, ldrd / strd, writeback
    push {r4-r7, lr}
    and r1, r1, #0x3c
    ldr r4, [r0, #4]
    ldr r5, [r0, #8]!
    ldrb r6, [r0], #1
    strh r6, [r0, #2]
    ldrsb r7, [r0, r1]
    ldrsh r2, [r0, #6]
    str r4, [r0, r1, lsl #1]
    ldrh r3, [r0, #-2]
    strb r5, [r0, #-7]
    bic r0, r0, #7
    ldrd r4, r5, [r0, #16]
    add r4, r4, r6
    strd r4, r5, [r0, #24]
    ldr r1, .Lmem_lit
    eor r0, r1, r7
    pop {r4-r7, pc}
.Lmem_lit:
    .word 0x12345678

dt_call:                        // calls, a stacked frame, a tail call
    push {r4, r11, lr}
    add r11, sp, #4
    mov r4, r0
    bl dt_leaf
    add r0, r0, r4
    bl dt_leaf
    pop {r4, r11, lr}
    b dt_leaf
dt_leaf:
    mul r0, r0, r1
    add r0, r0, #3
    bx lr

dt_switch:                      // a jump table bound by the cmp
    and r0, r0, #7
    cmp r0, #4
    addls pc, pc, r0, lsl #2
    b .Lsw_def
    b .Lsw0
    b .Lsw1
    b .Lsw2
    b .Lsw3
    b .Lsw4
.Lsw0:
    add r0, r1, #10
    bx lr
.Lsw1:
    sub r0, r1, #11
    bx lr
.Lsw2:
    eor r0, r1, #12
    bx lr
.Lsw3:
    orr r0, r1, #13
    bx lr
.Lsw4:
    rsb r0, r1, #14
    bx lr
.Lsw_def:
    mov r0, #0
    bx lr

dt_vfp:                         // VFP f32 / f64: arithmetic, fused and chained multiply-add, convert, compare
    vmov s0, r0
    vcvt.f32.s32 s0, s0
    vadd.f32 s4, s2, s3
    vmul.f32 s5, s4, s0
    vmla.f32 s6, s4, s5
    vsub.f64 d4, d5, d6
    vabs.f64 d7, d4
    vsqrt.f64 d7, d7
    vdiv.f64 d8, d7, d6
    vneg.f32 s1, s5
    vcvt.f64.f32 d9, s6
    vcmp.f64 d9, d8
    vmrs APSR_nzcv, fpscr
    vmovge.f64 d10, d9
    vmovlt.f64 d10, d8
    vcvt.s32.f64 s0, d10
    vcvt.u32.f32 s1, s4
    vmov r0, s0
    vmov r1, s1
    vldr d11, .Lvfp_lit
    vadd.f64 d12, d11, d4
    bx lr
    .balign 8
.Lvfp_lit:
    .double 2.25

dt_neon:                        // NEON: structure loads / stores, integer and float lanes, permutes
    bic r0, r0, #7
    vld1.32 {d0, d1}, [r0]
    vld1.16 {d2}, [r0]!
    vadd.i32 q1, q0, q1
    vsub.i16 d3, d2, d0
    vmul.i16 d4, d3, d2
    vmax.s32 q2, q0, q1
    vmin.u8 d6, d0, d2
    vpadd.i32 d7, d4, d5
    vext.8 q4, q2, q3, #5
    vzip.16 d8, d9
    vdup.32 q5, r1
    vshl.i32 q6, q5, #3
    vshr.u16 d14, d8, #2
    vmovl.u8 q7, d6
    vmovn.i32 d16, q7
    vbsl d17, d16, d14
    vmul.f32 q9, q5, q0
    vst1.32 {d8, d9}, [r0]
    bx lr

dt_neonf:                       // NEON f32 arithmetic, pairwise, compares and conversions (denormal inputs: FZ)
    vadd.f32 q8, q0, q1
    vsub.f32 d18, d2, d3
    vmul.f32 q10, q2, q3
    vmul.f32 d22, d4, d5[1]
    vrsqrts.f32 d23, d14, d15
    vmla.f32 q12, q4, q5
    vmls.f32 d26, d6, d7
    vrecps.f32 d27, d12, d13
    vfma.f32 q14, q6, q7
    vfms.f32 d30, d8, d9
    vabd.f32 d31, d10, d11
    vpadd.f32 d0, d0, d1
    vpmax.f32 d1, d2, d4
    vpmin.f32 d2, d3, d5
    vmax.f32 d3, d6, d8
    vmin.f32 d4, d7, d9
    vceq.f32 d5, d10, d12
    vcge.f32 d6, d11, d13
    vcgt.f32 d7, d14, #0
    vceq.f32 d8, d15, #0
    vclt.f32 d9, d12, #0
    vabs.f32 d10, d13
    vneg.f32 d11, d14
    vcvt.s32.f32 d12, d15
    bx lr

dt_bits:                        // bit fields, extends, byte reverse, parallel add / select (GE), halfword multiply
    clz r2, r0
    rbit r3, r1
    rev r4, r0
    rev16 r5, r1
    ubfx r6, r0, #3, #9
    sbfx r7, r1, #5, #11
    bfi r8, r0, #4, #12
    bfc r9, #2, #6
    uxtab r10, r0, r1
    sxtah r12, r1, r0, ror #8
    uadd8 r2, r0, r1
    sel r3, r0, r1
    usub16 r4, r1, r0
    sel r5, r1, r0
    smulbb r6, r0, r1
    smultb r7, r0, r1
    smmul r8, r0, r1
    pkhbt r9, r0, r1, lsl #8
    bx lr

dt_cond:                        // compares and conditional chains, movw / movt
    and r5, r1, #3                  // (two small values: equal a quarter of the time, so GE and GT differ often)
    and r6, r3, #3
    cmp r5, r6
    movge r12, #1
    movlt r12, #2
    cmp r0, r1
    movge r2, #1
    movlt r2, #2
    cmn r1, r3
    addgt r2, r2, #4
    suble r2, r2, #8
    tst r0, #0x80
    orrne r2, r2, #0x10
    teq r1, r3
    eormi r2, r2, #0x20
    cmp r3, r0
    addhi r2, r2, #0x40
    addls r2, r2, #0x80
    addcs r2, r2, #0x100
    addvs r2, r2, #0x200
    addvc r2, r2, #0x400
    movw r4, #0xbeef
    movt r4, #0xdead
    cmp r2, r4
    movge r0, r2
    movlt r0, r4
    bx lr

dt_rec:                         // bounded recursion: r0 = (r0 & 7)!, through the stack
    and r0, r0, #7
.Lfact:                          // (a local label: called with an unmasked count it would recurse without bound)
    cmp r0, #1
    movle r0, #1
    bxle lr
    push {r0, lr}
    sub r0, r0, #1
    bl .Lfact
    pop {r1, lr}
    mul r0, r0, r1
    bx lr

dt_shift:                       // register-shifted operands with flags, rrx
    and r3, r3, #63
    movs r4, r0, lsl r3
    movs r5, r1, lsr r3
    adc r4, r4, r5
    movs r6, r0, asr r3
    movs r7, r1, ror r3
    rrxs r8, r0
    adds r9, r4, r1, lsl r3
    sbcs r10, r5, r0, asr #31
    bx lr

dt_ldm:                         // ldm / stm forms with writeback, push / pop of many registers
    push {r4-r11, lr}
    bic r0, r0, #3
    ldmia r0!, {r4-r7}
    stmdb r0!, {r5, r6}
    ldmib r0, {r8, r9}
    stmda r0, {r4, r7}
    add r4, r4, r8
    add r5, r5, r9
    stmia r0, {r4, r5}
    mov r1, r0
    pop {r4-r11, pc}

dt_sat:                         // saturating arithmetic (APSR.Q), usat / ssat, signed multiply-accumulate halves
    qadd r2, r0, r1
    qsub r3, r1, r0
    qdadd r4, r0, r1
    usat r5, #8, r0
    ssat r6, #12, r1, asr #3
    smlabb r7, r0, r1, r2
    smlawt r8, r1, r0, r3
    uqadd8 r9, r0, r1
    shadd16 r10, r0, r1
    bx lr

    .balign 4
__text_end:
    .balign 0x1000
__ro_start:
    .balign 8
__mod0:
    .ascii "MOD0"
    .word __dynamic - __mod0, __bss - __mod0, __bss - __mod0, 0, 0, 0
__dynamic:
    .word 4, __hash - _start
    .word 6, __symtab - _start
    .word 5, __strtab - _start
    .word 0, 0
__hash:
    .word 1, 1, 0, 0
__symtab:
    .word 0, 0, 0
    .byte 0, 0
    .short 0
__strtab:
    .byte 0
    .balign 4
__ro_end:
__bss:
