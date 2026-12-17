// tests/fpcr/t_fpcr_rx.c: relaxed FZ (owner 11-29). Under fp_exact = relaxed the guest FPCR.FZ is the host's own
// flush-to-zero (x86-64 MXCSR.FTZ+DAZ, AArch64 FPCR.FZ: cpu.h rt_host_fz), set at thread start and at each guest MSR
// FPCR, never per op. Checks, all against the reference slow path run with the host flush OFF:
//  1. rt_host_fz / rt_set_fpcr set exactly the host flush bits (rounding mode and the rest untouched).
//  2. EXACT paths stay bit-exact when the host flush is on (a module with relaxed functions runs its exact functions
//     under it): t_fpcr.c's whole scalar/vector/FCVT run, the code under test with the host flush = FPCR.FZ.
//  3. RELAXED functions (the folded FPRX form) with FZ set and the host flush on: a denormal in is zero, a tiny
//     result is zero; every non-NaN result equals the ARM result except the documented denormal-edge cases (a result
//     that x86 rounds up to the smallest normal, bounded at 1%; FMIN/FMAX(NM) returning the unflushed denormal
//     operand, which only those ops may do), counted. NaN results are unchanged by the host flush (relaxed defines them: host NaN as is).
//     Compares (FCMP) see the flushed operand.
// SPDX-License-Identifier: MIT
#define GL_FP_RELAX 1
#define T_FPCR_NO_MAIN 1
#define T_HOST(f) rt_host_fz(f)
#include "t_fpcr.c"

static long rx_fixed, rx_edge_minn, rx_edge_den, rx_nan_same;

#if defined(__x86_64__)
static uint64_t host_word(void) { uint32_t w; __asm__ volatile("stmxcsr %0" : "=m"(w)); return w; }
#define HOST_FZ_BITS 0x8040ull
#define HOST_RC_BITS (3ull << 13)
#elif defined(__aarch64__)
static uint64_t host_word(void) { return rt_get_fpcr(); }
#define HOST_FZ_BITS (1ull << 24)
#define HOST_RC_BITS (3ull << 22)
#endif

static void host_bits(void) {
    uint64_t w0 = host_word();
    cases++;
    if (w0 & HOST_FZ_BITS) FAIL("host flush already on at start (%llx)\n", (unsigned long long)w0);
    rt_host_fz(FPCR_FZ | FPCR_DN | (3u << 22) | FPCR_AHP);
    uint64_t w1 = host_word();
    cases++;
    if ((w1 & HOST_FZ_BITS) != HOST_FZ_BITS || (w1 & ~HOST_FZ_BITS) != (w0 & ~HOST_FZ_BITS))
        FAIL("rt_host_fz(FZ|DN|RZ|AHP): host word %llx -> %llx (want only the flush bits set)\n",
             (unsigned long long)w0, (unsigned long long)w1);
    rt_host_fz(FPCR_FZ); // unchanged word: no write needed, still on
    cases++;
    if (host_word() != w1) FAIL("rt_host_fz(FZ) twice changed the word\n");
    rt_host_fz(3u << 22); // RMode alone: flush off, rounding untouched
    uint64_t w2 = host_word();
    cases++;
    if (w2 != w0 || (w2 & HOST_RC_BITS) != (w0 & HOST_RC_BITS)) FAIL("rt_host_fz(RZ): host word %llx, want %llx\n",
                                                                      (unsigned long long)w2, (unsigned long long)w0);
    rt_host_fz(FPCR_FZ);
    rt_set_fpcr(0); // thread start
    cases++;
    if (host_word() != w0) FAIL("rt_set_fpcr(0) did not clear the host flush (%llx)\n", (unsigned long long)host_word());
    // what the host flush does: a denormal input is zero (DAZ) and a tiny result is zero (FTZ)
    volatile float den = fv_s(0x00000123u), one = 1.0f, minn = fv_s(0x00800000u), half = 0.5f, r;
    rt_host_fz(FPCR_FZ);
    r = den * one;
    uint32_t r1 = fb_s(r);
    r = minn * half;
    uint32_t r2 = fb_s(r);
    rt_host_fz(0);
    cases += 2;
    if (r1 != 0) FAIL("host flush on: denormal * 1 = %08x, want 0\n", r1);
    if (r2 != 0) FAIL("host flush on: smallest normal * 0.5 = %08x, want 0\n", r2);
}

