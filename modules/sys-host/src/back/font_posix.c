// src/back/font_posix.c: the OS font source on Linux and macOS: fontconfig loaded with dlopen (Linux), CoreText (macOS,
// font_mac.c), and a walk of the usual font folders by file name. SPDX-License-Identifier: MIT
//
// Moved in M1 from the graphics library's util/font.c. Finds files; it never opens a font.
#if !defined(_WIN32)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include "nxplat_dl.h"     // (shared/plat)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "font_os.h"

#define FONT_MAX_BYTES (256u << 20)   // no system font is larger; a bigger file is not one we want in memory

int syshost__back_font_os_read(const char *path, uint8_t **data, uint64_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t *p = NULL;
    long n;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 || (unsigned long)n > FONT_MAX_BYTES || fseek(f, 0, SEEK_SET)) goto out;
    p = (uint8_t *)malloc((size_t)n + 16);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = NULL; }
    if (p) { memset(p + n, 0, 16); *data = p; *size = (uint64_t)n; }
out:
    fclose(f);
    return p ? 0 : -1;
}

// ---- file-name search in font folders
// Looks for names[] in dir (depth levels of sub-folders); keeps for each name the first path found (the first folder
// wins a tie).
typedef struct { char path[SYSHOST_FONT_MAX_NAMES][1024]; int found[SYSHOST_FONT_MAX_NAMES]; } Hits;

static void search_dir(const char *dir, const SyshostFontName *names, int depth, Hits *h) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char p[1024];
        if (snprintf(p, sizeof p, "%s/%s", dir, de->d_name) >= (int)sizeof p) continue;
        for (int i = 0; names[i].file && i < SYSHOST_FONT_MAX_NAMES; i++)
            if (!h->found[i] && !strcasecmp(de->d_name, names[i].file)) {
                struct stat st;
                if (!stat(p, &st) && S_ISREG(st.st_mode)) {
                    h->found[i] = 1;
                    snprintf(h->path[i], sizeof h->path[i], "%s", p);
                }
                break;
            }
        if (depth > 0) {
            struct stat st;
            if (!stat(p, &st) && S_ISDIR(st.st_mode)) search_dir(p, names, depth - 1, h);
        }
    }
    closedir(d);
}

static int add_cand(SyshostBackFontCandidate *out, int n, int max, uint32_t source, const char *path, int32_t face, const char *ps) {
    if (n >= max || strlen(path) >= sizeof out[n].path) return n;
    memset(&out[n], 0, sizeof out[n]);
    out[n].source = source;
    out[n].face_index = face;
    if (ps && strlen(ps) < sizeof out[n].ps_name) strcpy(out[n].ps_name, ps);
    strcpy(out[n].path, path);
    return n + 1;
}

// the hits of one folder set, in name rank order
static int walk(const char *const *dirs, const SyshostFontName *names, int depth, uint32_t source,
                SyshostBackFontCandidate *out, int n, int max) {
    static __thread Hits h;
    memset(&h, 0, sizeof h);
    for (const char *const *d = dirs; *d; d++) search_dir(*d, names, depth, &h);
    for (int i = 0; names[i].file && i < SYSHOST_FONT_MAX_NAMES; i++)
        if (h.found[i]) n = add_cand(out, n, max, source, h.path[i], names[i].face, names[i].ps);
    return n;
}

#if !defined(__APPLE__)
// ---- fontconfig, loaded at run time (no link dependency)
typedef struct { int nfont, sfont; void **fonts; } FcSetLite;  // FcFontSet: nfont, sfont, FcPattern **fonts
typedef struct {
    void *(*InitLoadConfigAndFonts)(void);
    void *(*PatternCreate)(void);
    int (*PatternAddString)(void *, const char *, const unsigned char *);
    int (*PatternAddInteger)(void *, const char *, int);
    int (*ConfigSubstitute)(void *, void *, int);
    void (*DefaultSubstitute)(void *);
    FcSetLite *(*FontSort)(void *, void *, int, void **, int *);
    int (*PatternGetString)(const void *, const char *, int, unsigned char **);
    int (*PatternGetInteger)(const void *, const char *, int, int *);
    void (*FontSetDestroy)(FcSetLite *);
    void (*PatternDestroy)(void *);
    void (*ConfigDestroy)(void *);
} Fc;

