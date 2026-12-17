// tests/replay/nvl_replay.c: the native-vs-lifted replay harness (lifter stage S3, step S3.0; README.md).
// Replays captured guest calls (case files of the capture patch, which is not part of this tree) on one pinned core
// and counts user-mode PMU events per call:
//   L  lifted: the port's own game code library (dlopen), entered as a lifted caller enters it. Indirect calls go
//      through the runtime's own dispatch (rt/dispatch_impl.h: table, inline caches, HLE calls), compiled in from the
//      header by build.sh (the sections between its anchors), not a copy.
//   N  native (aarch64 only): the same guest text on the CPU through the library's NCE (rt/nce): SVC / TPIDR / counter
//      sites patched, HLE fake addresses through the HLE island stub (every register through Cpu)
//   D  native-direct (aarch64 only): as N, each HLE entry a direct branch to a host leaf (nvl_direct.S)
// On x86_64 only the L arm runs (a fixed-work leg for x86 boxes). HLE / SVC calls return the results the capture
// recorded in every arm (host work is not replayed). Each run is checked against the capture's post state (sp and the
// hash of every page the capture saw written); N and D are checked against an untimed lifted reference run.
// NVL_TRACE=1 (aarch64): no timing; one single-stepped lifted run per case, its loads/stores charged to call edges
// (nvl_trace.inc; attr.sh aggregates).
// usage: nvl_replay <game.so> <static.img> <case.bin>...
// env: NVL_REPS (21) timed reps; NVL_TABLES tables entry symbol (default: the library file name without ".so" +
//      "_tables"); NVL_EXTRA=1 three more PMU events (aarch64 default raw 0x70 LD_SPEC, 0x71 ST_SPEC, 0x21 BR_RETIRED;
//      NVL_EXTRA_RAW="0x..,0x..,0x.." sets them, required on x86); NVL_DISPATCH_TABLE / NVL_DISPATCH_IC as the
//      runtime's <PREFIX>_DISPATCH_TABLE / _DISPATCH_IC.
// A game library imports port hooks (instruction patches, HLE functions by name) that the harness does not define:
// build.sh STUBS=<file.c> links the port's stand-ins (local, next to the captures; see README.md).
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <dlfcn.h>
#include <linux/perf_event.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include "cpu.h"
#if defined(__aarch64__)
#define NVL_NATIVE 1
#include "nce.h"
#else
#define NVL_NATIVE 0
#endif

static void die(const char *m) { perror(m); exit(2); }
static uint32_t g_div;  // divergences of the current run (an unexpected host call, an unregistered slot)
static sigjmp_buf g_jb;
static volatile int g_in_run;

// ---------------------------------------------------------------- the runtime's dispatch and what it needs
#define HLE_BASE 0x7080000000ull  // (core/rt/binders/compat/rt.h, A64)
#define HLE_SIZE 0x0000100000ull
#define MAX_HLE 4096
#define GAMELIB_MAX_MODULES 16
#define LOG(...) fprintf(stderr, __VA_ARGS__)
__attribute__((noreturn)) static void nvl_fatal(const char *f, ...) {  // (the runtime's FATAL: a divergence, the run stops)
    va_list ap; va_start(ap, f); fputs("FATAL: ", stderr); vfprintf(stderr, f, ap); va_end(ap);
    g_div++; siglongjmp(g_jb, 9);
}
#define FATAL(...) nvl_fatal(__VA_ARGS__)
typedef void (*HostFn)(Cpu *c);
typedef struct { const uint64_t *addrs; const GuestFn *fns; uint64_t count, lo, hi; GlIcEnt *ents; } FnTable;
static FnTable tables[GAMELIB_MAX_MODULES];
static int ntables;
typedef struct { const char *name; HostFn fn; } HleSlot;
static HleSlot hle_slots[MAX_HLE];
static int hle_count;
static uint64_t unimpl_pc;
typedef struct { const char *name; uint64_t base, text_off, text_size; } Module;
static Module g_modules[1];
static int g_nmodules;
static const char *gl_module_alias(const char *n) { (void)n; return NULL; }
const char *loader_symbol_at(uint64_t a, uint64_t *off) { (void)a; *off = 0; return NULL; }
static const char *ct_env(const char *k) { char b[64]; snprintf(b, sizeof b, "NVL_%s", k); return getenv(b); }
static HostFn override_find(uint64_t pc) { (void)pc; return NULL; }
static const GlIcEnt *override_ent(uint64_t pc) { (void)pc; return NULL; }
static void hle_unimplemented(Cpu *c) { (void)c; g_div++; }
void rt_sj_catch(Cpu *c) { (void)c; }
// rt_unwind_point / kernel_gate_reenter (the core's reboot point and core gate) modelled as one atomic load each
static volatile uint64_t g_gate_word;
__attribute__((noinline)) void rt_unwind_point(void) { (void)__atomic_load_n(&g_gate_word, __ATOMIC_ACQUIRE); }
__attribute__((noinline)) void kernel_gate_reenter(void) { (void)__atomic_load_n(&g_gate_word, __ATOMIC_ACQUIRE); }
static void ic_invalidate(GlIcEnt *e, uint64_t n) __attribute__((unused));
static void dispatch_table_init(void) __attribute__((unused));
#include "rt_dispatch.inc"  // (build.sh: rt/dispatch_impl.h dispatch_lookup_ent .. "---- inline cache (end)")

