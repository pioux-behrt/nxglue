// guestlifter/rt/sampler_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13): the sampling
// profiler (design L2, research/lifter-codegen-design-20261125.md section 10). No code in the lifted functions:
// every host thread that runs guest code (the gate list, rt/fnprof_impl.h) gets a sampler of its own, the hardware
// cycle counter through perf_event_open, or a CPU-time timer when perf events are blocked (perf_event_paranoid, no
// PMU, a container). Each sample's host PC goes into that thread's lock-free ring (the signal handler is the one
// producer; nothing allocates in it); a drain thread folds the rings into a PC count table. The report resolves the
// PCs through the game code library's own symbol table (the f_<guest addr> functions the lifter generated, built
// with the library and never committed) and writes the top functions plus a raw PC file.
// Off by default; when off nothing runs (one test of a static flag when a thread first runs guest code).
// Env only, in the lifter runtime's own namespace (GL_*, like GL_FP_COUNT_OUT; not a port <PFX>_ knob):
//   GL_PROF_SAMPLE=1 | <from>:<to>    sample the whole run | presented frames from..to
//   GL_PROF_SAMPLE_MODE=auto|perf|timer    (auto: perf, else timer)
//   GL_PROF_SAMPLE_PERIOD=<cycles>   perf period (default 2000000, ~1 kHz at 2 GHz)
//   GL_PROF_SAMPLE_HZ=<n>            timer rate in thread CPU time (default 1000)
//   GL_PROF_SAMPLE_OUT=<path>        report path (default build/profsample.txt; raw PCs in <path>.raw)
//   GL_PROF_SAMPLE_TOP=<n>           report rows (default 50; the log gets the first 10)
//   GL_PROF_SAMPLE_EVERY=<s>         rewrite the report + raw file every <s> seconds while recording (default 5, 0 = at
//                                    exit only); also at exit. A game killed by a bench or a crash still leaves the last one.
// SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_SAMPLER_IMPL_)
#define GUESTLIFTER_RT_SAMPLER_IMPL_
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef GL_SAMP_STANDALONE  // (tests/sampler: the unit test brings its own LOG)
#include "rt.h"
#endif
// the knob <name> (GL_PROF_SAMPLE...): environment only
static const char *gl_samp_env(const char *suffix) {
    char n[64];
    snprintf(n, sizeof n, "GL_%s", suffix);
    return getenv(n);
}

// ---- the ring: one per sampled thread; the thread's signal handler writes, the drain thread reads (SPSC)
#define GL_SAMP_RING (1u << 14)  // (16384 PCs: 16 s at 1 kHz between drains of 50 ms)
#define GL_SAMP_THREADS 256
typedef struct {
    _Atomic uint32_t head, tail;  // (head: producer, tail: consumer)
    _Atomic uint64_t dropped;
    int fd;          // perf event fd, or -1
    int used;        // (slot taken; slots are never reused: a late sample of a gone thread still lands)
    void *timer;     // (timer_t of the fallback; NULL with perf)
    uint64_t pc[GL_SAMP_RING];
} GlSampRing;
static inline int gl_samp_push(GlSampRing *r, uint64_t pc) {  // (async-signal-safe)
    uint32_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_acquire);
    if (h - t >= GL_SAMP_RING) { atomic_fetch_add_explicit(&r->dropped, 1, memory_order_relaxed); return 0; }
    r->pc[h & (GL_SAMP_RING - 1)] = pc;
    atomic_store_explicit(&r->head, h + 1, memory_order_release);
    return 1;
}
static inline int gl_samp_pop(GlSampRing *r, uint64_t *pc) {
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    uint32_t h = atomic_load_explicit(&r->head, memory_order_acquire);
    if (t == h) return 0;
    *pc = r->pc[t & (GL_SAMP_RING - 1)];
    atomic_store_explicit(&r->tail, t + 1, memory_order_release);
    return 1;
}

