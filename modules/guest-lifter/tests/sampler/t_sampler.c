// tests/sampler/t_sampler.c: the sampling profiler (rt/sampler_impl.h). unit: the ring (order, full, dropped), the
// count table, the symbol read of this program's own ELF file and the row merge. live: two threads spin in two
// f_<hex> functions (one 3x the work of the other) with the sampler on (GL_PROF_SAMPLE_MODE = perf | timer | auto);
// the report must name both, the hot one first. SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#define GUESTLIFTER_RT_IMPLEMENTATION
#include "../../include/guestlifter/rt/sampler_impl.h"
#include <dlfcn.h>
#include <pthread.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("t_sampler: FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static volatile uint64_t sink;
__attribute__((noinline)) void f_7100001000(uint64_t n) { uint64_t x = 1; for (uint64_t i = 0; i < n; i++) x = x * 6364136223846793005ull + i; sink += x; }
__attribute__((noinline)) void f_7100002000(uint64_t n) { uint64_t x = 3; for (uint64_t i = 0; i < n; i++) x = x * 2862933555777941757ull + i; sink += x; }

static GlSampRing ring;
static void unit(void) {
    uint64_t pc;
    CHECK(!gl_samp_pop(&ring, &pc), "empty ring pops");
    for (uint32_t i = 0; i < GL_SAMP_RING; i++) CHECK(gl_samp_push(&ring, 100 + i), "push %u", i);
    CHECK(!gl_samp_push(&ring, 1) && ring.dropped == 1, "full ring takes a push (dropped %llu)", (unsigned long long)ring.dropped);
    for (uint32_t i = 0; i < GL_SAMP_RING; i++) { CHECK(gl_samp_pop(&ring, &pc) && pc == 100 + i, "pop order %u", i); }
    CHECK(!gl_samp_pop(&ring, &pc), "drained ring pops");
    for (uint32_t i = 0; i < 3 * GL_SAMP_RING + 5; i++) { gl_samp_push(&ring, i + 1); CHECK(gl_samp_pop(&ring, &pc) && pc == i + 1, "wrap %u", i); }

    gl_samp_tab = calloc(GL_SAMP_TAB, sizeof *gl_samp_tab);
    Dl_info di;
    CHECK(dladdr((void *)f_7100001000, &di) && di.dli_fbase, "dladdr");
    GlSampObj o;
    memset(&o, 0, sizeof o);
    CHECK(readlink("/proc/self/exe", o.path, sizeof o.path - 1) > 0, "readlink");
    o.base = (uint64_t)(uintptr_t)di.dli_fbase;
    o.lo = 0, o.hi = UINT64_MAX;
    CHECK(!gl_samp_load_syms(&o) && o.nsym > 2, "symbols of the test program (%zu)", o.nsym);
    uint64_t a = (uint64_t)(uintptr_t)f_7100001000, b = (uint64_t)(uintptr_t)f_7100002000;
    const char *s = gl_samp_find(&o, a + 4 - o.base);
    CHECK(s && !strcmp(s, "f_7100001000"), "resolve inside f_7100001000: %s", s ? s : "(none)");
    s = gl_samp_find(&o, b - o.base);
    CHECK(s && !strcmp(s, "f_7100002000"), "resolve at f_7100002000: %s", s ? s : "(none)");
    CHECK(!gl_samp_find(&o, 0), "resolve 0: none");
    // three PCs in one function and one in the other: two rows, merged, ordered by count
    gl_samp_count(a + 1, 5), gl_samp_count(a + 2, 5), gl_samp_count(a + 3, 1), gl_samp_count(b + 1, 4), gl_samp_count(a + 1, 2);
    CHECK(gl_samp_total == 17 && gl_samp_distinct == 4, "table total %llu distinct %llu", (unsigned long long)gl_samp_total, (unsigned long long)gl_samp_distinct);
    GlSampRow *rows;
    size_t n = gl_samp_rows(&o, 1, &rows);
    CHECK(n == 2 && !strcmp(rows[0].name, "f_7100001000") && rows[0].n == 13 && !strcmp(rows[1].name, "f_7100002000") && rows[1].n == 4,
          "rows: %zu, %s %llu", n, n ? rows[0].name : "-", n ? (unsigned long long)rows[0].n : 0ull);
    free(rows), free(o.sym), free(o.str), free(gl_samp_tab);
    gl_samp_tab = NULL, gl_samp_total = gl_samp_distinct = 0;
    printf("t_sampler: unit %s\n", fails ? "FAIL" : "ok");
}

