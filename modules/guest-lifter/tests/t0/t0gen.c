// tests/t0/t0gen.c: the T0 case generator and the lift-block feeder (docs/oracle.md "T0"). SPDX-License-Identifier: MIT
//   t0gen cases [N] [SEED]   N cases per source class (default 60), deterministic: "<name> <seed> <fpcr> <words>"
//   t0gen blocks FILE        the blocks of a case or vector file as `glgen lift-block` reads them ("<name> <pc> <w>...")
// Sources (design 4, T0): (a) every A64 encoding group the block can hold (data processing immediate / register,
// loads and stores on window pointers, FP/SIMD) with random fields; the CPU is the validity filter (SIGILL drops a
// word, two boards that disagree drop the case); (b) idiom templates: compare / ccmp / csel / cset with all 14
// conditions (equal operands included), adds/adcs and subs/sbcs chains, bit-fields, fcmp / fccmp / fcsel with all
// conditions, FP ops on NaN / sNaN / denormal / inf seeds, FPCR in {0, FZ, DN, RMode x4} and set inside the block.
// Branches, system and exclusive / literal forms are out of a straight-line block (T1 covers control flow).
#include "t0.h"

static uint64_t R;  // the generator's own PRNG state
static uint64_t rnd(void) { return t0_sm(&R); }
static uint32_t rn(uint32_t n) { return (uint32_t)(rnd() % n); }
static const uint64_t FPCRS[] = {0, 1u << 24, 1u << 25, 1u << 22, 2u << 22, 3u << 22, (1u << 24) | (1u << 25)};
static uint64_t fpcr_pick(void) { return FPCRS[rn(T0_N(FPCRS))]; }
// a free register for templates: x7-x28 (x1-x4 point into the window, x5/x6 are offsets; x29/x30 kept for frames)
static uint32_t rr(void) { return 7 + rn(22); }
static int ncase;

static void emit(const char *cls, int k, const uint32_t *w, int nw) {
    T0Case c;
    snprintf(c.name, sizeof c.name, "%s_%d", cls, k);
    c.seed = rnd();
    c.fpcr = fpcr_pick();
    c.nw = nw;
    memcpy(c.w, w, nw * 4);
    t0_print_case(stdout, &c);
    putchar('\n');
    ncase++;
}