// ---------------------------------------------------------------- recorded host calls (every arm)
typedef struct { uint32_t kind, num; uint64_t x0, x1, pc; } NvlCall;
static NvlCall *g_calls;
static uint32_t g_ncall, g_cur;
uint64_t *g_direct_cur;  // D arm: next {x0, x1} pair (nvl_direct.S)
static uint64_t g_direct_buf[2 * 4096 + 2];
static int g_skip_hle;
static void take(Cpu *c, uint32_t kind, uint32_t num) {
    while (g_skip_hle && g_cur < g_ncall && g_calls[g_cur].kind == 1) g_cur++;
    if (g_cur < g_ncall && g_calls[g_cur].kind == kind && g_calls[g_cur].num == num) {
        c->x[0] = g_calls[g_cur].x0, c->x[1] = g_calls[g_cur].x1;
    } else { g_div++; c->x[0] = 0; }
    g_cur++;
}
static void hle_fn(Cpu *c) { take(c, 1, (uint32_t)((c->pc - HLE_BASE) >> 4)); }  // every slot: the recorded result
void nvl_divergence(void) { g_div++; }  // for STUBS: a port hook the replay must not reach (an abort HLE, ...)
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) { (void)pc; take(c, 2, imm); }
static uint64_t g_ticks;
uint64_t rt_ticks(void) { return g_ticks += 1000; }
void rt_udf(Cpu *c, uint64_t pc) { (void)c; (void)pc; siglongjmp(g_jb, 7); }
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) { (void)c; (void)imm; (void)pc; siglongjmp(g_jb, 6); }
void rt_hook_call(Cpu *c, uint32_t id) { (void)c; (void)id; g_div++; }
void rt_kick_point(void) {}
void fnprof_hit(uint64_t a, uint64_t lr, uint64_t x0) { (void)a; (void)lr; (void)x0; }
void kernel_preempt_point(void) {}
gl_sj_buf *rt_sj_begin(Cpu *c, uint64_t ret, uint64_t gsp, const void *hframe) { (void)c; (void)ret; (void)gsp; (void)hframe; g_div++; return 0; }

// ---------------------------------------------------------------- PMU (user mode only)
static int g_pfd;
static int g_nev = 2;
static long peo(struct perf_event_attr *a, int grp) { return syscall(SYS_perf_event_open, a, 0, -1, grp, 0); }
static void pmu_open(void) {
    struct perf_event_attr a = {0};
    a.size = sizeof a; a.type = PERF_TYPE_HARDWARE; a.config = PERF_COUNT_HW_CPU_CYCLES;
    a.exclude_kernel = 1; a.exclude_hv = 1; a.read_format = PERF_FORMAT_GROUP;
    g_pfd = (int)peo(&a, -1);
    if (g_pfd < 0) { perror("perf_event_open cycles"); exit(2); }
    a.config = PERF_COUNT_HW_INSTRUCTIONS;
    if (peo(&a, g_pfd) < 0) { perror("perf_event_open instructions"); exit(2); }
    if (getenv("NVL_EXTRA")) {
        uint64_t ev[3] = {0x70, 0x71, 0x21};  // A76/A78: LD_SPEC, ST_SPEC, BR_RETIRED
        const char *raw = getenv("NVL_EXTRA_RAW");
        if (raw) { char *e; for (int i = 0; i < 3; i++) { ev[i] = strtoull(raw, &e, 0); if (i < 2 && *e != ',') { fprintf(stderr, "NVL_EXTRA_RAW: three values\n"); exit(2); } raw = e + 1; } }
        else if (!NVL_NATIVE) { fprintf(stderr, "NVL_EXTRA on x86 needs NVL_EXTRA_RAW (raw event codes of this CPU)\n"); exit(2); }
        for (int i = 0; i < 3; i++) { a.type = PERF_TYPE_RAW; a.config = ev[i]; if (peo(&a, g_pfd) < 0) { perror("perf_event_open raw"); exit(2); } }
        g_nev = 5;
    }
}
static inline void pmu_read(uint64_t v[5]) { uint64_t b[6]; ssize_t want = (ssize_t)(8 * (1 + g_nev)); if (read(g_pfd, b, want) != want) exit(3); for (int i = 0; i < g_nev; i++) v[i] = b[1 + i]; }

