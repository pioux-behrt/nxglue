// guestlifter/rt/a32/svc32_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/a32/svc32.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_SVC32_IMPL_)
#define GUESTLIFTER_RT_SVC32_IMPL_
// guest-lifter src/a32 (arch = a32, CONTRACTS r5 draft): the AArch32 SVC shim. Origin: MANIFEST.sha256, from the A32 port's kernel.c
// rt32_svc (MIT). SPDX-License-Identifier: MIT
//
// Generated A32 code calls rt32_svc. It copies the thread's register file into the AArch64-shaped view the port's SVC
// handlers read (kernel_current_cpu(): the same thread's Cpu), calls the port's rt_svc, and copies the results back.
// The 32-bit Horizon ABI keeps the 64-bit one's register numbers for 32-bit values; 64-bit values arrive in register
// pairs and some arguments move (the SDK's own svc stubs show which). Pointers are zero-extended; the structs the
// kernel writes (MemoryInfo) have fixed-width fields in both ABIs. SVCs not listed below pass r0-r7 as x0-x7 and
// return r0 only: a new SVC with 64-bit or moved arguments, or more than one result, needs a line here.
#include "hle32.h"

void rt32_svc(Cpu32 *g, uint32_t imm, uint32_t pc) {
    Cpu *c = kernel_current_cpu();
    if (!c) FATAL("svc %#x at %x off a guest thread\n", imm, pc);
    uint32_t *r = g->r;
    uint64_t *x = c->x;
    for (int i = 0; i < 8; i++) x[i] = r[i];
    c->x[29] = r[11], c->x[30] = r[14], c->sp = r[13];  // (diagnostics: traces print the caller)
#define P(lo, hi) ((uint64_t)r[lo] | (uint64_t)r[hi] << 32)
    switch (imm) {
    case 0x08: x[4] = r[0], x[5] = r[4]; break;                  // CreateThread: prio r0, core r4
    case 0x0B: x[0] = P(0, 1); break;                            // SleepThread(ns)
    case 0x0F: x[2] = P(2, 3); break;                            // SetThreadCoreMask(h, core, mask)
    case 0x18: x[3] = P(0, 3); break;                            // WaitSynchronization: timeout r0:r3
    case 0x1C: x[3] = P(3, 4); break;                            // WaitProcessWideKeyAtomic: timeout r3:r4
    case 0x29: x[3] = P(0, 3); break;                            // GetInfo: id1 r0:r3
    case 0x34: x[3] = P(3, 4); break;                            // WaitForAddress: timeout r3:r4
    case 0x43: x[4] = P(0, 4); break;                            // ReplyAndReceive: timeout r0:r4
    case 0x44: x[4] = r[0], x[5] = r[4], x[6] = P(5, 6); break;  // ReplyAndReceiveWithUserBuffer
    case 0x5F: x[1] = P(2, 3), x[2] = P(1, 4); break;            // FlushProcessDataCache(h, addr, size)
    case 0x70: x[4] = r[0]; break;                               // CreatePort: name r0
    }
#undef P
    rt_svc(c, imm, pc);
    r[0] = (uint32_t)x[0];
    switch (imm) {
    case 0x1E: r[1] = (uint32_t)(x[0] >> 32); break;             // GetSystemTick
    case 0x0E: r[1] = (uint32_t)x[1], r[2] = (uint32_t)x[2], r[3] = (uint32_t)(x[2] >> 32); break;
    case 0x25: case 0x29: r[1] = (uint32_t)x[1], r[2] = (uint32_t)(x[1] >> 32); break;  // u64 out in r1:r2
    case 0x40: case 0x45: case 0x70: r[1] = (uint32_t)x[1], r[2] = (uint32_t)x[2]; break;
    case 0x01: case 0x06: case 0x08: case 0x0C: case 0x15: case 0x18: case 0x1F: case 0x23: case 0x41: case 0x43:
    case 0x44: case 0x50: case 0x72:
        r[1] = (uint32_t)x[1]; break;
    }
}
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