// ---- the count table: host PC -> samples (open addressing; consumer side only, under gl_samp_mu)
#define GL_SAMP_TAB (1u << 20)
typedef struct { uint64_t pc, n; } GlSampCount;
static GlSampCount *gl_samp_tab;  // (allocated when the sampler starts, never on a hot path)
static uint64_t gl_samp_total, gl_samp_tabfull, gl_samp_distinct;
static void gl_samp_count(uint64_t pc, uint64_t n) {
    uint64_t h = (pc * 0x9E3779B97F4A7C15ull) >> 44;  // (20 bits)
    for (uint32_t i = 0; i < 64; i++) {
        GlSampCount *e = &gl_samp_tab[(h + i) & (GL_SAMP_TAB - 1)];
        if (e->pc == pc) { e->n += n; gl_samp_total += n; return; }
        if (!e->pc) { e->pc = pc, e->n = n; gl_samp_total += n; gl_samp_distinct++; return; }
    }
    gl_samp_tabfull += n, gl_samp_total += n;
}

// ---- symbols: a sorted function table per loaded object, read from its ELF file (.symtab, else .dynsym)
typedef struct { uint64_t lo, hi; uint32_t name; } GlSampSym;
typedef struct {
    char path[512];
    uint64_t base, lo, hi;  // (load bias; the object's mapped range)
    GlSampSym *sym; size_t nsym;
    char *str;              // (a copy of the string table)
    int loaded;
    int fix_base;           // (base holds the offset-0 mapping: subtract the lowest PT_LOAD address on load)
} GlSampObj;
static int gl_samp_symcmp(const void *a, const void *b) {
    uint64_t x = ((const GlSampSym *)a)->lo, y = ((const GlSampSym *)b)->lo;
    return x < y ? -1 : x > y;
}
#if defined(__linux__) || defined(GL_SAMP_STANDALONE)
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
// reads the object's function symbols (STT_FUNC, size > 0); 0 on success. The values are link addresses: a PC
// resolves at pc - base.
static int gl_samp_load_syms(GlSampObj *o) {
    o->loaded = 1;
    int fd = open(o->path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(Elf64_Ehdr)) { close(fd); return -1; }
    const uint8_t *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return -1;
    size_t sz = (size_t)st.st_size;
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)m;
    int rc = -1;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 || !eh->e_shoff ||
        eh->e_shoff + (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr) > sz)
        goto out;
    if (o->base == UINT64_MAX) o->base = 0;  // (no offset-0 mapping seen: the test's direct form)
    else if (eh->e_phoff && eh->e_phoff + (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) <= sz && o->fix_base) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(m + eh->e_phoff);
        uint64_t lv = UINT64_MAX;
        for (int i = 0; i < eh->e_phnum; i++)
            if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr < lv) lv = ph[i].p_vaddr & ~(uint64_t)0xfff;
        if (lv != UINT64_MAX) o->base -= lv;
    }
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(m + eh->e_shoff);
    for (int want = SHT_SYMTAB; want && rc; want = want == SHT_SYMTAB ? SHT_DYNSYM : 0)
        for (int i = 0; i < eh->e_shnum; i++) {
            if (sh[i].sh_type != (uint32_t)want || sh[i].sh_link >= eh->e_shnum) continue;
            const Elf64_Shdr *ss = &sh[sh[i].sh_link];
            if (sh[i].sh_offset + sh[i].sh_size > sz || ss->sh_offset + ss->sh_size > sz || !sh[i].sh_entsize) continue;
            const Elf64_Sym *s = (const Elf64_Sym *)(m + sh[i].sh_offset);
            size_t n = sh[i].sh_size / sizeof(Elf64_Sym), k = 0;
            for (size_t j = 0; j < n; j++)
                if (ELF64_ST_TYPE(s[j].st_info) == STT_FUNC && s[j].st_size && s[j].st_shndx != SHN_UNDEF) k++;
            if (!k) continue;
            o->sym = malloc(k * sizeof *o->sym);
            o->str = malloc(ss->sh_size + 1);
            if (!o->sym || !o->str) { free(o->sym), free(o->str), o->sym = NULL, o->str = NULL; continue; }
            memcpy(o->str, m + ss->sh_offset, ss->sh_size);
            o->str[ss->sh_size] = 0;
            k = 0;
            for (size_t j = 0; j < n; j++)
                if (ELF64_ST_TYPE(s[j].st_info) == STT_FUNC && s[j].st_size && s[j].st_shndx != SHN_UNDEF &&
                    s[j].st_name < ss->sh_size)
                    o->sym[k++] = (GlSampSym){s[j].st_value, s[j].st_value + s[j].st_size, s[j].st_name};
            o->nsym = k;
            qsort(o->sym, k, sizeof *o->sym, gl_samp_symcmp);
            rc = 0;
            break;
        }
