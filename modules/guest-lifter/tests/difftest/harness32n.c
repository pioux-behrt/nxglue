// tests/difftest/harness32n.c: the native side of the A32 per-function difftest (tests/difftest/difftest32.py): the
// module's own A32 code run on an AArch32 CPU (an armv7/armv8 board in AArch32 user mode, an aarch64 Linux with
// 32-bit EL0 support, or qemu-arm). SPDX-License-Identifier: MIT
// Freestanding (no libc: the boards have no 32-bit libraries): raw Linux EABI syscalls, its own _start. Reads the same
// run file as harness32.c, maps the image at its base (read/write/execute), and per case loads the state into the CPU
// (r0-r14, APSR N Z C V Q GE, FPSCR, d0-d31) and branches to the function; r14 is the return address the run file
// names, where a stub page sends the CPU back here with the guest state saved. Output lines are harness32.c's.
// A fault or the timer (SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGTRAP, SIGALRM) resumes in dt_recover through the signal
// frame. Build: clang --target=armv7a-linux-gnueabihf -mfpu=neon-vfpv4 -mfloat-abi=hard -ffreestanding -nostdlib -static.
#include <stdint.h>

typedef struct __attribute__((packed)) { uint32_t r[15], nzcv, ge, q, fpscr, pad; uint64_t d[32]; } St;
typedef struct __attribute__((packed)) { uint32_t fn, cs; uint64_t seed; St s; } Case;
typedef struct __attribute__((packed)) { uint32_t magic, base, size, ncases, timeout_ms, ret, win, winsz; } Hdr;

static long sys6(long n, long a, long b, long c, long d, long e, long f) {
    register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c, r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e, r5 __asm__("r5") = f, r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
#define SYS_exit_group 248
#define SYS_read 3
#define SYS_write 4
#define SYS_open 5
#define SYS_mmap2 192
#define SYS_rt_sigaction 174
#define SYS_setitimer 104
#define SYS_cacheflush 0xf0002
static void die(int rc) { sys6(SYS_exit_group, rc, 0, 0, 0, 0, 0); for (;;) {} }
static void *mapf(uint32_t addr, uint32_t len, int prot, int fixed) {
    long p = sys6(SYS_mmap2, addr, (len + 0xFFF) & ~0xFFFu, prot, 0x22 | (fixed ? 0x100000 : 0), -1, 0);  // PRIVATE|ANON (|FIXED_NOREPLACE)
    if ((unsigned long)p > 0xFFFFF000ul || (fixed && (uint32_t)p != addr)) die(4);
    return (void *)p;
}
void *memcpy(void *d, const void *s, unsigned n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int v, unsigned n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)v; return d; }

