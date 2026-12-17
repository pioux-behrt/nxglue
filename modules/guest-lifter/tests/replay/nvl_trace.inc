// tests/replay/nvl_trace.inc (included by nvl_replay.c, NVL_TRACE=1; aarch64 only): S3.0 attribution of the lifted arm.
// One run of the case's lifted function in a forked child, single-stepped by ptrace from the parent. Every executed
// load/store instruction is classed by where its base register points (the Cpu block, the host stack, the guest
// stack, other guest memory, host data of the game library) or by where it runs (runtime = outside the game
// library's text), and the boundary traffic is charged to one lifted call edge (= one callee invocation):
//   Cpu and runtime/host-data loads    -> the previous event of the invocation (entry: its own edge; after a return
//                                         from G: G's edge = the reloads after the call)
//   Cpu and runtime/host-data stores   -> the next event (a call of G: G's edge = the writebacks before the call;
//                                         the exit: its own edge = the result writebacks)
//   host-stack stores                  -> own edge before the first event (prologue), else the next event's edge
//   host-stack loads                   -> own edge after the last event (epilogue), else the previous event's edge
// Edge kinds: ROOT (the harness entry), DIRECT (bl imm from lifted code), TAIL (b imm), INDIRECT (blr/br from lifted
// code or any entry through the runtime: rt_dispatch, IC). Guest-memory accesses are what native also does; they are
// counted per region only (the guest stack ones split by whether the owning function is census-clean: no sp escape,
// no variable frame = an S4 promotion candidate).
// Output (stdout, per case): "T" totals row and one "E" row per (callee, kind) with call counts and the callee's
// static leaf facts (glgen --census encoding rules for LR-as-data / sp escape / variable frame, plus leaf shape).
#include <elf.h>
#include <link.h>
#include <asm/ptrace.h>
#include <sys/ptrace.h>
#include <sys/uio.h>
#include <sys/wait.h>