out:
    munmap((void *)m, sz);
    return rc;
}
#endif
// the function holding link address a (NULL: none)
static const char *gl_samp_find(const GlSampObj *o, uint64_t a) {
    size_t lo = 0, hi = o->nsym;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (o->sym[mid].lo <= a) lo = mid + 1; else hi = mid;
    }
    if (!lo || a >= o->sym[lo - 1].hi) return NULL;
    return o->str + o->sym[lo - 1].name;
}

// ---- the report rows: one per function (guest f_<addr>, another named host function, or <object>+?)
typedef struct { char name[160]; uint64_t n; } GlSampRow;
static int gl_samp_rowcmp(const void *a, const void *b) {
    uint64_t x = ((const GlSampRow *)a)->n, y = ((const GlSampRow *)b)->n;
    return x < y ? 1 : x > y ? -1 : strcmp(((const GlSampRow *)a)->name, ((const GlSampRow *)b)->name);
}
static const char *gl_samp_base(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
// the row name of a PC: "f_<hex>" (a lifted guest function), "<sym> [<object>]", "<object>+?" or "?"
static void gl_samp_label(GlSampObj *objs, int nobj, uint64_t pc, char *out, size_t cap) {
    static int last;
    for (int k = 0; k < nobj; k++) {
        int i = (last + k) % nobj;
        GlSampObj *o = &objs[i];
        if (pc < o->lo || pc >= o->hi) continue;
        last = i;
#if defined(__linux__) || defined(GL_SAMP_STANDALONE)
        if (!o->loaded) gl_samp_load_syms(o);
#endif
        const char *s = o->nsym ? gl_samp_find(o, pc - o->base) : NULL;
        if (s && s[0] == 'f' && s[1] == '_') snprintf(out, cap, "%s", s);
        else if (s) snprintf(out, cap, "%.100s [%.50s]", s, gl_samp_base(o->path));
        else snprintf(out, cap, "%.100s+?", gl_samp_base(o->path));
        return;
    }
    snprintf(out, cap, "?");
}
static int gl_samp_namecmp(const void *a, const void *b) { return strcmp(((const GlSampRow *)a)->name, ((const GlSampRow *)b)->name); }
// folds the count table into rows (one per function, most samples first); returns the row count (rows: malloc'd,
// the caller frees). One label per PC, sorted by name, equal names merged: O(n log n) in the distinct PCs.
static size_t gl_samp_rows(GlSampObj *objs, int nobj, GlSampRow **rows_out) {
    GlSampRow *rows = malloc(sizeof *rows * (gl_samp_distinct + 1));
    size_t n = 0;
    *rows_out = rows;
    if (!rows) return 0;
    for (uint32_t i = 0; i < GL_SAMP_TAB && n <= gl_samp_distinct; i++) {
        if (!gl_samp_tab[i].pc) continue;
        gl_samp_label(objs, nobj, gl_samp_tab[i].pc, rows[n].name, sizeof rows[n].name);
        rows[n++].n = gl_samp_tab[i].n;
    }
    qsort(rows, n, sizeof *rows, gl_samp_namecmp);
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        if (m && !strcmp(rows[m - 1].name, rows[i].name)) { rows[m - 1].n += rows[i].n; continue; }
        if (m != i) rows[m] = rows[i];
        m++;
    }
    qsort(rows, m, sizeof *rows, gl_samp_rowcmp);
    return m;
}

