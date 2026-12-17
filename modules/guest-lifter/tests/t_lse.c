// tests/t_lse.c: the atomics lifted code uses (cpu.h exclusives, CAS, CASP, and the R6 fused forms), compiled by
// tests/test_lse.sh for aarch64 with the support-floor flags: no outline-atomics helper call may remain (X5).
// SPDX-License-Identifier: MIT
#include "cpu.h"

uint64_t t_ldx_stx(Cpu *c, uint64_t a, uint64_t v) { return ldx32(c, a) + stx32(c, a, v) + ldx64(c, a) + stx64(c, a, v); }
uint64_t t_ldx_stx_small(Cpu *c, uint64_t a, uint64_t v) { return ldx8(c, a) + stx8(c, a, v) + ldx16(c, a) + stx16(c, a, v); }
uint64_t t_cas(uint64_t a, uint64_t e, uint64_t v) { return cas8(a, e, v) + cas16(a, e, v) + cas32(a, e, v) + cas64(a, e, v); }
__uint128_t t_cas128(Cpu *c, uint64_t a, __uint128_t e, __uint128_t v) { return cas128(a, e, v) + ldx128(c, a) + stx128(c, a, v); }
uint64_t t_r6(uint64_t a, uint64_t v) {
    return __atomic_fetch_add((uint32_t *)(uintptr_t)a, (uint32_t)v, __ATOMIC_SEQ_CST) +
           __atomic_fetch_sub((uint64_t *)(uintptr_t)a, v, __ATOMIC_SEQ_CST) +
           __atomic_fetch_or((uint8_t *)(uintptr_t)a, (uint8_t)v, __ATOMIC_SEQ_CST) +
           __atomic_fetch_and((uint16_t *)(uintptr_t)a, (uint16_t)v, __ATOMIC_SEQ_CST) +
           __atomic_fetch_xor((uint64_t *)(uintptr_t)a, v, __ATOMIC_SEQ_CST) +
           __atomic_exchange_n((uint64_t *)(uintptr_t)a, v, __ATOMIC_SEQ_CST);
}
