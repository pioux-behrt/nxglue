// displays.ini: the per-monitor HDR calibration, one file for every port (hdr_out.h). Read
// when a HDR swapchain is made, written by the calibration screen (stage 2) through gfxhost__hdr_cal_save. Cold path only.
// SPDX-License-Identifier: MIT
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif
#include "hdr_out.h"

bool gfxhost__hdr_cal_path(const char *env_override, const char *xdg_config_home, const char *home, const char *appdata,
                           char *out, size_t n) {
    if (env_override && *env_override) return snprintf(out, n, "%s", env_override) < (int)n;
#ifdef _WIN32
    (void)xdg_config_home, (void)home;
    const char *a = appdata;
    if (!a || !*a) return false;
    return snprintf(out, n, "%s\\nxglue\\displays.ini", a) < (int)n;
#else
    (void)appdata;
    const char *x = xdg_config_home, *h = home;
    if (x && *x == '/') return snprintf(out, n, "%s/nxglue/displays.ini", x) < (int)n;
    if (h && *h) return snprintf(out, n, "%s/.config/nxglue/displays.ini", h) < (int)n;
    return false;
#endif
}

void gfxhost__hdr_display_key(const char *name, char *out, size_t n) {
    if (!n) return;
    const char *s = name && *name ? name : "default";
    while (*s == ' ' || *s == '\t') s++;
    const char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    size_t k = 0;
    for (; s < end && k + 1 < n; s++) {
        unsigned char c = (unsigned char)*s;
        out[k++] = c < 0x20 || c == 0x7f || c == '[' || c == ']' || c == '=' || c == ';' || c == '#' ? '_' : (char)c;
    }
    while (k && (out[k - 1] == ' ' || out[k - 1] == '\t')) k--;
    out[k] = 0;
    if (!k) snprintf(out, n, "default");
}

// one line [a, e): trimmed copy into buf
static void trim_copy(const char *a, const char *e, char *buf, size_t n) {
    while (a < e && (*a == ' ' || *a == '\t')) a++;
    while (e > a && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
    size_t l = (size_t)(e - a) < n - 1 ? (size_t)(e - a) : n - 1;
    memcpy(buf, a, l);
    buf[l] = 0;
}
// the section a line opens ("" when it opens none)
static bool section_of(const char *a, const char *e, char *name, size_t n) {
    char t[256];
    trim_copy(a, e, t, sizeof t);
    size_t l = strlen(t);
    if (l < 2 || t[0] != '[' || t[l - 1] != ']') return false;
    t[l - 1] = 0;
    trim_copy(t + 1, t + l - 1, name, n);
    return true;
}

bool gfxhost__hdr_cal_parse(const char *text, const char *display, GfxhostHdrCal *out) {
    memset(out, 0, sizeof *out);
    out->black_mnits = -1;
    if (!text) return false;
    char key[160];
    gfxhost__hdr_display_key(display, key, sizeof key);
    bool in = false;
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        if (!e) e = p + strlen(p);
        char sec[160];
        if (section_of(p, e, sec, sizeof sec)) {
            in = !strcmp(sec, key);
            if (in) out->have = true;
        } else if (in) {
            char line[256];
            trim_copy(p, e, line, sizeof line);
            char *eq = strchr(line, '=');
            if (line[0] && line[0] != '#' && line[0] != ';' && eq) {
                *eq = 0;
                char k[64], v[128];
                trim_copy(line, eq, k, sizeof k);
                trim_copy(eq + 1, eq + 1 + strlen(eq + 1), v, sizeof v);
                char *end;
                long x = strtol(v, &end, 10);
                bool num = *v && !*end;
                if (!strcmp(k, "peak_nits") && num && x >= 80 && x <= 10000) out->peak_nits = (int32_t)x;
                else if (!strcmp(k, "black_mnits") && num && x >= 0 && x <= 5000) out->black_mnits = (int32_t)x;
                else if (!strcmp(k, "paper_white") && num && x >= 40 && x <= 1000) out->paper_white = (int32_t)x;
                else if (!strcmp(k, "state")) snprintf(out->state, sizeof out->state, "%s", v);
            }
        }
        p = *e ? e + 1 : e;
    }
    return out->have;
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *b = NULL;
    size_t n = 0, cap = 0;
    for (;;) {
        if (n + 4096 + 1 > cap) {
            if (cap > (1u << 20)) break;   // (a monitor list is small: 1 MB is not one)
            char *nb = realloc(b, cap = cap ? cap * 2 : 8192);
            if (!nb) break;
            b = nb;
        }
        size_t r = fread(b + n, 1, 4096, f);
        n += r;
        if (r < 4096) break;
    }
    fclose(f);
    if (b) b[n] = 0;
    return b;
}

bool gfxhost__hdr_cal_load(const char *path, const char *display, GfxhostHdrCal *out) {
    char *t = path ? read_all(path) : NULL;
    bool r = gfxhost__hdr_cal_parse(t, display, out);
    free(t);
    return r;
}

static int mkdir_p(const char *path) {   // the file's folders
    char d[1024];
    snprintf(d, sizeof d, "%s", path);
    for (char *s = d + 1; *s; s++) {
        if (*s != '/' && *s != '\\') continue;
        char c = *s;
        *s = 0;
#ifdef _WIN32
        _mkdir(d);
#else
        mkdir(d, 0755);
#endif
        *s = c;
    }
    return 0;
}

int gfxhost__hdr_cal_save(const char *path, const char *display, const GfxhostHdrCal *c) {
    if (!path || !c) return EINVAL;
    char key[160];
    gfxhost__hdr_display_key(display, key, sizeof key);
    char *old = read_all(path);
    mkdir_p(path);
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) { free(old); return errno ? errno : EIO; }
    bool skip = false;
    if (!old) fputs("# nxglue: HDR calibration per monitor, shared by every port (written by the calibration screen)\n", f);
    for (const char *p = old ? old : ""; *p;) {   // every other section and line kept as it was
        const char *e = strchr(p, '\n');
        if (!e) e = p + strlen(p);
        char sec[160];
        if (section_of(p, e, sec, sizeof sec)) skip = !strcmp(sec, key);
        if (!skip) fwrite(p, 1, (size_t)(e - p), f), fputc('\n', f);
        p = *e ? e + 1 : e;
    }
    fprintf(f, "[%s]\n", key);
    if (c->peak_nits > 0) fprintf(f, "peak_nits = %d\n", (int)c->peak_nits);
    if (c->black_mnits >= 0) fprintf(f, "black_mnits = %d\n", (int)c->black_mnits);
    if (c->paper_white > 0) fprintf(f, "paper_white = %d\n", (int)c->paper_white);
    fprintf(f, "state = %s\n", c->state[0] ? c->state : "calibrated");
    free(old);
    int r = fflush(f) ? EIO : 0;
#ifndef _WIN32
    if (!r) fsync(fileno(f));
#endif
    if (fclose(f)) r = EIO;
    if (!r && rename(tmp, path) != 0) r = errno ? errno : EIO;
    if (r) remove(tmp);
    return r;
}