// ---------------------------------------------------------------- memory
typedef struct { char name[32]; uint64_t h[9]; } StatMod;  // h: base, size, text off, text size, ro off, ro size, data off, data size
static StatMod g_sm[16];
static uint64_t g_nsm;
static void *map_at(uint64_t a, uint64_t n) {
    void *p = mmap((void *)a, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
    return p == (void *)a ? p : NULL;
}
static int in_text(uint64_t a) {
    for (uint64_t i = 0; i < g_nsm; i++) { uint64_t lo = g_sm[i].h[0] + g_sm[i].h[2], hi = lo + g_sm[i].h[3]; if (a >= lo && a < hi) return 1; }
    return 0;
}
static int in_mod(uint64_t a) {
    for (uint64_t i = 0; i < g_nsm; i++) if (a >= g_sm[i].h[0] && a < g_sm[i].h[0] + ((g_sm[i].h[1] + 0xffff) & ~0xffffull)) return 1;
    return 0;
}
#if NVL_NATIVE
static NceModule g_nm[16];
static uint8_t *g_hle_full, *g_hle_direct;  // island page images (N / D)
extern void nvl_direct_stub(void);
#endif
static void load_static(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) die(path);
    char mg[8]; uint64_t n;
    if (fread(mg, 8, 1, f) != 1 || memcmp(mg, "NVLSTAT1", 8) || fread(&n, 8, 1, f) != 1 || n > 16) { fprintf(stderr, "bad static\n"); exit(2); }
    g_nsm = n;
    for (uint64_t i = 0; i < n; i++) if (fread(&g_sm[i], sizeof g_sm[i], 1, f) != 1) exit(2);
#if NVL_NATIVE
    if (nce_init()) exit(2);
#endif
    for (uint64_t i = 0; i < n; i++) {
        uint64_t base = g_sm[i].h[0], bytes = (g_sm[i].h[1] + 0xffff) & ~0xffffull;
        if (!map_at(base, bytes)) die("map module");
        uint64_t lo = base + g_sm[i].h[2], hi = (base + g_sm[i].h[4] + g_sm[i].h[5] + 4095) & ~4095ull;
        if (fread((void *)lo, 1, hi - lo, f) != hi - lo) die("static read");
        fprintf(stderr, "module %s base %llx bytes %llx text %llx ro %llx+%llx data %llx+%llx\n", g_sm[i].name, (unsigned long long)base,
                (unsigned long long)g_sm[i].h[1], (unsigned long long)g_sm[i].h[3], (unsigned long long)g_sm[i].h[4], (unsigned long long)g_sm[i].h[5],
                (unsigned long long)g_sm[i].h[6], (unsigned long long)g_sm[i].h[7]);
    }
    fclose(f);
#if NVL_NATIVE
    for (uint64_t i = 0; i < n; i++) {
        g_nm[i] = (NceModule){.name = g_sm[i].name, .base = g_sm[i].h[0] + g_sm[i].h[2], .text_size = g_sm[i].h[3],
                              .image_size = ((g_sm[i].h[1] + 0xffff) & ~0xffffull) - g_sm[i].h[2]};
        if (nce_patch_module(&g_nm[i]) || nce_seal_module(&g_nm[i])) { fprintf(stderr, "nce patch %s failed\n", g_sm[i].name); exit(2); }
        NceCensus *cs = &g_nm[i].census;
        fprintf(stderr, "nce %s:", g_sm[i].name);
        for (int k = 0; k < NCE_S_KINDS; k++) fprintf(stderr, " %s=%u", nce_site_names[k], cs->sites[k]);
        fprintf(stderr, " trap_form=%u unknown_range=%u island=%u %s\n", cs->trap_form, cs->unknown_range, cs->island_bytes, nce_facts());
    }
    if (!map_at(HLE_BASE, 0x40000)) die("map hle");
    if (nce_hle_island(HLE_BASE, MAX_HLE, 0x40000)) exit(2);
    g_hle_full = malloc(MAX_HLE * 16); g_hle_direct = malloc(MAX_HLE * 16);
    memcpy(g_hle_full, (void *)HLE_BASE, MAX_HLE * 16);
    for (int i = 0; i < MAX_HLE; i++) {  // ldr x16, #8 ; br x16 ; .quad nvl_direct_stub
        uint32_t *w = (uint32_t *)(g_hle_direct + 16 * i);
        w[0] = 0x58000050u; w[1] = 0xd61f0200u;
        *(uint64_t *)(w + 2) = (uint64_t)(uintptr_t)nvl_direct_stub;
    }
#endif
}
#if NVL_NATIVE
#define RET_PAGE 0x7f00000000ull
#define NEAR_PAGE 0x7002e00000ull  // thunk + baseline stub within branch reach of every module text
static uint64_t g_thunk;
static void near_setup(void) {
    if (!map_at(RET_PAGE, 0x10000)) die("map ret");
    nce_place_return_thunk((void *)RET_PAGE);
    mprotect((void *)RET_PAGE, 0x10000, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)RET_PAGE, (char *)RET_PAGE + 0x10000);
    if (!map_at(NEAR_PAGE, 0x10000)) die("map near");
    nce_place_return_thunk((void *)(NEAR_PAGE + 0x1000));
    g_thunk = NEAR_PAGE + 0x1000;
    uint32_t *w = (uint32_t *)NEAR_PAGE;
    w[0] = 0xd65f03c0u;  // ret (the empty guest function)
    w[1] = 0x14000000u | (uint32_t)(((g_thunk - (NEAR_PAGE + 4)) >> 2) & 0x3ffffff);  // b thunk (the baseline return site)
    mprotect((void *)NEAR_PAGE, 0x10000, PROT_READ | PROT_EXEC);
    if (!map_at(NEAR_PAGE + 0x20000, 0x10000)) die("map near stack");
    __builtin___clear_cache((char *)NEAR_PAGE, (char *)NEAR_PAGE + 0x10000);
}
static int patch_word(uint64_t a, uint32_t w) {
    long pg = sysconf(_SC_PAGESIZE);
    uint64_t p = a & ~(uint64_t)(pg - 1);
    if (mprotect((void *)p, pg, PROT_READ | PROT_WRITE)) return -1;
    *(volatile uint32_t *)a = w;
    mprotect((void *)p, pg, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)a, (char *)a + 4);
    return 0;
}
static int g_island_mode;  // 0 full, 1 direct
static void island(int direct) {
    if (g_island_mode == direct) return;
    long pg = sysconf(_SC_PAGESIZE);
    uint64_t len = (MAX_HLE * 16 + pg - 1) & ~(uint64_t)(pg - 1);
    mprotect((void *)HLE_BASE, len, PROT_READ | PROT_WRITE);
    memcpy((void *)HLE_BASE, direct ? g_hle_direct : g_hle_full, MAX_HLE * 16);
    mprotect((void *)HLE_BASE, len, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)HLE_BASE, (char *)HLE_BASE + MAX_HLE * 16);
    g_island_mode = direct;
}
#endif
// the game code library's tables (gamelib.h layout), entered as dispatch_init does; then the runtime's table init
typedef struct { const char *name; const uint64_t *addrs; const GuestFn *fns; const uint64_t *count; } GLMod;
typedef struct { uint32_t abi; const char *id; uint32_t nmodules; GLMod modules[16]; } GLTables;
static void load_gamelib(const char *so) {
    void *h = dlopen(so, RTLD_NOW | RTLD_GLOBAL);
    if (!h) { fprintf(stderr, "dlopen: %s (a missing port hook: build.sh STUBS=<file.c>)\n", dlerror()); exit(2); }
    char sym[256];
    if (getenv("NVL_TABLES")) snprintf(sym, sizeof sym, "%s", getenv("NVL_TABLES"));
    else {
        const char *b = strrchr(so, '/'); b = b ? b + 1 : so;
        snprintf(sym, sizeof sym, "%s", b);
        char *dot = strstr(sym, ".so"); if (dot) *dot = 0;
        strncat(sym, "_tables", sizeof sym - strlen(sym) - 1);
    }
    const GLTables *(*ent)(void) = (const GLTables *(*)(void))dlsym(h, sym);
    if (!ent) { fprintf(stderr, "no %s in %s (set NVL_TABLES)\n", sym, so); exit(2); }
    const GLTables *g = ent();
    for (uint32_t i = 0; i < g->nmodules && i < GAMELIB_MAX_MODULES; i++) {
        const GLMod *m = &g->modules[i];
        uint64_t n = *m->count;
        GlIcEnt *e = aligned_alloc(16, n * sizeof *e);
        for (uint64_t k = 0; k < n; k++) e[k].pc = m->addrs[k], e[k].fn = m->fns[k];
        tables[ntables++] = (FnTable){m->addrs, m->fns, n, m->addrs[0], m->addrs[n - 1], e};
        fprintf(stderr, "game lib module %s: %llu functions\n", m->name, (unsigned long long)n);
    }
    for (int i = 0; i < MAX_HLE; i++) hle_slots[i] = (HleSlot){"recorded", hle_fn};
    hle_count = MAX_HLE;
    dispatch_table_init();
    if (!g_disp_table_on) { fprintf(stderr, "dispatch table off (NVL_DISPATCH_TABLE=0 or no table)\n"); }
}