static uint64_t g_so_lo, g_so_hi, g_sotext_lo, g_sotext_hi;  // game library mapping / its text
static int phdr_cb(struct dl_phdr_info *i, size_t sz, void *u) {
    (void)sz;
    if (!strstr(i->dlpi_name, (const char *)u)) return 0;
    for (int k = 0; k < i->dlpi_phnum; k++) {
        const ElfW(Phdr) *p = &i->dlpi_phdr[k];
        if (p->p_type != PT_LOAD) continue;
        uint64_t lo = i->dlpi_addr + p->p_vaddr, hi = lo + p->p_memsz;
        if (!g_so_lo || lo < g_so_lo) g_so_lo = lo;
        if (hi > g_so_hi) g_so_hi = hi;
        if (p->p_flags & PF_X) { g_sotext_lo = lo; g_sotext_hi = hi; }
    }
    return 1;
}
// host fn pointer -> guest address (open addressing)
static uint64_t *g_fk, *g_fv, g_fmask;
static void fmap_build(void) {
    uint64_t n = 0;
    for (int t = 0; t < ntables; t++) n += tables[t].count;
    uint64_t cap = 1; while (cap < 4 * n) cap <<= 1;
    g_fk = calloc(cap, 8); g_fv = calloc(cap, 8); g_fmask = cap - 1;
    for (int t = 0; t < ntables; t++)
        for (uint64_t k = 0; k < tables[t].count; k++) {
            uint64_t key = (uint64_t)(uintptr_t)tables[t].fns[k], h = (key * 0x9e3779b97f4a7c15ull) >> 20;
            for (;; h++) { h &= g_fmask; if (!g_fk[h]) { g_fk[h] = key; g_fv[h] = tables[t].addrs[k]; break; } if (g_fk[h] == key) break; }
        }
}
static uint64_t fmap_get(uint64_t key) {
    for (uint64_t h = (key * 0x9e3779b97f4a7c15ull) >> 20;; h++) { h &= g_fmask; if (!g_fk[h]) return 0; if (g_fk[h] == key) return g_fv[h]; }
}
static uint64_t gfn_end(uint64_t a) {  // the next table address (function end; fragments count as functions)
    for (int t = 0; t < ntables; t++) {
        FnTable *ft = &tables[t];
        if (a < ft->lo || a > ft->hi) continue;
        uint64_t lo = 0, hi = ft->count;
        while (lo < hi) { uint64_t mid = (lo + hi) / 2; if (ft->addrs[mid] <= a) lo = mid + 1; else hi = mid; }
        return lo < ft->count ? ft->addrs[lo] : a + 4;
    }
    return a + 4;
}
// static facts of a guest function (its own words): bits + instruction count
enum { F_CALL = 1, F_LOOP = 2, F_OUT = 4, F_LR = 8, F_SPX = 16, F_VARF = 32, F_SVC = 64, F_BLR = 128 };  // (setjmp names: attr.sh, from a names file)
static int census_lr_reader(uint32_t w) {  // glgen gen.cpp census() lr_reader, same encodings
    const unsigned rd = w & 31, rn = (w >> 5) & 31, rm = (w >> 16) & 31, rt2 = (w >> 10) & 31;
    if ((w & 0xFF000000u) == 0xAA000000u && rm == 30) return 1;
    if ((w & 0x9F000000u) == 0x91000000u && rn == 30) return 1;
    if ((w & 0x9F000000u) == 0x8B000000u && (rn == 30 || rm == 30)) return 1;
    if ((w & 0x9F000000u) == 0x8A000000u && (rn == 30 || rm == 30)) return 1;
    if ((w & 0xFFC00000u) == 0xF9000000u && rd == 30 && rn != 31) return 1;
    if ((w & 0xFFE00C00u) == 0xF8000000u && rd == 30 && rn != 31) return 1;
    if (((w & 0xFFC00000u) == 0xA9000000u || (w & 0xFFC00000u) == 0xA9800000u || (w & 0xFFC00000u) == 0xA8800000u) &&
        (rd == 30 || rt2 == 30) && rn != 31) return 1;
    if ((w & 0xFFFFFC1Fu) == 0xD61F0000u && rn == 30) return 1;
    if ((w & 0xFFFFFC1Fu) == 0xD63F0000u && rn == 30) return 1;
    if ((w & 0x7F000000u) == 0x34000000u && rd == 30 && (w >> 31)) return 1;
    return 0;
}
static int64_t sext(uint64_t v, int bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }
static uint32_t gfacts(uint64_t a, uint32_t *nins) {
    uint64_t e = gfn_end(a);
    uint32_t f = 0;
    if (e - a > 4 * 4096) e = a + 4 * 4096;
    *nins = (uint32_t)((e - a) / 4);
    for (uint64_t p = a; p < e; p += 4) {
        uint32_t w = *(const uint32_t *)p;
        const unsigned rd = w & 31, rn = (w >> 5) & 31;
        int64_t tgt = -1;
        if ((w & 0xFC000000u) == 0x94000000u) f |= F_CALL;                                     // bl
        else if ((w & 0xFFFFFC1Fu) == 0xD63F0000u) f |= F_CALL | F_BLR;                        // blr
        else if ((w & 0xFFE0001Fu) == 0xD4000001u) f |= F_SVC;                                 // svc
        else if ((w & 0xFFFFFC1Fu) == 0xD61F0000u) f |= F_OUT;                                 // br (not ret)
        else if ((w & 0xFC000000u) == 0x14000000u) tgt = (int64_t)p + sext(w & 0x3ffffff, 26) * 4;     // b
        else if ((w & 0xFF000010u) == 0x54000000u) tgt = (int64_t)p + sext((w >> 5) & 0x7ffff, 19) * 4;  // b.cond
        else if ((w & 0x7E000000u) == 0x34000000u) tgt = (int64_t)p + sext((w >> 5) & 0x7ffff, 19) * 4;  // cbz/cbnz
        else if ((w & 0x7E000000u) == 0x36000000u) tgt = (int64_t)p + sext((w >> 5) & 0x3fff, 14) * 4;   // tbz/tbnz
        if (tgt >= 0) { if ((uint64_t)tgt < a || (uint64_t)tgt >= e) f |= F_OUT; else if ((uint64_t)tgt <= p) f |= F_LOOP; }
        if (census_lr_reader(w)) f |= F_LR;
        if ((w & 0xBF800000u) == 0x91000000u && rn == 31 && rd != 31 && rd != 29) f |= F_SPX;
        if (((w & 0xFFE0001Fu) == 0xCB20001Fu || (w & 0xFFE0001Fu) == 0x8B20001Fu) && rn == 31) f |= F_VARF;
        if ((w & 0xFFFFFC1Fu) == 0x9100001Fu && rn != 31) f |= F_VARF;
    }
    return f;
}