#if defined(__linux__) && !defined(GL_SAMP_STANDALONE)
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#if __has_include(<linux/perf_event.h>)
#include <linux/perf_event.h>
#define GL_SAMP_HAVE_PERF 1
#endif
#ifndef F_SETSIG
#define F_SETSIG 10
#endif
#ifndef F_SETOWN_EX
#define F_SETOWN_EX 15
#endif
#ifndef SIGEV_THREAD_ID
#define SIGEV_THREAD_ID 4
#endif
struct gl_samp_owner { int type; int pid; };  // (= struct f_owner_ex; type 0 = F_OWNER_TID)

static GlSampRing *gl_samp_rings;
static _Atomic int gl_samp_nring;
static _Atomic int gl_samp_state;    // 0 not read yet, 1 off, 2 on (set once, at the end of gl_samp_init)
static int gl_samp_mode_perf;        // (the mode the first thread got: 1 perf, 0 timer)
static _Atomic int gl_samp_rec;      // recording now (window)
static int gl_samp_reported;
static long gl_samp_from = -1, gl_samp_to = -1;
static uint64_t gl_samp_period = 2000000;
static int gl_samp_hz = 1000, gl_samp_top = 50, gl_samp_want = 0, gl_samp_every = 5;  // (want: 0 auto, 1 perf, 2 timer)
static pthread_mutex_t gl_samp_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread int gl_samp_slot = -1;

static void gl_samp_sig(int sig, siginfo_t *si, void *ucv) {
    (void)sig;
    int e = errno;
    int s = gl_samp_slot;
    if (s >= 0) {
        GlSampRing *r = &gl_samp_rings[s];
        if (atomic_load_explicit(&gl_samp_rec, memory_order_relaxed)) {
            ucontext_t *uc = ucv;
#if defined(__x86_64__)
            uint64_t pc = (uint64_t)uc->uc_mcontext.gregs[16];  // (REG_RIP)
#elif defined(__aarch64__)
            uint64_t pc = (uint64_t)uc->uc_mcontext.pc;
#else
            uint64_t pc = 0; (void)uc;
#endif
            if (pc) gl_samp_push(r, pc);
        }
#ifdef GL_SAMP_HAVE_PERF
        if (r->fd >= 0 && si && si->si_fd == r->fd) ioctl(r->fd, PERF_EVENT_IOC_REFRESH, 1);
#else
        (void)si;
#endif
    }
    errno = e;
}

static void gl_samp_report(const char *why);
static void gl_samp_drain(void) {  // (under gl_samp_mu)
    int n = atomic_load(&gl_samp_nring);
    for (int i = 0; i < n; i++) {
        uint64_t pc;
        while (gl_samp_pop(&gl_samp_rings[i], &pc)) gl_samp_count(pc, 1);
    }
}
static void *gl_samp_drainer(void *arg) {
    (void)arg;
    sigset_t m;
    sigemptyset(&m), sigaddset(&m, SIGPROF);
    pthread_sigmask(SIG_BLOCK, &m, NULL);
    for (long tick = 1;; tick++) {
        struct timespec ts = {0, 50 * 1000 * 1000};
        nanosleep(&ts, NULL);
        pthread_mutex_lock(&gl_samp_mu);
        gl_samp_drain();
        pthread_mutex_unlock(&gl_samp_mu);
        // the periodic report (a bench kills the game: the exit report would never run); only while recording
        if (gl_samp_every > 0 && tick % (gl_samp_every * 20L) == 0 && atomic_load(&gl_samp_rec) && !gl_samp_reported)
            gl_samp_report("periodic");
    }
    return NULL;
}