// Relaxed functions: the function-local FPCR carries FPCR_RX, so FPRX folds to 1 (glgen's --fp-exact relaxed form).
// The empty asm makes each call a side effect: the compiler does not model the host flush mode, so it would otherwise
// fold or merge two calls with the same operands across rt_host_fz.
#define RXW(name, fn, TT) static __attribute__((noinline)) TT name(uint64_t f, int op, TT a, TT b, TT d) { \
    __asm__ volatile("" ::: "memory"); Cpu L_; L_.fpcr = f | FPCR_RX; Cpu *c = &L_; OPSW(fn, a, b, d) }
RXW(rx_op_s, op_s, float)
RXW(rx_op_d, op_d, double)
RXW(rx_vop_s, vop_s, vf32)
RXW(rx_vop_d, vop_d, vf64)
static __attribute__((noinline)) uint64_t rx_cmp_s(uint64_t f, float a, float b) {
    __asm__ volatile("" ::: "memory"); Cpu L_; L_.fpcr = f | FPCR_RX; Cpu *c = &L_; return cmp_s(c, a, b);
}

// got (relaxed, host flush on) against ref (ARM, slow_x): equal, or one of the documented denormal-edge cases
#define RX_JUDGE(S, U, SGNB, MINNB, got, ref, off, what, ...) do {                                          \
    cases++;                                                                                               \
    if ((got) == (ref)) { if ((off) != (ref)) rx_fixed++; break; }                                         \
    if (iszero_##S(ref) && ((got) & ~(U)(SGNB)) == (U)(MINNB) && ((got) & (U)(SGNB)) == ((ref) & (U)(SGNB))) {\
        rx_edge_minn++; break; }                                                                           \
    if (FMINMAX(op) && isden_##S(got) && ((got) & (U)(SGNB)) == (ref)) { rx_edge_den++; break; }                         \
    FAIL(what __VA_ARGS__);                                                                                \
} while (0)

