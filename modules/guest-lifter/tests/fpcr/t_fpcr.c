// tests/fpcr/t_fpcr.c: the inline FPCR.FZ path and the inline host rounding-mode switch (fpcr-fast) against the
// reference slow path (slow_x: flush, round in the FPCR mode, recompute a smallest-normal result toward zero).
// Every scalar and vector FP op, single and double, every FPCR FZ / DN / RMode combination, operands chosen to
// hit denormal inputs, tiny outputs and the smallest-normal rounding boundary. Bits must match exactly.
// Also: simd_rm_* set the host mode libm sees and restore the host word; the RMode slow path rounds as libm does;
// FCVT double->single under FZ. SPDX-License-Identifier: MIT
#include <fenv.h>
#include <stdio.h>
#include <stdlib.h>

#include "guestlifter/simd.h"

// T_HOST(fpcr): the host flush mode the code under test runs in (t_fpcr_rx.c: rt_host_fz, the relaxed-FZ host flush;
// here none). References (slow_x, libm) always run with the host flush off.
#ifndef T_HOST
#define T_HOST(f) ((void)(f))
#endif

static uint64_t rs = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17; return rs; }
static long fails, cases, hit_den_in, hit_tiny_out, hit_minn;

static uint32_t pick_s(void) {
    uint32_t sg = (uint32_t)(rnd() & 1) << 31, k = (uint32_t)(rnd() % 8);
    switch (rnd() % 12) {
    case 0: { static const uint32_t sp[] = {0, 0x7f800000, 0x7fc00000, 0x7f800001, 0x7fc12345, 0x7fa00005, 0x7f7fffff,
                                            0x00800000, 0x00000001, 0x007fffff, 0x3f800000, 0x40000000};
              return sg | sp[rnd() % 12]; }
    case 1: return sg | (uint32_t)(rnd() & 0x7fffff);                   // denormal (or zero)
    case 2: return sg | (0x00800000u + k);                             // smallest normal + k ulp
    case 3: return sg | (0x01000000u + k - 4);                         // 2 * smallest normal +- ulp
    case 4: return sg | (0x3f800000u - k);                             // 1 - k ulp
    case 5: return sg | (0x3f800000u + k);                             // 1 + k ulp
    case 6: return sg | (0x3f000000u + k);                             // 0.5 + k ulp
    case 7: return sg | (((uint32_t)(rnd() % 40) + 1) << 23) | (uint32_t)(rnd() & 0x7fffff); // exponent near min
    case 8: return sg | (((uint32_t)(rnd() % 40) + 100) << 23) | (uint32_t)(rnd() & 0x7fffff); // tiny * small
    default: return (uint32_t)rnd();
    }
}
static uint64_t pick_d(void) {
    uint64_t sg = (rnd() & 1) << 63, k = rnd() % 8, mm = (1ull << 52) - 1;
    switch (rnd() % 12) {
    case 0: { static const uint64_t sp[] = {0, 0x7ff0000000000000ull, 0x7ff8000000000000ull, 0x7ff0000000000001ull,
                                            0x7ff8000000012345ull, 0x7ff4000000000005ull, 0x7fefffffffffffffull,
                                            0x0010000000000000ull, 1, 0xfffffffffffffull, 0x3ff0000000000000ull, 0x4000000000000000ull};
              return sg | sp[rnd() % 12]; }
    case 1: return sg | (rnd() & mm);
    case 2: return sg | (0x0010000000000000ull + k);
    case 3: return sg | (0x0020000000000000ull + k - 4);
    case 4: return sg | (0x3ff0000000000000ull - k);
    case 5: return sg | (0x3ff0000000000000ull + k);
    case 6: return sg | (0x3fe0000000000000ull + k);
    case 7: return sg | ((rnd() % 60 + 1) << 52) | (rnd() & mm);
    case 8: return sg | ((rnd() % 60 + 900) << 52) | (rnd() & mm);
    default: return rnd();
    }
}

static const uint64_t fpcrs[] = {0, FPCR_FZ, FPCR_DN, FPCR_FZ | FPCR_DN,
                                 1u << 22, 2u << 22, 3u << 22, FPCR_FZ | (1u << 22), FPCR_FZ | (2u << 22),
                                 FPCR_FZ | (3u << 22), FPCR_FZ | FPCR_DN | (3u << 22), FPCR_FZ | FPCR_AHP};
#define NF (int)(sizeof fpcrs / sizeof fpcrs[0])
static const int ops[] = {FOP_ADD, FOP_SUB, FOP_MUL, FOP_MULX, FOP_NMUL, FOP_DIV, FOP_ABD, FOP_SQRT, FOP_MADD,
                          FOP_RECPS, FOP_RSQRTS, FOP_MAX, FOP_MIN, FOP_MAXNM, FOP_MINNM};