// ---- encodings (Arm ARM A64 classes)
static uint32_t addsub_reg(int sf, int op, int s, int sh, int rm, int imm6, int rn_, int rd) {
    return (sf << 31) | (op << 30) | (s << 29) | 0x0B000000u | (sh << 22) | (rm << 16) | (imm6 << 10) | (rn_ << 5) | rd;
}
static uint32_t addsub_imm(int sf, int op, int s, int sh, int imm12, int rn_, int rd) {
    return (sf << 31) | (op << 30) | (s << 29) | 0x11000000u | (sh << 22) | (imm12 << 10) | (rn_ << 5) | rd;
}
static uint32_t adc(int sf, int op, int s, int rm, int rn_, int rd) {
    return (sf << 31) | (op << 30) | (s << 29) | 0x1A000000u | (rm << 16) | (rn_ << 5) | rd;
}
static uint32_t ccmp(int sf, int op, int imm, int rm, int cond, int rn_, int nzcv) {
    return (sf << 31) | (op << 30) | 0x3A400000u | (rm << 16) | (cond << 12) | (imm << 11) | (rn_ << 5) | nzcv;
}
static uint32_t csel(int sf, int op, int o2, int rm, int cond, int rn_, int rd) {
    return (sf << 31) | (op << 30) | 0x1A800000u | (rm << 16) | (cond << 12) | (o2 << 10) | (rn_ << 5) | rd;
}
static uint32_t cset(int sf, int cond, int rd) { return csel(sf, 0, 1, 31, cond ^ 1, 31, rd); }
static uint32_t bfm(int sf, int opc, int immr, int imms, int rn_, int rd) {
    return (sf << 31) | (opc << 29) | 0x13000000u | (sf << 22) | (immr << 16) | (imms << 10) | (rn_ << 5) | rd;
}
static uint32_t extr(int sf, int rm, int imms, int rn_, int rd) {
    return (sf << 31) | 0x13800000u | (sf << 22) | (rm << 16) | (imms << 10) | (rn_ << 5) | rd;
}
static uint32_t dp2(int sf, int op, int rm, int rn_, int rd) {
    return (sf << 31) | 0x1AC00000u | (rm << 16) | (op << 10) | (rn_ << 5) | rd;
}
static uint32_t dp1(int sf, int op, int rn_, int rd) { return (sf << 31) | 0x5AC00000u | (op << 10) | (rn_ << 5) | rd; }
static uint32_t dp3(int sf, int op31, int o0, int rm, int ra, int rn_, int rd) {
    return (sf << 31) | 0x1B000000u | (op31 << 21) | (rm << 16) | (o0 << 15) | (ra << 10) | (rn_ << 5) | rd;
}
static uint32_t fcmp(int ft, int opc, int rm, int rn_) { return 0x1E202000u | (ft << 22) | (rm << 16) | (rn_ << 5) | (opc << 3); }
static uint32_t fccmp(int ft, int e, int rm, int cond, int rn_, int nzcv) {
    return 0x1E200400u | (ft << 22) | (rm << 16) | (cond << 12) | (rn_ << 5) | (e << 4) | nzcv;
}
static uint32_t fcsel(int ft, int rm, int cond, int rn_, int rd) {
    return 0x1E200C00u | (ft << 22) | (rm << 16) | (cond << 12) | (rn_ << 5) | rd;
}
static uint32_t fp2(int ft, int op, int rm, int rn_, int rd) {
    return 0x1E200800u | (ft << 22) | (rm << 16) | (op << 12) | (rn_ << 5) | rd;
}
static uint32_t fp1(int ft, int op, int rn_, int rd) { return 0x1E204000u | (ft << 22) | (op << 15) | (rn_ << 5) | rd; }
static uint32_t fp3(int ft, int o1, int o0, int rm, int ra, int rn_, int rd) {
    return 0x1F000000u | (ft << 22) | (o1 << 21) | (rm << 16) | (o0 << 15) | (ra << 10) | (rn_ << 5) | rd;
}
static uint32_t fpint(int sf, int ft, int rmode, int op, int rn_, int rd) {
    return (sf << 31) | 0x1E200000u | (ft << 22) | (rmode << 19) | (op << 16) | (rn_ << 5) | rd;
}
static uint32_t v3fp(int q, int u, int a, int sz, int opc, int rm, int rn_, int rd) {
    return 0x0E200400u | (q << 30) | (u << 29) | (a << 23) | (sz << 22) | (rm << 16) | (opc << 11) | (rn_ << 5) | rd;
}
static uint32_t ldp(int opc, int v, int type, int l, int imm7, int rt2, int rn_, int rt) {
    return (opc << 30) | 0x28000000u | (v << 26) | (type << 23) | (l << 22) | ((imm7 & 0x7F) << 15) | (rt2 << 10) | (rn_ << 5) | rt;
}
static uint32_t ldst_u(int size, int v, int opc, int imm12, int rn_, int rt) {
    return (size << 30) | 0x39000000u | (v << 26) | (opc << 22) | (imm12 << 10) | (rn_ << 5) | rt;
}
static uint32_t movz(int sf, int hw, int imm16, int rd) { return (sf << 31) | 0x52800000u | (hw << 21) | (imm16 << 5) | rd; }
#define MRS_NZCV(t) (0xD53B4200u | (t))
#define MSR_NZCV(t) (0xD51B4200u | (t))
#define MRS_FPSR(t) (0xD53B4420u | (t))
#define MSR_FPCR(t) (0xD51B4400u | (t))
#define MRS_FPCR(t) (0xD53B4400u | (t))

