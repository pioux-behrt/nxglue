// src/plat/random.c: bytes from the OS CSPRNG, for the csrng service (src/front/csrng.c). SPDX-License-Identifier: MIT
// Internal to the library (not part of syshost_plat.h). Returns 1 when every byte came from the OS source.
#include <stddef.h>
#include <stdint.h>
#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#ifdef _MSC_VER
#pragma comment(lib, "bcrypt")   // (MSVC; mingw-w64 links -lbcrypt on the app link line)
#endif
int syshost__plat_random(void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    while (n) {
        ULONG k = n > 0x10000000u ? 0x10000000u : (ULONG)n;
        if (BCryptGenRandom(NULL, p, k, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return 0;
        p += k, n -= k;
    }
    return 1;
}
#elif defined(__linux__)
#include <errno.h>
#include <sys/random.h>
int syshost__plat_random(void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    while (n) {
        ssize_t k = getrandom(p, n > 256u * 1024 ? 256u * 1024 : n, 0);
        if (k < 0) { if (errno == EINTR) continue; return 0; }
        p += k, n -= (size_t)k;
    }
    return 1;
}
#else
#include <stdlib.h>
int syshost__plat_random(void *buf, size_t n) { arc4random_buf(buf, n); return 1; }
#endif
