// src/back/profile.c: the device facts and the profile table (src/back/profiles.tsv, compiled in as
// build/gen/profiles.inc). SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include "audiohost_out.h"

typedef struct Row {
    const char *os, *id, *soc, *server, *transport, *api;
    uint32_t period, target, grow, extra_ms;
    const char *note;
} Row;
static const Row rows[] = {
#include "profiles.inc"
};

static void cpy(char *d, size_t n, const char *s) {   // (a cut copy, on purpose)
    size_t l = strlen(s);
    if (l >= n) l = n - 1;
    memcpy(d, s, l);
    d[l] = 0;
}
static int field(const char *want, const char *have) {   // -1 = no match, 0 = "*", 1 = named and equal
    if (!strcmp(want, "*")) return 0;
    return have && !strcmp(want, have) ? 1 : -1;
}
void audiohost_out_rules_match(const AudiohostOutFacts *f, AudiohostOutRules *p) {
    int best = -1, score = -1;
    for (int i = 0; i < (int)(sizeof rows / sizeof rows[0]); i++) {
        const Row *r = &rows[i];
        int a = field(r->os, f->os), b = field(r->id, f->id), c = field(r->soc, f->soc), d = field(r->server, f->server),
            e = field(r->transport, f->transport);
        if (a < 0 || b < 0 || c < 0 || d < 0 || e < 0) continue;
        int s = a + b + c + d + e;
        if (s >= score) score = s, best = i;
    }
    memset(p, 0, sizeof *p);
    p->size = sizeof *p;
    if (best < 0) { snprintf(p->api, sizeof p->api, "sdl"), snprintf(p->row, sizeof p->row, "(no row)"); return; }
    const Row *r = &rows[best];
    snprintf(p->api, sizeof p->api, "%s", r->api);
    p->period = r->period, p->target = r->target, p->grow = r->grow, p->extra_ms = r->extra_ms;
    snprintf(p->row, sizeof p->row, "%s", r->note);
}

static void read_line_value(const char *path, const char *key, char *out, size_t n) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    size_t kl = strlen(key);
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, key, kl) || line[kl] != '=') continue;
        char *v = line + kl + 1;
        v[strcspn(v, "\r\n")] = 0;
        if (*v == '"') { v++; char *q = strchr(v, '"'); if (q) *q = 0; }
        cpy(out, n, v);
        break;
    }
    fclose(f);
}
void audiohost_out_facts_read(AudiohostOutFacts *f) {
    memset(f, 0, sizeof *f);
    f->size = sizeof *f;
#if defined(__ANDROID__)
    snprintf(f->os, sizeof f->os, "android");
#elif defined(__linux__)
    snprintf(f->os, sizeof f->os, "linux");
#elif defined(_WIN32)
    snprintf(f->os, sizeof f->os, "windows");
#elif defined(__APPLE__)
    snprintf(f->os, sizeof f->os, "macos");
#else
    snprintf(f->os, sizeof f->os, "other");
#endif
    read_line_value("/etc/os-release", "ID", f->id, sizeof f->id);
    if (!f->id[0]) read_line_value("/usr/lib/os-release", "ID", f->id, sizeof f->id);
    if (!f->id[0]) {   // (ROCKNIX writes no ID line: its OS_NAME, lower case)
        read_line_value("/etc/os-release", "OS_NAME", f->id, sizeof f->id);
        for (char *c = f->id; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
    }
    FILE *dt = fopen("/proc/device-tree/compatible", "rb");   // (NUL-separated, most specific first: the SoC is last)
    if (dt) {
        char b[512];
        size_t n = fread(b, 1, sizeof b - 1, dt);
        fclose(dt);
        b[n] = 0;
        while (n && !b[n - 1]) n--;
        size_t s = n;
        while (s && b[s - 1]) s--;
        cpy(f->soc, sizeof f->soc, b + s);
    }
    snprintf(f->transport, sizeof f->transport, "%s", "");
}
