// tests/t0/t0run.c: the T0 lifted arm (docs/oracle.md "T0"). SPDX-License-Identifier: MIT
// Linked with `glgen lift-block` output for the blocks of a vector file (T0_FNS[] in the file's order). For every
// vector it builds the seeded state and window, runs the lifted block until its capture SVC (#0x7e5: every guest
// register is in the Cpu struct there) and compares the whole state and window with what the CPU left (the vector).
//   t0run VECTORS [--known FILE] [--quiet]
// Output: one FAIL line per differing case with each differing field (got / want), GAP lines for blocks the lifter
// does not take (a runtime call before the capture: rt_udf, rt_dispatch, ...), a summary line. Exit 1 on any FAIL
// (and on a wrong count of functions), 0 otherwise. --known: "<case-name prefix> <field>[,<field>...] <reason>"
// lines; a listed field of a matching case is WAIVED (counted, never silent).
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include "cpu.h"
#include "t0.h"

typedef void (*T0Fn)(Cpu *);
extern const T0Fn T0_FNS[];
extern const int T0_NFNS;

static sigjmp_buf jb;
static volatile sig_atomic_t in_body;
static Cpu cap;  // the state at the capture SVC
static void on_sig(int s) {
    if (in_body) siglongjmp(jb, s);
    _exit(3);
}
#define T0_CAPTURED 200
#define T0_RUNTIME 100
volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t l, uint64_t x) { (void)a, (void)l, (void)x; }
uint64_t rt_ticks(void) { return 0; }
void rt_dispatch(Cpu *c) { (void)c; siglongjmp(jb, T0_RUNTIME); }
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    (void)pc;
    if (imm != 0x7e5) siglongjmp(jb, T0_RUNTIME);
    cap = *c;
#if defined(__aarch64__) && !defined(T0_SIMD_C)
    cap.fpcr = rt_get_fpcr(), cap.fpsr = rt_get_fpsr();  // (the asm FP/SIMD path keeps FPCR/FPSR in the host)
#endif
    siglongjmp(jb, T0_CAPTURED);
}
void rt_brk(Cpu *c, uint32_t i, uint64_t p) { (void)c, (void)i, (void)p; siglongjmp(jb, T0_RUNTIME); }
void rt_udf(Cpu *c, uint64_t p) { (void)c, (void)p; siglongjmp(jb, T0_RUNTIME); }

typedef struct {
    char pre[48];
    char fields[256];
    long hits;
} Known;
static Known known[256];
static int nknown;

