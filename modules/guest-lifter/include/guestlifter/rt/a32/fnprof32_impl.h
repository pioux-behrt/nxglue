// guestlifter/rt/a32/fnprof32_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/a32/fnprof32.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_FNPROF32_IMPL_)
#define GUESTLIFTER_RT_FNPROF32_IMPL_
// guest-lifter src/a32 (arch = a32, CONTRACTS r5 draft): the A32 entry watches of the function-entry profiler
// (src/fnprof.c fnprof_hit calls fnprof32_hit when fnprof32_on). Origin: MANIFEST.sha256 (MIT).
// SPDX-License-Identifier: MIT
//
// Bring-up switches (debug only; they set g_fnprof bit 0, so every lifted function entry reaches fnprof_hit):
//   <PREFIX>_A32_WATCH=<hex addr>[,...]   every entry of those A32 functions, with r0-r3, lr and the first words at r0
//                                         (up to <PREFIX>_A32_WATCH_MAX lines, default 200)
//   <PREFIX>_A32_MEMWATCH=<hex addr>      the first function entries after the word there changes (20 at most)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle32.h"

extern volatile int g_fnprof;  // src/fnprof.c
int fnprof32_on;               // read by src/fnprof.c before it calls fnprof32_hit

static uint32_t w32[16];
static int w32_n = -1, w32_left;
static void watch32(uint64_t a) {
    for (int i = 0; i < w32_n; i++)
        if (w32[i] == a && w32_left > 0) {
            w32_left--;
            Cpu32 *c = kernel_current_cpu32();
            if (!c) return;
            uint32_t r0 = c->r[0];
            uint32_t q[4] = {0};
            if (r0 >= GUEST32_LO && !(r0 & 3)) memcpy(q, G2H(r0), sizeof q);
            // (the SDK's ThreadType at TLS + 0x1FC and its handle at + 0xF0, as the 32-bit nnSdk lays them out)
            uint32_t tt = c->tpidruro ? *(const uint32_t *)G2H(c->tpidruro + 0x1FC) : 0;
            uint32_t th = tt >= GUEST32_LO ? *(const uint32_t *)G2H(tt + 0xF0) : 0;
            fprintf(stderr, "[watch32] %x r0 %x r1 %x r2 %x r3 %x lr %x sp %x [r0] %x %x %x %x tls %x thread %x (%x)\n",
                    (unsigned)a, r0, c->r[1], c->r[2], c->r[3], c->r[14], c->r[13], q[0], q[1], q[2], q[3],
                    c->tpidruro, tt, th);
        }
}
__attribute__((constructor)) static void watch32_init(void) {
    const char *e = ct_env("A32_WATCH");
    w32_n = 0;
    for (const char *p = e; p && *p && w32_n < 16;) {
        w32[w32_n++] = (uint32_t)strtoul(p, (char **)&p, 16);
        while (*p == ',' || *p == ' ') p++;
    }
    w32_left = ct_env("A32_WATCH_MAX") ? atoi(ct_env("A32_WATCH_MAX")) : 200;
    if (w32_n) g_fnprof |= 1, fnprof32_on = 1;
}

static uint32_t mw_addr, mw_last;
static int mw_left;
__attribute__((constructor)) static void memwatch_init(void) {
    const char *e = ct_env("A32_MEMWATCH");
    if (!e) return;
    mw_addr = (uint32_t)strtoul(e, NULL, 16);
    mw_left = 20;
    g_fnprof |= 1, fnprof32_on = 1;
}
static void memwatch(uint64_t a, uint64_t lr) {
    uint32_t v = *(const volatile uint32_t *)G2H(mw_addr);
    if (v == mw_last || mw_left <= 0) return;
    mw_left--;
    fprintf(stderr, "[memwatch] [%x] %x -> %x before entering %x (lr %x)\n", mw_addr, mw_last, v, (unsigned)a, (unsigned)lr);
    mw_last = v;
}

void fnprof32_hit(uint64_t a, uint64_t lr) {
    if (w32_n > 0) watch32(a);
    if (mw_addr) memwatch(a, lr);
}
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