typedef struct { GlSampObj *o; int n, cap; } GlSampObjs;
// one entry per /proc/self/maps line (never merged across lines: a device file mapped many times, e.g. /dev/dri, would
// otherwise span the guest object). base = the offset-0 mapping of that file minus the object lowest PT_LOAD address
// (gl_samp_load_syms). Only executable file lines (not /dev/) get a symbol table; device lines and
// anonymous/[heap]/[stack] lines are labelled by their own line. Anonymous non-executable lines are skipped.
static void gl_samp_parse(FILE *f, GlSampObjs *v) {
    char line[1024];
    while (f && fgets(line, sizeof line, f)) {
        unsigned long long lo, hi, off;
        char perm[8], path[sizeof ((GlSampObj *)0)->path];
        path[0] = 0;
        if (sscanf(line, "%llx-%llx %7s %llx %*s %*s %511[^\n]", &lo, &hi, perm, &off, path) < 4) continue;
        int exec = strchr(perm, 0x78) != NULL;
        if (!path[0]) { if (!exec) continue; snprintf(path, sizeof path, "[anon]"); }
        if (v->n == v->cap) continue;
        GlSampObj *o = &v->o[v->n++];
        memset(o, 0, sizeof *o);
        snprintf(o->path, sizeof o->path, "%s", path);
        o->lo = lo, o->hi = hi, o->base = UINT64_MAX;
        if (path[0] != 0x2f || !strncmp(path, "/dev/", 5)) { o->loaded = 1; continue; }  // (device, [anon], [heap]: own line, no symbols)
        for (int i = 0; i < v->n - 1; i++)
            if (v->o[i].fix_base && !strcmp(v->o[i].path, path)) { o->base = v->o[i].base; break; }
        if (off == 0 && o->base == UINT64_MAX) o->base = lo;
        o->fix_base = o->base != UINT64_MAX;
        if (!exec) o->loaded = 1;  // (a data segment: named by its object, no symbol read)
    }
}
static void gl_samp_maps(GlSampObjs *v) {
    FILE *f = fopen("/proc/self/maps", "r");
    gl_samp_parse(f, v);
    if (f) fclose(f);
}

