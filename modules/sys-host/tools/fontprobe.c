// tools/fontprobe.c: which shared font syshost_pl_font gives on THIS machine, and a test card for it.
//   fontprobe [type...]                    one line per type: the library's own [pl] line, then the size
//   fontprobe --card [--out DIR] [--mode normal|env|dump|hidden] [--all-modes] [--no-fail] [--env-font FILE]
//             [--dump-dir DIR] [type...]   card PNG per type + report (stdout and DIR/report.txt); exit 1 on any FAIL
//   fontprobe --lang                       the language the settings/set front end gives for the current locale env
//   fontprobe --rules                      the PASS/FAIL rules
// The library allows one instance per process, so --all-modes runs one child (this program again) per mode.
// Settings come from the environment (NXGLUE_FONT, NXGLUE_FONT_DIR, NXGLUE_FONT_SOURCE). SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <unistd.h>
#include "syshost.h"
#include "fontcard.h"
#include "../src/front/nxglue_debug.h"

extern const unsigned char syshost_font_mplus1p[];
extern const unsigned long syshost_font_mplus1p_size;

static const char *const TYPE_NAME[6] = {"Standard", "ChineseSimplified", "ExtChineseSimplified", "ChineseTraditional", "Korean", "NintendoExtension"};

static FILE *g_rep;   // report.txt (may be NULL)
static int g_card;
static char g_lines[128][400];
static int g_nlines;

static void say(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    fputs(b, stdout);
    if (g_rep) fputs(b, g_rep);
}
static void h_log(void *c, int lvl, const char *m) {
    (void)c, (void)lvl;
    if (!g_card) { printf("%s\n", m); return; }
    if (g_nlines < 128) snprintf(g_lines[g_nlines++], sizeof g_lines[0], "%s", m);
}
static void h_fatal(void *c, const char *m) { (void)c; fprintf(stderr, "FATAL: %s\n", m); exit(3); }
static void *h_alloc(void *c, uint64_t n, uint64_t al, uint64_t *ga) { (void)c, (void)al; void *p = malloc((size_t)n); *ga = (uint64_t)(uintptr_t)p; return p; }
static void h_free(void *c, uint64_t ga) { (void)c; free((void *)(uintptr_t)ga); }
static void *h_g2h(void *c, uint64_t ga, uint64_t n, int w) { (void)c, (void)n, (void)w; return (void *)(uintptr_t)ga; }

static const char *const ENV_CLEAR[] = {"NXGLUE_FONT", "NXGLUE_FONT_DIR", "NXGLUE_FONT_SOURCE", NULL};

static int is_dir(const char *p) { struct stat st; return p && *p && stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return p && *p && stat(p, &st) == 0 && S_ISREG(st.st_mode); }
static int dir_has_files(const char *p) {
    DIR *d = opendir(p);
    if (!d) return 0;
    int n = 0;
    for (struct dirent *e; (e = readdir(d));) n += e->d_name[0] != '.';
    closedir(d);
    return n;
}
static void mkdirs(const char *p) {
    char b[1024];
    snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(b, 0777); *s = '/'; }
    mkdir(b, 0777);
}

static int do_rules(void) {
    puts("fontprobe --card rules (per type; thresholds are percent of the requested code points that the font's cmap maps):\n"
         "  all types   FAIL: not a usable sfnt; ascent <= descent; any zero-advance glyph among present glyphs; >10% of present glyphs whose ink\n"
         "              pokes out of the advance box by more than 1/8 em.\n"
         "              WARN: any present glyph whose box leaves the hhea ascent/descent band (the real console font does this for 17% of glyphs).  (button-pua glyphs are exempt from advance and band checks)\n"
         "  0 Standard  FAIL unless ascii 100%, hiragana >=95%, katakana >=95%, kanji (about 100 common ones) >=95%.  WARN: latin accents <90%.\n"
         "  1, 2 / 3    FAIL unless ascii 100% and simplified / traditional hanzi set >=95%.\n"
         "  4 Korean    FAIL unless ascii 100% and the Hangul syllable set >=95%.\n"
         "  5 NintendoExt  own font (not shared with Standard): FAIL unless >=10 of the 34 button code points (E0A0-E0AB, E0E0-E0F5; list UNVERIFIED);\n"
         "              shared with Standard (no buttons font found): WARN only.\n"
         "  A FAIL on 1-4 usually means the type fell back to Standard (no OS font with that script): game text in that language shows boxes.\n"
         "  Exit code 1 on any FAIL unless --no-fail; the tool never crashes or aborts on a missing or broken font.");
    return 0;
}

