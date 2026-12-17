// tests/crypto_flags.c (cpumap-use 11-27): the guest crypto/CRC helpers of simd.h (AESE/AESD/AESMC/AESIMC, SHA1*,
// SHA256*, CRC32/CRC32C) on seeded random states. tests/test_crypto_flags.sh builds it with the CPU's crypto features
// off and on (aarch64 +aes+sha2+crc, x86 -maes -msha + v4) and requires the same output. The helpers are portable C
// (table AES, no intrinsics): the features may only change how the compiler lowers that C. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "simd.h"
static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static uint64_t h = 1469598103934665603ull;
static void mix(const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull; }
int main(void) {
    static Cpu c;
    for (int it = 0; it < 20000; it++) {
        for (int r = 0; r < 4; r++) c.v[r] = ((__uint128_t)rnd() << 64) | rnd();
        int op = it % 15;
        if (op < 4) sv_aes(&c, op, 0, 1);
        else if (op < 7) sv_sha1hash(&c, op - 4, 0, 1, 2);
        else if (op < 9) sv_sha256hash(&c, op == 7, 0, 1, 2);
        else if (op < 14) sv_sha_misc(&c, op - 9, 0, 1, 2);
        else { uint64_t a = rnd(), v = rnd(); int n = 1 << (it / 15 % 4); uint32_t x = CRC32(a, v, n), y = CRC32C(a, v, n); mix(&x, 4); mix(&y, 4); }
        mix(c.v, 4 * 16);
    }
    printf("crypto_flags %016llx\n", (unsigned long long)h);
    return 0;
}
