// gfx-host util: system font lookup for ports whose guest asks for the console's shared fonts (gfxhost_util.h,
// "System font lookup"). Port side: this reads the environment, the file system and (Linux) fontconfig; the core
// does none of that.
//
// MOVE NOTE: standalone: C library only, no gfx-host type or call (gfxhost_font.h). It is meant to move as a plain
// file move into sys-host.
//
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#if !defined(_WIN32)
#include <dlfcn.h>
#endif

#include "gfxhost_font.h"

static __thread char g_err[400];
static int fail(int code, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static int fail(int code, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_err, sizeof g_err, fmt, ap);
    va_end(ap);
    return code;
}
const char *gfxhost_font_last_error(void) { return g_err; }

#define FONT_MAX_BYTES (256u << 20)  // no system font is larger; a bigger file is not one we want in memory

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *p = NULL;
    long n;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) <= 0 || (unsigned long)n > FONT_MAX_BYTES || fseek(f, 0, SEEK_SET)) goto out;
    p = malloc((size_t)n + 16);
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = NULL; }
    if (p) { *len = (size_t)n; memset(p + n, 0, 16); }
out:
    fclose(f);
    return p;
}

// ---- script coverage: does the font's cmap map these code points? (formats 4 and 12, Unicode subtables)
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int cmap_sub_has(const uint8_t *s, size_t n, uint32_t cp) {
    if (n < 4) return 0;
    uint32_t fmt = rd16(s);
    if (fmt == 12) {
        if (n < 16) return 0;
        uint32_t ng = rd32(s + 12);
        for (uint32_t i = 0; i < ng && 16 + 12 * (size_t)(i + 1) <= n; i++) {
            const uint8_t *g = s + 16 + 12 * (size_t)i;
            if (cp >= rd32(g) && cp <= rd32(g + 4)) return rd32(g + 8) + (cp - rd32(g)) != 0;
        }
        return 0;
    }
    if (fmt == 4) {
        if (n < 16 || cp > 0xFFFF) return 0;
        uint32_t sx2 = rd16(s + 6);
        size_t endo = 14, starto = 16 + sx2, deltao = 16 + 2 * (size_t)sx2, rangeo = 16 + 3 * (size_t)sx2;
        if (rangeo + sx2 > n) return 0;
        for (uint32_t i = 0; i < sx2 / 2; i++) {
            if (cp > rd16(s + endo + 2 * i)) continue;
            if (cp < rd16(s + starto + 2 * i)) return 0;
            uint32_t ro = rd16(s + rangeo + 2 * i), delta = rd16(s + deltao + 2 * i);
            if (ro == 0) return ((cp + delta) & 0xFFFF) != 0;
            size_t ga = rangeo + 2 * (size_t)i + ro + 2 * (size_t)(cp - rd16(s + starto + 2 * i));
            return ga + 2 <= n && rd16(s + ga) != 0;
        }
    }
    return 0;
}
// 1 if the font maps every code point of the 0-terminated list `cps`
static int sfnt_covers(const uint8_t *d, size_t len, const uint32_t *cps) {
    if (len < 12) return 0;
    uint32_t nt = rd16(d + 4);
    if (12 + 16 * (size_t)nt > len) return 0;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = d + 12 + 16 * (size_t)i;
        if (memcmp(e, "cmap", 4)) continue;
        size_t off = rd32(e + 8), n = rd32(e + 12);
        if (off > len || n > len - off || n < 4) return 0;
        const uint8_t *t = d + off;
        uint32_t nenc = rd16(t + 2);
        for (; *cps; cps++) {
            int found = 0;
            for (uint32_t k = 0; k < nenc && 4 + 8 * (size_t)(k + 1) <= n && !found; k++) {
                const uint8_t *r = t + 4 + 8 * (size_t)k;
                uint32_t plat = rd16(r), enc = rd16(r + 2), so = rd32(r + 4);
                if (!(plat == 0 || (plat == 3 && (enc == 1 || enc == 10))) || so >= n) continue;
                found = cmap_sub_has(t + so, n - so, *cps);
            }
            if (!found) return 0;
        }
        return 1;
    }
    return 0;
}
// .bfttf -> TTF in place. Real layout (VERIFIED on a console dump): bytes 0-3 magic and 4-7 size, both XORed byte-wise
// with the key 49 62 18 06; the magic then reads 0x7F9A0218 big-endian, the size is big-endian and equals the file
// length - 8; bytes 8.. are the sfnt, XORed with the same key repeated (key index = offset mod 4).
// Returns the new length, or 0 and *why = the reason.
static size_t bfttf_decode(uint8_t *d, size_t len, const char **why) {
    static const uint8_t KEY[4] = {0x49, 0x62, 0x18, 0x06};
    if (len < 20) { *why = "bad size (file too short)"; return 0; }
    uint8_t h[8];
    for (int i = 0; i < 8; i++) h[i] = d[i] ^ KEY[i & 3];
    if (h[0] != 0x7F || h[1] != 0x9A || h[2] != 0x02 || h[3] != 0x18) { *why = "bad magic (not a bfttf)"; return 0; }
    size_t size = (size_t)h[4] << 24 | (size_t)h[5] << 16 | (size_t)h[6] << 8 | h[7];
    if (size < 12 || size > len - 8) { *why = "bad size field"; return 0; }
    for (size_t i = 0; i < size; i++) d[i] = d[8 + i] ^ KEY[i & 3];
    return size;
}