// ---------------------------------------------------------------- signals
static uint64_t g_faddr, g_fpc;
static void on_sig(int sig, siginfo_t *si, void *ucv) {
    ucontext_t *uc = ucv;
#if NVL_NATIVE
    if (sig == SIGTRAP && nce_trap(uc)) return;
    g_fpc = uc->uc_mcontext.pc;
#else
    g_fpc = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
#endif
    g_faddr = (uint64_t)(uintptr_t)si->si_addr;
    if (g_in_run) siglongjmp(g_jb, sig == SIGSEGV ? 1 : sig == SIGBUS ? 2 : sig == SIGILL ? 3 : sig == SIGALRM ? 5 : 8);
    _exit(90 + sig);
}

static int g_trace, g_pairw;
#if NVL_NATIVE
#include "nvl_trace.inc"
#endif

// ---------------------------------------------------------------- one case
typedef struct { uint64_t addr, prot, pre_h, post_h; uint8_t *data; } Pg;
static uint64_t hashp(const void *p, uint64_t n) {
    const uint64_t *q = p; uint64_t h = 0x9e3779b97f4a7c15ull;
    for (uint64_t i = 0; i < n / 8; i++) h = (h ^ q[i]) * 0x100000001b3ull, h ^= h >> 29;
    return h;
}
static int cmpu(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static uint64_t med(uint64_t *v, int n) { qsort(v, n, 8, cmpu); return v[n / 2]; }
static uint64_t g_ovh_c, g_ovh_i, g_ovh_lc, g_ovh_li, g_ovh_nc, g_ovh_ni;
static uint64_t g_ovx_l[3], g_ovx_n[3];  // extra events: lifted empty call, native empty call
static uint64_t g_badpg;
static void empty_fn(Cpu *c) { (void)c; }

static int run_case(const char *path, int reps) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 1; }
    uint64_t hdr[8];
    if (fread(hdr, sizeof hdr, 1, f) != 1 || hdr[0] != 0x315041434c564eull || hdr[3] != sizeof(Cpu)) { fprintf(stderr, "%s: bad header\n", path); fclose(f); return 1; }
    static Cpu pre, post, cc;
    if (fread(&pre, sizeof pre, 1, f) != 1) return 1;
    for (uint64_t i = 0; i < hdr[4]; i++) {  // module data segments at capture time
        uint64_t h2[2];
        if (fread(h2, 16, 1, f) != 1) return 1;
        if (in_mod(h2[0])) { if (fread((void *)h2[0], 1, h2[1], f) != h2[1]) return 1; }
        else fseek(f, (long)h2[1], SEEK_CUR);
    }
    uint64_t mid[4];
    if (fread(mid, sizeof mid, 1, f) != 1 || fread(&post, sizeof post, 1, f) != 1) return 1;
    uint64_t npg = mid[0];
    Pg *pg = calloc(npg + 1, sizeof *pg);
    uint64_t nw = 0, ntext = 0, nmapfail = 0;
    for (uint64_t i = 0; i < npg; i++) {
        uint64_t r[4];
        if (fread(r, 32, 1, f) != 1) return 1;
        pg[i] = (Pg){r[0], r[1], r[2], r[3], malloc(4096)};
        if (fread(pg[i].data, 1, 4096, f) != 4096) return 1;
        if (in_text(r[0])) { ntext++; continue; }
        if (!in_mod(r[0]) && !map_at(r[0], 4096)) {
            if (mprotect((void *)r[0], 4096, PROT_READ | PROT_WRITE)) { nmapfail++; continue; }  // (mapped by an earlier case)
        }
        memcpy((void *)r[0], pg[i].data, 4096);
        if (r[2] != r[3]) nw++;
    }
    g_ncall = (uint32_t)mid[1];
    free(g_calls);
    g_calls = calloc(g_ncall + 1, sizeof *g_calls);
    if (g_ncall && fread(g_calls, sizeof *g_calls, g_ncall, f) != g_ncall) return 1;
    fclose(f);
    uint32_t nhle = 0, nsvc = 0;
    for (uint32_t i = 0; i < g_ncall; i++) { if (g_calls[i].kind == 1) { g_direct_buf[2 * nhle] = g_calls[i].x0; g_direct_buf[2 * nhle + 1] = g_calls[i].x1; nhle++; } else nsvc++; }
    uint64_t a = hdr[1];
    GuestFn fn = dispatch_lookup(a);
    if (!fn) { printf("%llx\t%llu\tNOFN\n", (unsigned long long)a, (unsigned long long)hdr[2]); return 1; }
    int lr_ok = 0;