#define NOPS (int)(sizeof ops / sizeof ops[0])

// The public entry points take a constant op (that is how the generated code calls them); one switch per op.
#define OPSW(fn, ...) switch (op) { \
    case FOP_ADD: return fn(c, FOP_ADD, __VA_ARGS__); case FOP_SUB: return fn(c, FOP_SUB, __VA_ARGS__); \
    case FOP_MUL: return fn(c, FOP_MUL, __VA_ARGS__); case FOP_MULX: return fn(c, FOP_MULX, __VA_ARGS__); \
    case FOP_NMUL: return fn(c, FOP_NMUL, __VA_ARGS__); case FOP_DIV: return fn(c, FOP_DIV, __VA_ARGS__); \
    case FOP_ABD: return fn(c, FOP_ABD, __VA_ARGS__); case FOP_SQRT: return fn(c, FOP_SQRT, __VA_ARGS__); \
    case FOP_MADD: return fn(c, FOP_MADD, __VA_ARGS__); case FOP_RECPS: return fn(c, FOP_RECPS, __VA_ARGS__); \
    case FOP_RSQRTS: return fn(c, FOP_RSQRTS, __VA_ARGS__); case FOP_MAX: return fn(c, FOP_MAX, __VA_ARGS__); \
    case FOP_MIN: return fn(c, FOP_MIN, __VA_ARGS__); case FOP_MAXNM: return fn(c, FOP_MAXNM, __VA_ARGS__); \
    default: return fn(c, FOP_MINNM, __VA_ARGS__); }
static __attribute__((noinline)) float t_op_s(Cpu *c, int op, float a, float b, float d) { OPSW(op_s, a, b, d) }
static __attribute__((noinline)) double t_op_d(Cpu *c, int op, double a, double b, double d) { OPSW(op_d, a, b, d) }
static __attribute__((noinline)) vf32 t_vop_s(Cpu *c, int op, vf32 a, vf32 b, vf32 d) { OPSW(vop_s, a, b, d) }
static __attribute__((noinline)) vf64 t_vop_d(Cpu *c, int op, vf64 a, vf64 b, vf64 d) { OPSW(vop_d, a, b, d) }

static void note_s(uint64_t fpcr, uint32_t a, uint32_t b, uint32_t d, uint32_t r) {
    if (!(fpcr & FPCR_FZ)) return;
    if (isden_s(a) || isden_s(b) || isden_s(d)) hit_den_in++;
    if ((r & 0x7fffffffu) == 0x00800000u) hit_minn++;
    else if (iszero_s(r)) hit_tiny_out++;
}
static void note_d(uint64_t fpcr, uint64_t a, uint64_t b, uint64_t d, uint64_t r) {
    if (!(fpcr & FPCR_FZ)) return;
    if (isden_d(a) || isden_d(b) || isden_d(d)) hit_den_in++;
    if ((r & ~(1ull << 63)) == 0x0010000000000000ull) hit_minn++;
    else if (iszero_d(r)) hit_tiny_out++;
}
#define FAIL(...) do { if (fails++ < 20) printf("t_fpcr: FAIL " __VA_ARGS__); } while (0)

