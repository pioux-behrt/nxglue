// tests/t0/t0native.c: the T0 reference runner (docs/oracle.md "T0"). SPDX-License-Identifier: MIT
// AArch64 Linux only (a board through `b`, or `qemu-aarch64 -cpu cortex-a76` user as a black-box second opinion: qemu 8.2
// `-cpu max` dies with an internal SIGSEGV on a faulting FEAT_MOPS copy). For every case of
// argv[1] it builds the seeded state, copies an entry stub + the block's own words + a capture stub into a code page
// at T0_PC, runs it natively and prints the vector: "<case> : <delta>" (t0.h). The entry stub loads every guest
// register (x0-x30, sp, NZCV, FPCR, FPSR, q0-q31) from the data page and falls into the block; the capture stub
// stores them all back and returns to the host frame, so no guest register is touched by the harness. A fault, an
// undefined instruction or a timeout drops the case (stderr counts; `t0native --why` prints the dropped ones).
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include "t0.h"

#if !defined(__aarch64__)
#error "t0native runs guest blocks natively: build it for aarch64"
#endif

#define DATA (T0_CODE + 0x2000)  // in: +0, out: +0x400, host: +0x800 (layout NatSt / host frame below)
typedef struct {
    uint64_t x[32];  // x0-x30, sp
    uint64_t nzcv, fpcr, fpsr, pad;
    uint64_t v[64];
} NatSt;
_Static_assert(sizeof(NatSt) == 800, "NatSt layout is the stubs' layout");

