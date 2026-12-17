// src/nce/nce_a64.S: NCE entry/exit stubs (aarch64 Linux host). SPDX-License-Identifier: MIT
// Design after Ryujinx NCE (MIT, Copyright (c) Ryujinx Team
// and Contributors), as carried in Kenji-NX libryujinx_bionic 280c427 (MIT, Copyright (c) Kenji-NX Team and
// Contributors): host-stack switch and in-host flag around a guest-to-host crossing. Our own code; none copied.
//
// Cpu offsets (cpu.h): x[i] 8*i, sp 256, nzcv 272, tpidr 280, v[i] 512+16*i. NceThread offsets: nce.h NCE_TB_*.
// The three blobs (SVC stub, HLE stub, return thunk) are position independent; nce.c copies them into each module's
// island (and the HLE island) and fills their literal slots (TLS offset of the thread block, C entry points).
//
// State word (thread block +32): bit 0 = in host, bit 1 = kick pending. Every change of bit 0 is an exclusive
// read-modify-write that keeps bit 1, so a kick marked while the thread is in host code is not lost: the stubs'
// way back to guest code sees it and runs nce_kick_service first (step 2b; design section 4).
#if defined(__aarch64__)
    .text

// state |= 1 at [\a] (\t, \s scratch)
.macro STATE_ENTER_HOST a, t, s
1:  ldaxr \t, [\a]
    orr \t, \t, #1
    stlxr \s, \t, [\a]
    cbnz \s, 1b
.endm

// ---- shared guest-to-host stub (island copy). Entered from a site trampoline:
//   stp x16, x30, [sp, #-16]! ; movz/movk w16, #code ; bl stub ; (ret) ldp x16, x30, [sp], #16 ; b site+4 ; .quad site
// so [sp] = guest x16, [sp+8] = guest x30, w16 = code, x30 = trampoline return, [x30 + 8] = site address.
// Host frame (400 bytes below the innermost nce_enter's SP): v8-v31 (Horizon keeps all FP/SIMD state across an
// SVC), then the trampoline return and the guest frame; on the host stack, so a host call may nest guest code.
    .p2align 4
    .globl nce_blob_stub, nce_blob_stub_end, nce_stub_lit_tboff, nce_stub_lit_call, nce_stub_lit_kick
    .globl nce_stub_brk_sp, nce_stub_brk_v16, nce_stub_brk_x18