static void scalar_vector(int n) {
    for (int fi = 0; fi < NF; fi++)
        for (int oi = 0; oi < NOPS; oi++) {
            uint64_t fpcr = fpcrs[fi];
            int op = ops[oi];
            Cpu cc; memset(&cc, 0, sizeof cc); cc.fpcr = fpcr;
            for (int i = 0; i < n; i++) {
                uint32_t a = pick_s(), b = pick_s(), d = pick_s();
                if (rnd() & 1) b = (b & 0x80000000u) | (0x3f800000u ^ (uint32_t)(rnd() & 7)); // operand near 1
                uint32_t ref = fb_s(slow_x_s(fpcr, op, fv_s(a), fv_s(b), fv_s(d)));
                T_HOST(fpcr);
                uint32_t got = fb_s(t_op_s(&cc, op, fv_s(a), fv_s(b), fv_s(d)));
                T_HOST(0);
                cases++, note_s(fpcr, a, b, d, ref);
                if (got != ref) FAIL("op_s fpcr=%llx op=%d a=%08x b=%08x d=%08x: got %08x want %08x\n",
                                     (unsigned long long)fpcr, op, a, b, d, got, ref);
                uint64_t A = pick_d(), B = pick_d(), D = pick_d();
                if (rnd() & 1) B = (B & (1ull << 63)) | (0x3ff0000000000000ull ^ (rnd() & 7));
                uint64_t refd = fb_d(slow_x_d(fpcr, op, fv_d(A), fv_d(B), fv_d(D)));
                T_HOST(fpcr);
                uint64_t gotd = fb_d(t_op_d(&cc, op, fv_d(A), fv_d(B), fv_d(D)));
                T_HOST(0);
                cases++, note_d(fpcr, A, B, D, refd);
                if (gotd != refd) FAIL("op_d fpcr=%llx op=%d a=%016llx b=%016llx d=%016llx: got %016llx want %016llx\n",
                                       (unsigned long long)fpcr, op, (unsigned long long)A, (unsigned long long)B,
                                       (unsigned long long)D, (unsigned long long)gotd, (unsigned long long)refd);
            }
            for (int i = 0; i < n / 4; i++) {
                vf32 va, vb, vd; vf64 wa, wb, wd;
                for (int l = 0; l < 4; l++) va[l] = fv_s(pick_s()), vb[l] = fv_s(pick_s()), vd[l] = fv_s(pick_s());
                for (int l = 0; l < 2; l++) wa[l] = fv_d(pick_d()), wb[l] = fv_d(pick_d()), wd[l] = fv_d(pick_d());
                if (rnd() % 4) // most vectors: all lanes ordinary so the native-lane path (not the rerun) is what runs
                    for (int l = 0; l < 4; l++) if (va[l] != va[l]) va[l] = 1.5f;
                T_HOST(fpcr);
                vf32 vr = t_vop_s(&cc, op, va, vb, vd);
                vf64 wr = t_vop_d(&cc, op, wa, wb, wd);
                T_HOST(0);
                for (int l = 0; l < 4; l++) {
                    uint32_t ref = fb_s(slow_x_s(fpcr, op, va[l], vb[l], vd[l]));
                    cases++;
                    if (fb_s(vr[l]) != ref) FAIL("vop_s fpcr=%llx op=%d lane %d a=%08x b=%08x: got %08x want %08x\n",
                                                 (unsigned long long)fpcr, op, l, fb_s(va[l]), fb_s(vb[l]), fb_s(vr[l]), ref);
                }
                for (int l = 0; l < 2; l++) {
                    uint64_t ref = fb_d(slow_x_d(fpcr, op, wa[l], wb[l], wd[l]));
                    cases++;
                    if (fb_d(wr[l]) != ref) FAIL("vop_d fpcr=%llx op=%d lane %d: got %016llx want %016llx\n",
                                                 (unsigned long long)fpcr, op, l, (unsigned long long)fb_d(wr[l]),
                                                 (unsigned long long)ref);
                }
            }
        }
}

// libm reference for RMode (no FZ, no NaN): an independent check of the inline MXCSR / FPCR mode switch
static double libm_ref(int mode, int op, double a, double b, double d, int dbl) {
#pragma STDC FENV_ACCESS ON
    fesetround(mode);
    volatile double va = a, vb = b, vd = d, r;
    if (dbl) {
        switch (op) {
        case FOP_ADD: r = va + vb; break; case FOP_MUL: r = va * vb; break; case FOP_DIV: r = va / vb; break;
        case FOP_SQRT: r = __builtin_sqrt(va); break; default: r = __builtin_fma(vb, vd, va); break;
        }
    } else {
        volatile float fa = (float)va, fb_ = (float)vb, fd = (float)vd, fr;
        switch (op) {
        case FOP_ADD: fr = fa + fb_; break; case FOP_MUL: fr = fa * fb_; break; case FOP_DIV: fr = fa / fb_; break;
        case FOP_SQRT: fr = __builtin_sqrtf(fa); break; default: fr = __builtin_fmaf(fb_, fd, fa); break;
        }
        r = fr;
    }
    fesetround(FE_TONEAREST);
    return r;
}

static float libm_d2s(int mode, double x) {
#pragma STDC FENV_ACCESS ON
    fesetround(mode);
    volatile double vx = x;
    volatile float r = (float)vx;
    fesetround(FE_TONEAREST);
    return r;
}

// The rounding mode the host's float arithmetic uses now, as ARM RMode (0 RN, 1 RP, 2 RM, 3 RZ). (glibc's
// fegetround reads the x87 control word on x86-64, not MXCSR, so it cannot see simd_rm_to there.)
static int probe_mode(void) {
#pragma STDC FENV_ACCESS ON
    volatile float one = 1.0f, t = 0x1p-30f, up, dn;
    up = one + t, dn = -one - t;
    if (up > 1.0f) return 1;
    if (dn < -1.0f) return 2;
    volatile float h = 0x1.000002p0f, q = 0x1.8p-24f; // 1+ulp + 0.75 ulp: RN rounds up, RZ down
    return h + q > 0x1.000002p0f ? 0 : 3;
}