static void gl_samp_report(const char *why) {
    pthread_mutex_lock(&gl_samp_mu);
    gl_samp_drain();
    uint64_t dropped = 0;
    int nr = atomic_load(&gl_samp_nring);
    for (int i = 0; i < nr; i++) dropped += atomic_load(&gl_samp_rings[i].dropped);
    GlSampObjs v = {calloc(4096, sizeof(GlSampObj)), 0, 4096};
    if (v.o) gl_samp_maps(&v);
    GlSampRow *rows = NULL;
    size_t n = v.o ? gl_samp_rows(v.o, v.n, &rows) : 0;
    const char *out = gl_samp_env("PROF_SAMPLE_OUT") ? gl_samp_env("PROF_SAMPLE_OUT") : "build/profsample.txt";
    char raw[600], tmp[620];
    int quiet = !strcmp(why, "periodic");  // (the periodic rewrite: no log lines; each file is written aside and renamed, so a kill leaves a whole file)
    snprintf(raw, sizeof raw, "%s.raw", out);
    snprintf(tmp, sizeof tmp, "%s.tmp", out);
    uint64_t guest = 0;
    for (size_t i = 0; i < n; i++)
        if (rows[i].name[0] == 'f' && rows[i].name[1] == '_') guest += rows[i].n;
    double tot = gl_samp_total ? (double)gl_samp_total : 1.0;
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "# sampler %s, %d thread(s), %llu samples (%llu dropped, %llu past the table), guest code %.1f%%; %s\n",
                gl_samp_mode_perf ? "perf cycles" : "timer cpu-time", nr, (unsigned long long)gl_samp_total,
                (unsigned long long)dropped, (unsigned long long)gl_samp_tabfull, 100.0 * (double)guest / tot, why);
        fprintf(f, "# share%%\tsamples\tfunction (f_<guest addr> = lifted guest function)\n");
        for (size_t i = 0; i < n && (int)i < gl_samp_top; i++)
            fprintf(f, "%.2f\t%llu\t%s\n", 100.0 * (double)rows[i].n / tot, (unsigned long long)rows[i].n, rows[i].name);
        fclose(f);
        if (rename(tmp, out)) f = NULL;
    }
    char rtmp[640];
    snprintf(rtmp, sizeof rtmp, "%s.tmp", raw);
    FILE *r = fopen(rtmp, "w");  // (raw: object, offset from its load base, samples; for a later resolve)
    if (r) {
        for (uint32_t i = 0; i < GL_SAMP_TAB; i++) {
            if (!gl_samp_tab[i].pc) continue;
            const GlSampObj *o = NULL;
            for (int j = 0; j < v.n; j++)
                if (gl_samp_tab[i].pc >= v.o[j].lo && gl_samp_tab[i].pc < v.o[j].hi) { o = &v.o[j]; break; }
            fprintf(r, "%s\t%llx\t%llu\n", o ? gl_samp_base(o->path) : "?",
                    (unsigned long long)(o ? gl_samp_tab[i].pc - (o->base == UINT64_MAX ? o->lo : o->base) : gl_samp_tab[i].pc), (unsigned long long)gl_samp_tab[i].n);
        }
        fclose(r);
        if (rename(rtmp, raw)) unlink(rtmp);
    }
    if (!quiet) LOG("[prof] sampler %s: %llu samples, %d thread(s), %llu dropped, guest code %.1f%%, %zu functions; written %s (%s)\n",
        gl_samp_mode_perf ? "perf" : "timer", (unsigned long long)gl_samp_total, nr, (unsigned long long)dropped,
        100.0 * (double)guest / tot, n, f ? out : "(open failed)", why);
    for (size_t i = 0; i < n && i < 10 && !quiet; i++)
        LOG("[prof] %5.2f%% %s\n", 100.0 * (double)rows[i].n / tot, rows[i].name);
    free(rows);
    for (int i = 0; v.o && i < v.n; i++) free(v.o[i].sym), free(v.o[i].str);
    free(v.o);
    pthread_mutex_unlock(&gl_samp_mu);
}
static void gl_samp_atexit(void) {
    if (gl_samp_state == 2 && !gl_samp_reported && atomic_load(&gl_samp_rec)) {
        atomic_store(&gl_samp_rec, 0);
        gl_samp_reported = 1;
        gl_samp_report("at exit");
    }
}