// the stubs: position-independent (absolute data addresses by movz/movk), copied around the block
__asm__(".text\n.balign 4\n"
        ".global t0_entry_start\n.global t0_entry_end\n.global t0_cap_start\n.global t0_cap_end\n.global t0_enter\n"
        "t0_entry_start:\n"
        " movz x30, #0x2000\n movk x30, #0x71, lsl #32\n"
        " add x0, x30, #288\n"
        " ldp q0, q1, [x0, #0]\n ldp q2, q3, [x0, #32]\n ldp q4, q5, [x0, #64]\n ldp q6, q7, [x0, #96]\n"
        " ldp q8, q9, [x0, #128]\n ldp q10, q11, [x0, #160]\n ldp q12, q13, [x0, #192]\n ldp q14, q15, [x0, #224]\n"
        " ldp q16, q17, [x0, #256]\n ldp q18, q19, [x0, #288]\n ldp q20, q21, [x0, #320]\n ldp q22, q23, [x0, #352]\n"
        " ldp q24, q25, [x0, #384]\n ldp q26, q27, [x0, #416]\n ldp q28, q29, [x0, #448]\n ldp q30, q31, [x0, #480]\n"
        " ldr x0, [x30, #256]\n msr nzcv, x0\n"
        " ldr x0, [x30, #264]\n msr fpcr, x0\n"
        " ldr x0, [x30, #272]\n msr fpsr, x0\n"
        " ldr x0, [x30, #248]\n mov sp, x0\n"
        " ldp x0, x1, [x30, #0]\n ldp x2, x3, [x30, #16]\n ldp x4, x5, [x30, #32]\n ldp x6, x7, [x30, #48]\n"
        " ldp x8, x9, [x30, #64]\n ldp x10, x11, [x30, #80]\n ldp x12, x13, [x30, #96]\n ldp x14, x15, [x30, #112]\n"
        " ldp x16, x17, [x30, #128]\n ldp x18, x19, [x30, #144]\n ldp x20, x21, [x30, #160]\n ldp x22, x23, [x30, #176]\n"
        " ldp x24, x25, [x30, #192]\n ldp x26, x27, [x30, #208]\n ldp x28, x29, [x30, #224]\n"
        " ldr x30, [x30, #240]\n"
        "t0_entry_end:\n"
        "t0_cap_start:\n"
        " msr tpidr_el0, x0\n"
        " movz x0, #0x2400\n movk x0, #0x71, lsl #32\n"
        " stp x1, x2, [x0, #8]\n stp x3, x4, [x0, #24]\n stp x5, x6, [x0, #40]\n stp x7, x8, [x0, #56]\n"
        " stp x9, x10, [x0, #72]\n stp x11, x12, [x0, #88]\n stp x13, x14, [x0, #104]\n stp x15, x16, [x0, #120]\n"
        " stp x17, x18, [x0, #136]\n stp x19, x20, [x0, #152]\n stp x21, x22, [x0, #168]\n stp x23, x24, [x0, #184]\n"
        " stp x25, x26, [x0, #200]\n stp x27, x28, [x0, #216]\n stp x29, x30, [x0, #232]\n"
        " mrs x1, tpidr_el0\n str x1, [x0, #0]\n"
        " mov x1, sp\n str x1, [x0, #248]\n"
        " mrs x1, nzcv\n str x1, [x0, #256]\n"
        " mrs x1, fpcr\n str x1, [x0, #264]\n"
        " mrs x1, fpsr\n str x1, [x0, #272]\n"
        " add x1, x0, #288\n"
        " stp q0, q1, [x1, #0]\n stp q2, q3, [x1, #32]\n stp q4, q5, [x1, #64]\n stp q6, q7, [x1, #96]\n"
        " stp q8, q9, [x1, #128]\n stp q10, q11, [x1, #160]\n stp q12, q13, [x1, #192]\n stp q14, q15, [x1, #224]\n"
        " stp q16, q17, [x1, #256]\n stp q18, q19, [x1, #288]\n stp q20, q21, [x1, #320]\n stp q22, q23, [x1, #352]\n"
        " stp q24, q25, [x1, #384]\n stp q26, q27, [x1, #416]\n stp q28, q29, [x1, #448]\n stp q30, q31, [x1, #480]\n"
        " movz x9, #0x2800\n movk x9, #0x71, lsl #32\n"
        " ldr x1, [x9, #0]\n mov sp, x1\n"
        " ldr x1, [x9, #8]\n msr tpidr_el0, x1\n"
        " ldr x1, [x9, #16]\n msr fpcr, x1\n msr fpsr, xzr\n"
        " ldp x19, x20, [x9, #32]\n ldp x21, x22, [x9, #48]\n ldp x23, x24, [x9, #64]\n ldp x25, x26, [x9, #80]\n"
        " ldp x27, x28, [x9, #96]\n ldp x29, x30, [x9, #112]\n"
        " ldp d8, d9, [x9, #128]\n ldp d10, d11, [x9, #144]\n ldp d12, d13, [x9, #160]\n ldp d14, d15, [x9, #176]\n"
        " ret\n"
        "t0_cap_end:\n"
        "t0_enter:\n"  // x0 = the entry stub's address
        " movz x9, #0x2800\n movk x9, #0x71, lsl #32\n"
        " mov x1, sp\n str x1, [x9, #0]\n"
        " mrs x1, tpidr_el0\n str x1, [x9, #8]\n"
        " mrs x1, fpcr\n str x1, [x9, #16]\n"
        " stp x19, x20, [x9, #32]\n stp x21, x22, [x9, #48]\n stp x23, x24, [x9, #64]\n stp x25, x26, [x9, #80]\n"
        " stp x27, x28, [x9, #96]\n stp x29, x30, [x9, #112]\n"
        " stp d8, d9, [x9, #128]\n stp d10, d11, [x9, #144]\n stp d12, d13, [x9, #160]\n stp d14, d15, [x9, #176]\n"
        " br x0\n");
extern const uint32_t t0_entry_start[], t0_entry_end[], t0_cap_start[], t0_cap_end[];
void t0_enter(uint64_t entry);

static sigjmp_buf jb;
static volatile sig_atomic_t in_block;
static void on_sig(int s) {
    if (in_block) siglongjmp(jb, s);
    _exit(3);
}

