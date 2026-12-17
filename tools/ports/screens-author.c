// SPDX-License-Identifier: MIT
// tools/ports/screens-author.c: authoring tool for ports/<code>/screens.tsv (design research/screen-insets-design-20261215.md
// sections 1 and 4). Dev tool, C only, ships nowhere. Sub-commands:
//   cut      a window shot of a stacked tour stop -> main and sub images (by the run's logged screen rects)
//   scan     one state's sub-screen shots -> PROPOSED widget rows (static non-background regions, nearest corner anchor)
//   preview  a rows file drawn onto the tour's own images at 5 window shapes (placement = gfx-host screen_layout.c, linked)
//   check    the rows grammar: the PRE check `screens-rows` (tools/ports/screens-rows.sh runs it on every ports/*/screens.tsv)
//   draw     flat-colour rectangles to a PNG (the selftest's test images; never a game picture)
// Memory: one image plane at a time (8-bit); scan holds three planes of the sub screen, preview the window plane plus the
// two source images. PNG via sys-host's vendored stb_image / stb_image_write (no new dependency).
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "stb_image.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#include "screen_layout.h"

#define MAX_W 32
#define MAX_SETS 16
#define MAX_TAPS 16
#define MAX_RULES 16
#define NAME_MAX_LEN 23
#define SURF_MAX_W 854   // the largest known second-screen surface (Wii U GamePad); 3DS bottom is 320x240
#define SURF_MAX_H 480

static const char *ANCH[9] = {"top-left", "top", "top-right", "left", "centre", "right", "bottom-left", "bottom", "bottom-right"};
static int die(const char *m) { fprintf(stderr, "screens-author: %s\n", m); return 2; }

// ---------------------------------------------------------------- rows
typedef struct {
    char name[32]; int line, scr; float sx, sy, sw, sh; int at; float dx, dy, scale, opacity; unsigned flags; char sets[160];
} Widget;
enum { F_BARS = 1, F_WINDOW = 2, F_INTEGER = 4, F_NOTOUCH = 8 };
typedef struct {
    Widget w[MAX_W]; int nw;
    char set[MAX_SETS + 2][32]; int ns;
    char tap[MAX_TAPS][32]; int nt;
    int nr, has_screen, surf_w, surf_h; float safe; int tall_hud;
    int errs;
} Rows;

static void err(Rows *R, const char *f, int ln, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
#include <stdarg.h>
static void err(Rows *R, const char *f, int ln, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); printf("FAIL %s:%d: ", f, ln); vprintf(fmt, ap); printf("\n"); va_end(ap); R->errs++;
}
static int in_list(const char *csv, const char *v) {   // v is one of the comma list
    size_t n = strlen(v);
    for (const char *p = csv; *p;) {
        const char *e = strchr(p, ','); size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && !memcmp(p, v, n)) return 1;
        if (!e) break; p = e + 1;
    }
    return 0;
}
static int one_of(const char *v, const char *csv) { return in_list(csv, v); }
static int num(const char *s, float *o) { char *e; if (!*s) return 0; *o = strtof(s, &e); return *e == 0 && isfinite(*o); }
static int inum(const char *s, long *o) { char *e; if (!*s) return 0; *o = strtol(s, &e, 0); return *e == 0; }
static int good_name(const char *s) {
    size_t n = strlen(s); if (n < 1 || n > NAME_MAX_LEN) return 0;
    for (; *s; s++) if (!(islower((unsigned char)*s) || isdigit((unsigned char)*s) || *s == '_' || *s == '-')) return 0;
    return 1;
}
static int has_name(char (*a)[32], int n, const char *s) { for (int i = 0; i < n; i++) if (!strcmp(a[i], s)) return 1; return 0; }

typedef struct { char k[24], v[200]; } KV;
// split args into key=value tokens; "label=" takes the rest of the line (it may hold spaces)
static int split_kv(char *args, KV *kv, int max) {
    int n = 0; char *lab = strstr(args, "label="); char lv[200] = ""; int hasl = 0;
    if (lab && (lab == args || lab[-1] == ' ' || lab[-1] == '\t')) { snprintf(lv, sizeof lv, "%s", lab + 6); *lab = 0; hasl = 1; }
    for (char *t = strtok(args, " \t"); t && n < max; t = strtok(NULL, " \t")) {
        char *eq = strchr(t, '='); if (!eq) { snprintf(kv[n].k, sizeof kv[n].k, "%s", t); kv[n].v[0] = 0; kv[n].v[1] = 1; n++; continue; }
        *eq = 0; snprintf(kv[n].k, sizeof kv[n].k, "%s", t); snprintf(kv[n].v, sizeof kv[n].v, "%s", eq + 1); n++;
    }
    if (hasl && n < max) { strcpy(kv[n].k, "label"); snprintf(kv[n].v, sizeof kv[n].v, "%s", lv); n++; }
    return n;
}
static const char *kvget(KV *kv, int n, const char *k) { for (int i = 0; i < n; i++) if (!strcmp(kv[i].k, k)) return kv[i].v; return NULL; }
static int keys_ok(Rows *R, const char *f, int ln, KV *kv, int n, const char *allowed) {
    int ok = 1;
    for (int i = 0; i < n; i++) {
        if (!in_list(allowed, kv[i].k)) { err(R, f, ln, "unknown key '%s'", kv[i].k); ok = 0; }
        else if (kv[i].v[0] == 0 && kv[i].v[1] == 1) { err(R, f, ln, "key '%s' has no '=value'", kv[i].k); ok = 0; }
        for (int j = 0; j < i; j++) if (!strcmp(kv[i].k, kv[j].k)) { err(R, f, ln, "key '%s' twice", kv[i].k); ok = 0; }
    }
    return ok;
}
static int is_hex_build(const char *b) {
    if (!strcmp(b, "*")) return 1;
    size_t n = strlen(b); if (n < 16 || n > 64) return 0;
    for (; *b; b++) if (!isxdigit((unsigned char)*b)) return 0;
    return 1;
}
static int check_sets_list(Rows *R, const char *f, int ln, const char *csv, int pass2, Rows *dummy) {
    (void)dummy; (void)pass2; (void)R; (void)f; (void)ln; (void)csv; return 1;
}