static long gl_samp_num(const char *k, long def) {
    const char *e = gl_samp_env(k);
    return e && *e ? strtol(e, NULL, 0) : def;
}
// once, from the first thread that runs guest code: reads the knobs; allocates the rings and the table
static int gl_samp_init_(void);
static void gl_samp_init(void) { atomic_store(&gl_samp_state, gl_samp_init_()); }
static int gl_samp_init_(void) {
    const char *e = gl_samp_env("PROF_SAMPLE");
    if (!e || !*e || !strcmp(e, "0")) return 1;
    if (strchr(e, ':')) {
        if (sscanf(e, "%ld:%ld", &gl_samp_from, &gl_samp_to) != 2 || gl_samp_to <= gl_samp_from) {
            LOG("[prof] sampler: GL_PROF_SAMPLE=%s: want 1 or <from>:<to> (frames); off\n", e);
            return 1;
        }
    }
    const char *m = gl_samp_env("PROF_SAMPLE_MODE");
    gl_samp_want = m && !strcmp(m, "perf") ? 1 : m && !strcmp(m, "timer") ? 2 : 0;
    long p = gl_samp_num("PROF_SAMPLE_PERIOD", 2000000);
    gl_samp_period = p >= 10000 ? (uint64_t)p : 10000;
    long hz = gl_samp_num("PROF_SAMPLE_HZ", 1000);
    gl_samp_hz = hz >= 1 && hz <= 100000 ? (int)hz : 1000;
    long top = gl_samp_num("PROF_SAMPLE_TOP", 50);
    long ev = gl_samp_num("PROF_SAMPLE_EVERY", 5);
    gl_samp_every = ev >= 0 && ev <= 3600 ? (int)ev : 5;
    gl_samp_top = top > 0 ? (int)top : 50;
    gl_samp_rings = mmap(NULL, sizeof(GlSampRing) * GL_SAMP_THREADS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    gl_samp_tab = mmap(NULL, sizeof(GlSampCount) * GL_SAMP_TAB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (gl_samp_rings == MAP_FAILED || gl_samp_tab == MAP_FAILED) { LOG("[prof] sampler: no memory; off\n"); return 1; }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = gl_samp_sig;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGPROF, &sa, NULL)) { LOG("[prof] sampler: sigaction failed; off\n"); return 1; }
    pthread_t t;
    if (pthread_create(&t, NULL, gl_samp_drainer, NULL)) { LOG("[prof] sampler: no drain thread; off\n"); return 1; }
    pthread_detach(t);
    atexit(gl_samp_atexit);
    if (gl_samp_from < 0) atomic_store(&gl_samp_rec, 1);
    return 2;
}