static int do_lang(void) {
    const char *k[] = {"LANG", "LC_ALL", "LC_MESSAGES", "LANGUAGE", "NXGLUE_GAME_LANGUAGE", "FONTPROBE_LANGUAGE", NULL};
    puts("locale environment:");
    for (int i = 0; k[i]; i++) { const char *v = getenv(k[i]); printf("  %s=%s\n", k[i], v ? v : "(unset)"); }
    puts("sys-host settings/set front end: NOT PRESENT (src/front/services.c: the service table is empty until M3; syshost_service_open(\"set\") answers 0).\n"
         "  GetLanguageCode / GetRegionCode / GetDesiredLanguage: not answered by the library; no NXGLUE_GAME_LANGUAGE setting exists (settings.tsv has none).\n"
         "  The ports answer them themselves; see the 11-13 font-card study (a port-side probe runs the port's own mapping).");
    return 0;
}

typedef struct { int source_idx; char src[40]; char path[600]; char note[160]; char skips[3000]; int nmore; } TypeLog;

// pull the library's lines for this call into a TypeLog
static void parse_lines(int type, TypeLog *tl) {
    char tag[24];
    snprintf(tag, sizeof tag, "[type %d]", type);
    char tp[40];
    snprintf(tp, sizeof tp, "[pl] type %d:", type);
    for (int i = 0; i < g_nlines; i++) {
        const char *l = g_lines[i];
        if (!strncmp(l, "[pl] font source: ", 18) && strstr(l, tag)) {
            const char *s = l + 18, *c = strstr(s, ": ");
            if (c) {
                snprintf(tl->src, sizeof tl->src, "%.*s", (int)(c - s < 39 ? c - s : 39), s);
                const char *p = c + 2, *e = strstr(p, " (");
                snprintf(tl->path, sizeof tl->path, "%.*s", e ? (int)(e - p) : (int)strlen(p), p);
            }
        } else if (!strncmp(l, tp, strlen(tp))) snprintf(tl->note, sizeof tl->note, "%s", l + strlen(tp) + 1);
        else if (!strncmp(l, "[pl] skip ", 10) || !strncmp(l, "[pl] no usable", 14)) {
            int dup = 0;
            for (int j = 0; j < i && !dup; j++) dup = !strcmp(g_lines[j], l);   // (the library lists some fonts twice)
            if (dup) continue;
            size_t n = strlen(tl->skips);
            if (n > sizeof tl->skips - 400) { tl->nmore++; continue; }
            snprintf(tl->skips + n, sizeof tl->skips - n, "%s%.300s", n ? "\n    " : "", l);
        }
    }
    g_nlines = 0;
}