// Parse and check a rows file. Two passes: pass 1 collects every set / widget / tap name, pass 2 resolves references.
static int rows_parse(const char *path, Rows *R, int verbose) {
    memset(R, 0, sizeof *R); R->safe = 0.02f; R->surf_w = SURF_MAX_W; R->surf_h = SURF_MAX_H;
    strcpy(R->set[R->ns++], "base");
    FILE *fp = fopen(path, "r"); if (!fp) { printf("FAIL %s:0: cannot open\n", path); return 1; }
    static char lines[2048][512]; int nl = 0; char buf[1024];
    while (fgets(buf, sizeof buf, fp) && nl < 2048) {
        size_t l = strlen(buf); while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = 0;
        snprintf(lines[nl++], sizeof lines[0], "%s", buf);
    }
    fclose(fp);
    // pass 1: names
    for (int i = 0; i < nl; i++) {
        char t[512]; snprintf(t, sizeof t, "%s", lines[i]); if (!t[0] || t[0] == '#') continue;
        char *f1 = strtok(t, "\t"), *f2 = strtok(NULL, "\t"), *f3 = strtok(NULL, "\t"); if (!f1 || !f2 || !f3) continue;
        if (!strcmp(f2, "set") && R->ns < MAX_SETS + 1 && !has_name(R->set, R->ns, f3)) snprintf(R->set[R->ns++], 32, "%s", f3);
        if (!strcmp(f2, "set") && !strcmp(f3, "base")) { /* an explicit base set is the implicit one */ }
    }
    char wn[MAX_W + 8][32]; int nwn = 0; char tn[MAX_TAPS + 8][32]; int ntn = 0; int nset_rows = 0; int ndef_base = 0;
    for (int i = 0; i < nl; i++) {
        int ln = i + 1; char t[512]; snprintf(t, sizeof t, "%s", lines[i]);
        if (!t[0] || t[0] == '#') continue;
        // fields: build kind name args (args may be missing only for no-arg rows; all rows here need args)
        char *fld[4]; int nf = 0; char *p = t;
        while (nf < 3) { char *tab = strchr(p, '\t'); if (!tab) break; *tab = 0; fld[nf++] = p; p = tab + 1; }
        fld[nf++] = p;
        if (nf != 4) { err(R, path, ln, "needs 4 tab-separated columns: build kind name args"); continue; }
        const char *build = fld[0], *kind = fld[1], *name = fld[2]; char args[512]; snprintf(args, sizeof args, "%s", fld[3]);
        if (!is_hex_build(build)) { err(R, path, ln, "build '%s' is not * or 16+ hex digits", build); continue; }
        KV kv[16]; int n = split_kv(args, kv, 16);
        if (!strcmp(kind, "screen")) {
            if (strcmp(name, "-")) err(R, path, ln, "the screen row's name is '-'");
            if (R->has_screen) err(R, path, ln, "a second screen row");
            R->has_screen = 1;
            if (!keys_ok(R, path, ln, kv, n, "default,expand,safe,tall,hotkeys,stylus,surface")) continue;
            const char *v;
            if ((v = kvget(kv, n, "default")) && !one_of(v, "hud,main,large,stacked,side,sub")) err(R, path, ln, "default=%s: not hud|main|large|stacked|side|sub", v);
            if ((v = kvget(kv, n, "expand")) && !one_of(v, "on,off")) err(R, path, ln, "expand=%s: not on|off", v);
            if ((v = kvget(kv, n, "hotkeys")) && !one_of(v, "on,off")) err(R, path, ln, "hotkeys=%s: not on|off", v);
            if ((v = kvget(kv, n, "stylus")) && !one_of(v, "free,insets")) err(R, path, ln, "stylus=%s: not free|insets", v);
            if ((v = kvget(kv, n, "tall"))) { if (!one_of(v, "stacked,hud")) err(R, path, ln, "tall=%s: not stacked|hud", v); R->tall_hud = !strcmp(v, "hud"); }
            if ((v = kvget(kv, n, "safe"))) { float f; if (!num(v, &f) || f < 0 || f > 0.25f) err(R, path, ln, "safe=%s: not 0..0.25", v); else R->safe = f; }
            if ((v = kvget(kv, n, "surface"))) {
                int w, h; char x; if (sscanf(v, "%dx%d%c", &w, &h, &x) != 2 || w < 1 || h < 1 || w > 4096 || h > 4096) err(R, path, ln, "surface=%s: not <W>x<H>", v);
                else { R->surf_w = w; R->surf_h = h; }
            }
        } else if (!strcmp(kind, "set")) {
            nset_rows++;
            if (!good_name(name)) err(R, path, ln, "set name '%s': 1..%d bytes of a-z 0-9 _ -", name, NAME_MAX_LEN);
            if (!strcmp(name, "base")) { if (ndef_base++) err(R, path, ln, "set base twice"); }
            else if (nset_rows - ndef_base > 0 && has_name(wn, 0, name)) {}
            if (!keys_ok(R, path, ln, kv, n, "layout,swap,stylus,hold")) continue;
            const char *v;
            if ((v = kvget(kv, n, "layout")) && !one_of(v, "hud,main,large,stacked,side,sub,keep")) err(R, path, ln, "layout=%s: not hud|main|large|stacked|side|sub|keep", v);
            if ((v = kvget(kv, n, "swap")) && !one_of(v, "0,1")) err(R, path, ln, "swap=%s: not 0|1", v);
            if ((v = kvget(kv, n, "stylus")) && !one_of(v, "off,on")) err(R, path, ln, "stylus=%s: not off|on", v);
            long h; if ((v = kvget(kv, n, "hold")) && (!inum(v, &h) || h < 0 || h > 600)) err(R, path, ln, "hold=%s: not 0..600 frames", v);
        } else if (!strcmp(kind, "widget")) {
            if (!good_name(name)) err(R, path, ln, "widget name '%s': 1..%d bytes of a-z 0-9 _ -", name, NAME_MAX_LEN);
            if (has_name(wn, nwn, name)) err(R, path, ln, "widget '%s' twice (a widget placed differently in two states is two rows with two names)", name);
            else if (nwn < MAX_W + 8) snprintf(wn[nwn++], 32, "%s", name);
            if (!keys_ok(R, path, ln, kv, n, "src,at,dx,dy,scale,opacity,fade,sets,flags")) continue;
            Widget wd; memset(&wd, 0, sizeof wd); wd.line = ln; wd.scale = 1; wd.opacity = 1; wd.at = -1; snprintf(wd.name, sizeof wd.name, "%s", name); strcpy(wd.sets, "*");
            const char *v;
            if (!(v = kvget(kv, n, "src"))) err(R, path, ln, "widget has no src=");
            else {
                int s, x, y, w, h; char c;
                if (sscanf(v, "%d:%d,%d,%d,%d%c", &s, &x, &y, &w, &h, &c) != 5 || s < 1 || s > 3) err(R, path, ln, "src=%s: not <screen 1..3>:<x>,<y>,<w>,<h>", v);
                else if (x < 0 || y < 0 || w < 1 || h < 1) err(R, path, ln, "src=%s: crop is empty or negative", v);
                else {
                    int sw = R->surf_w, sh = R->surf_h;
                    if (x + w > sw || y + h > sh) err(R, path, ln, "src=%s: crop outside the %dx%d surface", v, sw, sh);
                    wd.scr = s; wd.sx = (float)x; wd.sy = (float)y; wd.sw = (float)w; wd.sh = (float)h;
                }
            }
            if (!(v = kvget(kv, n, "at"))) err(R, path, ln, "widget has no at=");
            else { for (int a = 0; a < 9; a++) if (!strcmp(v, ANCH[a])) wd.at = a; if (wd.at < 0) err(R, path, ln, "at=%s: not an anchor (top-left .. bottom-right)", v); }
            float f;
            if ((v = kvget(kv, n, "dx"))) { if (!num(v, &f) || fabsf(f) > 2) err(R, path, ln, "dx=%s: not -2..2", v); else wd.dx = f; }
            if ((v = kvget(kv, n, "dy"))) { if (!num(v, &f) || fabsf(f) > 2) err(R, path, ln, "dy=%s: not -2..2", v); else wd.dy = f; }
            if ((v = kvget(kv, n, "scale"))) { if (!num(v, &f) || f <= 0 || f > 8) err(R, path, ln, "scale=%s: not >0..8", v); else wd.scale = f; }
            if ((v = kvget(kv, n, "opacity"))) { if (!num(v, &f) || f < 0 || f > 1) err(R, path, ln, "opacity=%s: not 0..1", v); else wd.opacity = f; }
            if ((v = kvget(kv, n, "fade"))) { float o; int a, fr; char c; if (sscanf(v, "%f@%d/%d%c", &o, &a, &fr, &c) != 3 || o < 0 || o > 1 || a < 0 || fr < 0) err(R, path, ln, "fade=%s: not <opacity>@<after>/<frames>", v); }
            if ((v = kvget(kv, n, "flags"))) {
                char fb[80]; snprintf(fb, sizeof fb, "%s", v);
                for (char *t2 = strtok(fb, ","); t2; t2 = strtok(NULL, ",")) {
                    if (!strcmp(t2, "bars")) wd.flags |= F_BARS; else if (!strcmp(t2, "window")) wd.flags |= F_WINDOW;
                    else if (!strcmp(t2, "integer")) wd.flags |= F_INTEGER; else if (!strcmp(t2, "notouch")) wd.flags |= F_NOTOUCH;
                    else err(R, path, ln, "flags: unknown flag '%s'", t2);
                }
            }
            if ((v = kvget(kv, n, "sets"))) {
                snprintf(wd.sets, sizeof wd.sets, "%s", v);
                if (strcmp(v, "*")) { char sb[160]; snprintf(sb, sizeof sb, "%s", v);
                    for (char *t2 = strtok(sb, ","); t2; t2 = strtok(NULL, ",")) if (!has_name(R->set, R->ns, t2)) err(R, path, ln, "sets=%s: set '%s' is not defined by a set row", v, t2); }
            }
            if (R->nw < MAX_W) R->w[R->nw] = wd;
            R->nw++;
        } else if (!strcmp(kind, "tap")) {
            if (!good_name(name)) err(R, path, ln, "tap name '%s': 1..%d bytes of a-z 0-9 _ -", name, NAME_MAX_LEN);
            if (has_name(tn, ntn, name)) err(R, path, ln, "tap '%s' twice", name); else if (ntn < MAX_TAPS + 8) snprintf(tn[ntn++], 32, "%s", name);
            R->nt++;
            if (!keys_ok(R, path, ln, kv, n, "at,widget,pad,mode,sets,label")) continue;
            const char *at = kvget(kv, n, "at"), *wg = kvget(kv, n, "widget"), *v;
            if ((at != NULL) == (wg != NULL)) err(R, path, ln, "tap needs exactly one of at=<x>,<y> or widget=<name>");
            if (at) { int x, y; char c; if (sscanf(at, "%d,%d%c", &x, &y, &c) != 2 || x < 0 || y < 0 || x >= R->surf_w || y >= R->surf_h) err(R, path, ln, "at=%s: not a point inside the %dx%d surface", at, R->surf_w, R->surf_h); }
            if (wg && !has_name(wn, nwn, wg)) {
                int found = 0; for (int j = i + 1; j < nl; j++) { char q[512]; snprintf(q, sizeof q, "%s", lines[j]); char *a1 = strchr(q, '\t'); if (!a1) continue; char *a2 = strchr(a1 + 1, '\t'); if (!a2) continue; char *a3 = strchr(a2 + 1, '\t'); if (!a3) continue; *a3 = 0; if (!strncmp(a1 + 1, "widget\t", 7) && !strcmp(a2 + 1, wg)) found = 1; }
                if (!found) err(R, path, ln, "widget=%s: no such widget row", wg);
            }
            if (!(v = kvget(kv, n, "pad"))) err(R, path, ln, "tap has no pad=<control>");
            else { for (const char *c = v; *c; c++) if (!(islower((unsigned char)*c) || isdigit((unsigned char)*c) || *c == '_')) { err(R, path, ln, "pad=%s: not a control name (a-z 0-9 _)", v); break; } }
            if ((v = kvget(kv, n, "mode")) && !one_of(v, "tap,hold")) err(R, path, ln, "mode=%s: not tap|hold", v);
            if ((v = kvget(kv, n, "sets")) && strcmp(v, "*")) { char sb[160]; snprintf(sb, sizeof sb, "%s", v);
                for (char *t2 = strtok(sb, ","); t2; t2 = strtok(NULL, ",")) if (!has_name(R->set, R->ns, t2)) err(R, path, ln, "sets=%s: set '%s' is not defined by a set row", v, t2); }
            if ((v = kvget(kv, n, "label")) && (!*v || strlen(v) > 40)) err(R, path, ln, "label: 1..40 bytes of our own text");
        } else if (!strcmp(kind, "state")) {
            R->nr++;
            if (!good_name(name)) err(R, path, ln, "state name '%s': 1..%d bytes of a-z 0-9 _ -", name, NAME_MAX_LEN);
            if (!keys_ok(R, path, ln, kv, n, "set,mem,chain,type,mask,eq,ne,in")) continue;
            const char *v, *sv = kvget(kv, n, "set");
            if (!sv) err(R, path, ln, "state has no set="); else if (!has_name(R->set, R->ns, sv)) err(R, path, ln, "set=%s: no such set row", sv);
            if (!(v = kvget(kv, n, "mem")) || !*v) err(R, path, ln, "state has no mem=<[module+]0xOFF or symbol>");
            if ((v = kvget(kv, n, "type")) == NULL || !one_of(v, "u8,u16,u32")) err(R, path, ln, "type= is required: u8|u16|u32");
            long x; if ((v = kvget(kv, n, "mask")) && (!inum(v, &x) || x == 0)) err(R, path, ln, "mask=%s: not a non-zero number", v);
            int cmp = (kvget(kv, n, "eq") != NULL) + (kvget(kv, n, "ne") != NULL) + (kvget(kv, n, "in") != NULL);
            if (cmp != 1) err(R, path, ln, "state needs exactly one of eq= ne= in=");
            if ((v = kvget(kv, n, "eq")) && !inum(v, &x)) err(R, path, ln, "eq=%s: not a number", v);
            if ((v = kvget(kv, n, "ne")) && !inum(v, &x)) err(R, path, ln, "ne=%s: not a number", v);
            if ((v = kvget(kv, n, "in"))) { char sb[200]; snprintf(sb, sizeof sb, "%s", v); int c = 0; for (char *t2 = strtok(sb, ","); t2; t2 = strtok(NULL, ",")) { c++; if (!inum(t2, &x)) err(R, path, ln, "in=%s: '%s' is not a number", v, t2); } if (!c) err(R, path, ln, "in= is empty"); }
        } else err(R, path, ln, "unknown kind '%s' (screen set widget tap state)", kind);
    }
    (void)check_sets_list; (void)ndef_base;
    if (R->nw > MAX_W) err(R, path, 0, "%d widgets: over the limit of %d", R->nw, MAX_W);
    if (R->ns > MAX_SETS) err(R, path, 0, "%d sets (with base): over the limit of %d", R->ns, MAX_SETS);
    if (R->nt > MAX_TAPS) err(R, path, 0, "%d taps: over the limit of %d", R->nt, MAX_TAPS);
    if (R->nr > MAX_RULES) err(R, path, 0, "%d state rules: over the limit of %d", R->nr, MAX_RULES);
    if (verbose && !R->errs) printf("PASS %s: %d widgets, %d sets, %d taps, %d state rules\n", path, R->nw, R->ns, R->nt, R->nr);
    return R->errs != 0;
}