#ifdef GL_SAMP_HAVE_PERF
static int gl_samp_perf_open(int tid, int *err) {
    struct perf_event_attr a;
    memset(&a, 0, sizeof a);
    a.size = sizeof a;
    a.type = PERF_TYPE_HARDWARE;
    a.config = PERF_COUNT_HW_CPU_CYCLES;
    a.sample_period = gl_samp_period;
    a.exclude_kernel = 1, a.exclude_hv = 1;
    a.disabled = 1;
    a.wakeup_events = 1;
    int fd = (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
    if (fd < 0) { *err = errno; return -1; }
    struct gl_samp_owner ow = {0, tid};
    if (fcntl(fd, F_SETFD, FD_CLOEXEC) || fcntl(fd, F_SETFL, O_ASYNC) || fcntl(fd, F_SETSIG, SIGPROF) ||
        fcntl(fd, F_SETOWN_EX, &ow)) {
        *err = errno;
        close(fd);
        return -1;
    }
    return fd;
}
#endif
static int gl_samp_timer_open(GlSampRing *r, int tid, int *err) {
    struct sigevent sev;
    memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_THREAD_ID;
    sev.sigev_signo = SIGPROF;
#ifdef sigev_notify_thread_id
    sev.sigev_notify_thread_id = tid;
#else
    sev._sigev_un._tid = tid;
#endif
    timer_t t;
    if (timer_create(CLOCK_THREAD_CPUTIME_ID, &sev, &t)) { *err = errno; return -1; }
    long ns = 1000000000L / gl_samp_hz;
    struct itimerspec it = {{ns / 1000000000L, ns % 1000000000L}, {ns / 1000000000L, ns % 1000000000L}};
    if (timer_settime(t, 0, &it, NULL)) { *err = errno; timer_delete(t); return -1; }
    r->timer = (void *)t;
    return 0;
}

// the calling thread starts running guest code (rt/fnprof_impl.h gl_gate_set, outside the gate lock)
static void gl_samp_thread_on(void) {
    if (__builtin_expect(atomic_load_explicit(&gl_samp_state, memory_order_acquire) == 1, 1)) return;
    pthread_mutex_lock(&gl_samp_mu);
    if (!gl_samp_state) gl_samp_init();
    if (gl_samp_state != 2 || gl_samp_slot >= 0) { pthread_mutex_unlock(&gl_samp_mu); return; }
    int s = atomic_load(&gl_samp_nring);
    if (s >= GL_SAMP_THREADS) {
        static int warned;
        if (!warned++) LOG("[prof] sampler: more than %d threads; the rest are not sampled\n", GL_SAMP_THREADS);
        pthread_mutex_unlock(&gl_samp_mu);
        return;
    }
    GlSampRing *r = &gl_samp_rings[s];
    r->fd = -1, r->used = 1, r->timer = NULL;
    int tid = (int)syscall(SYS_gettid), perr = 0, terr = 0, ok = 0, perf = 0;
#ifdef GL_SAMP_HAVE_PERF
    if (gl_samp_want != 2) {
        int fd = gl_samp_perf_open(tid, &perr);
        if (fd >= 0) r->fd = fd, ok = perf = 1;
    }
#else
    perr = ENOSYS;
#endif
    if (!ok && gl_samp_want != 1 && !gl_samp_timer_open(r, tid, &terr)) ok = 1;
    if (!ok) {
        LOG("[prof] sampler: thread %d not sampled (perf_event_open: %s; timer: %s)\n", tid, strerror(perr),
            gl_samp_want == 1 ? "not tried (GL_PROF_SAMPLE_MODE=perf)" : strerror(terr));
        r->used = 0;
        pthread_mutex_unlock(&gl_samp_mu);
        return;
    }
    gl_samp_slot = s;
    atomic_store(&gl_samp_nring, s + 1);
    if (s == 0) {
        gl_samp_mode_perf = perf;
        if (perf)
            LOG("[prof] sampler on: perf cycles, period %llu, SIGPROF%s\n", (unsigned long long)gl_samp_period,
                gl_samp_from >= 0 ? " (frame window)" : "");
        else
            LOG("[prof] sampler on: timer, %d Hz thread CPU time (perf_event_open: %s)%s\n", gl_samp_hz,
                perr ? strerror(perr) : "not tried", gl_samp_from >= 0 ? " (frame window)" : "");
    } else if (perf != gl_samp_mode_perf)
        LOG("[prof] sampler: thread %d uses %s (the first thread got %s)\n", tid, perf ? "perf" : "the timer",
            gl_samp_mode_perf ? "perf" : "the timer");
    pthread_mutex_unlock(&gl_samp_mu);
#ifdef GL_SAMP_HAVE_PERF
    if (perf) ioctl(r->fd, PERF_EVENT_IOC_REFRESH, 1);
#endif
}
// the calling thread leaves the gate list (its last guest code ran): its sampler stops; its ring stays for the drain
static void gl_samp_thread_off(void) {
    int s = gl_samp_slot;
    if (s < 0) return;
    GlSampRing *r = &gl_samp_rings[s];
    gl_samp_slot = -1;
#ifdef GL_SAMP_HAVE_PERF
    if (r->fd >= 0) { ioctl(r->fd, PERF_EVENT_IOC_DISABLE, 0); close(r->fd); r->fd = -1; }
#endif
    if (r->timer) { timer_delete((timer_t)r->timer); r->timer = NULL; }
}
// each presented frame (fnprof_frame): the <from>:<to> window
static void gl_samp_frame(uint64_t frame) {
    if (__builtin_expect(gl_samp_state != 2 || gl_samp_from < 0, 1)) return;
    if ((long)frame == gl_samp_from) { atomic_store(&gl_samp_rec, 1); LOG("[prof] sampler recording from frame %llu\n", (unsigned long long)frame); }
    if ((long)frame == gl_samp_to && !gl_samp_reported) {
        atomic_store(&gl_samp_rec, 0);
        gl_samp_reported = 1;
        char why[64];
        snprintf(why, sizeof why, "frames %ld-%ld", gl_samp_from, gl_samp_to);
        gl_samp_report(why);
    }
}
#elif !defined(GL_SAMP_STANDALONE)
static void gl_samp_thread_on(void) {}
static void gl_samp_thread_off(void) {}
static void gl_samp_frame(uint64_t frame) { (void)frame; }
#endif
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