// ---- per-trace state
enum { C_CPU, C_GATE, C_HS, C_RT, C_N };  // edge classes (ld, st each)
typedef struct { uint64_t gaddr; int kind, seg, prev_edge; uint32_t pst[C_N], pld_hs, pld_rt; } Inv;
typedef struct { uint64_t ret; int inv_at_call, first_inv; } Shadow;
typedef struct { uint64_t gaddr; int kind; uint64_t calls, ld[C_N], st[C_N]; } EdgeAcc;
#define MAXINV (1 << 20)
static Inv *g_inv; static int g_ninv;
static Shadow g_sh[4096]; static int g_nsh;
static EdgeAcc g_ea[8192]; static int g_nea;
static int *g_inv_ea;  // invocation -> edge accumulator index
enum { K_ROOT, K_DIRECT, K_TAIL, K_INDIRECT };
static const char *kname[] = {"ROOT", "DIRECT", "TAIL", "INDIRECT"};
static int ea_of(uint64_t gaddr, int kind) {
    for (int i = 0; i < g_nea; i++) if (g_ea[i].gaddr == gaddr && g_ea[i].kind == kind) return i;
    if (g_nea >= 8192) { fprintf(stderr, "trace: edge table full\n"); exit(2); }
    g_ea[g_nea] = (EdgeAcc){.gaddr = gaddr, .kind = kind};
    return g_nea++;
}
static void charge(int inv, int cls, int st, uint64_t n) { if (inv < 0 || !n) return; EdgeAcc *e = &g_ea[g_inv_ea[inv]]; if (st) e->st[cls] += n; else e->ld[cls] += n; }
// an event in invocation `cur`: its pending stores go to `next_edge`; host-stack loads pending since the last event go
// to the previous edge (or to its own at the exit)
static void flush(int cur, int next_edge, int exit) {
    Inv *v = &g_inv[cur];
    for (int k = 0; k < C_N; k++) {
        int to = next_edge;
        if (k == C_HS && v->seg == 0) to = cur;  // prologue pushes
        charge(to, k, 1, v->pst[k]); v->pst[k] = 0;
    }
    charge(exit ? cur : v->prev_edge, C_HS, 0, v->pld_hs); v->pld_hs = 0;
    charge(next_edge, C_RT, 0, v->pld_rt); v->pld_rt = 0;
}
// totals per region
enum { R_CPU, R_GATE, R_HS, R_RT, R_HD, R_GS, R_GSP, R_GO, R_N };
static const char *rname[] = {"cpu", "gate", "hs", "rt", "hd", "gs", "gsP", "go"};
static uint64_t g_rld[R_N], g_rst[R_N], g_steps, g_br;
static uint64_t g_fck[1 << 16]; static uint32_t g_fcv[1 << 16];
static uint32_t gfacts(uint64_t a, uint32_t *nins);
static uint32_t gfacts_cached(uint64_t a) {
    uint32_t h = (uint32_t)((a * 0x9e3779b97f4a7c15ull) >> 48), n;
    if (g_fck[h] != a) { g_fck[h] = a; g_fcv[h] = gfacts(a, &n); }
    return g_fcv[h];
}

static int ldst_kind(uint32_t w, int *lit) {  // 0 none, 1 load, 2 store, 3 both (LSE atomic)
    *lit = 0;
    if ((w & 0x0A000000u) != 0x08000000u) return 0;
    if ((w & 0x3F000000u) == 0x08000000u) return (w >> 22) & 1 ? 1 : 2;                 // exclusive / ordered
    if ((w & 0x3B000000u) == 0x18000000u) { *lit = 1; return (w >> 30) == 3 && !(w & (1u << 26)) ? 0 : 1; }  // ldr literal (prfm lit: none)
    if ((w & 0x3A000000u) == 0x28000000u) return (w >> 22) & 1 ? 1 : 2;                 // pairs
    if ((w & 0x3B000000u) == 0x38000000u || (w & 0x3B000000u) == 0x39000000u) {        // single register
        unsigned opc = (w >> 22) & 3, size = w >> 30, v = (w >> 26) & 1;
        if (!(w & 0x01000000u) && (w & (1u << 21)) && ((w >> 10) & 3) == 0 && !v) return 3;  // LSE atomic
        if (!v && size == 3 && opc == 2) return 0;                                       // prfm
        return opc == 0 ? 2 : 1;
    }
    if ((w & 0xBF000000u) == 0x0C000000u) return (w >> 22) & 1 ? 1 : 2;                  // simd structures
    return 0;
}