// ---------------------------------------------------------------- images (RGB8)
static uint8_t *img_load(const char *p, int *w, int *h) {
    int c; uint8_t *d = stbi_load(p, w, h, &c, 3);
    if (!d) fprintf(stderr, "screens-author: cannot read PNG %s\n", p);
    return d;
}
static int img_save(const char *p, const uint8_t *d, int w, int h) {
    if (!stbi_write_png(p, w, h, 3, d, w * 3)) { fprintf(stderr, "screens-author: cannot write %s\n", p); return 1; }
    return 0;
}
static int parse_rc(const char *s, int *r) { char c; return sscanf(s, "%d,%d,%d,%d%c", r, r + 1, r + 2, r + 3, &c) == 4 && r[2] > 0 && r[3] > 0 && r[0] >= 0 && r[1] >= 0; }
static int parse_wh(const char *s, int *w, int *h) { char c; return sscanf(s, "%dx%d%c", w, h, &c) == 2 && *w > 0 && *h > 0 && *w <= 8192 && *h <= 8192; }
static void put(uint8_t *d, int W, int H, int x, int y, int r, int g, int b) { if (x >= 0 && y >= 0 && x < W && y < H) { uint8_t *p = d + ((size_t)y * W + x) * 3; p[0] = r; p[1] = g; p[2] = b; } }
static void box(uint8_t *d, int W, int H, int x, int y, int w, int h, int r, int g, int b) {
    for (int i = 0; i < w; i++) { put(d, W, H, x + i, y, r, g, b); put(d, W, H, x + i, y + h - 1, r, g, b); }
    for (int j = 0; j < h; j++) { put(d, W, H, x, y + j, r, g, b); put(d, W, H, x + w - 1, y + j, r, g, b); }
}
static const int PAL[6][3] = {{255, 64, 64}, {64, 255, 64}, {64, 160, 255}, {255, 220, 40}, {255, 64, 255}, {40, 240, 240}};