static int waived(const char *name, const char *field) {
    for (int i = 0; i < nknown; i++) {
        if (strncmp(name, known[i].pre, strlen(known[i].pre))) continue;
        char f[260];
        snprintf(f, sizeof f, ",%s,", known[i].fields);
        char k[24];
        snprintf(k, sizeof k, ",%s,", field);
        if (strstr(f, k) || (field[0] == 'v' && strstr(f, ",v*,"))) {
            known[i].hits++;
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: t0run VECTORS [--known FILE] [--quiet]\n");
        return 2;
    }
    int quiet = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--quiet")) quiet = 1;
        else if (!strcmp(argv[i], "--known") && i + 1 < argc) {
            FILE *k = fopen(argv[++i], "r");
            if (!k) { perror(argv[i]); return 2; }
            char l[512];
            while (fgets(l, sizeof l, k) && nknown < 256)
                if (l[0] != '#' && sscanf(l, "%47s %255s", known[nknown].pre, known[nknown].fields) == 2) nknown++;
            fclose(k);
        }
    }
    uint8_t *m = mmap((void *)T0_MEM, T0_MEMSZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (m != (void *)T0_MEM) { perror("mmap"); return 2; }
    uint8_t *want_m = malloc(T0_MEMSZ);
    static char altstk[65536];
    stack_t ss = {.ss_sp = altstk, .ss_size = sizeof altstk};
    sigaltstack(&ss, 0);
    struct sigaction sa = {0};
    sa.sa_handler = on_sig;
    sa.sa_flags = SA_ONSTACK | SA_NODEFER;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGALRM, SIGABRT};
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, 0);
    FILE *f = fopen(argv[1], "r");
    if (!f) { perror(argv[1]); return 2; }
    static char line[1 << 16];
    long n = 0, npass = 0, nfail = 0, ngap = 0, ncrash = 0, nwaived = 0;
    static Cpu c;
    T0Case tc;
    while (fgets(line, sizeof line, f)) {
        char *rest;
        if (!t0_parse_case(line, &tc, &rest)) continue;
        if (n >= T0_NFNS) { fprintf(stderr, "t0run: more vectors than lifted blocks (%d)\n", T0_NFNS); return 1; }
        T0St in, want;
        t0_seed(&in, tc.seed, tc.fpcr);
        want = in;
        t0_fill(m, tc.seed);
        memcpy(want_m, m, T0_MEMSZ);
        if (!t0_apply_delta(rest, &want, want_m)) { fprintf(stderr, "t0run: %s: bad vector\n", tc.name); return 2; }
        memset(&c, 0, sizeof c);
        memcpy(c.x, in.x, sizeof in.x);
        c.sp = in.sp, c.nzcv = in.nzcv, c.fpcr = in.fpcr, c.fpsr = in.fpsr;
        memcpy(c.v, in.v, sizeof in.v);
        c.excl_addr = ~0ull;
        c.pc = T0_PC;
#if defined(__aarch64__) && !defined(T0_SIMD_C)
        rt_set_fpcr(in.fpcr), rt_set_fpsr(in.fpsr);
#endif
        int r = sigsetjmp(jb, 1);
        if (!r) {
            in_body = 1;
            alarm(2);
            T0_FNS[n](&c);
            r = -1;  // (returned without reaching the capture)
        }
        in_body = 0;
        alarm(0);
#if defined(__aarch64__)
        rt_set_fpcr(0), rt_set_fpsr(0);
#endif
        n++;
        if (r == T0_RUNTIME) {
            ngap++;
            if (!quiet) printf("GAP %s (a runtime call before the capture)\n", tc.name);
            continue;
        }
        if (r != T0_CAPTURED) {
            ncrash++;
            printf("FAIL %s: %s %d (the CPU ran the block to the end)\n", tc.name, r < 0 ? "returned" : "signal", r);
            continue;
        }
        T0St got;
        memcpy(got.x, cap.x, sizeof got.x);
        got.sp = cap.sp, got.nzcv = cap.nzcv, got.fpcr = cap.fpcr, got.fpsr = cap.fpsr;
        memcpy(got.v, cap.v, sizeof got.v);
        char msg[4096];
        int len = 0, bad = 0, w = 0;
        char fld[16];
#define CHK(name_, g, wv)                                                                                         \
    if ((g) != (wv)) {                                                                                            \
        if (waived(tc.name, name_)) w++;                                                                          \
        else if (len < 3800) bad++, len += snprintf(msg + len, sizeof msg - len, " %s=%lx/%lx", name_, (unsigned long)(g), (unsigned long)(wv)); \
        else bad++;                                                                                               \
    }
        uint64_t mrsf = 0;  // registers an MRS FPSR of the block wrote: waivable as "fpsr-read" where FPSR is (known.txt)
        for (int i = 0; i < tc.nw; i++)
            if ((tc.w[i] & ~31u) == 0xD53B4420u) mrsf |= 1ull << (tc.w[i] & 31);
        for (int i = 0; i < 31; i++) {
            snprintf(fld, sizeof fld, "x%d", i);
            if (((mrsf >> i) & 1) && got.x[i] != want.x[i] && waived(tc.name, "fpsr-read")) { w++; continue; }
            CHK(fld, got.x[i], want.x[i]);
        }
        CHK("sp", got.sp, want.sp);
        CHK("nzcv", got.nzcv & 0xF0000000ull, want.nzcv & 0xF0000000ull);
        CHK("fpcr", got.fpcr, want.fpcr);
        CHK("fpsr", got.fpsr, want.fpsr);
        for (int i = 0; i < 32; i++) {
            snprintf(fld, sizeof fld, "v%d", i);
            if (got.v[2 * i] != want.v[2 * i] || got.v[2 * i + 1] != want.v[2 * i + 1]) {
                if (waived(tc.name, fld)) w++;
                else {
                    bad++;
                    if (len < 3800)
                        len += snprintf(msg + len, sizeof msg - len, " %s=%lx.%lx/%lx.%lx", fld, (unsigned long)got.v[2 * i + 1],
                                        (unsigned long)got.v[2 * i], (unsigned long)want.v[2 * i + 1], (unsigned long)want.v[2 * i]);
                }
            }
        }
        for (uint64_t o = 0; o < T0_MEMSZ; o += 8) {
            uint64_t g, wv;
            memcpy(&g, m + o, 8), memcpy(&wv, want_m + o, 8);
            if (g != wv) {
                if (waived(tc.name, "mem")) { w++; break; }
                bad++;
                if (len < 3800) len += snprintf(msg + len, sizeof msg - len, " m%lx=%lx/%lx", (unsigned long)o, (unsigned long)g, (unsigned long)wv);
            }
        }
        if (bad) {
            nfail++;
            printf("FAIL %s [", tc.name);
            for (int i = 0; i < tc.nw; i++) printf("%s%08x", i ? " " : "", tc.w[i]);
            printf("] (got/want):%s\n", msg);
        } else {
            npass++;
            if (w) nwaived++;
        }
    }
    if (n != T0_NFNS) { fprintf(stderr, "t0run: %ld vectors for %d lifted blocks\n", n, T0_NFNS); return 1; }
    for (int i = 0; i < nknown; i++)
        if (known[i].hits) printf("WAIVED %s %s: %ld field(s)\n", known[i].pre, known[i].fields, known[i].hits);
    printf("t0run: %ld vectors: %ld pass (%ld with waived fields), %ld FAIL, %ld crash, %ld gap (not lifted)\n", n, npass,
           nwaived, nfail, ncrash, ngap);
    return nfail || ncrash ? 1 : 0;
}

// (the per-site cache of cpu.h GL_IC_CALL / GL_IC_TAIL: here every site takes rt_dispatch)
const GlIcEnt rt_ic_none = {~0ull, rt_dispatch};
const GlIcEnt *rt_ic_miss(Cpu *c, const GlIcEnt **site) { (void)c; (void)site; return &rt_ic_none; }
