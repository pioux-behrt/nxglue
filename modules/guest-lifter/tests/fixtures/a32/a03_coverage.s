// Gap table (12-16, G0 triage): left out because the lifter does not lower or model them: smlald, smlsld, sxtb16, vmull.p64 (A32 traps),
// vq* saturating narrows (QC in FPSCR not modelled), vmsr FPSCR RMode change before vcvtr (rounding mode not honoured), vfnms.f32 / vnmls.f32 (NaN sign).
// a03_coverage: AArch32 (A32) lowering paths no other fixture reached (coverage of 12-16): carry ALU forms and
// 32-bit shifts, APSR moves, long / dual multiplies, CRC32, acquire / release and doubleword exclusives, packing
// and SIMD-in-GPR, VFP core moves / fixed-point and half converts / selects / maxnm / rint, NEON immediates,
// inserts, long / wide / narrowing (saturating) forms, swaps, bit selects, tables, lane loads, half converts and
// crypto. Our own code; no game bytes. Every dt_* function is self-contained (no SVC, no TLS, no call out of the
// module). r0 points into the harness's memory window. tests/mknso32.py links it at 0. SPDX-License-Identifier: MIT
    .syntax unified
    .arch armv8-a
    .arch_extension crc
    .fpu crypto-neon-fp-armv8
    .arm
    .text
    .globl _start
_start:
    b dt_entry
    .word __mod0 - _start

dt_entry:                       // not tested: makes every dt_* a bl target (a function start)
    push {r4, lr}
    bl dt_alu2
    bl dt_mul2
    bl dt_crc
    bl dt_excl2
    bl dt_pack
    bl dt_vfpmov
    bl dt_vfpcvt
    bl dt_vfpsel
    bl dt_neonimm
    bl dt_neonlong
    bl dt_neonperm
    bl dt_neoncry
    pop {r4, pc}

dt_alu2:                        // sbc / sbcs, 32-bit immediate shifts with carry out, orrs / bics, APSR moves
    sbc r2, r0, r1
    sbcs r3, r1, r2
    orrs r4, r0, r1, lsr #32
    bics r5, r1, r2, asr #32
    movs r6, r0, lsr #32
    mrs r7, apsr
    msr APSR_nzcvq, r0
    mrs r8, apsr
    adcs r9, r1, r2
    msr APSR_nzcvq, #0x60000000
    mrs r10, apsr
    bx lr

dt_mul2:                        // umaal, halfword / dual long and dual accumulate (Q), most-significant word
    umaal r2, r3, r0, r1
    smlalbt r4, r5, r0, r1
    smmla r10, r0, r1, r2
    smuad r11, r0, r1
    smlsd r12, r0, r1, r2
    smladx r3, r1, r0, r12
    bx lr

dt_crc:                         // CRC32 / CRC32C, all widths
    crc32b r2, r0, r1
    crc32h r3, r2, r1
    crc32w r4, r3, r0
    crc32cb r5, r4, r1
    crc32ch r6, r5, r0
    crc32cw r7, r6, r1
    bx lr