static void rounding(int n) {
    static const int fe[4] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
    simd_rmw w0 = simd_rm_get();
    for (unsigned rm = 0; rm < 4; rm++) {
        simd_rmw w = simd_rm_get();
        simd_rm_to(w, rm);
        int got = probe_mode();
        simd_rm_put(w);
        cases++;
        if (got != (int)rm) FAIL("simd_rm_to(%u): SSE/FP arithmetic rounds in ARM mode %d\n", rm, got);
        if (probe_mode() != 0 || simd_rm_get() != w) FAIL("simd_rm_put did not restore the host word\n");
    }
    static const int rops[] = {FOP_ADD, FOP_MUL, FOP_DIV, FOP_SQRT, FOP_MADD};
    for (unsigned rm = 1; rm < 4; rm++)
        for (int k = 0; k < 5; k++)
            for (int i = 0; i < n; i++) {
                int op = rops[k];
                double a = (double)fv_s(pick_s() & 0x3fffffffu), b = (double)fv_s(pick_s() | 0x3f000000u);
                double d = (double)fv_s(pick_s() & 0x3fffffffu);
                if (a != a || b != b || d != d) continue;
                float rf = slow_x_s((uint64_t)rm << 22, op, (float)a, (float)b, (float)d);
                float lf = (float)libm_ref(fe[rm], op, a, b, d, 0);
                cases++;
                if (fb_s(rf) != fb_s(lf) && !(rf != rf && lf != lf))
                    FAIL("slow_x_s rm=%u op=%d a=%a b=%a: got %a want %a\n", rm, op, a, b, rf, lf);
                double A = fv_d(pick_d() & 0x3fffffffffffffffull), B = fv_d(pick_d() | 0x3fe0000000000000ull), D = a;
                if (A != A || B != B || B == 0) continue;
                double rd = slow_x_d((uint64_t)rm << 22, op, A, B, D), ld = libm_ref(fe[rm], op, A, B, D, 1);
                cases++;
                if (fb_d(rd) != fb_d(ld) && !(rd != rd && ld != ld))
                    FAIL("slow_x_d rm=%u op=%d a=%a b=%a: got %a want %a\n", rm, op, A, B, rd, ld);
            }
    // FCVT double -> single: FZ inline (tiny before rounding -> zero), RMode via the slow path
    for (int fi = 0; fi < NF; fi++)
        for (int i = 0; i < n; i++) {
            Cpu cc; memset(&cc, 0, sizeof cc); cc.fpcr = fpcrs[fi];
            uint64_t u = (rnd() & 3) ? (((rnd() % 80 + 830) << 52) | (rnd() & ((1ull << 52) - 1)) | (rnd() & 1) << 63) : pick_d();
            double x = fv_d(u);
            T_HOST(cc.fpcr);
            float got = simd_d2s(&cc, x);
            T_HOST(0);
            uint32_t want;
            uint64_t fu = fb_d(fz_d(&cc, x));
            if (isnan_d(fu)) want = fb_s(simd_d2s(&cc, x)); // NaN rules are not what this checks
            else if ((cc.fpcr & FPCR_FZ) && __builtin_fabs(fv_d(fu)) < 0x1p-126 && fv_d(fu) != 0)
                want = (uint32_t)(fu >> 63) << 31;
            else want = fb_s(libm_d2s(fe[(cc.fpcr >> 22) & 3], fv_d(fu)));
            cases++;
            if (fb_s(got) != want) FAIL("d2s fpcr=%llx x=%016llx: got %08x want %08x\n", (unsigned long long)cc.fpcr,
                                        (unsigned long long)u, fb_s(got), want);
        }
    cases++;
    if (simd_rm_get() != w0) FAIL("host rounding word changed across the run\n");
}

#ifndef T_FPCR_NO_MAIN
int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 4000;
    scalar_vector(n);
    rounding(n);
    printf("t_fpcr: %ld cases, %ld fail; FZ coverage: %ld denormal inputs, %ld flushed/zero results, %ld smallest-normal results\n",
           cases, fails, hit_den_in, hit_tiny_out, hit_minn);
    if (!fails && (hit_den_in < 100 || hit_tiny_out < 100 || hit_minn < 10)) {
        printf("t_fpcr: FAIL operand mix does not reach the FZ boundary cases\n");
        return 1;
    }
    return fails ? 1 : 0;
}
#endif