static void trace_case(uint64_t a, GuestFn fn, Cpu *ccp, uint64_t gsp, const char *path) {
    static int init;
    if (!init) {
        init = 1;
        dl_iterate_phdr(phdr_cb, (void *)"_game.so");
        if (!g_sotext_lo) { fprintf(stderr, "trace: game library text not found\n"); exit(2); }
        fmap_build();
        g_inv = calloc(MAXINV, sizeof *g_inv); g_inv_ea = calloc(MAXINV, sizeof *g_inv_ea);
        printf("#T\tcase\troot\tsteps\tbr");
        for (int r = 0; r < R_N; r++) printf("\t%s_ld\t%s_st", rname[r], rname[r]);
        printf("\n#E\tcase\troot\tcallee\tkind\tcalls\tnins\tflags\tcpu_ld\tcpu_st\tgate_ld\tgate_st\ths_ld\ths_st\trt_ld\trt_st\n");
        fflush(stdout);
    }
    pid_t pid = fork();
    if (pid < 0) die("fork");
    if (pid == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        raise(SIGSTOP);
        __asm__ volatile("brk #0x7e0");
        fn(ccp);
        __asm__ volatile("brk #0x7e1");
        _exit(0);
    }
    int st;
    waitpid(pid, &st, 0);  // SIGSTOP
    ptrace(PTRACE_SETOPTIONS, pid, 0, PTRACE_O_EXITKILL);
    ptrace(PTRACE_CONT, pid, 0, 0);
    waitpid(pid, &st, 0);  // brk 0x7e0
    struct user_pt_regs r; struct iovec io = {&r, sizeof r};
    ptrace(PTRACE_GETREGSET, pid, NT_PRSTATUS, &io);
    if (*(uint32_t *)r.pc != 0xD420FC00u) { fprintf(stderr, "trace: not at the start brk (%llx)\n", (unsigned long long)r.pc); kill(pid, 9); waitpid(pid, &st, 0); return; }
    r.pc += 4; ptrace(PTRACE_SETREGSET, pid, NT_PRSTATUS, &io);
    const uint64_t hs_hi = r.sp + 4096, hs_lo = r.sp - (8u << 20);
    const uint64_t cpu_lo = (uint64_t)(uintptr_t)ccp, cpu_hi = cpu_lo + sizeof(Cpu);
    const uint64_t gs_lo = gsp - (1u << 20), gs_hi = gsp + (64u << 10);
    memset(g_rld, 0, sizeof g_rld); memset(g_rst, 0, sizeof g_rst); g_steps = g_br = 0;
    g_ninv = 0; g_nsh = 0; g_nea = 0;
    int cur = -1;
    uint32_t pw = 0; uint64_t ppc = 0; int pin = 0;
    for (;;) {
        if (ptrace(PTRACE_GETREGSET, pid, NT_PRSTATUS, &io)) { fprintf(stderr, "trace: getregs failed\n"); break; }
        uint64_t pc = r.pc;
        uint32_t w = *(const uint32_t *)pc;
        if (w == 0xD420FC20u) break;  // brk 0x7e1: done
        // ---- transition caused by the previous instruction
        int pbl = (pw & 0xFC000000u) == 0x94000000u, pb = (pw & 0xFC000000u) == 0x14000000u;
        int pblr = (pw & 0xFFFFFC1Fu) == 0xD63F0000u, pbr = (pw & 0xFFFFFC1Fu) == 0xD61F0000u, pret = (pw & 0xFFFFFC1Fu) == 0xD65F0000u;
        if (ppc && (pbl || pblr)) {
            if (g_nsh >= 4096) { fprintf(stderr, "trace: shadow overflow\n"); break; }
            g_sh[g_nsh++] = (Shadow){ppc + 4, cur, -1};
        }
        uint64_t ga = (pbl || pb || pblr || pbr || !ppc) ? fmap_get(pc) : 0;
        if (ga) {
            int kind = g_ninv == 0 ? K_ROOT : (pin && pbl) ? K_DIRECT : (pin && pb) ? K_TAIL : K_INDIRECT;
            int tail = !(pbl || pblr) && g_nsh > 0 && g_sh[g_nsh - 1].first_inv >= 0;  // b / br: replaces the frame's invocation
            if (g_ninv >= MAXINV) { fprintf(stderr, "trace: too many invocations\n"); break; }
            int n = g_ninv++;
            g_inv[n] = (Inv){.gaddr = ga, .kind = kind, .seg = 0, .prev_edge = n};
            g_inv_ea[n] = ea_of(ga, kind);
            g_ea[g_inv_ea[n]].calls++;
            if (kind != K_ROOT && cur >= 0) {
                if (tail) flush(cur, n, 1);
                else { flush(cur, n, 0); g_inv[cur].seg++; }
            }
            if (g_nsh > 0 && g_sh[g_nsh - 1].first_inv < 0) g_sh[g_nsh - 1].first_inv = n;
            if (kind == K_ROOT && g_nsh > 0) g_sh[g_nsh - 1].first_inv = n;
            cur = n;
        } else if (ppc && pret) {
            int k = g_nsh - 1;
            while (k >= 0 && g_sh[k].ret != pc) k--;
            if (k >= 0) {
                Shadow s = g_sh[k];
                g_nsh = k;
                if (s.first_inv >= 0) {
                    if (cur >= 0) flush(cur, cur, 1);
                    cur = s.inv_at_call;
                    if (cur >= 0) { g_inv[cur].prev_edge = s.first_inv; g_inv[cur].seg++; }
                }
            }
        }
        // ---- this instruction
        int lit, lk = ldst_kind(w, &lit);
        uint32_t wt = (g_pairw && (w & 0x3A000000u) == 0x28000000u) ? 2 : 1;  // NVL_TRACE_PAIRS: a pair = two accesses
        int in = pc >= g_sotext_lo && pc < g_sotext_hi;
        g_steps++;
        if ((w & 0x7C000000u) == 0x14000000u || (w & 0xFE000000u) == 0xD6000000u || (w & 0xFF000010u) == 0x54000000u ||
            (w & 0x7E000000u) == 0x34000000u || (w & 0x7E000000u) == 0x36000000u) g_br++;
        if (lk) {
            unsigned rn = (w >> 5) & 31;
            uint64_t base = lit ? pc : rn == 31 ? r.sp : r.regs[rn];
            int reg, cls;
            if (!in) reg = R_RT, cls = C_RT;
            else if (lit || (base >= g_so_lo && base < g_so_hi)) reg = R_HD, cls = C_RT;
            else if (base >= cpu_lo && base < cpu_hi) {
                int gate = base - cpu_lo == 344;
                if (!gate && (w & 0x3B000000u) == 0x39000000u) {  // unsigned offset form: base + scaled imm12
                    unsigned sz = w >> 30; uint64_t off = (uint64_t)((w >> 10) & 0xfff) << sz;
                    if (((w >> 26) & 1) && ((w >> 23) & 1)) off = (uint64_t)((w >> 10) & 0xfff) << 4;  // q register
                    gate = base + off == cpu_lo + 344;
                }
                reg = gate ? R_GATE : R_CPU; cls = gate ? C_GATE : C_CPU;
            }
            else if (base >= hs_lo && base < hs_hi) reg = R_HS, cls = C_HS;
            else if (base >= gs_lo && base < gs_hi) { reg = (cur >= 0 && !(gfacts_cached(g_inv[cur].gaddr) & (F_SPX | F_VARF))) ? R_GSP : R_GS; cls = -1; }
            else reg = R_GO, cls = -1;
            if (lk & 1) g_rld[reg] += wt;
            if (lk & 2) g_rst[reg] += wt;
            if (cls >= 0 && cur >= 0) {
                Inv *v = &g_inv[cur];
                if (lk & 2) v->pst[cls] += wt;
                if (lk & 1) {
                    if (cls == C_HS) v->pld_hs += wt;
                    else if (cls == C_RT) v->pld_rt += wt;  // runtime / host-data loads: charged to the next event, like stores
                    else charge(v->prev_edge, cls, 0, wt);
                }
            }
        }
        pw = w; ppc = pc; pin = in;
        if (ptrace(PTRACE_SINGLESTEP, pid, 0, 0)) { fprintf(stderr, "trace: step failed\n"); break; }
        waitpid(pid, &st, 0);
        if (!WIFSTOPPED(st)) { fprintf(stderr, "trace: child gone (%x)\n", st); pid = 0; break; }
        if (WSTOPSIG(st) != SIGTRAP) { fprintf(stderr, "trace: signal %d at %llx\n", WSTOPSIG(st), (unsigned long long)r.pc); break; }
    }
    if (pid) { kill(pid, 9); waitpid(pid, &st, 0); }
    const char *cs = strrchr(path, '/'); cs = cs ? cs + 1 : path;
    printf("T\t%s\t%llx\t%llu\t%llu", cs, (unsigned long long)a, (unsigned long long)g_steps, (unsigned long long)g_br);
    for (int k = 0; k < R_N; k++) printf("\t%llu\t%llu", (unsigned long long)g_rld[k], (unsigned long long)g_rst[k]);
    printf("\n");
    for (int i = 0; i < g_nea; i++) {
        EdgeAcc *e = &g_ea[i];
        uint32_t nins, f = gfacts(e->gaddr, &nins);
        printf("E\t%s\t%llx\t%llx\t%s\t%llu\t%u\t%u", cs, (unsigned long long)a, (unsigned long long)e->gaddr, kname[e->kind], (unsigned long long)e->calls, nins, f);
        for (int k = 0; k < C_N; k++) printf("\t%llu\t%llu", (unsigned long long)e->ld[k], (unsigned long long)e->st[k]);
        printf("\n");
    }
    fflush(stdout);
}