// cut: crop a rect of the window shot (window pixels), optionally nearest-resampled to the screen's native size
static int crop_to(const uint8_t *src, int W, int H, const int *rc, int nw, int nh, const char *out) {
    if (rc[0] + rc[2] > W || rc[1] + rc[3] > H) { fprintf(stderr, "screens-author: rect %d,%d,%d,%d is outside the %dx%d shot\n", rc[0], rc[1], rc[2], rc[3], W, H); return 1; }
    int ow = nw ? nw : rc[2], oh = nh ? nh : rc[3];
    uint8_t *o = malloc((size_t)ow * oh * 3); if (!o) return 1;
    for (int y = 0; y < oh; y++) for (int x = 0; x < ow; x++) {
        int sx = rc[0] + (int)(((int64_t)(2 * x + 1) * rc[2]) / (2 * ow)), sy = rc[1] + (int)(((int64_t)(2 * y + 1) * rc[3]) / (2 * oh));
        memcpy(o + ((size_t)y * ow + x) * 3, src + ((size_t)sy * W + sx) * 3, 3);
    }
    int r = img_save(out, o, ow, oh); free(o); return r;
}
static int cmd_cut(int argc, char **argv) {
    int m[4] = {0}, s[4] = {0}, hm = 0, hs = 0, mw = 0, mh = 0, sw = 0, sh = 0; const char *in = NULL, *pre = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--main") && i + 1 < argc) { if (!parse_rc(argv[++i], m)) return die("--main x,y,w,h"); hm = 1; }
        else if (!strcmp(argv[i], "--sub") && i + 1 < argc) { if (!parse_rc(argv[++i], s)) return die("--sub x,y,w,h"); hs = 1; }
        else if (!strcmp(argv[i], "--main-native") && i + 1 < argc) { if (!parse_wh(argv[++i], &mw, &mh)) return die("--main-native WxH"); }
        else if (!strcmp(argv[i], "--sub-native") && i + 1 < argc) { if (!parse_wh(argv[++i], &sw, &sh)) return die("--sub-native WxH"); }
        else if (!in) in = argv[i]; else if (!pre) pre = argv[i]; else return die("cut: too many arguments");
    }
    if (!in || !pre || (!hm && !hs)) return die("usage: cut --main x,y,w,h --sub x,y,w,h [--main-native WxH] [--sub-native WxH] shot.png out-prefix");
    int W, H; uint8_t *d = img_load(in, &W, &H); if (!d) return 1;
    int rc = 0; char o[1024];
    if (hm) { snprintf(o, sizeof o, "%s-main.png", pre); rc |= crop_to(d, W, H, m, mw, mh, o); }
    if (hs) { snprintf(o, sizeof o, "%s-sub.png", pre); rc |= crop_to(d, W, H, s, sw, sh, o); }
    free(d); return rc;
}