// .ttc -> face `index` as its own sfnt (table data copied, offsets rewritten); malloc'd, NULL if bad
static uint8_t *ttc_face(const uint8_t *f, size_t len, uint32_t index, size_t *out_len) {
    if (len < 16 || memcmp(f, "ttcf", 4)) return NULL;
    uint32_t nfaces = be32(f + 8);
    if (index >= nfaces || 12 + 4 * (size_t)(index + 1) > len) return NULL;
    uint32_t o = be32(f + 12 + 4 * index);
    if ((size_t)o + 12 > len) return NULL;
    uint32_t nt = (uint32_t)f[o + 4] << 8 | f[o + 5];
    if ((size_t)o + 12 + 16 * (size_t)nt > len) return NULL;
    size_t total = 12 + 16 * (size_t)nt;
    for (uint32_t i = 0; i < nt; i++) {
        uint32_t n = be32(f + o + 12 + 16 * i + 12);
        if (n > len) return NULL;
        total += (n + 3) & ~3u;
    }
    uint8_t *out = calloc(1, total + 16);
    if (!out) return NULL;
    memcpy(out, f + o, 12);
    size_t pos = 12 + 16 * (size_t)nt;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = f + o + 12 + 16 * i;
        uint32_t off = be32(e + 8), n = be32(e + 12);
        if ((size_t)off + n > len) { free(out); return NULL; }
        memcpy(out + 12 + 16 * i, e, 8);  // tag, checksum
        put32(out + 12 + 16 * i + 8, (uint32_t)pos);
        put32(out + 12 + 16 * i + 12, n);
        memcpy(out + pos, f + off, n);
        pos += (n + 3) & ~3u;
    }
    *out_len = total;
    return out;
}

// What a single sfnt holds: its outline kind, and whether it has a cmap. 0 / 0 for anything that isn't one.
static uint32_t sfnt_outlines(const uint8_t *d, size_t len, int *has_cmap) {
    *has_cmap = 0;
    if (len < 12) return GFXHOST_FONT_OUTLINES_OTHER;
    uint32_t ver = be32(d);
    if (ver != 0x00010000u && ver != 0x74727565u /* 'true' */ && ver != 0x4F54544Fu /* 'OTTO' */) return GFXHOST_FONT_OUTLINES_OTHER;
    uint32_t nt = (uint32_t)d[4] << 8 | d[5];
    if (12 + 16 * (size_t)nt > len) return GFXHOST_FONT_OUTLINES_OTHER;
    int glyf = 0, cff = 0;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = d + 12 + 16 * i;
        if (!memcmp(e, "glyf", 4)) glyf = 1;
        else if (!memcmp(e, "CFF ", 4) || !memcmp(e, "CFF2", 4)) cff = 1;
        else if (!memcmp(e, "cmap", 4)) *has_cmap = 1;
    }
    return glyf ? GFXHOST_FONT_OUTLINES_TRUETYPE : cff ? GFXHOST_FONT_OUTLINES_CFF : GFXHOST_FONT_OUTLINES_OTHER;
}