static int run_card(int argc, char **argv, const char *mode, const char *outdir, int no_fail, const char *envfont, const char *dumpdir, const int *types, int ntypes) {
    (void)argc, (void)argv;
    mkdirs(outdir);
    char rp[1100];
    snprintf(rp, sizeof rp, "%s/report.txt", outdir);
    g_rep = fopen(rp, "w");
    g_card = 1;
    const char *skip = NULL;
    if (!strcmp(mode, "env") || !strcmp(mode, "dump") || !strcmp(mode, "hidden") || !strcmp(mode, "normal"))
        for (const char *const *e = ENV_CLEAR; *e; e++) unsetenv(*e);
    if (!strcmp(mode, "env")) {
        if (!is_file(envfont)) skip = "no font file for env mode (--env-font FILE or NXGLUE_DEBUG_TEST=fontcard_env_font)"; else setenv("NXGLUE_FONT", envfont, 1);
    } else if (!strcmp(mode, "dump")) {
        if (!is_dir(dumpdir) || !dir_has_files(dumpdir)) skip = "no console dump folder (--dump-dir DIR or NXGLUE_DEBUG_LOG=fontcard_dump_dir, absent or empty)"; else setenv("NXGLUE_FONT_DIR", dumpdir, 1);
    } else if (!strcmp(mode, "hidden")) setenv("NXGLUE_FONT_SOURCE", "bundled", 1);
    else if (strcmp(mode, "normal") && strcmp(mode, "user")) { fprintf(stderr, "unknown mode %s\n", mode); return 2; }
    say("== mode %s ==\n", mode);
    if (skip) { say("SKIP mode %s: %s\n", mode, skip); if (g_rep) fclose(g_rep); return 0; }
    SyshostHost h;
    memset(&h, 0, sizeof h);
    h.size = sizeof h, h.abi = NXGLUE_ABI, h.log = h_log, h.fatal = h_fatal, h.guest_alloc = h_alloc, h.guest_free = h_free, h.g2h = h_g2h;
    SyshostConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg, cfg.abi = NXGLUE_ABI, cfg.host = &h, cfg.guest_abi = SYSHOST_GUEST_LP64, cfg.settings_prefix = "FONTPROBE";
    SyshostInstance *inst;
    int rc = syshost_create(&cfg, &inst);
    if (rc) { say("FAIL create: %s\n", syshost_result_name(rc)); return 1; }
    int fails = 0;
    for (int t = 0; t <= 5; t++) {
        if (ntypes) { int want = 0; for (int i = 0; i < ntypes; i++) want |= types[i] == t; if (!want) continue; }
        uint64_t ga = 0, size = 0;
        rc = syshost_pl_font(inst, (uint32_t)t, &ga, &size);
        TypeLog tl;
        memset(&tl, 0, sizeof tl);
        parse_lines(t, &tl);
        int shared = strstr(tl.note, "Standard") != NULL;
        const char *src = tl.src[0] ? tl.src : shared ? "Standard (shared)" : "none";
        char h1[256], h2[900], png[1200];
        snprintf(h1, sizeof h1, "type %d %s  |  mode %s", t, TYPE_NAME[t], mode);
        snprintf(h2, sizeof h2, "source: %s%s%s | file: %s | %llu bytes", src, shared ? " - " : "", shared ? tl.note : "", tl.path[0] ? tl.path : "(see Standard)", (unsigned long long)size);
        snprintf(png, sizeof png, "%s/card-type%d.png", outdir, t);
        FcResult r;
        if (rc != SYSHOST_OK) {
            memset(&r, 0, sizeof r);
            r.level = 2;
            snprintf(r.verdict, sizeof r.verdict, "FAIL: syshost_pl_font %s", syshost_result_name(rc));
        } else {
            int pr = fc_card((const uint8_t *)(uintptr_t)ga, (size_t)size, t, shared, h1, h2, syshost_font_mplus1p, syshost_font_mplus1p_size, png, &r);
            if (pr && r.level < 2) { r.level = 2; snprintf(r.verdict, sizeof r.verdict, "FAIL: card PNG could not be written (%.200s)", png); }
        }
        say("type %d %s\n  source: %s\n  file: %s\n  bytes: %llu%s%s\n", t, TYPE_NAME[t], src, tl.path[0] ? tl.path : "(Standard's)", (unsigned long long)size,
            shared ? "  note: " : "", shared ? tl.note : "");
        if (tl.skips[0]) say("  rejected:\n    %s\n", tl.skips);
        if (tl.nmore) say("    ... and %d more\n", tl.nmore);
        if (r.loaded) {
            say("  metrics: ascent %d descent %d lineGap %d unitsPerEm %d (line = %d units); red boxes on card %d\n", r.asc, r.desc, r.gap, r.upem, r.asc - r.desc + r.gap, r.red_boxes);
            say("  %-11s %9s %8s %8s %8s %8s %8s\n", "script", "requested", "present", "missing", "zero-adv", "overlap", "clipped");
            for (int i = 0; i < r.nsets; i++) {
                const FcSetStat *s = &r.set[i];
                say("  %-11s %9d %8d %8d %8d %8d %8d\n", s->id, s->req, s->present, s->missing, s->zero_adv, s->overlap, s->clipped);
            }
        }
        say("  %s  type %d %s [%s]\n", fc_level_name(r.level), t, TYPE_NAME[t], mode);
        say("  verdict: %s\n", r.verdict);
        if (r.level == 2) fails++;
    }
    syshost_destroy(inst);
    say("summary mode %s: %d FAIL\n", mode, fails);
    if (g_rep) fclose(g_rep);
    return fails && !no_fail ? 1 : 0;
}