// scan
typedef struct { int x0, y0, x1, y1; long px; } Reg;
static int cmd_scan(int argc, char **argv) {
    int W = 0, H = 0, thr = 12, gap = 4, minpx = 24, scr = 1; const char *set = "base", *out = NULL, *chg = NULL; int ni = 0; const char *imgs[512];
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--size") && i + 1 < argc) { if (!parse_wh(argv[++i], &W, &H)) return die("--size WxH"); }
        else if (!strcmp(argv[i], "--set") && i + 1 < argc) set = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(argv[i], "--changed") && i + 1 < argc) chg = argv[++i];
        else if (!strcmp(argv[i], "--thr") && i + 1 < argc) thr = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--gap") && i + 1 < argc) gap = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--min") && i + 1 < argc) minpx = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--screen") && i + 1 < argc) scr = atoi(argv[++i]);
        else if (ni < 512) imgs[ni++] = argv[i];
    }
    if (!W || !ni || !out || !good_name(set) || scr < 1 || scr > 3) return die("usage: scan --size WxH --set name [--screen 1] [--thr 12] [--gap 4] [--min 24] --out proposed.tsv [--changed changed.png] sub1.png [sub2.png ...]");
    size_t N = (size_t)W * H; uint8_t *mn = malloc(N), *mx = malloc(N), *mask = malloc(N); uint32_t *stk = malloc(N * sizeof *stk);
    if (!mn || !mx || !mask || !stk) return die("out of memory");
    uint32_t hist[256] = {0}; int used = 0;
    for (int k = 0; k < ni; k++) {
        int w, h; uint8_t *d = img_load(imgs[k], &w, &h); if (!d) return 1;   // one image at a time
        if (w != W || h != H) { fprintf(stderr, "screens-author: %s is %dx%d, want %dx%d\n", imgs[k], w, h, W, H); free(d); return 1; }
        for (size_t i = 0; i < N; i++) {
            uint8_t l = (uint8_t)((77 * d[i * 3] + 150 * d[i * 3 + 1] + 29 * d[i * 3 + 2]) >> 8);
            if (!used) { mn[i] = mx[i] = l; hist[l]++; } else { if (l < mn[i]) mn[i] = l; if (l > mx[i]) mx[i] = l; }
        }
        used++; free(d);
    }
    int bg = 0; for (int i = 1; i < 256; i++) if (hist[i] > hist[bg]) bg = i;   // background = the most common luminance of the first image
    if (chg) {   // changed map: white = moved between the state's shots
        uint8_t *c = malloc(N * 3); if (!c) return die("out of memory");
        for (size_t i = 0; i < N; i++) { uint8_t v = (mx[i] - mn[i] > thr) ? 255 : 0; c[i * 3] = c[i * 3 + 1] = c[i * 3 + 2] = v; }
        if (img_save(chg, c, W, H)) return 1; free(c);
    }
    // foreground = static across the shots (range <= thr) and not background
    for (size_t i = 0; i < N; i++) mask[i] = (mx[i] - mn[i] <= thr) && abs((int)mx[i] - bg) > thr;
    Reg reg[512]; int nr = 0;
    for (size_t s0 = 0; s0 < N; s0++) {
        if (mask[s0] != 1) continue;
        Reg r = {W, H, -1, -1, 0}; int sp = 0; stk[sp++] = (uint32_t)s0; mask[s0] = 2;
        while (sp) {
            uint32_t p = stk[--sp]; int x = (int)(p % W), y = (int)(p / W);
            if (x < r.x0) r.x0 = x; if (y < r.y0) r.y0 = y; if (x > r.x1) r.x1 = x; if (y > r.y1) r.y1 = y; r.px++;
            if (x > 0 && mask[p - 1] == 1) { mask[p - 1] = 2; stk[sp++] = p - 1; }
            if (x + 1 < W && mask[p + 1] == 1) { mask[p + 1] = 2; stk[sp++] = p + 1; }
            if (y > 0 && mask[p - W] == 1) { mask[p - W] = 2; stk[sp++] = p - W; }
            if (y + 1 < H && mask[p + W] == 1) { mask[p + W] = 2; stk[sp++] = p + W; }
        }
        if (r.px >= minpx && nr < 512) reg[nr++] = r;
    }
    for (int again = 1; again;) {   // merge regions closer than gap px
        again = 0;
        for (int i = 0; i < nr; i++) for (int j = i + 1; j < nr; j++)
            if (reg[i].x0 - gap <= reg[j].x1 && reg[j].x0 - gap <= reg[i].x1 && reg[i].y0 - gap <= reg[j].y1 && reg[j].y0 - gap <= reg[i].y1) {
                if (reg[j].x0 < reg[i].x0) reg[i].x0 = reg[j].x0; if (reg[j].y0 < reg[i].y0) reg[i].y0 = reg[j].y0;
                if (reg[j].x1 > reg[i].x1) reg[i].x1 = reg[j].x1; if (reg[j].y1 > reg[i].y1) reg[i].y1 = reg[j].y1;
                reg[i].px += reg[j].px; reg[j] = reg[--nr]; again = 1; j--;
            }
    }
    for (int i = 0; i < nr; i++) for (int j = i + 1; j < nr; j++)   // order: top to bottom, left to right
        if (reg[j].y0 < reg[i].y0 || (reg[j].y0 == reg[i].y0 && reg[j].x0 < reg[i].x0)) { Reg t = reg[i]; reg[i] = reg[j]; reg[j] = t; }
    FILE *f = fopen(out, "a"); if (!f) return die("cannot write --out");
    fprintf(f, "# PROPOSED by screens-author scan (set %s, %d shot(s), bg luma %d): review by hand, names and sets are placeholders\n", set, used, bg);
    for (int i = 0; i < nr; i++) {
        int w = reg[i].x1 - reg[i].x0 + 1, h = reg[i].y1 - reg[i].y0 + 1;
        int right = (reg[i].x0 + w / 2) >= W / 2, bottom = (reg[i].y0 + h / 2) >= H / 2;
        const char *at = ANCH[(bottom ? 6 : 0) + (right ? 2 : 0)];
        char nm[40]; snprintf(nm, sizeof nm, "%.18s_%d", set, i + 1);
        fprintf(f, "*\twidget\t%s\tsrc=%d:%d,%d,%d,%d at=%s dx=0 dy=0 scale=1 sets=%s\n", nm, scr, reg[i].x0, reg[i].y0, w, h, at, strcmp(set, "base") ? set : "*");
    }
    fclose(f); printf("scan %s: %d region(s) -> %s\n", set, nr, out);
    free(mn); free(mx); free(mask); free(stk); return 0;
}

