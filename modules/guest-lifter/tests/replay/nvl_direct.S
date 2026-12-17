// tests/replay/nvl_direct.S (aarch64; SPDX-License-Identifier: MIT): the D arm's HLE entry target, a host leaf called straight from guest code on the guest stack
// (no Cpu, no stack switch): returns the next recorded {x0, x1} pair. Uses only x0, x1, x16, x17.
    .text
    .p2align 4
    .globl nvl_direct_stub
nvl_direct_stub:
    adrp x16, g_direct_cur
    ldr x17, [x16, :lo12:g_direct_cur]
    ldp x0, x1, [x17], #16
    str x17, [x16, :lo12:g_direct_cur]
    ret