static int ends_with(const char *s, const char *suf) {
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && !strcasecmp(s + n - m, suf);
}

// Code points a Standard (Japanese) font must map: a, A (kana), god, sun (kanji), plus Latin A, a, 0 (a CJK-only font such as DroidSansFallback crashes the game: it looks Latin glyphs up). Applied to the user and OS fonts (steps 3
// and 4) unless GFXHOST_FONT_NO_COVERAGE: a Latin-only font such as DejaVu is skipped so the bundled M+ 1p answers.
static const uint32_t COVER_JA[] = {0x3042, 0x30A2, 0x795E, 0x65E5, 0x41, 0x61, 0x30, 0};

// One line per rejected source (stderr, "[font] skip <path>: <reason>"), so a broken dump or a Latin-only font is never silent.
static void skip_log(const char *path, const char *why) { fprintf(stderr, "[font] skip %s: %s\n", path, why); }

// Reads path into out (decoded, one sfnt). need_tt: refuse anything that isn't TrueType-with-cmap. cover (0-terminated code
// points, may be NULL): the font must map them all. 0 = no usable font (a skip line says why, a missing file included).
static int load_path(const char *path, uint32_t index, int need_tt, const uint32_t *cover, uint32_t source, GfxhostFont *out) {
    size_t len;
    const char *why = NULL;
    uint8_t *d = read_file(path, &len);
    if (!d) { skip_log(path, "missing file"); return 0; }
    if (ends_with(path, ".bfttf")) {
        len = bfttf_decode(d, len, &why);
        if (!len) { skip_log(path, why ? why : "decode failure"); free(d); return 0; }
    } else if (len >= 4 && !memcmp(d, "ttcf", 4)) {
        size_t l2;
        uint8_t *f = ttc_face(d, len, index, &l2);
        free(d);
        if (!f) { skip_log(path, "decode failure (collection face)"); return 0; }
        d = f;
        len = l2;
    }
    int cmap;
    uint32_t ol = sfnt_outlines(d, len, &cmap);
    if (ol == GFXHOST_FONT_OUTLINES_OTHER) why = "not an sfnt font (decode failure)";
    else if (need_tt && ol != GFXHOST_FONT_OUTLINES_TRUETYPE) why = "CFF outlines, TrueType needed";
    else if (need_tt && !cmap) why = "no cmap";
    else if (cover && !sfnt_covers(d, len, cover)) why = "no coverage (needs kana, kanji and Latin letters)";
    else if (strlen(path) >= sizeof out->path) why = "path too long";
    if (why) { skip_log(path, why); free(d); return 0; }
    out->data = d;
    out->len = len;
    out->source = source;
    out->outlines = ol;
    snprintf(out->path, sizeof out->path, "%s", path);
    return 1;
}

// ---- file-name search in font folders ----------------------------------------------------------------------------

// Looks for the names in dir (depth levels of sub-folders); keeps in best[] the path of the lowest-ranked name found
// (rank = its index in names). A name ranks before any other name later in the list; the first folder wins a tie.
typedef struct { char path[1024]; int rank; } Best;

static void search_dir(const char *dir, const char *const *names, int depth, Best *best) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char p[1024];
        if (snprintf(p, sizeof p, "%s/%s", dir, de->d_name) >= (int)sizeof p) continue;
        for (int i = 0; names[i] && (best->rank < 0 || i < best->rank); i++)
            if (!strcasecmp(de->d_name, names[i])) {
                struct stat st;
                if (!stat(p, &st) && S_ISREG(st.st_mode)) {
                    best->rank = i;
                    snprintf(best->path, sizeof best->path, "%s", p);
                }
                break;
            }
        if (depth > 0) {
            struct stat st;
            if (!stat(p, &st) && S_ISDIR(st.st_mode)) search_dir(p, names, depth - 1, best);
        }
    }
    closedir(d);
}