// preview
static void blit(uint8_t *dst, int W, int H, const ScreenRect *r, const uint8_t *src, int sw, int sh, const float *crop, float op, int rot) {
    // draw the crop (sx,sy,sw,sh of src) into the rect r (window pixels), nearest, rotation 0 only is drawn (the previews are unrotated)
    (void)rot; int x0 = (int)r->x, y0 = (int)r->y, w = (int)r->w, h = (int)r->h; if (w < 1 || h < 1) return;
    float cx = crop ? crop[0] : 0, cy = crop ? crop[1] : 0, cw = crop ? crop[2] : (float)sw, ch = crop ? crop[3] : (float)sh;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int dx = x0 + x, dy = y0 + y; if (dx < 0 || dy < 0 || dx >= W || dy >= H) continue;
        int sx = (int)(cx + (x + 0.5f) * cw / w), sy = (int)(cy + (y + 0.5f) * ch / h); if (sx >= sw) sx = sw - 1; if (sy >= sh) sy = sh - 1;
        const uint8_t *s = src + ((size_t)sy * sw + sx) * 3; uint8_t *d = dst + ((size_t)dy * W + dx) * 3;
        for (int c = 0; c < 3; c++) d[c] = (uint8_t)(d[c] + (s[c] - d[c]) * op);
    }
}
static int shown_in(const Widget *w, const char *set) { return !strcmp(w->sets, "*") || in_list(w->sets, set); }
static int cmd_preview(int argc, char **argv) {
    const char *rows = NULL, *mainp = NULL, *subp = NULL, *set = "base", *outd = NULL; float hudscale = 1;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--main") && i + 1 < argc) mainp = argv[++i];
        else if (!strcmp(argv[i], "--sub") && i + 1 < argc) subp = argv[++i];
        else if (!strcmp(argv[i], "--set") && i + 1 < argc) set = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) outd = argv[++i];
        else if (!strcmp(argv[i], "--hud-scale") && i + 1 < argc) hudscale = (float)atof(argv[++i]);
        else if (!rows) rows = argv[i]; else return die("preview: too many arguments");
    }
    if (!rows || !mainp || !subp || !outd) return die("usage: preview rows.tsv --main main.png --sub sub.png [--set name] [--hud-scale 1] --out dir");
    Rows *R = malloc(sizeof *R); if (!R) return 1;
    if (rows_parse(rows, R, 0)) { free(R); return 1; }
    int mw, mh, sw, sh; uint8_t *mi = img_load(mainp, &mw, &mh); if (!mi) return 1; uint8_t *si = img_load(subp, &sw, &sh); if (!si) return 1;
    static const struct { const char *n; int w, h; } SHAPES[5] = {{"16x9", 1280, 720}, {"16x10", 1280, 800}, {"4x3", 1024, 768}, {"21x9", 1680, 720}, {"upright", 720, 1280}};
    ScreenIn in[2] = {{(float)mw / mh, 1, (uint32_t)mw, (uint32_t)mh, 0}, {(float)sw / sh, 0, (uint32_t)sw, (uint32_t)sh, 0}};
    int topalign = 0;
    for (int i = 0; i < R->nw && i < MAX_W; i++) if (shown_in(&R->w[i], set) && (R->w[i].flags & F_BARS) && R->w[i].at >= 6) topalign = 1;
    for (int s = 0; s < 5; s++) {
        int W = SHAPES[s].w, H = SHAPES[s].h; uint8_t *win = malloc((size_t)W * H * 3); if (!win) return 1; memset(win, 28, (size_t)W * H * 3);
        ScreenArea a = {0, 0, (float)W, (float)H, SCREEN_SINGLE_HUD, 0, 0, 0, 0}; ScreenRect rc[2];
        if (!screen_layout(&a, in, 2, rc)) { free(win); continue; }
        // placement rules of design 1.2 not (yet) in screen_layout.c: top-align when a shown widget has bars + a bottom anchor
        // (the free space becomes one strip); the bar test; the safe margin. GAP: gfx-host gfx-hud-sets carries these (follow-up).
        if (topalign && rc[0].y > 0) rc[0].y = 0;
        blit(win, W, H, &rc[0], mi, mw, mh, NULL, 1, 0);
        int k = 0;
        for (int i = 0; i < R->nw && i < MAX_W; i++) {
            const Widget *w = &R->w[i]; if (!shown_in(w, set)) continue;
            HudIn h = {(uint32_t)w->scr, w->sx, w->sy, w->sw, w->sh, (uint32_t)w->at, (w->flags & F_WINDOW) ? SCREEN_HUD_IN_WINDOW : 0, w->dx, w->dy, w->scale * hudscale};
            ScreenArea aa = a; ScreenRect o; float crop[4];
            if (!(w->flags & F_WINDOW) && (w->flags & F_BARS)) {   // sit in the bar when the bar on the anchor side is as large as the widget
                screen_hud(&aa, in, 2, rc, &h, 1, &o, crop);
                float bar = (w->at >= 6) ? H - (rc[0].y + rc[0].h) : (w->at <= 2) ? rc[0].y : (w->at == 3) ? rc[0].x : (w->at == 5) ? W - (rc[0].x + rc[0].w) : 0;
                float need = (w->at >= 6 || w->at <= 2) ? o.h : o.w;
                if (bar >= need && need > 0) h.flags |= SCREEN_HUD_IN_WINDOW;
            }
            if (h.flags & SCREEN_HUD_IN_WINDOW) { float m = R->safe * H; aa.x += m; aa.y += m; aa.w -= 2 * m; aa.h -= 2 * m; }
            screen_hud(&aa, in, 2, rc, &h, 1, &o, crop);
            if (!o.visible) continue;
            blit(win, W, H, &o, si, sw, sh, crop, w->opacity, 0);
            box(win, W, H, (int)o.x, (int)o.y, (int)o.w, (int)o.h, PAL[k % 6][0], PAL[k % 6][1], PAL[k % 6][2]);
            printf("%s %s %s: rect %d,%d %dx%d\n", SHAPES[s].n, set, w->name, (int)o.x, (int)o.y, (int)o.w, (int)o.h); k++;
        }
        char p[1024]; snprintf(p, sizeof p, "%s/%s-%s.png", outd, set, SHAPES[s].n); int r = img_save(p, win, W, H); free(win); if (r) return 1;
    }
    int k = 0;   // the sub image with the crop outlines (all widgets shown in this set)
    for (int i = 0; i < R->nw && i < MAX_W; i++) if (shown_in(&R->w[i], set)) { const Widget *w = &R->w[i];
        box(si, sw, sh, (int)w->sx, (int)w->sy, (int)w->sw, (int)w->sh, PAL[k % 6][0], PAL[k % 6][1], PAL[k % 6][2]); k++; }
    char p[1024]; snprintf(p, sizeof p, "%s/%s-sub.png", outd, set); int r = img_save(p, si, sw, sh);
    free(mi); free(si); free(R); return r;
}