static char ob[1 << 16];
static unsigned on;
static void flush(void) { unsigned o = 0; while (o < on) { long w = sys6(SYS_write, 1, (long)(ob + o), on - o, 0, 0, 0); if (w <= 0) die(5); o += w; } on = 0; }
static void put(const char *s) { while (*s) { if (on == sizeof ob) flush(); ob[on++] = *s++; } }
static void hex(uint64_t v, int pad) {
    char t[17]; int i = 16; t[16] = 0;
    do { t[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v || 16 - i < pad);
    put(t + i);
}
static void dec(uint32_t v) {  // (no division: armv7-a has no divide instruction and there is no libgcc here)
    static const uint32_t p10[] = {1000000000u, 100000000u, 10000000u, 1000000u, 100000u, 10000u, 1000u, 100u, 10u, 1u};
    char t[11]; int n = 0;
    for (int i = 0; i < 10; i++) { char d = '0'; while (v >= p10[i]) { v -= p10[i]; d++; } if (d != '0' || n || i == 9) t[n++] = d; }
    t[n] = 0; put(t);
}

// guest entry / exit (assembly below)
uint32_t dt_regs[16];          // r0-r12, sp, lr, pc (the function) for the entry ldm
uint32_t dt_out[16];           // r1-r14 (as stored), APSR, unused
uint32_t dt_out_r0, dt_out_fpscr;
uint64_t dt_out_d[32];
uint32_t dt_host_sp;
volatile uint32_t dt_sig;
uint32_t dt_go(void);          // returns 0 on a return through the stub, else the recover path's status
void dt_recover(void);
void dt_ret_real(void);
void dt_restorer(void);
__asm__(
    ".text\n.arm\n.fpu neon-vfpv4\n"
    ".global dt_go\ndt_go:\n"
    "  push {r4-r11, lr}\n  vpush {d8-d15}\n"
    "  ldr r0, =dt_host_sp\n  str sp, [r0]\n"
    "  ldr r0, =dt_in_fpscr\n  ldr r0, [r0]\n  vmsr fpscr, r0\n"
    "  ldr r0, =dt_in_d\n  vldmia r0!, {d0-d15}\n  vldmia r0, {d16-d31}\n"
    "  ldr r0, =dt_in_apsr\n  ldr r0, [r0]\n  msr APSR_nzcvqg, r0\n"
    "  ldr r0, =dt_regs\n  ldm r0, {r0-r12, sp, lr, pc}\n"
    ".global dt_ret_real\ndt_ret_real:\n"          // r0 = guest r0 was saved by the stub page; r0 is free here
    "  ldr r0, =dt_out\n  stm r0, {r1-r12, sp, lr}\n"
    "  mrs r1, APSR\n  str r1, [r0, #56]\n"
    "  vmrs r1, fpscr\n  ldr r0, =dt_out_fpscr\n  str r1, [r0]\n"
    "  ldr r0, =dt_out_d\n  vstmia r0!, {d0-d15}\n  vstmia r0, {d16-d31}\n"
    "  ldr r0, =dt_host_sp\n  ldr sp, [r0]\n  vpop {d8-d15}\n  mov r0, #0\n  pop {r4-r11, pc}\n"
    ".global dt_recover\ndt_recover:\n"
    "  ldr r0, =dt_host_sp\n  ldr sp, [r0]\n  vpop {d8-d15}\n  ldr r0, =dt_sig\n  ldr r0, [r0]\n  pop {r4-r11, pc}\n"
    ".global dt_restorer\ndt_restorer:\n  mov r7, #173\n  svc 0\n"   // rt_sigreturn
    ".global _start\n_start:\n  mov r0, sp\n  bic sp, sp, #15\n  bl dt_main\n"
    ".ltorg\n");
uint32_t dt_in_fpscr, dt_in_apsr;
uint64_t dt_in_d[32];

struct ksigaction { void (*h)(int, void *, void *); unsigned long flags; void (*restorer)(void); uint32_t mask[2]; };
static void on_sig(int s, void *info, void *uc) {
    (void)info;
    uint32_t *m = (uint32_t *)((uint8_t *)uc + 20);  // uc_flags, uc_link, uc_stack (12 bytes), then sigcontext
    dt_sig = s == 14 ? 2 : 1;                         // (SIGALRM: timeout, else a fault)
    m[3 + 13] = dt_host_sp - 0;                       // arm_sp (the recover path reloads it anyway)
    m[3 + 15] = (uint32_t)dt_recover;                 // arm_pc
    m[3 + 16] &= ~0x20u;                              // arm_cpsr: ARM state
}

static uint64_t sm(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

void dt_main(uint32_t *sp0) {
    int argc = (int)sp0[0];
    char **argv = (char **)(sp0 + 1);
    if (argc < 2) die(2);
    long fd = sys6(SYS_open, (long)argv[1], 0, 0, 0, 0, 0);
    if (fd < 0) die(2);
    // read the whole run file into an anonymous buffer (grown by remapping a larger one)
    uint32_t cap = 1 << 24, len = 0;
    uint8_t *buf = mapf(0, cap, 3, 0);
    for (;;) {
        if (len == cap) { uint8_t *nb = mapf(0, cap * 2, 3, 0); memcpy(nb, buf, len); buf = nb; cap *= 2; }
        long r = sys6(SYS_read, fd, (long)(buf + len), cap - len, 0, 0, 0);
        if (r < 0) die(2);
        if (r == 0) break;
        len += r;
    }
    Hdr *h = (Hdr *)buf;
    if (len < sizeof *h || h->magic != 0x32335444u) die(2);
    uint8_t *img = mapf(h->base, h->size, 7, 1);
    uint8_t *win = mapf(h->win, h->winsz, 3, 1);
    uint8_t *src = buf + sizeof *h;
    // the return stub at h->ret: save guest r0 next to it, jump to dt_ret_real
    uint32_t *stub = mapf(h->ret & ~0xFFFu, 0x1000, 7, 1);
    uint32_t *sp_ = (uint32_t *)((uint8_t *)stub + (h->ret & 0xFFF));
    sp_[0] = 0xE58F00F8u;  // str r0, [pc, #0xf8]   -> stub + 0x100
    sp_[1] = 0xE59F00F8u;  // ldr r0, [pc, #0xf8]   <- stub + 0x104
    sp_[2] = 0xE12FFF10u;  // bx r0
    sp_[0x40] = 0; sp_[0x41] = (uint32_t)dt_ret_real;
    sys6(SYS_cacheflush, (long)stub, (long)stub + 0x1000, 0, 0, 0, 0);
    uint32_t ss[3] = {(uint32_t)mapf(0, 0x10000, 3, 0), 0, 0x10000};  // (the guest sp may be anywhere: an alternate stack)
    sys6(186, (long)ss, 0, 0, 0, 0, 0);                                  // sigaltstack
    struct ksigaction sa = {on_sig, 0x04000004ul | 0x40000000ul | 0x08000000ul, dt_restorer, {0, 0}};  // SA_RESTORER|SA_SIGINFO|SA_NODEFER|SA_ONSTACK
    int sigs[] = {4, 5, 7, 8, 11, 14};  // ILL TRAP BUS FPE SEGV ALRM
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) sys6(SYS_rt_sigaction, sigs[i], (long)&sa, 0, 8, 0, 0);
    Case *cs = (Case *)(src + h->size);
    static const char *stn[] = {"ret", "fault", "timeout"};
    for (uint32_t n = 0; n < h->ncases; n++) {
        Case *k = &cs[n];
        if (argc > 2) {  // (debug: name each case on stderr before it runs)
            uint32_t o = on; char *b = ob + on; hex(k->fn, 1); put(" "); dec(k->cs); put("\n");
            sys6(SYS_write, 2, (long)b, on - o, 0, 0, 0); on = o;
        }
        memcpy(img, src, h->size);
        sys6(SYS_cacheflush, (long)img, (long)img + h->size, 0, 0, 0, 0);
        uint64_t s = k->seed;
        for (uint32_t i = 0; i < h->winsz; i += 8) { uint64_t v = sm(&s); memcpy(win + i, &v, 8); }
        memcpy(dt_regs, k->s.r, 15 * 4);
        dt_regs[15] = k->fn;
        dt_in_fpscr = k->s.fpscr;
        dt_in_apsr = (k->s.nzcv & 0xF0000000u) | (k->s.ge & 0x000F0000u) | (k->s.q ? 0x08000000u : 0);
        memcpy(dt_in_d, k->s.d, sizeof dt_in_d);
        dt_sig = 0;
        uint32_t it[4] = {0, 0, h->timeout_ms / 1000, (h->timeout_ms % 1000) * 1000}, off[4] = {0, 0, 0, 0};
        sys6(SYS_setitimer, 0, (long)it, 0, 0, 0, 0);
        uint32_t st = dt_go();
        sys6(SYS_setitimer, 0, (long)off, 0, 0, 0, 0);
        uint64_t hsh = 0xcbf29ce484222325ull;
        for (uint32_t i = 0; i < h->winsz; i++) hsh = (hsh ^ win[i]) * 0x100000001b3ull;
        hex(k->fn, 1); put(" "); dec(k->cs); put(" "); put(stn[st > 2 ? 1 : st]);
        uint32_t r[15];
        r[0] = sp_[0x40];
        for (int i = 1; i < 15; i++) r[i] = dt_out[i - 1];
        uint32_t apsr = dt_out[14];
        for (int i = 0; i < 15; i++) { put(" "); hex(st ? 0 : r[i], 1); }
        put(" "); hex(st ? 0 : apsr & 0xF0000000u, 1); put(" "); hex(st ? 0 : apsr & 0x000F0000u, 1);
        put(" "); hex(st ? 0 : (apsr >> 27) & 1, 1); put(" "); hex(st ? 0 : dt_out_fpscr, 1);
        for (int i = 0; i < 32; i++) { put(" "); hex(st ? 0 : dt_out_d[i], 1); }
        put(" "); hex(hsh, 16); put("\n");
    }
    flush();
    die(0);
}