// maps: a synthetic /proc/self/maps where /dev/dri mappings sit below, between and above the segments of the guest
// object (here this program, at a fake base). The device must not swallow the guest: guest functions resolve, the device
// rows are separate, anonymous executable memory has its own row.
static void maps_test(void) {
    char exe[512] = "";
    CHECK(readlink("/proc/self/exe", exe, sizeof exe - 1) > 0, "readlink");
    Dl_info di;
    CHECK(dladdr((void *)f_7100001000, &di) && di.dli_fbase, "dladdr");
    uint64_t real = (uint64_t)(uintptr_t)di.dli_fbase, B = 0x7f1200000000ull;
    FILE *f = tmpfile();
    CHECK(f != NULL, "tmpfile");
    fprintf(f, "%llx-%llx rw-s 00000000 00:06 77 /dev/dri/renderD129\n", (unsigned long long)(B - 0x400000), (unsigned long long)(B - 0x300000));
    fprintf(f, "%llx-%llx r--p 00000000 08:01 5 %s\n", (unsigned long long)B, (unsigned long long)B + 0x1000, exe);
    fprintf(f, "%llx-%llx r-xp 00001000 08:01 5 %s\n", (unsigned long long)B + 0x1000, (unsigned long long)B + 0x800000, exe);
    fprintf(f, "%llx-%llx rw-s 00000000 00:06 77 /dev/dri/renderD129\n", (unsigned long long)B + 0x800000, (unsigned long long)B + 0x900000);
    fprintf(f, "%llx-%llx rw-p 00801000 08:01 5 %s\n", (unsigned long long)B + 0x900000, (unsigned long long)B + 0x910000, exe);
    fprintf(f, "%llx-%llx rw-s 00000000 00:06 77 /dev/dri/renderD129\n", (unsigned long long)B + 0x1000000, (unsigned long long)B + 0x1100000);
    fprintf(f, "7ffd00000000-7ffd00100000 rw-p 00000000 00:00 0 [stack]\n7f9900000000-7f9900010000 rwxp 00000000 00:00 0\n7f9900020000-7f9900030000 rw-p 00000000 00:00 0\n");
    rewind(f);
    GlSampObjs v = {calloc(64, sizeof(GlSampObj)), 0, 64};
    gl_samp_parse(f, &v);
    fclose(f);
    CHECK(v.n == 8, "one entry per line, anon data skipped: %d", v.n);
    gl_samp_tab = calloc(GL_SAMP_TAB, sizeof *gl_samp_tab);
    uint64_t a = (uint64_t)(uintptr_t)f_7100001000 - real + B, b = (uint64_t)(uintptr_t)f_7100002000 - real + B;
    gl_samp_count(a + 8, 6), gl_samp_count(b + 4, 2);
    gl_samp_count(B + 0x850000, 5);          // the device mapping between the guest segments
    gl_samp_count(B - 0x350000, 3);          // the device below
    gl_samp_count(0x7f9900000100ull, 1);     // anonymous executable
    GlSampRow *rows;
    size_t n = gl_samp_rows(v.o, v.n, &rows), g = 0, dev = 0, anon = 0;
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(rows[i].name, "f_7100001000") && rows[i].n == 6) g += 6;
        else if (!strcmp(rows[i].name, "f_7100002000") && rows[i].n == 2) g += 2;
        else if (!strncmp(rows[i].name, "renderD129", 10)) dev += rows[i].n;
        else if (!strncmp(rows[i].name, "[anon]", 6)) anon += rows[i].n;
    }
    CHECK(g == 8 && dev == 8 && anon == 1, "maps rows: guest %zu device %zu anon %zu of %zu rows", g, dev, anon, n);
    free(rows);
    for (int i = 0; i < v.n; i++) free(v.o[i].sym), free(v.o[i].str);
    free(v.o), free(gl_samp_tab);
    gl_samp_tab = NULL, gl_samp_total = gl_samp_distinct = 0;
    printf("t_sampler: maps %s\n", fails ? "FAIL" : "ok");
}