static int cmd_check(int argc, char **argv) {
    int rc = 0, n = 0; if (argc < 1) return die("usage: check rows.tsv...");
    for (int i = 0; i < argc; i++) { Rows *R = malloc(sizeof *R); if (!R) return 1; rc |= rows_parse(argv[i], R, 1); free(R); n++; }
    return rc;
}
static int cmd_draw(int argc, char **argv) {   // draw out.png W H R,G,B [x,y,w,h,R,G,B]...
    if (argc < 4) return die("usage: draw out.png W H R,G,B [x,y,w,h,R,G,B]...");
    int W = atoi(argv[1]), H = atoi(argv[2]), r, g, b; if (W < 1 || H < 1 || W > 4096 || H > 4096 || sscanf(argv[3], "%d,%d,%d", &r, &g, &b) != 3) return die("draw: bad size or colour");
    uint8_t *d = malloc((size_t)W * H * 3); if (!d) return 1;
    for (size_t i = 0; i < (size_t)W * H; i++) { d[i * 3] = r; d[i * 3 + 1] = g; d[i * 3 + 2] = b; }
    for (int i = 4; i < argc; i++) { int x, y, w, h; if (sscanf(argv[i], "%d,%d,%d,%d,%d,%d,%d", &x, &y, &w, &h, &r, &g, &b) != 7) return die("draw: bad rect");
        for (int yy = y; yy < y + h; yy++) for (int xx = x; xx < x + w; xx++) put(d, W, H, xx, yy, r, g, b); }
    int rr = img_save(argv[0], d, W, H); free(d); return rr;
}

int main(int argc, char **argv) {
    if (argc < 2) return die("usage: screens-author cut|scan|preview|check|draw ... (see tools/ports/screens-author.c)");
    if (!strcmp(argv[1], "cut")) return cmd_cut(argc - 2, argv + 2);
    if (!strcmp(argv[1], "scan")) return cmd_scan(argc - 2, argv + 2);
    if (!strcmp(argv[1], "preview")) return cmd_preview(argc - 2, argv + 2);
    if (!strcmp(argv[1], "check")) return cmd_check(argc - 2, argv + 2);
    if (!strcmp(argv[1], "draw")) return cmd_draw(argc - 2, argv + 2);
    return die("unknown sub-command");
}