#if NVL_NATIVE
    uint64_t lr = pre.x[30]; uint32_t lr_word = 0;  // native returns to the real caller LR, patched to `b thunk`
    if (in_text(lr) && !(lr & 3) && (int64_t)(g_thunk - lr) < (128ll << 20) && (int64_t)(lr - g_thunk) < (128ll << 20)) {
        lr_word = *(uint32_t *)lr;
        lr_ok = !patch_word(lr, 0x14000000u | (uint32_t)(((g_thunk - lr) >> 2) & 0x3ffffff));
    }
#endif
    int fsig[3] = {0};
    uint64_t x0bad[3] = {0}, membad[3] = {0}; g_badpg = 0; g_faddr = g_fpc = 0;
    for (int k = 1; k <= 4; k++) map_at(((pre.sp - 1) & ~4095ull) - 4096ull * (uint64_t)(k - 1), 4096);  // guest stack pages below SP
    // reference: one untimed lifted run (checked against the capture); its final pages = what N and D must produce above SP
    uint8_t *ref = malloc(npg * 4096 + 1); int ref_ok = 0;
    {
        for (uint64_t i = 0; i < npg; i++) if (pg[i].pre_h != pg[i].post_h && !in_text(pg[i].addr)) memcpy((void *)pg[i].addr, pg[i].data, 4096);
        cc = pre; cc.gate_flags = 0; g_cur = 0; g_div = 0; g_skip_hle = 0;
        g_in_run = 1; alarm(5);
        if (!sigsetjmp(g_jb, 1)) { fn(&cc); ref_ok = cc.sp == post.sp && !g_div && g_cur == g_ncall; }
        alarm(0); g_in_run = 0;
        for (uint64_t i = 0; i < npg; i++) { if (in_text(pg[i].addr)) continue; memcpy(ref + i * 4096, (void *)pg[i].addr, 4096); if (hashp(ref + i * 4096, 4096) != pg[i].post_h) ref_ok = 0; }
    }
    if (g_trace) {
#if NVL_NATIVE
        for (uint64_t i = 0; i < npg; i++) if (pg[i].pre_h != pg[i].post_h && !in_text(pg[i].addr)) memcpy((void *)pg[i].addr, pg[i].data, 4096);
        cc = pre; cc.gate_flags = 0; g_cur = 0; g_div = 0; g_skip_hle = 0;
        if (ref_ok) trace_case(a, fn, &cc, pre.sp, path);
        else printf("X\t%s\t%llx\tref_fail\n", path, (unsigned long long)a);
        if (lr_ok) patch_word(lr, lr_word);
#endif
        for (uint64_t i = 0; i < npg; i++) free(pg[i].data);
        free(pg); free(ref);
        return 0;
    }
    const char *arms = !NVL_NATIVE ? "L" : nhle ? "LND" : "LN";
    int narm = (int)strlen(arms);
    uint64_t *ex[3][3];
    for (int k = 0; k < 3; k++) for (int e = 0; e < 3; e++) ex[k][e] = calloc(reps + 1, 8);
    uint64_t *cy[3], *in[3], cold[3] = {0}, okc[3] = {0}, fail[3] = {0}, div[3] = {0};
    for (int k = 0; k < 3; k++) cy[k] = calloc(reps + 1, 8), in[k] = calloc(reps + 1, 8);
    int nk[3] = {0};
    for (int rep = 0; rep <= reps; rep++)
        for (int k = 0; k < narm; k++) {
            char arm = arms[(k + rep) % narm];  // rotate the order every rep
            int ai = arm == 'L' ? 0 : arm == 'N' ? 1 : 2;
            for (uint64_t i = 0; i < npg; i++)
                if (pg[i].pre_h != pg[i].post_h && !in_text(pg[i].addr)) memcpy((void *)pg[i].addr, pg[i].data, 4096);
            cc = pre;
            cc.gate_flags = 0;
            g_cur = 0; g_div = 0; g_direct_cur = g_direct_buf;
            g_skip_hle = ai == 2;
#if NVL_NATIVE
            if (ai) { island(ai == 2); cc.x[30] = lr_ok ? lr : RET_PAGE; nce_thread_reset(cc.tpidrro, cc.tpidr); }
#endif
            uint64_t v0[5], v1[5];
            int r;
            g_in_run = 1;
            alarm(5);
            if (!(r = sigsetjmp(g_jb, 1))) {
                pmu_read(v0);
#if NVL_NATIVE
                if (ai == 0) fn(&cc); else nce_enter(&cc, a);
#else
                fn(&cc);
#endif
                pmu_read(v1);
            }
            if (ai == 2 && !r) { while (g_cur < g_ncall && g_calls[g_cur].kind == 1) g_cur++; if ((uint64_t)(g_direct_cur - g_direct_buf) != 2ull * nhle) g_div++; }
            alarm(0);
            g_in_run = 0;
            if (r) { fail[ai]++; fsig[ai] = r; continue; }
            int ok = cc.sp == post.sp, bad = 0;
            for (uint64_t i = 0; i < npg; i++) {
                if (in_text(pg[i].addr)) continue;
                uint64_t from = pg[i].addr;
                if (ai && post.sp > pg[i].addr && post.sp - pg[i].addr < 0x10000 + 4096) from = post.sp < pg[i].addr + 4096 ? post.sp : pg[i].addr + 4096;  // below the final SP: dead
                int d = ai ? memcmp((void *)from, ref + i * 4096 + (from - pg[i].addr), pg[i].addr + 4096 - from) != 0 : hashp((void *)pg[i].addr, 4096) != pg[i].post_h;
                if (d) { ok = 0; bad++; if (!g_badpg) g_badpg = pg[i].addr; }
            }
            if (ai && !ref_ok) ok = 0;
            if (cc.x[0] != post.x[0]) x0bad[ai]++;
            if (bad) membad[ai]++;
            if (ok && !g_div && g_cur == g_ncall) okc[ai]++;
            if (g_div || g_cur != g_ncall) div[ai]++;
            uint64_t c = v1[0] - v0[0], ins = v1[1] - v0[1];
            { uint64_t oc = g_ovh_c + (ai ? g_ovh_nc : g_ovh_lc), oi = g_ovh_i + (ai ? g_ovh_ni : g_ovh_li);
              c = c > oc ? c - oc : 0; ins = ins > oi ? ins - oi : 0; }
            if (rep == 0) cold[ai] = c;
            else { for (int e = 0; e < 3 && g_nev == 5; e++) { uint64_t d = v1[2 + e] - v0[2 + e], o = ai ? g_ovx_n[e] : g_ovx_l[e]; ex[ai][e][nk[ai]] = d > o ? d - o : 0; }
                   cy[ai][nk[ai]] = c; in[ai][nk[ai]] = ins; nk[ai]++; }
        }
    // addr frame npages nwritten nhle nsvc cap_ns | per arm: n ok fail div cold_cyc med_cyc min_cyc med_ins
    printf("%llx\t%llu\t%llu\t%llu\t%u\t%u\t%llu", (unsigned long long)a, (unsigned long long)hdr[2], (unsigned long long)npg,
           (unsigned long long)nw, nhle, nsvc, (unsigned long long)mid[3]);
    for (int ai = 0; ai < 3; ai++) {
        if (ai >= narm) { printf("\t-\t-\t-\t-\t-\t-\t-\t-"); continue; }
        uint64_t mi = 0;
        if (nk[ai]) { uint64_t *t = cy[ai]; mi = t[0]; for (int i = 1; i < nk[ai]; i++) if (t[i] < mi) mi = t[i]; }
        printf("\t%d\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu", nk[ai], (unsigned long long)okc[ai], (unsigned long long)fail[ai], (unsigned long long)div[ai],
               (unsigned long long)cold[ai], nk[ai] ? (unsigned long long)med(cy[ai], nk[ai]) : 0ull, (unsigned long long)mi,
               nk[ai] ? (unsigned long long)med(in[ai], nk[ai]) : 0ull);
    }
    if (g_nev == 5) for (int ai = 0; ai < 3; ai++) for (int e = 0; e < 3; e++) printf("\t%llu", ai < narm && nk[ai] ? (unsigned long long)med(ex[ai][e], nk[ai]) : 0ull);
    printf("\t%llu\t%llu\t%d\t%d\t%d\t%llu/%llu/%llu\t%llu/%llu/%llu\t%llx\t%llx\t%llx\n", (unsigned long long)ntext, (unsigned long long)nmapfail, lr_ok, fsig[0], fsig[1] ? fsig[1] : fsig[2],
           (unsigned long long)x0bad[0], (unsigned long long)x0bad[1], (unsigned long long)x0bad[2], (unsigned long long)membad[0], (unsigned long long)membad[1], (unsigned long long)membad[2],
           (unsigned long long)g_badpg, (unsigned long long)g_faddr, (unsigned long long)g_fpc);