// Sans fonts that are TrueType in the usual distributions, nearest-to-the-console first: a Japanese gothic like
// UD Shin Go where the OS has one, then the common metric-compatible sans families. Not Noto Sans CJK: CFF outlines.
static const char *const builtin_names[] = {
    "YuGothR.ttc", "YuGothM.ttc",
    "\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAE\xE3\x83\x8E\xE8\xA7\x92\xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF W4.ttc",  // Hiragino Sans W4
    "DejaVuSans.ttf", "LiberationSans-Regular.ttf", "NotoSans-Regular.ttf", "Roboto-Regular.ttf", "Arial.ttf", "SegoeUI.ttf",
    "Helvetica.ttc", "FreeSans.ttf", "OpenSans-Regular.ttf", "Ubuntu-R.ttf", "Tahoma.ttf", "Verdana.ttf", NULL};

// names = q->prefer, then the built-in list (concatenated into a fixed array)
static void build_names(const GfxhostFontQuery *q, const char **out, size_t cap) {
    size_t n = 0;
    if (q->prefer)
        for (const char *const *p = q->prefer; *p && n + 1 < cap; p++) out[n++] = *p;
    for (const char *const *p = builtin_names; *p && n + 1 < cap; p++) out[n++] = *p;
    out[n] = NULL;
}

static int try_dirs(const char *const *dirs, const char *const *names, int depth, const uint32_t *cover, uint32_t source, GfxhostFont *out) {
    // the best-ranked name may be unreadable or not TrueType: go on with the names after it until one loads
    for (size_t base = 0; names[base];) {
        Best best = {.rank = -1};
        for (const char *const *d = dirs; *d; d++) search_dir(*d, names + base, depth, &best);
        if (best.rank < 0) return 0;
        if (load_path(best.path, 0, 1, cover, source, out)) return 1;
        base += (size_t)best.rank + 1;
    }
    return 0;
}

// ---- fontconfig, loaded at run time -------------------------------------------------------------------------------

#if !defined(_WIN32) && !defined(__APPLE__)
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