static int all_modes(const char *self, const char *outdir, int no_fail, const char *envfont, const char *dumpdir, const int *types, int ntypes) {
    static const char *const modes[] = {"normal", "env", "dump", "hidden"};
    int bad = 0;
    for (int m = 0; m < 4; m++) {
        char sub[1100];
        snprintf(sub, sizeof sub, "%s/%s", outdir, modes[m]);
        fflush(stdout);
        pid_t p = fork();
        if (p == 0) {
            char *av[32];
            int n = 0;
            char tb[8][4];
            av[n++] = (char *)self; av[n++] = "--card"; av[n++] = "--mode"; av[n++] = (char *)modes[m]; av[n++] = "--out"; av[n++] = sub;
            if (no_fail) av[n++] = "--no-fail";
            if (envfont) { av[n++] = "--env-font"; av[n++] = (char *)envfont; }
            if (dumpdir) { av[n++] = "--dump-dir"; av[n++] = (char *)dumpdir; }
            for (int i = 0; i < ntypes && i < 6; i++) { snprintf(tb[i], 4, "%d", types[i]); av[n++] = tb[i]; }
            av[n] = NULL;
            execv(self, av);
            _exit(127);
        }
        int st = 0;
        if (p < 0 || waitpid(p, &st, 0) < 0) { bad = 1; continue; }
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) { printf("mode %s: child exit %d\n", modes[m], WIFEXITED(st) ? WEXITSTATUS(st) : -1); bad = 1; }
    }
    {   // DIR/report.txt = the four mode reports in order
        char rp[1100];
        snprintf(rp, sizeof rp, "%s/report.txt", outdir);
        FILE *o = fopen(rp, "w");
        for (int m = 0; o && m < 4; m++) {
            char sp[1100], buf[4096];
            snprintf(sp, sizeof sp, "%s/%s/report.txt", outdir, modes[m]);
            FILE *i = fopen(sp, "r");
            for (size_t n; i && (n = fread(buf, 1, sizeof buf, i)) > 0;) fwrite(buf, 1, n, o);
            if (i) fclose(i);
        }
        if (o) fclose(o);
    }
    return bad && !no_fail ? 1 : 0;
}

int main(int argc, char **argv) {
    int card = 0, all = 0, no_fail = 0, lang = 0, types[6], nt = 0;
    const char *out = "fontcard-out", *mode = "", *envfont = nxglue_getenv("NXGLUE_DEBUG_TEST:fontcard_env_font"), *dumpdir = nxglue_getenv("NXGLUE_DEBUG_LOG:fontcard_dump_dir");
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--card")) card = 1;
        else if (!strcmp(a, "--all-modes")) card = all = 1;
        else if (!strcmp(a, "--no-fail")) no_fail = 1;
        else if (!strcmp(a, "--lang")) lang = 1;
        else if (!strcmp(a, "--rules")) return do_rules();
        else if (!strcmp(a, "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "--mode") && i + 1 < argc) mode = argv[++i];
        else if (!strcmp(a, "--env-font") && i + 1 < argc) envfont = argv[++i];
        else if (!strcmp(a, "--dump-dir") && i + 1 < argc) dumpdir = argv[++i];
        else if (a[0] >= '0' && a[0] <= '5' && !a[1] && nt < 6) types[nt++] = a[0] - '0';
        else { fprintf(stderr, "usage: fontprobe [--card [--out DIR] [--mode normal|env|dump|hidden] [--all-modes] [--no-fail] [--env-font F] [--dump-dir D]] [--lang] [--rules] [type 0-5...]\n"); return 2; }
    }
    if (lang) return do_lang();
    if (all) mkdirs(out);
    if (all) return all_modes(argv[0][0] == '/' ? argv[0] : argv[0], out, no_fail, envfont, dumpdir, types, nt);
    if (card) return run_card(argc, argv, *mode ? mode : "user", out, no_fail, envfont, dumpdir, types, nt);

    SyshostHost h;
    memset(&h, 0, sizeof h);
    h.size = sizeof h, h.abi = NXGLUE_ABI, h.log = h_log, h.fatal = h_fatal, h.guest_alloc = h_alloc, h.guest_free = h_free, h.g2h = h_g2h;
    SyshostConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg, cfg.abi = NXGLUE_ABI, cfg.host = &h, cfg.guest_abi = SYSHOST_GUEST_LP64, cfg.settings_prefix = "FONTPROBE";
    SyshostInstance *inst;
    int rc = syshost_create(&cfg, &inst);
    if (rc) { fprintf(stderr, "create: %s\n", syshost_result_name(rc)); return 1; }
    for (int t = 0; t <= 5; t++) {
        if (nt) { int want = 0; for (int i = 0; i < nt; i++) want |= types[i] == t; if (!want) continue; }
        uint64_t ga = 0, size = 0;
        rc = syshost_pl_font(inst, (uint32_t)t, &ga, &size);
        printf("type %d: %s, %llu bytes\n", t, syshost_result_name(rc), (unsigned long long)size);
    }
    syshost_destroy(inst);
    return 0;
}