static void relaxed_fz(int n) {
    static const uint64_t fz[] = {FPCR_FZ, FPCR_FZ | FPCR_DN, FPCR_FZ | FPCR_AHP};
    // the relaxed form really is relaxed here: with the host flush off a denormal passes unflushed (main's relaxed)
    cases++;
    if (fb_s(rx_op_s(FPCR_FZ, FOP_ADD, fv_s(0x00000123u), 0.0f, 0)) != 0x00000123u)
        FAIL("relaxed wrapper did not fold to the relaxed form (FPRX)\n");
    T_HOST(FPCR_FZ);
    uint32_t z = fb_s(rx_op_s(FPCR_FZ, FOP_ADD, fv_s(0x00000123u), 0.0f, 0));
    uint32_t t = fb_s(rx_op_s(FPCR_FZ, FOP_MUL, fv_s(0x00800000u), 0.5f, 0));
    uint64_t q = rx_cmp_s(FPCR_FZ, fv_s(0x80000123u), 0.0f);
    T_HOST(0);
    cases += 3;
    if (z != 0) FAIL("relaxed FZ: denormal + 0 = %08x, want +0\n", z);
    if (t != 0) FAIL("relaxed FZ: smallest normal * 0.5 = %08x, want +0\n", t);
    if (q != 0x60000000ull) FAIL("relaxed FZ: FCMP(-denormal, 0) nzcv %llx, want equal (0x60000000)\n", (unsigned long long)q);
    for (int fi = 0; fi < 3; fi++)
        for (int oi = 0; oi < NOPS; oi++) {
            uint64_t fpcr = fz[fi];
            int op = ops[oi];
            for (int i = 0; i < n; i++) {
                uint32_t a = pick_s(), b = pick_s(), d = pick_s();
                if (rnd() & 1) b = (b & 0x80000000u) | (0x3f800000u ^ (uint32_t)(rnd() & 7));
                uint32_t ref = fb_s(slow_x_s(fpcr, op, fv_s(a), fv_s(b), fv_s(d)));
                uint32_t off = fb_s(rx_op_s(fpcr, op, fv_s(a), fv_s(b), fv_s(d)));
                T_HOST(fpcr);
                uint32_t got = fb_s(rx_op_s(fpcr, op, fv_s(a), fv_s(b), fv_s(d)));
                T_HOST(0);
                if (isnan_s(ref) || isnan_s(got) || isnan_s(off)) { // (a NaN operand gives a NaN result; d is unused by most ops)
                    cases++;
                    if (isnan_s(got) != isnan_s(ref)) { // relaxed never makes a number NaN or a NaN a number
                        FAIL("rx op_s NaN-ness differs from ARM: op=%d a=%08x b=%08x d=%08x: got %08x want %08x\n", op, a, b, d, got, ref);
                        continue;
                    }
                    // relaxed NaN = the host's NaN: the host flush must not change it (a denormal operand may still
                    // decide invalid vs not, e.g. inf * denormal, so only the cases without one)
                    if (!isden_s(a) && !isden_s(b) && !isden_s(d)) {
                        if (got != off) FAIL("rx op_s NaN changed by the host flush: op=%d a=%08x b=%08x d=%08x: %08x vs %08x\n",
                                             op, a, b, d, got, off);
                        else rx_nan_same++;
                    }
                    continue;
                }
                RX_JUDGE(s, uint32_t, 0x80000000u, 0x00800000u, got, ref, off,
                         "rx op_s fpcr=%llx op=%d a=%08x b=%08x d=%08x: got %08x want %08x\n",
                         , (unsigned long long)fpcr, op, a, b, d, got, ref);
                uint64_t A = pick_d(), B = pick_d(), D = pick_d();
                if (rnd() & 1) B = (B & (1ull << 63)) | (0x3ff0000000000000ull ^ (rnd() & 7));
                uint64_t refd = fb_d(slow_x_d(fpcr, op, fv_d(A), fv_d(B), fv_d(D)));
                uint64_t offd = fb_d(rx_op_d(fpcr, op, fv_d(A), fv_d(B), fv_d(D)));
                T_HOST(fpcr);
                uint64_t gotd = fb_d(rx_op_d(fpcr, op, fv_d(A), fv_d(B), fv_d(D)));
                T_HOST(0);
                if (isnan_d(refd) || isnan_d(gotd) || isnan_d(offd)) {
                    cases++;
                    if (isnan_d(gotd) != isnan_d(refd)) {
                        FAIL("rx op_d NaN-ness differs from ARM: op=%d a=%016llx b=%016llx: got %016llx want %016llx\n", op,
                             (unsigned long long)A, (unsigned long long)B, (unsigned long long)gotd, (unsigned long long)refd);
                        continue;
                    }
                    if (!isden_d(A) && !isden_d(B) && !isden_d(D)) {
                        if (gotd != offd) FAIL("rx op_d NaN changed by the host flush: op=%d a=%016llx b=%016llx d=%016llx: %016llx vs %016llx\n",
                                               op, (unsigned long long)A, (unsigned long long)B, (unsigned long long)D,
                                               (unsigned long long)gotd, (unsigned long long)offd);
                        else rx_nan_same++;
                    }
                    continue;
                }
                RX_JUDGE(d, uint64_t, 1ull << 63, 0x0010000000000000ull, gotd, refd, offd,
                         "rx op_d fpcr=%llx op=%d a=%016llx b=%016llx d=%016llx: got %016llx want %016llx\n",
                         , (unsigned long long)fpcr, op, (unsigned long long)A, (unsigned long long)B,
                         (unsigned long long)D, (unsigned long long)gotd, (unsigned long long)refd);
            }
            for (int i = 0; i < n / 4; i++) {
                vf32 va, vb, vd; vf64 wa, wb, wd;
                for (int l = 0; l < 4; l++) va[l] = fv_s(pick_s()), vb[l] = fv_s(pick_s()), vd[l] = fv_s(pick_s());
                for (int l = 0; l < 2; l++) wa[l] = fv_d(pick_d()), wb[l] = fv_d(pick_d()), wd[l] = fv_d(pick_d());
                vf32 vo = rx_vop_s(fpcr, op, va, vb, vd);
                vf64 wo = rx_vop_d(fpcr, op, wa, wb, wd);
                T_HOST(fpcr);
                vf32 vr = rx_vop_s(fpcr, op, va, vb, vd);
                vf64 wr = rx_vop_d(fpcr, op, wa, wb, wd);
                T_HOST(0);
                for (int l = 0; l < 4; l++) {
                    uint32_t ref = fb_s(slow_x_s(fpcr, op, va[l], vb[l], vd[l])), got = fb_s(vr[l]), off = fb_s(vo[l]);
                    cases++;
                    if (isnan_s(got) != isnan_s(ref)) FAIL("rx vop_s NaN-ness differs from ARM: op=%d lane %d a=%08x b=%08x: got %08x want %08x\n",
                                                           op, l, fb_s(va[l]), fb_s(vb[l]), got, ref);
                    if (isnan_s(ref) || isnan_s(got)) continue;
                    RX_JUDGE(s, uint32_t, 0x80000000u, 0x00800000u, got, ref, off,
                             "rx vop_s fpcr=%llx op=%d lane %d a=%08x b=%08x: got %08x want %08x\n",
                             , (unsigned long long)fpcr, op, l, fb_s(va[l]), fb_s(vb[l]), got, ref);
                }
                for (int l = 0; l < 2; l++) {
                    uint64_t ref = fb_d(slow_x_d(fpcr, op, wa[l], wb[l], wd[l])), got = fb_d(wr[l]), off = fb_d(wo[l]);
                    cases++;
                    if (isnan_d(got) != isnan_d(ref)) FAIL("rx vop_d NaN-ness differs from ARM: op=%d lane %d: got %016llx want %016llx\n",
                                                           op, l, (unsigned long long)got, (unsigned long long)ref);
                    if (isnan_d(ref) || isnan_d(got)) continue;
                    RX_JUDGE(d, uint64_t, 1ull << 63, 0x0010000000000000ull, got, ref, off,
                             "rx vop_d fpcr=%llx op=%d lane %d: got %016llx want %016llx\n",
                             , (unsigned long long)fpcr, op, l, (unsigned long long)got, (unsigned long long)ref);
                }
            }
        }
}