dt_excl2:                       // doubleword exclusives, load-acquire / store-release, clrex, pld
    bic r0, r0, #7
    ldrexd r2, r3, [r0]
    adds r2, r2, #1
    adc r3, r3, #0
    strexd r4, r2, r3, [r0]
    lda r5, [r0]
    stl r1, [r0]
    ldab r6, [r0]
    stlh r1, [r0]
    ldrex r7, [r0]
    clrex
    strex r8, r1, [r0]
    pld [r0, #32]
    bx lr

dt_pack:                        // sum of absolute differences, byte extends (with add), pack halfwords, GE + sel
    usad8 r2, r0, r1
    usada8 r3, r0, r1, r2
    uxtb16 r4, r0, ror #8
    uxtab16 r5, r1, r0
    pkhbt r6, r0, r1, lsl #8
    pkhtb r7, r0, r1, asr #16
    uqsub16 r9, r0, r1
    usub8 r10, r0, r1
    sel r11, r0, r1
    bx lr

dt_vfpmov:                      // core <-> VFP pair moves, lane moves, immediates, FPSCR access
    vmov d0, r0, r1
    vmov r2, r3, d1
    vmov s2, s3, r0, r1
    vmov r4, r5, s4, s5
    vmov.32 d2[1], r0
    vmov.s8 r6, d3[5]
    vmov.u16 r7, d3[2]
    vmov.8 d4[3], r1
    vmov.f32 s10, #1.5
    vmov.f64 d6, #-2.0
    vmrs r8, fpscr
    vadd.f32 s11, s10, s12
    vcvtr.s32.f32 s13, s14
    vmsr fpscr, r8
    vmrs r10, fpscr
    bx lr

dt_vfpcvt:                      // half <-> single, fixed point, round-by-FPSCR, f64 -> f32, fused / negated forms
    vcvtb.f32.f16 s0, s1
    vcvtt.f16.f32 s2, s3
    vcvt.f32.s32 s4, s4, #16
    vcvt.u32.f32 s5, s5, #8
    vcvt.f32.u16 s6, s6, #4
    vcvt.s16.f32 s7, s7, #3
    vcvt.u16.f32 s8, s8, #1
    vcvtr.s32.f32 s9, s10
    vcvt.f32.f64 s11, d6
    vmls.f32 s12, s13, s14
    vnmla.f64 d7, d8, d9
    vnmul.f64 d10, d11, d12
    vfnma.f64 d13, d14, d15
    bx lr

dt_vfpsel:                      // vsel on each condition, maxnm / minnm, round to integral
    cmp r0, r1
    vseleq.f32 s0, s1, s2
    vselge.f64 d2, d3, d4
    vselgt.f32 s10, s11, s12
    vselvs.f64 d7, d8, d9
    vmaxnm.f32 s20, s21, s22
    vminnm.f64 d12, d13, d14
    vrinta.f32 s23, s24
    vrintz.f64 d15, d0
    vrintm.f32 s25, s26
    vrintp.f64 d1, d5
    vrintx.f32 s27, s28
    vrintr.f64 d6, d11
    bx lr

dt_neonimm:                     // modified immediates, insert shifts
    vmvn.i32 q0, #0xff00
    vorr.i16 d2, #0x0011
    vbic.i32 d3, #0x00ff0000
    vmov.i64 d4, #0xff00ff00ff00ff00
    vmov.i8 d5, #0x7e
    vsli.32 q3, q4, #5
    vsri.16 d10, d11, #3
    vsli.8 d12, d13, #7
    vsri.64 q7, q8, #40
    bx lr

dt_neonlong:                    // long / wide / pairwise-accumulate / abs-diff-accumulate / saturating narrows
    vmull.p8 q0, d14, d15
    vmull.s16 q1, d16, d17
    vaddw.u8 q2, q2, d18
    vsubw.s16 q3, q3, d19
    vpaddl.s16 q4, q5
    vpadal.u8 q6, q7
    vaba.s8 d16, d17, d18
    vabal.u16 q9, d20, d21
    bx lr

dt_neonperm:                    // unzip, swap, bit insert, table lookup, half converts, lane / all-lane loads
    bic r0, r0, #7
    vuzp.8 d4, d5
    vuzp.32 q3, q4
    vswp d26, d27
    vbit d28, d29, d30
    vbif d1, d2, d3
    vtbl.8 d31, {d0, d1}, d2
    vtbx.8 d30, {d4, d5, d6}, d7
    vcvt.f16.f32 d8, q5
    vcvt.f32.f16 q6, d9
    vld1.8 {d16[3]}, [r0]
    vld1.32 {d17[]}, [r0]
    vld2.16 {d18[1], d19[1]}, [r0]
    vst1.16 {d20[1]}, [r0]
    bx lr

dt_neoncry:                     // AES, SHA-1, SHA-256, 64-bit polynomial multiply
    aese.8 q0, q1
    aesmc.8 q2, q0
    aesd.8 q3, q4
    aesimc.8 q5, q3
    sha1c.32 q6, q7, q8
    sha1h.32 q9, q10
    sha1su0.32 q11, q12, q13
    sha1su1.32 q14, q15
    sha256h.32 q0, q1, q2
    sha256h2.32 q3, q4, q5
    sha256su0.32 q6, q7
    sha256su1.32 q8, q9, q10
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
