// tools/sdkbind/opusgate.c: the corpus half of the codec.opus mode-F rule (the replay half is
// sdkdiff_rt.c, which holds the same constants). Compares two directories of decoded PCM (int16 LE, one <stream>.pcm per
// stream: the reference decoder's and the decoder under test's) and applies: per-sample max |diff| <= LIMIT (10) by default;
// per-stream overrides from a LOCAL tsv (stream key, decoder version, max LSB, decision ref; void if the version differs
// from -v); global guards over the whole corpus (mean |diff| < GUARD_MEAN, share over 1 LSB <= GUARD_SHARE_PPM, caps and
// measured values in sdkdiff_rt.c). A stream over its limit without a valid override is printed (stream, max, count) and,
// with -f, appended as a TSV row (stream, max, count, limit, version, sample index of the max) for a reporting tool. Exit 0 pass, 1 fail, 2 usage.
// usage: opusgate -v <decoder version> [-o overrides.tsv] [-f fails.tsv] <refdir> <testdir>. SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LIMIT 10
#define GUARD_MEAN 1.0
#define GUARD_SHARE_PPM 1000.0
static int ver_eq(const char *want, const char *have) {   // same rule as sdkdiff_rt.c sb_ver_eq
    if (!strncmp(want, "libopus ", 8)) want += 8;
    if (!strncmp(have, "libopus ", 8)) have += 8;
    size_t n = strlen(want);
    return n && !strncmp(want, have, n) && (!have[n] || have[n] == '-');
}
typedef struct { char key[256], ver[64]; int lsb; } Ov;
static Ov ov[1024];
static int nov;
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
int main(int argc, char **argv) {
    const char *ver = NULL, *ovf = NULL, *failf = NULL, *dirs[2];
    int nd = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v") && i + 1 < argc) ver = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) ovf = argv[++i];
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) failf = argv[++i];
        else if (nd < 2) dirs[nd++] = argv[i];
        else nd = 3;
    }
    if (nd != 2 || !ver) { fprintf(stderr, "usage: opusgate -v <decoder version> [-o overrides.tsv] [-f fails.tsv] <refdir> <testdir>\n"); return 2; }
    if (ovf) {
        FILE *f = fopen(ovf, "r");
        char ln[768];
        if (!f) { fprintf(stderr, "opusgate: cannot read %s\n", ovf); return 2; }
        while (nov < 1024 && fgets(ln, sizeof ln, f)) {
            char *fl[3] = {0}, *p = ln;
            if (ln[0] == '#' || ln[0] == '\n') continue;
            for (int i = 0; i < 3 && p; i++) { fl[i] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
            if (!fl[2]) continue;
            snprintf(ov[nov].key, sizeof ov[nov].key, "%s", fl[0]), snprintf(ov[nov].ver, sizeof ov[nov].ver, "%s", fl[1]);
            ov[nov++].lsb = atoi(fl[2]);
        }
        fclose(f);
    }
    DIR *d = opendir(dirs[0]);
    if (!d) { fprintf(stderr, "opusgate: cannot open %s\n", dirs[0]); return 2; }
    char **names = NULL;
    size_t nn = 0;
    for (struct dirent *e; (e = readdir(d));) {
        size_t l = strlen(e->d_name);
        if (l > 4 && !strcmp(e->d_name + l - 4, ".pcm")) { names = realloc(names, (nn + 1) * sizeof *names); names[nn++] = strdup(e->d_name); }
    }
    closedir(d);
    qsort(names, nn, sizeof *names, cmp_str);
    unsigned long long tot = 0, sum = 0, over1 = 0;
    int failed = 0, missing = 0;
    FILE *ff = failf ? fopen(failf, "a") : NULL;
    static int16_t x[65536], y[65536];
    for (size_t s = 0; s < nn; s++) {
        char pa[4096], pb[4096], key[256];
        snprintf(pa, sizeof pa, "%s/%s", dirs[0], names[s]), snprintf(pb, sizeof pb, "%s/%s", dirs[1], names[s]);
        snprintf(key, sizeof key, "%.*s", (int)strlen(names[s]) - 4, names[s]);
        if (strlen(key) > 5 && !strcmp(key + strlen(key) - 5, ".opus")) key[strlen(key) - 5] = 0;
        FILE *a = fopen(pa, "rb"), *b = fopen(pb, "rb");
        if (!a || !b) { printf("MISSING %s\n", key); missing++; if (a) fclose(a); if (b) fclose(b); continue; }
        int lim = LIMIT, voided = 0;
        for (int i = 0; i < nov; i++) {
            if (strcmp(ov[i].key, key)) continue;
            if (ver_eq(ov[i].ver, ver)) lim = ov[i].lsb; else voided = 1;
        }
        unsigned long long over = 0;
        int mx = 0;
        unsigned long long at = 0, pos = 0;   // (sample index of the largest |diff|)
        for (;;) {
            size_t n = fread(x, 2, 65536, a), m = fread(y, 2, 65536, b);
            if (m != n) { printf("LENGTH %s differs\n", key); over++, mx = 65535; break; }   // (a different output length fails)
            if (!n) break;
            for (size_t i = 0; i < n; i++) {
                int df = abs(x[i] - y[i]);
                tot++, sum += (unsigned)df, over1 += df > 1;
                if (df > mx) mx = df, at = pos + i;
                over += df > lim;
            }
            pos += n;
        }
        fclose(a), fclose(b);
        if (voided && over) printf("note: override of %s is void (decoder %s)\n", key, ver);
        if (over) {
            printf("FAIL stream %s: max |diff| %d, %llu sample(s) over the %d LSB limit\n", key, mx, over, lim);
            if (ff) fprintf(ff, "%s\t%d\t%llu\t%d\t%s\t%llu\n", key, mx, over, lim, ver, at);
            failed++;
        }
    }
    if (ff) fclose(ff);
    double mean = tot ? (double)sum / (double)tot : 0, ppm = tot ? 1e6 * (double)over1 / (double)tot : 0;
    int gf = mean >= GUARD_MEAN || ppm > GUARD_SHARE_PPM;
    printf("opusgate: %zu stream(s), %llu sample(s), %d stream(s) over their limit, %d missing; guards: mean |diff| %.6f (< %.1f), %.1f ppm over 1 LSB (cap %.0f): %s\n",
           nn, tot, failed, missing, mean, GUARD_MEAN, ppm, GUARD_SHARE_PPM, gf ? "GUARD FAIL" : "ok");
    return failed || missing || gf || !nn;
}