// The first TrueType font fontconfig ranks for "sans-serif" (a CFF one, Noto Sans CJK on many distributions, is
// skipped: the games' font engine wants glyf outlines). 0 if fontconfig isn't there, has no config, or finds none.
static int try_fontconfig(const GfxhostFontQuery *q, const uint32_t *cover, GfxhostFont *out) {
    const char *lib = q->fontconfig_lib ? q->fontconfig_lib : "libfontconfig.so.1";
    void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "[font] skip fontconfig: library %s not available\n", lib); return 0; }
    Fc f;
    *(void **)&f.InitLoadConfigAndFonts = dlsym(h, "FcInitLoadConfigAndFonts");
    *(void **)&f.PatternCreate = dlsym(h, "FcPatternCreate");
    *(void **)&f.PatternAddString = dlsym(h, "FcPatternAddString");
    *(void **)&f.PatternAddInteger = dlsym(h, "FcPatternAddInteger");
    *(void **)&f.ConfigSubstitute = dlsym(h, "FcConfigSubstitute");
    *(void **)&f.DefaultSubstitute = dlsym(h, "FcDefaultSubstitute");
    *(void **)&f.FontSort = dlsym(h, "FcFontSort");
    *(void **)&f.PatternGetString = dlsym(h, "FcPatternGetString");
    *(void **)&f.PatternGetInteger = dlsym(h, "FcPatternGetInteger");
    *(void **)&f.FontSetDestroy = dlsym(h, "FcFontSetDestroy");
    *(void **)&f.PatternDestroy = dlsym(h, "FcPatternDestroy");
    *(void **)&f.ConfigDestroy = dlsym(h, "FcConfigDestroy");
    int ok = 0;
    if (!f.InitLoadConfigAndFonts || !f.PatternCreate || !f.PatternAddString || !f.PatternAddInteger || !f.ConfigSubstitute ||
        !f.DefaultSubstitute || !f.FontSort || !f.PatternGetString || !f.PatternGetInteger || !f.FontSetDestroy ||
        !f.PatternDestroy || !f.ConfigDestroy) {
        dlclose(h);
        return 0;
    }
    void *cfg = f.InitLoadConfigAndFonts();
    void *pat = cfg ? f.PatternCreate() : NULL;
    if (pat) {
        f.PatternAddString(pat, "family", (const unsigned char *)"sans-serif");
        if (cover) f.PatternAddString(pat, "lang", (const unsigned char *)"ja");   // :lang=ja first; coverage is checked on each file anyway
        f.PatternAddInteger(pat, "weight", 80);  // FC_WEIGHT_REGULAR
        f.ConfigSubstitute(cfg, pat, 0 /* FcMatchPattern */);
        f.DefaultSubstitute(pat);
        int res = 0;
        FcSetLite *set = f.FontSort(cfg, pat, 1, NULL, &res);
        for (int i = 0; set && !ok && i < set->nfont && i < 64; i++) {
            unsigned char *file = NULL, *fmt = NULL;
            int index = 0;
            if (f.PatternGetString(set->fonts[i], "file", 0, &file) != 0 || !file) continue;
            if (f.PatternGetString(set->fonts[i], "fontformat", 0, &fmt) == 0 && fmt && strcmp((const char *)fmt, "TrueType")) continue;
            f.PatternGetInteger(set->fonts[i], "index", 0, &index);
            ok = load_path((const char *)file, (uint32_t)(index & 0xFFFF), 1, cover, GFXHOST_FONT_SRC_SYSTEM, out);
        }
        if (set) f.FontSetDestroy(set);
        f.PatternDestroy(pat);
    }
    if (cfg) f.ConfigDestroy(cfg);
    dlclose(h);
    return ok;
}
#else
static int try_fontconfig(const GfxhostFontQuery *q, const uint32_t *cover, GfxhostFont *out) { (void)q; (void)cover; (void)out; return 0; }
#endif

// ---- the public calls ---------------------------------------------------------------------------------------------

static int env_dir(char *buf, size_t n, const char *var, const char *tail) {
    const char *v = getenv(var);
    if (!v || !*v) return 0;
    return snprintf(buf, n, "%s%s", v, tail) < (int)n;
}