// ---- source (a): encoding groups with random fields
// CONSTRAINED UNPREDICTABLE load/store forms (Arm ARM K1.2): writeback with the base also a transfer register
// (rn != sp), and a load pair into one register. CPUs may agree on them, but the architecture does not fix the result.
static int is_cu_ldst(uint32_t w) {
    uint32_t rt = w & 31, rn_ = (w >> 5) & 31, rt2 = (w >> 10) & 31, v = (w >> 26) & 1;
    if ((w & 0x38000000u) == 0x28000000u) {  // load/store pair: type (bits 24:23) 1 post, 3 pre; L bit 22
        uint32_t type = (w >> 23) & 3, l = (w >> 22) & 1;
        if ((type & 1) && !v && rn_ != 31 && (rt == rn_ || rt2 == rn_)) return 1;
        if (l && rt == rt2) return 1;
    }
    if ((w & 0x3B200400u) == 0x38000400u && !v && rn_ != 31 && rt == rn_) return 1;  // single register, post/pre-index
    return 0;
}
static int is_excluded_ldst(uint32_t w) {
    if ((w & 0x3B000000u) == 0x18000000u) return 1;  // load literal (reads the code page)
    if ((w & 0x3F000000u) == 0x08000000u) return 1;  // exclusives / load-acquire-store-release pair class
    return 0;
}
static void src_a(int n) {
    for (int k = 0; k < n * 4; k++) {  // data processing, immediate: op0 = 100x
        uint32_t w = (rnd() & ~0x1C000000u) | 0x10000000u;
        emit("a_dpimm", k, &w, 1);
    }
    for (int k = 0; k < n * 6; k++) {  // data processing, register: x101
        uint32_t w = (rnd() & ~0x0E000000u) | 0x0A000000u;
        emit("a_dpreg", k, &w, 1);
    }
    for (int k = 0; k < n * 6;) {  // loads and stores: x1x0, base x1-x4 / sp, register offsets x5/x6 half the time
        uint32_t w = (rnd() & ~0x0A000000u) | 0x08000000u;
        if (is_excluded_ldst(w)) continue;
        static const int bases[] = {1, 2, 3, 4, 31};
        w = (w & ~(31u << 5)) | (uint32_t)bases[rn(5)] << 5;
        if (rn(2)) w = (w & ~(31u << 16)) | (uint32_t)(5 + rn(2)) << 16;
        if (is_cu_ldst(w)) continue;  // (after the base / offset registers are set)
        emit("a_ldst", k++, &w, 1);
    }
    for (int k = 0; k < n * 8; k++) {  // FP / SIMD data processing: x111
        uint32_t w = (rnd() & ~0x0E000000u) | 0x0E000000u;
        emit("a_simd", k, &w, 1);
    }
}

