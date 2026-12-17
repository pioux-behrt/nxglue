// tests/a32rt/test_a32rt.c: src/a32 unit test with a stub port (tests/a32rt/port/rt.h). The SVC shim (svc32.c)
// against a recording rt_svc: the register pairs and moved arguments of the listed SVCs, the results back; the SDK
// division helpers (divide32.c) including division by zero; RT32_SETJMP + the longjmp binding (sjlj32.c) on one
// register file. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include <setjmp.h>

#include "hle32.h"

// RT32_SETJMP as cpu32.h defines it (cpu32.h is generated code's header; it is not included next to cpu.h)
jmp_buf *rt32_setjmp_begin(Cpu32 *c);
#define RT32_SETJMP(c) do { if (!setjmp(*rt32_setjmp_begin(c))) (c)->r[0] = 0; } while (0)

static Cpu view;      // the A64 view (kernel_current_cpu)
static Cpu32 regs;    // the A32 register file (kernel_current_cpu32)
static uint64_t seen[8];
static uint32_t seen_imm;
Cpu *kernel_current_cpu(void) { return &view; }
Cpu32 *kernel_current_cpu32(void) { return &regs; }
void kernel_gate_reenter(void) {}
void rt_unwind_point(void) {}
const char *ct_env(const char *s) { (void)s; return NULL; }
Module g_modules[4];
int g_nmodules;
Module *loader_module(const char *n) { (void)n; return NULL; }
const char *loader_symbol_at(uint64_t a, uint64_t *o) { (void)a; *o = 0; return NULL; }
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    (void)pc;
    seen_imm = imm;
    memcpy(seen, c->x, sizeof seen);
    c->x[0] = 0x1111111100000000ull | imm;  // results: x0 (high half for GetSystemTick), x1, x2
    c->x[1] = 0x2222222233333333ull;
    c->x[2] = 0x4444444455555555ull;
}
uint64_t rt_ticks(void) { return 0; }
void rt32_print_guest_chain(const Cpu32 *c) { (void)c; }  // (src/a32/dispatch32.c; not linked here)
void hle___udivsi3(Cpu32 *c);
void hle___umodsi3(Cpu32 *c);
void hle___udivmodsi4(Cpu32 *c);
void hle_longjmp(Cpu32 *c);

static int fails;
#define CHECK(what, got, want) do { unsigned long long g_ = (got), w_ = (want); \
    if (g_ != w_) { printf("test_a32rt: %s FAIL (got %#llx, want %#llx)\n", what, g_, w_); fails++; } } while (0)

static void svc(uint32_t imm) {
    for (int i = 0; i < 8; i++) regs.r[i] = 0x100 + i;
    rt32_svc(&regs, imm, 0x1000);
}

static void jmp_caller(Cpu32 *c, int *hits) {
    c->r[0] = 0x00300000;  // jmp_buf guest address
    c->r[4] = 0x44;
    RT32_SETJMP(c);
    (*hits)++;
    if (c->r[0] == 0) {    // first return: clobber a callee-saved register, then longjmp(buf, 7)
        c->r[4] = 0x99;
        c->r[0] = 0x00300000, c->r[1] = 7;
        hle_longjmp(c);
    }
}

int main(void) {
    svc(0x0B);  // SleepThread(ns): r0:r1 -> x0
    CHECK("svc 0b x0", seen[0], 0x0000010100000100ull);
    svc(0x18);  // WaitSynchronization: timeout r0:r3 -> x3
    CHECK("svc 18 x3", seen[3], 0x0000010300000100ull);
    CHECK("svc 18 x1", seen[1], 0x101);
    CHECK("svc 18 r1 out", regs.r[1], 0x33333333);
    svc(0x08);  // CreateThread: prio r0 -> x4, core r4 -> x5
    CHECK("svc 08 x4", seen[4], 0x100);
    CHECK("svc 08 x5", seen[5], 0x104);
    svc(0x5F);  // FlushProcessDataCache(h, addr r2:r3, size r1:r4)
    CHECK("svc 5f x1", seen[1], 0x0000010300000102ull);
    CHECK("svc 5f x2", seen[2], 0x0000010400000101ull);
    svc(0x1E);  // GetSystemTick: x0 -> r0:r1
    CHECK("svc 1e r0", regs.r[0], 0x1E);
    CHECK("svc 1e r1", regs.r[1], 0x11111111);
    svc(0x29);  // GetInfo: id1 r0:r3 -> x3; u64 out x1 -> r1:r2
    CHECK("svc 29 x3", seen[3], 0x0000010300000100ull);
    CHECK("svc 29 r1", regs.r[1], 0x33333333);
    CHECK("svc 29 r2", regs.r[2], 0x22222222);
    svc(0x0E);  // GetThreadCoreMask: r1 = x1, r2:r3 = x2
    CHECK("svc 0e r3", regs.r[3], 0x44444444);
    svc(0x13);  // an unlisted SVC: r0-r7 as x0-x7, r0 back only
    CHECK("svc 13 x7", seen[7], 0x107);
    CHECK("svc 13 r1 kept", regs.r[1], 0x101);
    CHECK("svc imm", seen_imm, 0x13);

    regs.r[0] = 100, regs.r[1] = 7; hle___udivsi3(&regs); CHECK("udiv", regs.r[0], 14);
    regs.r[0] = 100, regs.r[1] = 0; hle___udivsi3(&regs); CHECK("udiv /0", regs.r[0], 0);
    regs.r[0] = 100, regs.r[1] = 7; hle___umodsi3(&regs); CHECK("umod", regs.r[0], 2);
    regs.r[0] = 100, regs.r[1] = 0; hle___umodsi3(&regs); CHECK("umod /0", regs.r[0], 100);
    regs.r[0] = 100, regs.r[1] = 0, regs.r[2] = 0; hle___udivmodsi4(&regs); CHECK("udivmod /0 no rem", regs.r[0], 0);

    int hits = 0;
    jmp_caller(&regs, &hits);
    CHECK("setjmp returns twice", hits, 2);
    CHECK("longjmp value", regs.r[0], 7);
    CHECK("longjmp restores r4", regs.r[4], 0x44);

    printf("test_a32rt: %d failure(s)\n", fails);
    return fails != 0;
}