#if NVL_NATIVE
    if (lr_ok) patch_word(lr, lr_word);
#endif
    fflush(stdout);
    for (uint64_t i = 0; i < npg; i++) free(pg[i].data);
    free(pg); free(ref);
    for (int k = 0; k < 3; k++) { free(cy[k]); free(in[k]); for (int e = 0; e < 3; e++) free(ex[k][e]); }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: nvl_replay <game.so> <static.img> <case.bin>...\n"); return 2; }
    int reps = getenv("NVL_REPS") ? atoi(getenv("NVL_REPS")) : 21;
    if (reps < 1) reps = 1;
    struct sigaction sa = {0};
    static uint8_t alt[1 << 16];
    stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt};
    sigaltstack(&ss, 0);
    sa.sa_sigaction = on_sig;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGALRM, SIGABRT, SIGSYS};
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, 0);
    load_static(argv[2]);
#if NVL_NATIVE
    near_setup();
#endif
    load_gamelib(argv[1]);
    g_trace = getenv("NVL_TRACE") != NULL; g_pairw = getenv("NVL_TRACE_PAIRS") != NULL;
    if (g_trace) {
        if (!NVL_NATIVE) { fprintf(stderr, "NVL_TRACE: aarch64 only\n"); return 2; }
        for (int i = 3; i < argc; i++) run_case(argv[i], 0);
        return 0;
    }
    pmu_open();
    uint64_t oc[64], oi[64];
    for (int i = 0; i < 64; i++) { uint64_t v0[5], v1[5]; pmu_read(v0); pmu_read(v1); oc[i] = v1[0] - v0[0]; oi[i] = v1[1] - v0[1]; }
    g_ovh_c = med(oc, 64); g_ovh_i = med(oi, 64);
    fprintf(stderr, "pmu read overhead: %llu cycles %llu instructions (subtracted)\n", (unsigned long long)g_ovh_c, (unsigned long long)g_ovh_i);
    { // empty-call baselines: lifted = an empty GuestFn through a pointer; native = nce_enter of a guest `ret` returning via the `b thunk` site
      static Cpu z; uint64_t lc[201], li[201], nc[201], ni[201], tl[3][201], tn[3][201];
      void (*volatile ef)(Cpu *) = empty_fn;
#if NVL_NATIVE
      island(0);
#endif
      for (int i = 0; i < 201; i++) {
          uint64_t v0[5], v1[5];
          pmu_read(v0); ef(&z); pmu_read(v1); lc[i] = v1[0] - v0[0] - g_ovh_c; li[i] = v1[1] - v0[1] - g_ovh_i;
          for (int e = 0; e < 3 && g_nev == 5; e++) tl[e][i] = v1[2 + e] - v0[2 + e];
          nc[i] = ni[i] = 0;
#if NVL_NATIVE
          memset(&z, 0, sizeof z); z.x[30] = NEAR_PAGE + 4; z.sp = NEAR_PAGE + 0x30000 - 64; nce_thread_reset(0, 0);
          pmu_read(v0); nce_enter(&z, NEAR_PAGE); pmu_read(v1); nc[i] = v1[0] - v0[0] - g_ovh_c; ni[i] = v1[1] - v0[1] - g_ovh_i;
          for (int e = 0; e < 3 && g_nev == 5; e++) tn[e][i] = v1[2 + e] - v0[2 + e];
#else
          for (int e = 0; e < 3; e++) tn[e][i] = 0;
#endif
      }
      if (g_nev == 5) for (int e = 0; e < 3; e++) { g_ovx_l[e] = med(tl[e], 201); g_ovx_n[e] = med(tn[e], 201);
          fprintf(stderr, "extra event %d baselines (read + call): lifted %llu native %llu\n", e, (unsigned long long)g_ovx_l[e], (unsigned long long)g_ovx_n[e]); }
      g_ovh_lc = med(lc, 201); g_ovh_li = med(li, 201); g_ovh_nc = med(nc, 201); g_ovh_ni = med(ni, 201);
      fprintf(stderr, "empty call: lifted %llu cycles %llu ins; native enter+return %llu cycles %llu ins (subtracted per arm)\n",
              (unsigned long long)g_ovh_lc, (unsigned long long)g_ovh_li, (unsigned long long)g_ovh_nc, (unsigned long long)g_ovh_ni);
    }
    printf("# addr\tframe\tnpages\tnwritten\tnhle\tnsvc\tcap_ns");
    const char *an[3] = {"L", "N", "D"};
    for (int k = 0; k < 3; k++) printf("\t%s_n\t%s_ok\t%s_fail\t%s_div\t%s_cold\t%s_med\t%s_min\t%s_ins", an[k], an[k], an[k], an[k], an[k], an[k], an[k], an[k]);
    if (g_nev == 5) for (int k = 0; k < 3; k++) printf("\t%s_ev1\t%s_ev2\t%s_ev3", an[k], an[k], an[k]);
    printf("\tntext\tnmapfail\tlr_ok\tLsig\tNsig\tx0bad_LND\tmembad_LND\tbadpg\tfaddr\tfpc\n");
    for (int i = 3; i < argc; i++) run_case(argv[i], reps);
    return 0;
}