nce_blob_stub:
    stp x17, x30, [sp, #-16]!       // [sp] g x17, [sp+8] ret, [sp+16] g x16, [sp+24] g x30
    mrs x17, tpidr_el0
    ldr x30, nce_stub_lit_tboff
    add x17, x17, x30               // x17 = thread block
    str x16, [x17, #56]             // code
    ldr x30, [x17, #16]             // x30 = Cpu
    stp x0, x1, [x30, #0]
    stp x2, x3, [x30, #16]
    stp x4, x5, [x30, #32]
    stp x6, x7, [x30, #48]
    stp x8, x9, [x30, #64]
    stp x10, x11, [x30, #80]
    stp x12, x13, [x30, #96]
    stp x14, x15, [x30, #112]
    ldr x0, [sp, #16]
    ldr x1, [sp]
    stp x0, x1, [x30, #128]         // guest x16, x17
    stp x18, x19, [x30, #144]
    stp x20, x21, [x30, #160]
    stp x22, x23, [x30, #176]
    stp x24, x25, [x30, #192]
    stp x26, x27, [x30, #208]
    stp x28, x29, [x30, #224]
    ldr x0, [sp, #24]
    str x0, [x30, #240]             // guest x30
    add x1, sp, #32
    str x1, [x30, #256]             // guest sp
    mrs x0, nzcv
    str x0, [x30, #272]
    ldr x0, [x17, #8]
    str x0, [x30, #280]             // tpidr (host SVC code reads the Cpu copy)
    add x1, x30, #512
    st1 {v0.2d, v1.2d, v2.2d, v3.2d}, [x1], #64
    st1 {v4.2d, v5.2d, v6.2d, v7.2d}, [x1], #64
    ldr x0, [x17, #24]
    sub x0, x0, #400                // host frame
    mov x1, x0
    st1 {v8.2d, v9.2d, v10.2d, v11.2d}, [x1], #64
    st1 {v12.2d, v13.2d, v14.2d, v15.2d}, [x1], #64
    st1 {v16.2d, v17.2d, v18.2d, v19.2d}, [x1], #64
    st1 {v20.2d, v21.2d, v22.2d, v23.2d}, [x1], #64
    st1 {v24.2d, v25.2d, v26.2d, v27.2d}, [x1], #64
    st1 {v28.2d, v29.2d, v30.2d, v31.2d}, [x1], #64
    ldr x1, [sp, #8]
    mov x2, sp
    stp x1, x2, [x0, #384]          // trampoline return, guest frame
    stp x1, x2, [x17, #40]          // (copies for diagnosis)
    add x3, x17, #32
    STATE_ENTER_HOST x3, x4, w5
    mov sp, x0                      // host stack
    mov x0, x30                     // Cpu *
    ldr w1, [x17, #56]              // code
    ldr x2, [sp, #384]
    ldr x2, [x2, #8]                // site
    ldr x16, nce_stub_lit_call
    blr x16                         // nce_host_call(c, code, site)
.Lstub_back:
    mrs x17, tpidr_el0
    ldr x16, nce_stub_lit_tboff
    add x17, x17, x16
    add x16, x17, #32
2:  ldaxr x0, [x16]                 // state: in guest, unless a kick is pending
    tbnz x0, #1, .Lstub_kick
    and x0, x0, #~1
    stlxr w1, x0, [x16]
    cbnz w1, 2b
    ldr x16, [sp, #392]             // guest frame
    mov x1, sp
    ld1 {v8.2d, v9.2d, v10.2d, v11.2d}, [x1], #64
    ld1 {v12.2d, v13.2d, v14.2d, v15.2d}, [x1], #64
nce_stub_brk_v16:
    ld1 {v16.2d, v17.2d, v18.2d, v19.2d}, [x1]
    add x1, x1, #64
    ld1 {v20.2d, v21.2d, v22.2d, v23.2d}, [x1], #64
    ld1 {v24.2d, v25.2d, v26.2d, v27.2d}, [x1], #64
    ld1 {v28.2d, v29.2d, v30.2d, v31.2d}, [x1]
    ldr x30, [sp, #384]             // trampoline return
nce_stub_brk_sp:
    mov sp, x16                     // back on the guest stack
    ldr x16, [x17, #16]             // Cpu
    add x0, x16, #512
    ld1 {v0.2d, v1.2d, v2.2d, v3.2d}, [x0], #64
    ld1 {v4.2d, v5.2d, v6.2d, v7.2d}, [x0], #64
    ldr x0, [x16, #272]
    msr nzcv, x0
    ldr x0, [x16, #128]
    str x0, [sp, #16]               // guest x16 and x30 go back through the trampoline's pop
    ldr x0, [x16, #240]
    str x0, [sp, #24]
    ldp x0, x1, [x16, #0]
    ldp x2, x3, [x16, #16]
    ldp x4, x5, [x16, #32]
    ldp x6, x7, [x16, #48]
    ldp x8, x9, [x16, #64]
    ldp x10, x11, [x16, #80]
    ldp x12, x13, [x16, #96]
    ldp x14, x15, [x16, #112]
    // x19-x29 too: a counter site's destination may be callee-saved (`mrs x20, cntpct_el0` in the SDK's
    // TimedWait); the host call writes it into the Cpu, and the host's callee-saved copy would come back instead
    ldp x20, x21, [x16, #160]
    ldp x22, x23, [x16, #176]
    ldp x24, x25, [x16, #192]
    ldp x26, x27, [x16, #208]
    ldp x28, x29, [x16, #224]
    ldr x19, [x16, #152]
nce_stub_brk_x18:
    ldr x18, [x16, #144]
    ldr x17, [x16, #136]
    add sp, sp, #16
    ret
.Lstub_kick:                        // a kick came while in host: serve it (still in host, on the host stack)
    clrex
    ldr x16, nce_stub_lit_kick
    blr x16                         // nce_kick_service()
    b .Lstub_back
    .p2align 3
nce_stub_lit_tboff: .quad 0
nce_stub_lit_call: .quad 0
nce_stub_lit_kick: .quad 0
nce_blob_stub_end:

// ---- HLE stub (island copy; HLE island and module islands). Entered from an HLE entry or a replace-hook thunk:
//   str x16, [sp, #-16]! ; movz w16, #imm ; movk w16, #kind, lsl #16 ; b stub
// with x30 = the guest's return address (a BLR to the fake address, or the caller's BL of the hooked function).
// A function call: every guest register goes to Cpu, the host runs on the host stack (and may call guest code
// through nce_enter), and every register comes back from Cpu, so the host's changes are the call's results; then
// RET to Cpu x30. TPIDR_EL0 is synced both ways (thread block <-> Cpu).
    .p2align 4
    .globl nce_blob_hle, nce_blob_hle_end, nce_hle_lit_tboff, nce_hle_lit_call, nce_hle_lit_kick, nce_hle_brk_lr
nce_blob_hle:
    stp x17, x30, [sp, #-16]!       // [sp] g x17, [sp+8] g x30, [sp+16] g x16
    mrs x17, tpidr_el0
    ldr x30, nce_hle_lit_tboff
    add x17, x17, x30
    str x16, [x17, #56]             // code
    ldr x30, [x17, #16]             // Cpu
    stp x0, x1, [x30, #0]
    stp x2, x3, [x30, #16]
    stp x4, x5, [x30, #32]
    stp x6, x7, [x30, #48]
    stp x8, x9, [x30, #64]
    stp x10, x11, [x30, #80]
    stp x12, x13, [x30, #96]
    stp x14, x15, [x30, #112]
    ldr x0, [sp, #16]
    ldr x1, [sp]
    stp x0, x1, [x30, #128]         // guest x16, x17
    stp x18, x19, [x30, #144]
    stp x20, x21, [x30, #160]
    stp x22, x23, [x30, #176]
    stp x24, x25, [x30, #192]
    stp x26, x27, [x30, #208]
    stp x28, x29, [x30, #224]
    ldr x0, [sp, #8]
    str x0, [x30, #240]             // guest x30 (the return address)
    add x1, sp, #32
    str x1, [x30, #256]             // guest sp at the call
    mrs x0, nzcv
    str x0, [x30, #272]
    ldr x0, [x17, #8]
    str x0, [x30, #280]             // tpidr
    add x1, x30, #512
    st1 {v0.2d, v1.2d, v2.2d, v3.2d}, [x1], #64
    st1 {v4.2d, v5.2d, v6.2d, v7.2d}, [x1], #64
    st1 {v8.2d, v9.2d, v10.2d, v11.2d}, [x1], #64
    st1 {v12.2d, v13.2d, v14.2d, v15.2d}, [x1], #64
    st1 {v16.2d, v17.2d, v18.2d, v19.2d}, [x1], #64
    st1 {v20.2d, v21.2d, v22.2d, v23.2d}, [x1], #64
    st1 {v24.2d, v25.2d, v26.2d, v27.2d}, [x1], #64
    st1 {v28.2d, v29.2d, v30.2d, v31.2d}, [x1], #64
    add x3, x17, #32
    STATE_ENTER_HOST x3, x4, w5
    ldr x0, [x17, #24]
    mov sp, x0                      // host stack (innermost nce_enter frame)
    mov x0, x30                     // Cpu *
    ldr w1, [x17, #56]              // code
    ldr x2, [x30, #240]             // "site": the return address (diagnosis)
    ldr x16, nce_hle_lit_call
    blr x16                         // nce_host_call(c, code, lr)
.Lhle_back:
    mrs x17, tpidr_el0
    ldr x16, nce_hle_lit_tboff
    add x17, x17, x16
    add x16, x17, #32
3:  ldaxr x0, [x16]
    tbnz x0, #1, .Lhle_kick
    and x0, x0, #~1
    stlxr w1, x0, [x16]
    cbnz w1, 3b
    ldr x16, [x17, #16]             // Cpu
    ldr x0, [x16, #280]
    str x0, [x17, #8]               // tpidr (the host may have set it)
    add x0, x16, #512
    ld1 {v0.2d, v1.2d, v2.2d, v3.2d}, [x0], #64
    ld1 {v4.2d, v5.2d, v6.2d, v7.2d}, [x0], #64
    ld1 {v8.2d, v9.2d, v10.2d, v11.2d}, [x0], #64
    ld1 {v12.2d, v13.2d, v14.2d, v15.2d}, [x0], #64
    ld1 {v16.2d, v17.2d, v18.2d, v19.2d}, [x0], #64
    ld1 {v20.2d, v21.2d, v22.2d, v23.2d}, [x0], #64
    ld1 {v24.2d, v25.2d, v26.2d, v27.2d}, [x0], #64
    ld1 {v28.2d, v29.2d, v30.2d, v31.2d}, [x0], #64
    ldr x0, [x16, #272]
    msr nzcv, x0
    ldr x0, [x16, #256]
    mov sp, x0                      // guest stack (the str x16 slot below it is dead now)
    ldp x0, x1, [x16, #0]
    ldp x2, x3, [x16, #16]
    ldp x4, x5, [x16, #32]
    ldp x6, x7, [x16, #48]
    ldp x8, x9, [x16, #64]
    ldp x10, x11, [x16, #80]
    ldp x12, x13, [x16, #96]
    ldp x14, x15, [x16, #112]
    ldp x18, x19, [x16, #144]
    ldp x20, x21, [x16, #160]
    ldp x22, x23, [x16, #176]
    ldp x24, x25, [x16, #192]
    ldp x26, x27, [x16, #208]
    ldp x28, x29, [x16, #224]
nce_hle_brk_lr:
    ldr x30, [x16, #240]
    ldr x17, [x16, #136]
    ldr x16, [x16, #128]
    ret
.Lhle_kick:
    clrex
    ldr x16, nce_hle_lit_kick
    blr x16                         // nce_kick_service()
    b .Lhle_back
    .p2align 3
nce_hle_lit_tboff: .quad 0
nce_hle_lit_call: .quad 0
nce_hle_lit_kick: .quad 0
nce_blob_hle_end:

// ---- return thunk (island copy; the x30 a guest function is entered with). Stores the full guest state into Cpu,
// marks the thread in host, switches to the host SP of the innermost nce_enter and leaves through nce_enter_exit.
    .p2align 4
    .globl nce_blob_ret, nce_blob_ret_end, nce_ret_lit_tboff, nce_ret_lit_exit
nce_blob_ret:
    stp x16, x17, [sp, #-16]!
    mrs x16, tpidr_el0
    ldr x17, nce_ret_lit_tboff
    add x17, x16, x17               // thread block
    ldr x16, [x17, #16]             // Cpu
    stp x0, x1, [x16, #0]
    stp x2, x3, [x16, #16]
    stp x4, x5, [x16, #32]
    stp x6, x7, [x16, #48]
    stp x8, x9, [x16, #64]
    stp x10, x11, [x16, #80]
    stp x12, x13, [x16, #96]
    stp x14, x15, [x16, #112]
    ldp x0, x1, [sp], #16
    stp x0, x1, [x16, #128]
    stp x18, x19, [x16, #144]
    stp x20, x21, [x16, #160]
    stp x22, x23, [x16, #176]
    stp x24, x25, [x16, #192]
    stp x26, x27, [x16, #208]
    stp x28, x29, [x16, #224]
    str x30, [x16, #240]
    mov x0, sp
    str x0, [x16, #256]
    mrs x0, nzcv
    str x0, [x16, #272]
    ldr x0, [x17, #8]
    str x0, [x16, #280]             // tpidr: the Cpu copy is synced at the boundary
    add x1, x16, #512
    st1 {v0.2d, v1.2d, v2.2d, v3.2d}, [x1], #64
    st1 {v4.2d, v5.2d, v6.2d, v7.2d}, [x1], #64
    st1 {v8.2d, v9.2d, v10.2d, v11.2d}, [x1], #64
    st1 {v12.2d, v13.2d, v14.2d, v15.2d}, [x1], #64
    st1 {v16.2d, v17.2d, v18.2d, v19.2d}, [x1], #64
    st1 {v20.2d, v21.2d, v22.2d, v23.2d}, [x1], #64
    st1 {v24.2d, v25.2d, v26.2d, v27.2d}, [x1], #64
    st1 {v28.2d, v29.2d, v30.2d, v31.2d}, [x1], #64
    add x1, x17, #32
    STATE_ENTER_HOST x1, x0, w2
    ldr x0, [x17, #24]
    mov sp, x0
    ldr x16, nce_ret_lit_exit
    br x16
    .p2align 3
nce_ret_lit_tboff: .quad 0
nce_ret_lit_exit: .quad 0
nce_blob_ret_end:

// ---- void nce_enter(Cpu *c, uint64_t pc): host to guest. Frame: x19-x30, d8-d15, previous host_sp and cpu.
// A kick marked while in host stays pending (bit 1 kept); the next stub return serves it.
    .p2align 4
    .globl nce_enter, nce_enter_exit
    .type nce_enter, %function
nce_enter:
    sub sp, sp, #176
    stp x19, x20, [sp, #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    adrp x9, nce_tb_off
    ldr x9, [x9, :lo12:nce_tb_off]
    mrs x10, tpidr_el0
    add x9, x9, x10                 // thread block
    ldr x10, [x9, #24]
    ldr x11, [x9, #16]
    stp x10, x11, [sp, #160]        // nesting: previous host_sp and cpu
    mov x10, sp
    str x10, [x9, #24]
    str x0, [x9, #16]
    ldr x10, [x0, #280]
    str x10, [x9, #8]               // guest TPIDR_EL0 from the Cpu copy
    add x10, x9, #32
4:  ldaxr x11, [x10]                // state: in guest (bit 1 kept)
    and x11, x11, #~1
    stlxr w12, x11, [x10]
    cbnz w12, 4b
    mov x16, x1                     // x16 = entry address (IP0, as after a veneer)
    ldr x10, [x0, #272]
    msr nzcv, x10
    add x10, x0, #512
    ld1 {v0.2d, v1.2d, v2.2d, v3.2d}, [x10], #64
    ld1 {v4.2d, v5.2d, v6.2d, v7.2d}, [x10], #64
    ld1 {v8.2d, v9.2d, v10.2d, v11.2d}, [x10], #64
    ld1 {v12.2d, v13.2d, v14.2d, v15.2d}, [x10], #64
    ld1 {v16.2d, v17.2d, v18.2d, v19.2d}, [x10], #64
    ld1 {v20.2d, v21.2d, v22.2d, v23.2d}, [x10], #64
    ld1 {v24.2d, v25.2d, v26.2d, v27.2d}, [x10], #64
    ld1 {v28.2d, v29.2d, v30.2d, v31.2d}, [x10], #64
    ldr x10, [x0, #256]
    mov sp, x10
    mov x30, x0
    ldp x0, x1, [x30, #0]
    ldp x2, x3, [x30, #16]
    ldp x4, x5, [x30, #32]
    ldp x6, x7, [x30, #48]
    ldp x8, x9, [x30, #64]
    ldp x10, x11, [x30, #80]
    ldp x12, x13, [x30, #96]
    ldp x14, x15, [x30, #112]
    ldr x17, [x30, #136]
    ldp x18, x19, [x30, #144]
    ldp x20, x21, [x30, #160]
    ldp x22, x23, [x30, #176]
    ldp x24, x25, [x30, #192]
    ldp x26, x27, [x30, #208]
    ldp x28, x29, [x30, #224]
    ldr x30, [x30, #240]
    br x16
    .size nce_enter, . - nce_enter

nce_enter_exit:                     // from a return thunk: sp = nce_enter frame, x17 = thread block
    ldp x10, x11, [sp, #160]
    str x10, [x17, #24]
    str x11, [x17, #16]
    ldp x19, x20, [sp, #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    add sp, sp, #176
    ret
#endif
    .section .note.GNU-stack, "", %progbits
