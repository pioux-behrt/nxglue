// tests/oracle/idiff_harness.c: the per-instruction A/B harness of tests/oracle/idiff.py. SPDX-License-Identifier: MIT
// Linked with the generated bodies file (tables IA[], IB[], NI): each table entry is one instruction lifted by lifter
// A or lifter B. For every case record on argv[1] it fills the memory window from the case's seed, runs IA[k] on the
// case state, saves the result, refills the window, runs IB[k] on the same state and writes both results plus the
// first differing memory offset to stdout (binary records, idiff.py reads them). A fault or a runtime call in a body
// (rt_* / rt32_*) ends that run with crash = signal number or 100 (runtime). Build with -DIDIFF_A32 for Cpu32.
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifdef IDIFF_A32
#include "cpu32.h"
typedef Cpu32 C_;
#define MEMB 0x10000000ull
#define CODEB 0x20000000ull
typedef struct __attribute__((packed)) { uint32_t r[15], nzcv, ge, q, fpscr, pad; uint64_t d[32]; } St;
#else
#include "cpu.h"
typedef Cpu C_;
#define MEMB 0x7200000000ull
#define CODEB 0x7100000000ull
typedef struct __attribute__((packed)) { uint64_t x[31], sp, nzcv, fpcr, fpsr, v[64]; } St;
#endif
#define MEMSZ 0x10000ull

typedef void (*IFn)(C_ *);
extern const IFn IA[], IB[];
extern const uint32_t IW[];
extern const int NI;

static sigjmp_buf jb;
static volatile int in_body;
static void on_sig(int s) { if (in_body) siglongjmp(jb, s); _exit(3); }
#define RT_CRASH siglongjmp(jb, 100)
volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t l, uint64_t x) { (void)a; (void)l; (void)x; }
uint64_t rt_ticks(void) { return 0; }
#ifdef IDIFF_A32
void rt32_dispatch(Cpu32 *c) { (void)c; RT_CRASH; }
void rt32_svc(Cpu32 *c, uint32_t i, uint32_t p) { (void)c; (void)i; (void)p; RT_CRASH; }
void rt32_brk(Cpu32 *c, uint32_t i, uint32_t p) { (void)c; (void)i; (void)p; RT_CRASH; }
void rt32_udf(Cpu32 *c, uint32_t p) { (void)c; (void)p; RT_CRASH; }
jmp_buf *rt32_setjmp_begin(Cpu32 *c) { (void)c; RT_CRASH; }
#else
void rt_dispatch(Cpu *c) { (void)c; RT_CRASH; }
void rt_svc(Cpu *c, uint32_t i, uint64_t p) { (void)c; (void)i; (void)p; RT_CRASH; }
void rt_brk(Cpu *c, uint32_t i, uint64_t p) { (void)c; (void)i; (void)p; RT_CRASH; }
void rt_udf(Cpu *c, uint64_t p) { (void)c; (void)p; RT_CRASH; }
#endif

static uint64_t sm(uint64_t *s) {  // splitmix64
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static void fill(uint8_t *m, uint64_t seed) {
    for (uint64_t i = 0; i < MEMSZ; i += 8) { uint64_t v = sm(&seed); memcpy(m + i, &v, 8); }
}

static void load(C_ *c, const St *s) {
    memset(c, 0, sizeof *c);
#ifdef IDIFF_A32
    memcpy(c->r, s->r, sizeof s->r); c->nzcv = s->nzcv; c->ge = s->ge; c->q = s->q; c->fpscr = s->fpscr;
    memcpy(c->v.d, s->d, sizeof s->d); c->excl_addr = ~0u;
#else
    memcpy(c->x, s->x, sizeof s->x); c->sp = s->sp; c->nzcv = s->nzcv; c->fpcr = s->fpcr; c->fpsr = s->fpsr;
    memcpy(c->v, s->v, sizeof s->v); c->excl_addr = ~0ull;
#if defined(__aarch64__)
    rt_set_fpcr(s->fpcr); rt_set_fpsr(s->fpsr);  // (the asm FP/SIMD path uses the host's FPCR/FPSR)
#endif
#endif
}
static void save(St *s, const C_ *c) {
    memset(s, 0, sizeof *s);
#ifdef IDIFF_A32
    memcpy(s->r, c->r, sizeof s->r); s->nzcv = c->nzcv; s->ge = c->ge; s->q = c->q; s->fpscr = c->fpscr;
    memcpy(s->d, c->v.d, sizeof s->d);
#else
    memcpy(s->x, c->x, sizeof s->x); s->sp = c->sp; s->nzcv = c->nzcv; memcpy(s->v, c->v, sizeof s->v);
    s->fpcr = c->fpcr; s->fpsr = c->fpsr;
#if defined(__aarch64__) && !defined(IDIFF_SIMD_C)
    s->fpcr = rt_get_fpcr(); s->fpsr = rt_get_fpsr();
#endif
#endif
}

static int run1(IFn f, C_ *c) {
    int r = sigsetjmp(jb, 1);
    if (r) { in_body = 0; return r; }
    in_body = 1; f(c); in_body = 0;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: harness <cases>\n"); return 2; }
    uint8_t *m = mmap((void *)MEMB, MEMSZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    uint32_t *code = mmap((void *)CODEB, 0x1000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (m != (void *)MEMB || code != (void *)CODEB) { perror("mmap"); return 2; }
    uint8_t *ma = malloc(MEMSZ);
    struct sigaction sa = {0};
    sa.sa_handler = on_sig; sa.sa_flags = SA_NODEFER;
    sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0); sigaction(SIGFPE, &sa, 0); sigaction(SIGILL, &sa, 0);
    sigaction(SIGTRAP, &sa, 0); sigaction(SIGABRT, &sa, 0);
    FILE *in = fopen(argv[1], "rb");
    if (!in) { perror(argv[1]); return 2; }
    struct __attribute__((packed)) { uint64_t k, seed; St s; } rec;
    struct __attribute__((packed)) { int32_t ca, cb; int64_t memdiff; St a, b; } out;
    static C_ c;
    while (fread(&rec, sizeof rec, 1, in) == 1) {
        if (rec.k >= (uint64_t)NI) return 2;
        memset(code, 0, 0x1000); code[0] = IW[rec.k];  // (pc-relative loads read the code page, as the lifters assume)
        fill(m, rec.seed); load(&c, &rec.s); out.ca = run1(IA[rec.k], &c); save(&out.a, &c); memcpy(ma, m, MEMSZ);
        fill(m, rec.seed); load(&c, &rec.s); out.cb = run1(IB[rec.k], &c); save(&out.b, &c);
        out.memdiff = -1;
        for (uint64_t i = 0; i < MEMSZ; i++) if (ma[i] != m[i]) { out.memdiff = (int64_t)i; break; }
        fwrite(&out, sizeof out, 1, stdout);
    }
    fflush(stdout);
    return 0;
}

#ifdef IDIFF_A32
// (the per-site cache of cpu32_state.h GL_IC32_*: here every site takes rt32_dispatch)
const GlIcEnt32 rt32_ic_none = {~0ull, rt32_dispatch};
const GlIcEnt32 *rt32_ic_miss(Cpu32 *c, const GlIcEnt32 **site) { (void)c; (void)site; return &rt32_ic_none; }
#else
// (the per-site cache of cpu.h GL_IC_CALL / GL_IC_TAIL: here every site takes rt_dispatch)
const GlIcEnt rt_ic_none = {~0ull, rt_dispatch};
const GlIcEnt *rt_ic_miss(Cpu *c, const GlIcEnt **site) { (void)c; (void)site; return &rt_ic_none; }
#endif