int gfxhost_font_find(const GfxhostFontQuery *q, GfxhostFont *out) {
        if (!q || !out) return fail(GFXHOST_FONT_E_INVALID, "%s is NULL", q ? "out" : "q");
    if (q->size < sizeof *q)
        return fail(GFXHOST_FONT_E_INVALID, "q->size %u is below the version-1 size", q->size);
    if (out->size < sizeof *out) return fail(GFXHOST_FONT_E_INVALID, "out->size %u is below %zu", out->size, sizeof *out);
    uint32_t keep = out->size;
    memset(out, 0, sizeof *out);
    out->size = keep;
    GfxhostFontQuery qq = *q;

    // 1. the environment variable
    if (qq.env_name) {
        const char *p = getenv(qq.env_name);
        if (p && *p && load_path(p, 0, 0, NULL, GFXHOST_FONT_SRC_ENV, out)) return GFXHOST_FONT_OK;
    }
    const uint32_t *cover = (qq.flags & GFXHOST_FONT_NO_COVERAGE) ? NULL : COVER_JA;
    // 2. the player's console dump
    const char *fdir = qq.fonts_dir ? qq.fonts_dir : "fonts";
    int dump_names = 0, dump_missing = 0;
    for (const char *const *n = qq.dump_names; n && *n; n++) {
        char p[1024];
        struct stat st;
        dump_names++;
        if (snprintf(p, sizeof p, "%s/%s", fdir, *n) >= (int)sizeof p) continue;
        if (stat(p, &st)) { dump_missing++; continue; }   // absent: one summary line below
        if (load_path(p, 0, 0, NULL, GFXHOST_FONT_SRC_DUMP, out)) return GFXHOST_FONT_OK;
    }
    if (dump_names && dump_missing == dump_names) skip_log(fdir, "no console dump file (missing file)");
    const char *names[64];
    build_names(&qq, names, sizeof names / sizeof *names);
    // 3. the user's font folders
    {
        char d1[1024], d2[1024];
        const char *dirs[5];
        size_t n = 0;
#if defined(_WIN32)
        if (env_dir(d1, sizeof d1, "LOCALAPPDATA", "/Microsoft/Windows/Fonts")) dirs[n++] = d1;
#elif defined(__APPLE__)
        if (env_dir(d1, sizeof d1, "HOME", "/Library/Fonts")) dirs[n++] = d1;
#else
        const char *xdg = getenv("XDG_DATA_HOME");
        if (xdg && *xdg) { if (env_dir(d1, sizeof d1, "XDG_DATA_HOME", "/fonts")) dirs[n++] = d1; }
        else if (env_dir(d1, sizeof d1, "HOME", "/.local/share/fonts")) dirs[n++] = d1;
        if (env_dir(d2, sizeof d2, "HOME", "/.fonts")) dirs[n++] = d2;
#endif
        (void)d2;
        dirs[n++] = fdir;  // a font the player put in the port's fonts/ folder under its own name
        dirs[n] = NULL;
        if (try_dirs(dirs, names, 3, cover, GFXHOST_FONT_SRC_USER, out)) return GFXHOST_FONT_OK;
    }
    // 4. the OS
    if (!(qq.flags & GFXHOST_FONT_NO_SYSTEM_QUERY)) {
        if (try_fontconfig(&qq, cover, out)) return GFXHOST_FONT_OK;
        char w[1024];
        const char *dirs[6];
        size_t n = 0;
#if defined(_WIN32)
        if (env_dir(w, sizeof w, "WINDIR", "/Fonts")) dirs[n++] = w;
        else dirs[n++] = "C:/Windows/Fonts";
#elif defined(__APPLE__)
        (void)w;
        dirs[n++] = "/System/Library/Fonts";
        dirs[n++] = "/Library/Fonts";
#else
        (void)w;
        dirs[n++] = "/usr/share/fonts";
        dirs[n++] = "/usr/local/share/fonts";
        dirs[n++] = "/run/host/fonts";  // inside a Flatpak
#endif
        dirs[n] = NULL;
        if (try_dirs(dirs, names, 4, cover, GFXHOST_FONT_SRC_SYSTEM, out)) return GFXHOST_FONT_OK;
    }
    // 5. the port's bundled font
    if (qq.bundled_path && load_path(qq.bundled_path, 0, 1, NULL, GFXHOST_FONT_SRC_BUNDLED, out)) return GFXHOST_FONT_OK;
    return fail(GFXHOST_FONT_E_NOT_FOUND, "no font: no env file, dump, user or system TrueType sans font, and the bundled font %s%s",
                         qq.bundled_path ? qq.bundled_path : "(none given)", qq.bundled_path ? " is missing or not TrueType" : "");
}

int gfxhost_font_read(const char *path, uint32_t require_truetype, GfxhostFont *out) {
        if (!path || !out) return fail(GFXHOST_FONT_E_INVALID, "%s is NULL", path ? "out" : "path");
    if (out->size < sizeof *out) return fail(GFXHOST_FONT_E_INVALID, "out->size %u is below %zu", out->size, sizeof *out);
    uint32_t keep = out->size;
    memset(out, 0, sizeof *out);
    out->size = keep;
    FILE *f = fopen(path, "rb");
    if (!f) return fail(GFXHOST_FONT_E_NOT_FOUND, "%s: cannot open", path);
    fclose(f);
    if (!load_path(path, 0, require_truetype != 0, NULL, 0, out))
        return fail(GFXHOST_FONT_E_BAD_FONT, "%s: not a %sfont file", path, require_truetype ? "TrueType " : "");
    return GFXHOST_FONT_OK;
}

void gfxhost_font_free(GfxhostFont *f) {
    if (!f) return;
    free(f->data);
    uint32_t keep = f->size;
    memset(f, 0, sizeof *f);
    f->size = keep;
}
