// nxglue port entry, AArch32 guests: an SDK row's arguments from an AAPCS32 call (core/port, header-only; used by
// nxglue_port_a32_sdk.h, tested by tests/t_port_aapcs32.c). The row's sig (nx_sdk_row.h grammar: 'p' a guest pointer,
// 'i' a 32-bit integer, 'l' 64 bits, then '>' and the result) names each argument; the words come from r0-r3, then the
// stack (4-byte slots). A 64-bit argument takes an even register pair, or (once the registers are used up) an
// 8-aligned stack pair, and from then on no word goes back to a register (AAPCS32 5.5 C.3-C.5). Each argument widens
// to the row's parameter: 'p' zero-extended, 'i' sign-extended (the row reads int32_t), 'l' the pair, low word first.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// The number of arguments (at most max), or -1: a letter this widening does not pass ('f', 'd', 'L', 't' / 'B' not
// normalised to 'p' / dropped by the caller), or more arguments than max.
static inline int nxglue_port_aapcs32_widen(const char *shape, const uint32_t r[4], const uint32_t *stk, uint64_t *a, int max) {
    unsigned ncrn = 0, nsaa = 0;
    int n = 0;
    for (const char *s = shape; *s && *s != '>'; s++, n++) {
        if (n >= max) return -1;
        if (*s == 'l') {
            ncrn = (ncrn + 1) & ~1u;
            if (ncrn < 4) {
                a[n] = r[ncrn] | (uint64_t)r[ncrn + 1] << 32;
                ncrn += 2;
            } else {
                ncrn = 4;
                nsaa = (nsaa + 1) & ~1u;
                a[n] = stk[nsaa] | (uint64_t)stk[nsaa + 1] << 32;
                nsaa += 2;
            }
        } else if (*s == 'p' || *s == 'i') {
            uint32_t w = ncrn < 4 ? r[ncrn++] : stk[nsaa++];
            a[n] = *s == 'i' ? (uint64_t)(int64_t)(int32_t)w : w;
        } else return -1;
    }
    return n;
}