int main(int argc, char **argv) {
    int n = argc > 1 ? atoi(argv[1]) : 4000;
    host_bits();
    long c0 = cases, f0 = fails;
    scalar_vector(n); // 2. exact paths with the host flush on (T_HOST = rt_host_fz)
    rounding(n);
    long c1 = cases;
    long f1 = fails;
    relaxed_fz(n);
    long nrx = cases - c1;
    printf("t_fpcr_rx: exact under host flush %ld cases (%ld fail); relaxed FZ %ld cases, %ld fail: %ld made ARM-equal by "
           "the host flush, edges %ld smallest-normal + %ld denormal FMIN/FMAX, %ld NaN unchanged\n",
           c1 - c0, f1 - f0, nrx, fails - f1, rx_fixed, rx_edge_minn, rx_edge_den, rx_nan_same);
    if (!fails && (rx_fixed < 100 || rx_nan_same < 100 || hit_den_in < 100)) {
        printf("t_fpcr_rx: FAIL operand mix does not reach the relaxed-FZ cases\n");
        return 1;
    }
    if (!fails && rx_edge_minn * 100 > nrx) {
        printf("t_fpcr_rx: FAIL smallest-normal edge cases above 1%% of the relaxed cases\n");
        return 1;
    }
    return fails ? 1 : 0;
}
