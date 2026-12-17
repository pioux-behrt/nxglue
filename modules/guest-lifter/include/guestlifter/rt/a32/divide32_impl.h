// guestlifter/rt/a32/divide32_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/a32/divide32.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_DIVIDE32_IMPL_)
#define GUESTLIFTER_RT_DIVIDE32_IMPL_
// guest-lifter src/a32 (arch = a32): origin in MANIFEST.sha256 (MIT). SPDX-License-Identifier: MIT
//
// The SDK's compiler-rt division helpers (src/a32/hle32_symbols.txt). Their unrolled loops enter themselves at a
// computed offset (add pc, pc, rN), which the lifter can't follow; the host divides instead. Division by zero gives 0,
// as the guest's __aeabi_idiv0 does.
#include "hle32.h"

void hle___udivsi3(Cpu32 *c);
void hle___aeabi_uidiv(Cpu32 *c);
void hle___umodsi3(Cpu32 *c);
void hle___udivmodsi4(Cpu32 *c);

void hle___udivsi3(Cpu32 *c) {  // (= __aeabi_uidiv)
    uint32_t a = c->r[0], b = c->r[1];
    c->r[0] = b ? a / b : 0;
}
void hle___aeabi_uidiv(Cpu32 *c) { hle___udivsi3(c); }
void hle___umodsi3(Cpu32 *c) {
    uint32_t a = c->r[0], b = c->r[1];
    c->r[0] = b ? a % b : a;
}
void hle___udivmodsi4(Cpu32 *c) {  // (a, b, unsigned *rem) -> a / b
    uint32_t a = c->r[0], b = c->r[1], rem = c->r[2];
    uint32_t q = b ? a / b : 0;
    if (rem) *(uint32_t *)G2H(rem) = b ? a % b : a;
    c->r[0] = q;
}
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