// ---- source (b): idiom templates
static void src_b(int n) {
    uint32_t w[8];
    int k = 0;
    for (int cond = 0; cond < 14; cond++)
        for (int i = 0; i < n; i++) {  // compare (reg / imm / same register / cmn) then a conditional select
            int sf = rn(2), a = rr(), b = rr(), d = rr();
            switch (i % 5) {
            case 0: w[0] = addsub_reg(sf, 1, 1, rn(3), b, rn(sf ? 64 : 32), a, 31); break;
            case 1: w[0] = addsub_imm(sf, 1, 1, rn(2), rn(4096), a, 31); break;
            case 2: w[0] = addsub_reg(sf, 1, 1, 0, a, 0, a, 31); break;  // cmp xa, xa: Z=1, N=V (GE vs GT)
            case 3: w[0] = addsub_reg(sf, 0, 1, 0, b, 0, a, 31); break;  // cmn
            default: w[0] = addsub_imm(sf, 1, 1, 0, 0, a, 31); break;    // cmp xa, #0
            }
            static const int o[4][2] = {{0, 0}, {0, 1}, {1, 0}, {1, 1}};
            int f = rn(5);
            w[1] = f == 4 ? cset(rn(2), cond, d) : csel(rn(2), o[f][0], o[f][1], rr(), cond, rr(), d);
            emit("b_cmpsel", k++, w, 2);
        }
    for (int cond = 0; cond < 14; cond++)
        for (int i = 0; i < n / 2 + 1; i++) {  // cmp; ccmp / ccmn (reg or imm) on cond; cset on a second condition
            int sf = rn(2);
            w[0] = addsub_reg(sf, 1, 1, 0, rr(), 0, rr(), 31);
            w[1] = ccmp(sf, rn(2), rn(2), rn(2) ? rr() : rn(32), cond, rr(), rn(16));
            w[2] = cset(1, rn(14), rr());
            emit("b_ccmp", k++, w, 3);
        }
    for (int i = 0; i < n * 3; i++) {  // add/sub with carry chains, then the flags read back
        int sf = rn(2), op = rn(2), len = 2 + rn(4);
        w[0] = addsub_reg(sf, op, 1, 0, rr(), 0, rr(), rr());
        for (int j = 1; j < len; j++) w[j] = adc(sf, op, rn(4) != 0, rr(), rr(), rr());
        w[len] = rn(2) ? cset(1, rn(14), rr()) : MRS_NZCV(rr());
        emit("b_carry", k++, w, len + 1);
    }
    for (int i = 0; i < n * 4; i++) {  // bit-fields: sbfm/bfm/ubfm (every alias), extr, shifts by register
        int sf = rn(2), m = sf ? 64 : 32;
        switch (i % 3) {
        case 0: w[0] = bfm(sf, rn(3), rn(m), rn(m), rr(), rr()); break;
        case 1: w[0] = extr(sf, rr(), rn(m), rr(), rr()); break;
        default: w[0] = dp2(sf, 8 + rn(4), rr(), rr(), rr()); break;
        }
        w[1] = bfm(rn(2), rn(3), rn(32), rn(32), rr(), rr());
        emit("b_bits", k++, w, 2);
    }
    for (int i = 0; i < n * 3; i++) {  // integer multiply / divide / bit ops (div by 0, INT_MIN / -1 come from seeds)
        int sf = rn(2);
        static const int d2[] = {2, 3};
        static const int m3[][2] = {{0, 0}, {0, 1}, {1, 0}, {1, 1}, {5, 0}, {5, 1}, {2, 0}, {6, 0}};
        switch (i % 3) {
        case 0: w[0] = dp2(sf, d2[rn(2)], rr(), rr(), rr()); break;
        case 1: w[0] = dp1(sf, rn(6), rr(), rr()); break;  // (rev x on w: unallocated, SIGILL drops it)
        default: { int j = rn(8); w[0] = dp3(j >= 4 ? 1 : sf, m3[j][0], m3[j][1], rr(), j >= 6 ? 31 : rr(), rr(), rr()); }
        }
        emit("b_mul", k++, w, 1);
    }
    for (int cond = 0; cond < 14; cond++)
        for (int i = 0; i < n; i++) {  // fcmp / fcmpe (reg, #0) or fccmp, then cset / fcsel on every condition
            int ft = rn(3) == 2 ? 1 : rn(2), a = rn(32), b = rn(32);
            int opc = rn(4);
            w[0] = i % 4 == 3 ? fccmp(ft, rn(2), b, rn(14), a, rn(16)) : fcmp(ft, opc, opc & 1 ? 0 : b, a);
            w[1] = rn(2) ? cset(rn(2), cond, rr()) : fcsel(ft, rn(32), cond, rn(32), rn(32));
            emit("b_fcmp", k++, w, 2);
        }
    for (int i = 0; i < n * 12; i++) {  // scalar FP arithmetic on special seeds (s, d; h for fcvt)
        int ft = rn(2), x = rn(4);
        switch (x) {
        case 0: w[0] = fp2(ft, rn(9), rn(32), rn(32), rn(32)); break;
        case 1: { static const int o1[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 14, 15};
                  int op = o1[rn(T0_N(o1))]; if (op == 4 + ft) op = 3; w[0] = fp1(ft, op, rn(32), rn(32)); break; }
        case 2: w[0] = fp3(ft, rn(2), rn(2), rn(32), rn(32), rn(32), rn(32)); break;
        default: { static const int ro[][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}, {1, 0}, {2, 0}, {3, 0}, {3, 1}};
                   int j = rn(T0_N(ro)); w[0] = fpint(rn(2), ft, ro[j][0], ro[j][1], ro[j][1] == 2 || ro[j][1] == 3 ? rr() : rn(32),
                                                      ro[j][1] == 2 || ro[j][1] == 3 ? rn(32) : rr()); }
        }
        int nw = 1;
        if (rn(3) == 0) w[nw++] = MRS_FPSR(rr());  // the cumulative exception flags read back in the block
        emit("b_fp", k++, w, nw);
    }
    for (int i = 0; i < n * 6; i++) {  // vector FP (4s / 2d): add/sub/mul/div/fmla/min/max/minnm/maxnm
        static const int v[][3] = {{0, 0, 26}, {0, 1, 26}, {1, 0, 27}, {1, 0, 31}, {0, 0, 25}, {0, 1, 25},
                                   {0, 0, 24}, {0, 1, 24}, {0, 0, 30}, {0, 1, 30}};
        int j = rn(T0_N(v));
        w[0] = v3fp(1, v[j][0], v[j][1], rn(2), v[j][2], rn(32), rn(32), rn(32));
        emit("b_vfp", k++, w, 1);
    }
    for (int i = 0; i < n * 2; i++) {  // FPCR written inside the block (rounding / FZ / DN), then FP ops, FPCR read back
        static const int hi[] = {0, 0x100, 0x200, 0x40, 0x80, 0xC0, 0x300};
        int t = rr();
        w[0] = movz(1, 1, hi[rn(T0_N(hi))], t);
        w[1] = MSR_FPCR(t);
        w[2] = rn(2) ? fp2(rn(2), rn(4), rn(32), rn(32), rn(32)) : fpint(rn(2), rn(2), 0, 2, rr(), rn(32));
        w[3] = fp1(rn(2), rn(2) ? 14 : 15, rn(32), rn(32));  // frintx / frinti: use the mode
        w[4] = MRS_FPCR(rr());
        emit("b_fpcr", k++, w, 5);
    }
    for (int i = 0; i < n * 3; i++) {  // nzcv written and read, then flag consumers
        int t = rr();
        w[0] = MSR_NZCV(t);
        w[1] = cset(rn(2), rn(14), rr());
        w[2] = adc(rn(2), rn(2), 0, rr(), rr(), rr());
        emit("b_nzcv", k++, w, 3);
    }
    for (int i = 0; i < n * 3; i++) {  // pairs and unsigned-offset loads/stores on the window pointers, with writeback
        static const int bases[] = {1, 2, 3, 4, 31};
        int b = bases[rn(5)], len = 1 + rn(3);
        for (int j = 0; j < len; j++) {
            if (rn(2)) {
                static const int pv[][2] = {{0, 0}, {2, 0}, {1, 0}, {0, 1}, {1, 1}, {2, 1}};
                int p = rn(6), l = rn(2), opc = pv[p][0], vv = pv[p][1];
                if (opc == 1 && !vv) l = 1;  // ldpsw
                do w[j] = ldp(opc, vv, 1 + rn(3), l, (int)rn(32) - 16, rn(2) ? rr() : rn(32), b, rn(2) ? rr() : rn(32));
                while (is_cu_ldst(w[j]));
            } else {
                int size = rn(4), vv = rn(4) == 0, opc = vv ? rn(2) : rn(size == 3 ? 2 : 4);
                w[j] = ldst_u(size, vv, opc, rn(64), b, rn(2) ? rr() : rn(32));
            }
        }
        emit("b_ldst", k++, w, len);
    }
    for (int i = 0; i < n * 2; i++) {  // mixed runs: up to 8 words from the integer templates (fused-idiom shapes)
        int len = 3 + rn(6);
        for (int j = 0; j < len; j++) {
            int sf = rn(2);
            switch (rn(6)) {
            case 0: w[j] = addsub_reg(sf, rn(2), rn(2), rn(3), rr(), rn(sf ? 64 : 32), rr(), rr()); break;
            case 1: w[j] = adc(sf, rn(2), rn(2), rr(), rr(), rr()); break;
            case 2: w[j] = csel(sf, rn(2), rn(2), rr(), rn(14), rr(), rr()); break;
            case 3: w[j] = bfm(sf, rn(3), rn(sf ? 64 : 32), rn(sf ? 64 : 32), rr(), rr()); break;
            case 4: w[j] = ccmp(sf, rn(2), rn(2), rr(), rn(14), rr(), rn(16)); break;
            default: w[j] = addsub_imm(sf, rn(2), rn(2), rn(2), rn(4096), rr(), rr()); break;
            }
        }
        emit("b_mix", k++, w, len);
    }
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "cases")) {
        int n = argc > 2 ? atoi(argv[2]) : 60;
        R = argc > 3 ? strtoull(argv[3], 0, 16) : 0x7E57B10Cull;
        printf("# T0 cases: t0gen cases %d %lx (synthetic; no game code)\n", n, (unsigned long)R);
        src_a(n);
        src_b(n);
        fprintf(stderr, "t0gen: %d cases\n", ncase);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "blocks")) {
        FILE *f = fopen(argv[2], "r");
        if (!f) { perror(argv[2]); return 2; }
        char line[4096];
        T0Case c;
        while (fgets(line, sizeof line, f))
            if (t0_parse_case(line, &c, 0)) {
                printf("%s %lx", c.name, (unsigned long)T0_PC);
                for (int i = 0; i < c.nw; i++) printf(" %08x", c.w[i]);
                putchar('\n');
            }
        return 0;
    }
    fprintf(stderr, "usage: t0gen cases [N] [SEED] | t0gen blocks FILE\n");
    return 2;
}