static void to_nat(NatSt *n, const T0St *s) {
    memset(n, 0, sizeof *n);
    memcpy(n->x, s->x, sizeof s->x);
    n->x[31] = s->sp;
    n->nzcv = s->nzcv, n->fpcr = s->fpcr, n->fpsr = s->fpsr;
    memcpy(n->v, s->v, sizeof s->v);
}
static void from_nat(T0St *s, const NatSt *n) {
    memcpy(s->x, n->x, sizeof s->x);
    s->sp = n->x[31];
    s->nzcv = n->nzcv, s->fpcr = n->fpcr, s->fpsr = n->fpsr;
    memcpy(s->v, n->v, sizeof s->v);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: t0native CASES [--why]\n");
        return 2;
    }
    int why = argc > 2 && !strcmp(argv[2], "--why");
    uint8_t *m = mmap((void *)T0_MEM, T0_MEMSZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    uint8_t *code = mmap((void *)T0_CODE, 0x3000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (m != (void *)T0_MEM || code != (void *)T0_CODE) {
        perror("mmap");
        return 2;
    }
    uint8_t *m0 = malloc(T0_MEMSZ);
    size_t elen = (size_t)((const char *)t0_entry_end - (const char *)t0_entry_start);
    size_t clen = (size_t)((const char *)t0_cap_end - (const char *)t0_cap_start);
    if (elen > 0x800 || 0x800 + 4 * T0_MAXW + clen > 0x2000) return 2;
    static char altstk[65536];
    stack_t ss = {.ss_sp = altstk, .ss_size = sizeof altstk};
    sigaltstack(&ss, 0);  // (a fault in the block runs the handler off the guest's sp)
    struct sigaction sa = {0};
    sa.sa_handler = on_sig;
    sa.sa_flags = SA_ONSTACK | SA_NODEFER;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGALRM, SIGSYS};
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, 0);
    FILE *f = fopen(argv[1], "r");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    char line[4096];
    long nok = 0, ndrop[64] = {0};
    T0Case c;
    T0St in, out;
    while (fgets(line, sizeof line, f)) {
        if (!t0_parse_case(line, &c, 0)) continue;
        t0_seed(&in, c.seed, c.fpcr);
        mprotect(code, 0x2000, PROT_READ | PROT_WRITE);
        memset(code, 0, 0x2000);
        uint8_t *pc = code + 0x800;
        memcpy(pc - elen, t0_entry_start, elen);
        memcpy(pc, c.w, 4 * c.nw);
        memcpy(pc + 4 * c.nw, t0_cap_start, clen);
        __builtin___clear_cache((char *)code, (char *)code + 0x2000);
        mprotect(code, 0x2000, PROT_READ | PROT_EXEC);
        NatSt *ni = (NatSt *)(code + 0x2000), *no = (NatSt *)(code + 0x2400);
        to_nat(ni, &in);
        memset(no, 0, sizeof *no);
        t0_fill(m, c.seed);
        memcpy(m0, m, T0_MEMSZ);
        int s = sigsetjmp(jb, 1);
        if (!s) {
            in_block = 1;
            alarm(2);
            t0_enter((uint64_t)(pc - elen));
            alarm(0);
            in_block = 0;
        } else {
            in_block = 0;
            alarm(0);
            __asm__ volatile("msr fpcr, xzr\n msr fpsr, xzr");
            ndrop[s & 63]++;
            if (why) fprintf(stderr, "drop %s sig %d\n", c.name, s);
            continue;
        }
        from_nat(&out, no);
        t0_print_case(stdout, &c);
        fputs(" : ", stdout);
        t0_print_delta(stdout, &in, &out, m0, m);
        putchar('\n');
        nok++;
    }
    fprintf(stderr, "t0native: %ld vectors; dropped: SIGILL %ld, SIGSEGV %ld, SIGBUS %ld, timeout %ld, other %ld\n", nok,
            ndrop[SIGILL], ndrop[SIGSEGV], ndrop[SIGBUS], ndrop[SIGALRM],
            ndrop[SIGFPE] + ndrop[SIGTRAP] + ndrop[SIGSYS]);
    return 0;
}