// fontconfig's ranking of "sans-serif" for lang, TrueType entries only (a CFF one, Noto Sans CJK on many
// distributions, is skipped: the games' font engine wants glyf outlines). 0 if fontconfig isn't there or has none.
static int fontconfig_query(const SyshostBackFontOs *o, const char *lang, SyshostBackFontCandidate *out, int n, int max) {
    const char *lib = o->cfg.dynamic_lib ? o->cfg.dynamic_lib : "libfontconfig.so.1";
    void *h = nxplat_dl_open(lib, NXPLAT_DL_LOCAL);
    if (!h) return n;
    Fc f;
    *(void **)&f.InitLoadConfigAndFonts = nxplat_dl_sym(h, "FcInitLoadConfigAndFonts");
    *(void **)&f.PatternCreate = nxplat_dl_sym(h, "FcPatternCreate");
    *(void **)&f.PatternAddString = nxplat_dl_sym(h, "FcPatternAddString");
    *(void **)&f.PatternAddInteger = nxplat_dl_sym(h, "FcPatternAddInteger");
    *(void **)&f.ConfigSubstitute = nxplat_dl_sym(h, "FcConfigSubstitute");
    *(void **)&f.DefaultSubstitute = nxplat_dl_sym(h, "FcDefaultSubstitute");
    *(void **)&f.FontSort = nxplat_dl_sym(h, "FcFontSort");
    *(void **)&f.PatternGetString = nxplat_dl_sym(h, "FcPatternGetString");
    *(void **)&f.PatternGetInteger = nxplat_dl_sym(h, "FcPatternGetInteger");
    *(void **)&f.FontSetDestroy = nxplat_dl_sym(h, "FcFontSetDestroy");
    *(void **)&f.PatternDestroy = nxplat_dl_sym(h, "FcPatternDestroy");
    *(void **)&f.ConfigDestroy = nxplat_dl_sym(h, "FcConfigDestroy");
    if (!f.InitLoadConfigAndFonts || !f.PatternCreate || !f.PatternAddString || !f.PatternAddInteger || !f.ConfigSubstitute ||
        !f.DefaultSubstitute || !f.FontSort || !f.PatternGetString || !f.PatternGetInteger || !f.FontSetDestroy ||
        !f.PatternDestroy || !f.ConfigDestroy) {
        nxplat_dl_close(h);
        return n;
    }
    void *cfg = f.InitLoadConfigAndFonts();
    void *pat = cfg ? f.PatternCreate() : NULL;
    if (pat) {
        f.PatternAddString(pat, "family", (const unsigned char *)"sans-serif");
        if (lang && lang[0]) f.PatternAddString(pat, "lang", (const unsigned char *)lang);
        f.PatternAddInteger(pat, "weight", 80);  // FC_WEIGHT_REGULAR
        f.ConfigSubstitute(cfg, pat, 0 /* FcMatchPattern */);
        f.DefaultSubstitute(pat);
        int res = 0;
        FcSetLite *set = f.FontSort(cfg, pat, 1, NULL, &res);
        for (int i = 0; set && n < max && i < set->nfont && i < 64; i++) {
            unsigned char *file = NULL, *fmt = NULL;
            int index = 0;
            if (f.PatternGetString(set->fonts[i], "file", 0, &file) != 0 || !file) continue;
            if (f.PatternGetString(set->fonts[i], "fontformat", 0, &fmt) == 0 && fmt && strcmp((const char *)fmt, "TrueType")) continue;
            f.PatternGetInteger(set->fonts[i], "index", 0, &index);
            n = add_cand(out, n, max, SYSHOST_BACK_FONT_SRC_SYSTEM, (const char *)file, index & 0xFFFF, NULL);
        }
        if (set) f.FontSetDestroy(set);
        f.PatternDestroy(pat);
    }
    if (cfg) f.ConfigDestroy(cfg);
    nxplat_dl_close(h);
    return n;
}
#endif

static int env_dir(char *buf, size_t n, const char *var, const char *tail) {
    const char *v = getenv(var);
    if (!v || !*v) return 0;
    return snprintf(buf, n, "%s%s", v, tail) < (int)n;
}

int syshost__back_font_os_query(const SyshostBackFontOs *o, const char *lang, const char *extra_dir,
                                SyshostBackFontCandidate *out, int max) {
    const SyshostFontName *names = syshost__back_font_names(lang);
    int n = 0;
    // user folders, then the extra folder (the player's own fonts/ next to the game), by file name
    char d1[1024], d2[1024];
    const char *udirs[5];
    if (o->cfg.user_dirs) {
        size_t k = 0;
        for (const char *const *p = o->cfg.user_dirs; *p && k < 3; p++) udirs[k++] = *p;
        if (extra_dir) udirs[k++] = extra_dir;
        udirs[k] = NULL;
    } else {
        size_t k = 0;
#if defined(__APPLE__)
        if (env_dir(d1, sizeof d1, "HOME", "/Library/Fonts")) udirs[k++] = d1;
#else
        const char *xdg = getenv("XDG_DATA_HOME");
        if (xdg && *xdg) { if (env_dir(d1, sizeof d1, "XDG_DATA_HOME", "/fonts")) udirs[k++] = d1; }
        else if (env_dir(d1, sizeof d1, "HOME", "/.local/share/fonts")) udirs[k++] = d1;
        if (env_dir(d2, sizeof d2, "HOME", "/.fonts")) udirs[k++] = d2;
#endif
        if (extra_dir) udirs[k++] = extra_dir;
        udirs[k] = NULL;
    }
    (void)d2;
    n = walk(udirs, names, 3, SYSHOST_BACK_FONT_SRC_USER, out, n, max);
    if (o->cfg.flags & SYSHOST_BACK_FONT_OS_NO_SYSTEM_QUERY) return n;
    // the OS's own query, then its folders
#if defined(__APPLE__)
    n += syshost__back_font_coretext(o, lang, out + n, max - n);
#else
    n = fontconfig_query(o, lang, out, n, max);
#endif
    if (o->cfg.system_dirs) n = walk(o->cfg.system_dirs, names, 4, SYSHOST_BACK_FONT_SRC_SYSTEM, out, n, max);
    else {
#if defined(__APPLE__)
        static const char *const sdirs[] = {"/System/Library/Fonts", "/Library/Fonts", NULL};
#else
        static const char *const sdirs[] = {"/usr/share/fonts", "/usr/local/share/fonts", "/run/host/fonts", NULL};  // the last: inside a Flatpak
#endif
        n = walk(sdirs, names, 4, SYSHOST_BACK_FONT_SRC_SYSTEM, out, n, max);
    }
    return n;
}
#else
typedef int syshost_font_posix_empty_unit;   // (Windows: font_win.c)
#endif