static void *spin(void *arg) {
    gl_samp_thread_on();
    uint64_t until = (uint64_t)(uintptr_t)arg;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    do { f_7100001000(3000000); f_7100002000(1000000); clock_gettime(CLOCK_MONOTONIC, &t); }
    while ((uint64_t)(t.tv_sec - t0.tv_sec) * 1000 + (uint64_t)(t.tv_nsec - t0.tv_nsec) / 1000000 < until);
    gl_samp_thread_off();
    return NULL;
}
static int live(const char *out) {
    pthread_t t[2];
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, spin, (void *)(uintptr_t)1500);
    for (int i = 0; i < 2; i++) pthread_join(t[i], NULL);
    if (gl_samp_state != 2 || !atomic_load(&gl_samp_nring)) { printf("t_sampler: live NOSAMPLER (no thread could be sampled)\n"); return 2; }
    gl_samp_reported = 1;
    gl_samp_report("t_sampler");
    FILE *f = fopen(out, "r");
    char line[512], first[200] = "", second[200] = "";
    double s1 = 0, s2 = 0;
    int k = 0;
    while (f && fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        double sh; unsigned long long n; char nm[200];
        if (sscanf(line, "%lf %llu %199s", &sh, &n, nm) != 3) continue;
        if (k == 0) strcpy(first, nm), s1 = sh;
        else if (k == 1) strcpy(second, nm), s2 = sh;
        k++;
    }
    if (f) fclose(f);
    CHECK(!strcmp(first, "f_7100001000"), "live: the hot function first (got %s %.1f%%)", first, s1);
    CHECK(!strcmp(second, "f_7100002000"), "live: the cold function second (got %s %.1f%%)", second, s2);
    CHECK(s1 > 1.5 * s2 && s1 + s2 > 80, "live: shares %.1f%% / %.1f%%", s1, s2);
    printf("t_sampler: live %s (%s, %llu samples, %s %.1f%%, %s %.1f%%)\n", fails ? "FAIL" : "ok", gl_samp_mode_perf ? "perf" : "timer",
           (unsigned long long)gl_samp_total, first, s1, second, s2);
    return fails ? 1 : 0;
}
// kill: the periodic report (GL_PROF_SAMPLE_EVERY=1) must leave a whole report behind a game that is killed: the threads
// spin, the process ends with _exit() (no atexit report) 1.7 s in; the caller (test_sampler.sh) reads the file.
static int killed(void) {
    pthread_t t[2];
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, spin, (void *)(uintptr_t)5000);
    struct timespec ts = {1, 700 * 1000 * 1000};
    nanosleep(&ts, NULL);
    if (gl_samp_state != 2 || !atomic_load(&gl_samp_nring)) { printf("t_sampler: kill NOSAMPLER\n"); _exit(2); }
    _exit(0);
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "kill")) return killed();
    if (argc > 1 && !strcmp(argv[1], "unit")) { unit(); maps_test(); return fails ? 1 : 0; }
    if (argc > 1 && !strcmp(argv[1], "live")) return live(getenv("GL_PROF_SAMPLE_OUT"));
    printf("usage: t_sampler unit|live\n");
    return 1;
}
