// tests/difftest/harness32.c: the lifted side of the A32 per-function difftest (tests/difftest/difftest32.py).
// SPDX-License-Identifier: MIT
// Linked with gen32.py's output (main_fn_addrs / main_fn_ptrs). argv[1] is the run file difftest32.py writes, the same
// one the native AArch32 harness (harness32n.c) reads:
//   header  u32 magic 'DT32', base, image size, case count, timeout ms, ret address, window base, window size
//   image   the module's flat image (text, rodata), mapped at base
//   cases   u32 function address, u32 case number, u64 window seed, then the state (r0-r14, nzcv, ge, q, fpscr, pad,
//           d0-d31); r14 holds the return address every function returns to
// Per case it fills the window from the seed (splitmix64), runs the lifted function on the state and prints
//   <fn hex> <case> <status> r0..r14 nzcv ge q fpscr d0..d31 <window fnv1a64>
// status: ret, fault (a signal in the lifted code), rt (a runtime call: dispatch out of the module, SVC, UDF), timeout.
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>

#include "cpu32.h"

extern const uint32_t main_fn_addrs[];
extern const GuestFn32 main_fn_ptrs[];
extern const uint32_t main_fn_count;

typedef struct __attribute__((packed)) { uint32_t r[15], nzcv, ge, q, fpscr, pad; uint64_t d[32]; } St;
typedef struct __attribute__((packed)) { uint32_t fn, cs; uint64_t seed; St s; } Case;
typedef struct __attribute__((packed)) { uint32_t magic, base, size, ncases, timeout_ms, ret, win, winsz; } Hdr;

static sigjmp_buf jb;
static volatile int in_fn;
static void on_sig(int s) { if (in_fn) siglongjmp(jb, s == SIGALRM ? 2 : 1); _exit(3); }
volatile int g_fnprof;
void fnprof_hit(uint64_t a, uint64_t l, uint64_t x) { (void)a; (void)l; (void)x; }
uint64_t rt_ticks(void) { return 0; }
void rt32_dispatch(Cpu32 *c) { (void)c; siglongjmp(jb, 3); }
void rt32_svc(Cpu32 *c, uint32_t i, uint32_t p) { (void)c; (void)i; (void)p; siglongjmp(jb, 3); }
void rt32_brk(Cpu32 *c, uint32_t i, uint32_t p) { (void)c; (void)i; (void)p; siglongjmp(jb, 3); }
void rt32_udf(Cpu32 *c, uint32_t p) { (void)c; (void)p; siglongjmp(jb, 3); }
jmp_buf *rt32_setjmp_begin(Cpu32 *c) { (void)c; siglongjmp(jb, 3); }
void hle_fx_hle(Cpu32 *c) { (void)c; siglongjmp(jb, 3); }  // (a01_core's HLE entry when lifted with its --hle list)

static uint64_t sm(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: harness32 <run file>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    Hdr h;
    if (!f || fread(&h, sizeof h, 1, f) != 1 || h.magic != 0x32335444u) { fprintf(stderr, "bad run file\n"); return 2; }
    // Guest addresses are host addresses (guest32.h GP). This program is a static PIE (difftest32.py lifted_cc): it,
    // its heap and its stack sit above 4 GB with or without ASLR. Reserve the 32-bit guest space PROT_NONE, so a wild
    // guest pointer faults the same way in every run, then put the image and the window into it. Fallback when the
    // reservation fails (something mapped below 4 GB): the two areas alone, MAP_FIXED_NOREPLACE.
    size_t isz = (h.size + 0xFFF) & ~0xFFFu, rlo = 0x10000, rsz = 0x100000000ull - rlo;
    void *rs = mmap((void *)rlo, rsz, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    int resv = rs == (void *)rlo;
    if (!resv && rs != MAP_FAILED) munmap(rs, rsz);  // (a kernel without MAP_FIXED_NOREPLACE treats it as a hint)
    if (!resv) printf("# noreserve\n");  // (difftest32.py prints a note: wild pointers are then layout dependent)
    int mf = MAP_PRIVATE | MAP_ANONYMOUS | (resv ? MAP_FIXED : MAP_FIXED_NOREPLACE);
    uint8_t *img = mmap((void *)(uintptr_t)h.base, isz, PROT_READ | PROT_WRITE, mf, -1, 0);
    uint8_t *win = mmap((void *)(uintptr_t)h.win, h.winsz, PROT_READ | PROT_WRITE, mf, -1, 0);
    if (img != (void *)(uintptr_t)h.base || win != (void *)(uintptr_t)h.win) { perror("mmap"); return 2; }
    if (fread(img, 1, h.size, f) != h.size) return 2;
    uint8_t *pristine = malloc(h.size);
    memcpy(pristine, img, h.size);
    struct sigaction sa = {0};
    stack_t ss = {.ss_sp = malloc(1 << 16), .ss_size = 1 << 16};  // (a runaway recursion overflows the host stack)
    sigaltstack(&ss, 0);
    sa.sa_handler = on_sig; sa.sa_flags = SA_NODEFER | SA_ONSTACK;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT, SIGALRM};
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, 0);
    static Cpu32 c;
    Case k;
    static const char *stn[] = {"ret", "fault", "timeout", "rt"};
    for (uint32_t n = 0; n < h.ncases && fread(&k, sizeof k, 1, f) == 1; n++) {
        GuestFn32 fn = 0;
        for (uint32_t i = 0; i < main_fn_count; i++) if (main_fn_addrs[i] == k.fn) fn = main_fn_ptrs[i];
        if (!fn) { fprintf(stderr, "no lifted function at %x\n", k.fn); return 2; }
        memcpy(img, pristine, h.size);
        uint64_t s = k.seed;
        for (uint32_t i = 0; i < h.winsz; i += 8) { uint64_t v = sm(&s); memcpy(win + i, &v, 8); }
        memset(&c, 0, sizeof c);
        memcpy(c.r, k.s.r, sizeof k.s.r); c.nzcv = k.s.nzcv; c.ge = k.s.ge; c.q = k.s.q; c.fpscr = k.s.fpscr;
        memcpy(c.v.d, k.s.d, sizeof k.s.d); c.excl_addr = ~0u;
        struct itimerval it = {{0, 0}, {h.timeout_ms / 1000, (h.timeout_ms % 1000) * 1000}}, off = {{0, 0}, {0, 0}};
        int st = sigsetjmp(jb, 1);
        if (!st) { in_fn = 1; setitimer(ITIMER_REAL, &it, 0); fn(&c); }
        setitimer(ITIMER_REAL, &off, 0); in_fn = 0;
        uint64_t hsh = 0xcbf29ce484222325ull;
        for (uint32_t i = 0; i < h.winsz; i++) hsh = (hsh ^ win[i]) * 0x100000001b3ull;
        printf("%x %u %s", k.fn, k.cs, stn[st]);
        for (int i = 0; i < 15; i++) printf(" %x", c.r[i]);
        printf(" %x %x %x %x", c.nzcv & 0xF0000000u, c.ge & 0x000F0000u, c.q ? 1 : 0, c.fpscr);
        for (int i = 0; i < 32; i++) printf(" %llx", (unsigned long long)c.v.d[i]);
        printf(" %016llx\n", (unsigned long long)hsh);
    }
    return 0;
}

// (the per-site cache of cpu32_state.h GL_IC32_*: here every site takes rt32_dispatch)
const GlIcEnt32 rt32_ic_none = {~0ull, rt32_dispatch};
const GlIcEnt32 *rt32_ic_miss(Cpu32 *c, const GlIcEnt32 **site) { (void)c; (void)site; return &rt32_ic_none; }
