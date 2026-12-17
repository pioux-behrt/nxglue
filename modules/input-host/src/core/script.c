// src/core/script.c: the script grammars, evaluated once per presented frame (inputhost_frame, st_mu held).
//   script       (NXGLUE_DEBUG_SCRIPT=input=...): logical level, passes the gate (rule 3)
//                "frame:NAME:frames,..." NAME = a layout script name, STICK_UP/DOWN/LEFT/RIGHT, RSTICK_..., STICK_<degrees>
//   host_script  (NXGLUE_DEBUG_SCRIPT=host_input=...): host level, through bindings and the menu
//                "frame:key:<key name>:frames" held key, "frame:pad:<pad name>:frames" held pad control,
//                "frame:lstick:<x>/<y>:frames" the left stick (y up, unshaped), "frame:sdlkey|keyev:<key>:frames" and
//                "frame:sdlpad|padev:<pad name>:frames" a press and its release as events (capture sees them),
//                "frame:type:<text>" typed (key events + text; "{Name}" a named key), "frame:shot:<name>" the port's
//   bind_test    (NXGLUE_DEBUG_SCRIPT=bind_test): "frame:pad|key:<control ini>:<host|esc|wait>" a capture, the press 90 frames
//                later; "frame:reset:pad|key"
// The grammar is the v0.2.1 front end's (NXGLUE_DEBUG_SCRIPT=input, NXGLUE_DEBUG_SCRIPT=host_input, NXGLUE_DEBUG_SCRIPT=bind_test), so bench routes keep working.
// State waits (script and host_script): a token "W:<timeout>:log:<regex>" ends a segment. The tokens after it count
//   their frames from the frame the wait was met (the tokens before the first wait: from frame 0, as before), and
//   only the current segment's tokens act (so presses before a wait repeat while it waits, then stop). The wait is
//   met by the first log line, written after the previous wait, that matches <regex> (POSIX extended; no ',' in it);
//   <timeout> frames after its segment began it gives up, logs TIMEOUT and goes on (0: wait for ever). The log is
//   the file in script_log (NXGLUE_DEBUG_LOG=script_log, <prefix>SCRIPT_LOG), else stderr when stderr is a regular file
//   (benches redirect it), read from where it stood at the first frame; the library's own "script:" lines never
//   match. Nothing is read once the last wait is met, and a script without W: tokens costs one test per frame.
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <ctype.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef _WIN32
#include <regex.h>
#endif

#include "internal.h"

// ---- state waits
enum { W_LOGICAL, W_HOST, W_KINDS, W_MAX = 64, W_LINE = 512, W_READ_BUDGET = 1 << 16 };
typedef struct Wait {
    int bad;   // not understood: passed over at once (it still ends its segment)
    uint64_t timeout;
    char pat[160];
#ifndef _WIN32
    regex_t re;
#endif
} Wait;
typedef struct Seq { int n, seg; uint64_t epoch; Wait w[W_MAX]; } Seq;
struct IhWaits {
    Seq s[W_KINDS];
    int fd;
    char src[256];
    char line[W_LINE];
    size_t linen;
    int skipping;   // the rest of an over-long line
};
static const char k_mark[] = "[inputhost] script:";   // (lines the library writes itself: never a match)
static const char *const k_which[W_KINDS] = {"script", "host_script"};

static int is_wait(const char *tok) { return tok[0] == 'W' && tok[1] == ':'; }

// the W: tokens of one script -> q (0 none); a bad token is logged and skipped
static int waits_parse(InputhostInstance *ih, const char *spec, Seq *q, const char *which) {
    if (!spec[0]) return 0;
    char *buf = strdup(spec);
    if (!buf) return 0;
    for (char *save = NULL, *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        if (!is_wait(tok)) continue;
        unsigned long t = 0;
        int at = 0;
        if (q->n >= W_MAX) {
            ih__log(ih, 1, "%s %s: more than %d waits: the rest of the script never runs\n", k_mark, which, W_MAX);
            break;
        }
        Wait *w = &q->w[q->n++];
        snprintf(w->pat, sizeof w->pat, "%s", tok);
        if (sscanf(tok, "W:%lu:log:%n", &t, &at) < 1 || !at || !tok[at]) {
            ih__log(ih, 1, "%s %s: wait \"%.60s\" not understood (W:<timeout>:log:<regex>): passed over\n", k_mark, which, tok);
            w->bad = 1;
            continue;
        }
        w->timeout = t;
        snprintf(w->pat, sizeof w->pat, "%s", tok + at);
#ifndef _WIN32
        int e = regcomp(&w->re, w->pat, REG_EXTENDED | REG_NOSUB);
        if (e) {
            char m[80];
            regerror(e, &w->re, m, sizeof m);
            ih__log(ih, 1, "%s %s: wait /%.60s/: %s (skipped)\n", k_mark, which, w->pat, m);
            w->bad = 1;
        }
#endif
    }
    free(buf);
    return q->n;
}

static int wait_match(Wait *w, const char *line) {
#ifndef _WIN32
    return regexec(&w->re, line, 0, NULL, 0) == 0;
#else
    return strstr(line, w->pat) != NULL;   // (no regex.h: a plain substring)
#endif
}

static void seq_next(InputhostInstance *ih, int k, uint64_t frame, const char *how, const char *line) {
    Seq *q = &ih->waits->s[k];
    ih__log(ih, 2, "%s %s wait %d/%d /%.40s/ %s at frame %llu (+%llu)%s%.90s\n", k_mark, k_which[k], q->seg + 1, q->n,
            q->w[q->seg].pat, how, (unsigned long long)frame, (unsigned long long)(frame - q->epoch), line ? ": " : "",
            line ? line : "");
    q->seg++, q->epoch = frame;
}

static void waits_init(InputhostInstance *ih, uint64_t frame) {
    ih->waits_checked = 1;
    const char *a = ih__str(ih, S_SCRIPT), *b = ih__str(ih, S_HOST_SCRIPT);
    if (!strstr(a, "W:") && !strstr(b, "W:")) return;
    struct IhWaits *W = calloc(1, sizeof *W);
    if (!W) return;
    W->fd = -1;
    ih->waits = W;
    int n = waits_parse(ih, a, &W->s[W_LOGICAL], k_which[W_LOGICAL]) + waits_parse(ih, b, &W->s[W_HOST], k_which[W_HOST]);
    if (!n) return;
    const char *path = ih__str(ih, S_SCRIPT_LOG);
#ifndef _WIN32
    struct stat st;
    if (!path[0] && fstat(2, &st) == 0 && S_ISREG(st.st_mode)) path = "/proc/self/fd/2";
#endif
    if (path[0]) {
        snprintf(W->src, sizeof W->src, "%s", path);
        W->fd = open(path, O_RDONLY);
        if (W->fd >= 0) lseek(W->fd, 0, SEEK_END);
    }
    if (W->fd >= 0) ih__log(ih, 2, "%s %d state wait(s) from frame %llu, log %s\n", k_mark, n, (unsigned long long)frame, W->src);
    else ih__log(ih, 0, "%s %d state wait(s) but no log to read (%s): set script_log; the waits can only time out\n", k_mark, n,
                 path[0] ? path : "stderr is not a regular file");
}

static void waits_line(InputhostInstance *ih, uint64_t frame, const char *line) {
    if (strstr(line, k_mark)) return;
    for (int k = 0; k < W_KINDS; k++) {
        Seq *q = &ih->waits->s[k];
        if (q->seg < q->n && !q->w[q->seg].bad && wait_match(&q->w[q->seg], line)) seq_next(ih, k, frame, "met", line);
    }
}

// once per frame before the scripts: the new log lines, then the timeouts
static void waits_frame(InputhostInstance *ih, uint64_t frame) {
    struct IhWaits *W = ih->waits;
    int pending = 0;
    for (int k = 0; k < W_KINDS; k++) {
        Seq *q = &W->s[k];
        while (q->seg < q->n && q->w[q->seg].bad) seq_next(ih, k, frame, "passed over", NULL);
        pending |= q->seg < q->n;
    }
    if (!pending) {
        if (W->fd >= 0) close(W->fd), W->fd = -1;
        return;
    }
    if (W->fd >= 0) {
        char buf[4096];
        size_t total = 0;
        ssize_t r;
        while (total < W_READ_BUDGET && (r = read(W->fd, buf, sizeof buf)) > 0) {
            total += (size_t)r;
            for (ssize_t i = 0; i < r; i++) {
                if (buf[i] == '\n') {
                    W->line[W->linen] = 0;
                    waits_line(ih, frame, W->line);
                    W->linen = 0, W->skipping = 0;
                } else if (!W->skipping && W->linen < W_LINE - 1) W->line[W->linen++] = buf[i];
                else W->skipping = 1;   // (an over-long line: matched on its first W_LINE - 1 bytes)
            }
        }
    }
    for (int k = 0; k < W_KINDS; k++) {
        Seq *q = &W->s[k];
        if (q->seg < q->n && q->w[q->seg].timeout && frame - q->epoch >= q->w[q->seg].timeout) seq_next(ih, k, frame, "TIMEOUT", NULL);
    }
}

// the token's frame relative to its segment; 0: a W: token or not in the current segment (seg counts W: tokens)
static int seg_frame(const InputhostInstance *ih, int k, const char *tok, int *seg, uint64_t frame, uint64_t *rel) {
    if (is_wait(tok)) { ++*seg; return 0; }
    if (!ih->waits) { *rel = frame; return 1; }
    const Seq *q = &ih->waits->s[k];
    if (*seg != q->seg) return 0;
    *rel = frame - q->epoch;
    return 1;
}

void ih__scripts_free(InputhostInstance *ih) {
    struct IhWaits *W = ih->waits;
    if (!W) return;
    if (W->fd >= 0) close(W->fd);
#ifndef _WIN32
    for (int k = 0; k < W_KINDS; k++) for (int i = 0; i < W->s[k].n; i++) if (!W->s[k].w[i].bad) regfree(&W->s[k].w[i].re);
#endif
    free(W);
    ih->waits = NULL;
}

static void logical_script(InputhostInstance *ih, uint64_t frame) {
    const char *spec = ih__str(ih, S_SCRIPT);
    ih->script_btn = 0;
    memset(ih->script_ax, 0, sizeof ih->script_ax);
    if (!spec[0]) return;
    char *buf = strdup(spec);
    if (!buf) return;
    int32_t *a = ih->script_ax;
    int seg = 0;
    const uint64_t abs_frame = frame;
    for (char *save = NULL, *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        unsigned long start = 0, len = 10;
        char name[32] = "";
        if (!seg_frame(ih, W_LOGICAL, tok, &seg, abs_frame, &frame)) continue;
        if (sscanf(tok, "%lu:%31[A-Z_0-9]:%lu", &start, name, &len) < 2) continue;
        if (frame < start || frame >= start + len) continue;
        if (!strcmp(name, "STICK_UP")) a[1] = 32767;
        else if (!strcmp(name, "STICK_DOWN")) a[1] = -32767;
        else if (!strcmp(name, "STICK_LEFT")) a[0] = -32767;
        else if (!strcmp(name, "STICK_RIGHT")) a[0] = 32767;
        else if (!strcmp(name, "RSTICK_UP")) a[3] = 32767;
        else if (!strcmp(name, "RSTICK_DOWN")) a[3] = -32767;
        else if (!strcmp(name, "RSTICK_LEFT")) a[2] = -32767;
        else if (!strcmp(name, "RSTICK_RIGHT")) a[2] = 32767;
        else if (!strncmp(name, "STICK_", 6) && name[6] >= '0' && name[6] <= '9') {
            double r = atoi(name + 6) * 3.14159265358979 / 180;
            a[0] = (int32_t)lround(cos(r) * 32767), a[1] = (int32_t)lround(sin(r) * 32767);
        }
        for (uint32_t c = 0; c < ih->layout->count; c++) {
            const InputhostControl *ctl = &ih->layout->controls[c];
            if (ctl->kind == INPUTHOST_CTL_BUTTON && ctl->script && !strcmp(name, ctl->script)) ih->script_btn |= ctl->bit;
        }
    }
    free(buf);
}

static int char_key(int ch, int *shift) {   // a typed character -> key usage (US layout)
    *shift = isupper(ch) != 0;
    ch = tolower(ch);
    if (ch >= 'a' && ch <= 'z') return 4 + ch - 'a';
    if (ch >= '1' && ch <= '9') return 30 + ch - '1';
    static const char sym[] = "0\n\x1b\b\t -=[]\\#;'`,./";   // 39 .. 56
    const char *p = strchr(sym, ch);
    return p && ch ? 39 + (int)(p - sym) : 0;
}

// "frame:nav:<keys>" (port commit 9142363): one pad control per letter, 8 frames each (held 4, released 4), for scripted
// menu walks: O = both stick presses, G = Guide, S = Start, U / D / L / R = d-pad, A = east, B = south, '.' = nothing
static uint32_t nav_buttons(uint64_t frame, unsigned long start, const char *keys) {
    size_t n = strlen(keys);
    if (frame < start || frame >= start + 8 * n || (frame - start) % 8 >= 4) return 0;
    switch (keys[(frame - start) / 8]) {
    case 'O': return 1u << INPUTHOST_PADH_LSTICK | 1u << INPUTHOST_PADH_RSTICK;
    case 'G': return 1u << INPUTHOST_PADH_GUIDE;
    case 'S': return 1u << INPUTHOST_PADH_START;
    case 'U': return 1u << INPUTHOST_PADH_DPAD_UP;
    case 'D': return 1u << INPUTHOST_PADH_DPAD_DOWN;
    case 'L': return 1u << INPUTHOST_PADH_DPAD_LEFT;
    case 'R': return 1u << INPUTHOST_PADH_DPAD_RIGHT;
    case 'A': return 1u << INPUTHOST_PADH_EAST;
    case 'B': return 1u << INPUTHOST_PADH_SOUTH;
    default: return 0;
    }
}

static int host_script(InputhostInstance *ih, uint64_t frame) {
    const char *spec = ih__str(ih, S_HOST_SCRIPT);
    if (!spec[0]) return 0;
    char *buf = strdup(spec);
    if (!buf) return 0;
    uint8_t keys[INPUTHOST_KEY_COUNT] = {0};
    uint32_t padm = 0;
    int32_t sx = 0, sy = 0, rx = 0, ry = 0;
    int ui = 0, seg = 0;
    const uint64_t abs_frame = frame;
    for (char *save = NULL, *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        unsigned long start = 0, len = 10;
        char dev[8] = "", name[160] = "";
        if (!seg_frame(ih, W_HOST, tok, &seg, abs_frame, &frame)) continue;
        if (sscanf(tok, "%lu:%7[a-z]:%159[^:]:%lu", &start, dev, name, &len) < 3) continue;
        if (!strcmp(dev, "shot")) continue;   // (the port saves its window)
        if (!strcmp(dev, "nav")) { padm |= nav_buttons(frame, start, name); continue; }
        if (!strcmp(dev, "sdlkey") || !strcmp(dev, "keyev")) {
            if (frame == start || frame == start + len) ih__synthetic_key(ih, inputhost_key_from_name(name), frame == start);
            ui = 1;
            continue;
        }
        if (!strcmp(dev, "sdlpad") || !strcmp(dev, "padev")) {
            int b = inputhost_pad_from_name(name);
            if (b >= 0 && b < INPUTHOST_PADH_LTRIGGER && (frame == start || frame == start + len)) ui |= ih__synthetic_button(ih, b, frame == start);
            continue;
        }
        if (!strcmp(dev, "type")) {
            if (frame != start) continue;
            ih__log(ih, 2, "[inputhost] script: typing \"%s\"\n", name);
            for (const char *p = name; *p; p++) {
                if (*p == '{' && strchr(p, '}')) {
                    char nm[32];
                    size_t n = (size_t)(strchr(p, '}') - p - 1);
                    snprintf(nm, sizeof nm, "%.*s", (int)(n < sizeof nm ? n : sizeof nm - 1), p + 1);
                    int u = inputhost_key_from_name(nm);
                    ih__synthetic_key(ih, u, 1), ih__synthetic_key(ih, u, 0);
                    p += n + 1;
                    continue;
                }
                int shift, u = char_key((unsigned char)*p, &shift);
                ih__synthetic_key(ih, u, 1);
                char t[2] = {*p, 0};
                if (ih->cap.state != INPUTHOST_CAPTURE_WAITING) ih__text_push(ih, t);
                ih__synthetic_key(ih, u, 0);
            }
            continue;
        }
        if (frame < start || frame >= start + len) continue;
        if (!strcmp(dev, "key")) { int u = inputhost_key_from_name(name); if (u) keys[u] = 1; }
        else if (!strcmp(dev, "lstick")) sscanf(name, "%d/%d", &sx, &sy);
        else if (!strcmp(dev, "rstick")) sscanf(name, "%d/%d", &rx, &ry);
        else { int h = inputhost_pad_from_name(name); if (h >= 0) padm |= 1u << h; }
    }
    free(buf);
    int pch = padm != ih->hs_pad || sx != ih->hs_lx || sy != ih->hs_ly || rx != ih->hs_rx || ry != ih->hs_ry;
    memcpy(ih->skeys, keys, sizeof keys);
    ih->hs_pad = padm, ih->hs_lx = sx, ih->hs_ly = sy, ih->hs_rx = rx, ih->hs_ry = ry;
    return ui | pch;
}

static void bind_test(InputhostInstance *ih, uint64_t frame) {
    const char *spec = ih__str(ih, S_BIND_TEST);
    if (!spec[0]) return;
    char *buf = strdup(spec);
    if (!buf) return;
    for (char *save = NULL, *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        unsigned long start = 0;
        char dev[8] = "", in[16] = "", host[40] = "";
        if (sscanf(tok, "%lu:%7[a-z]:%15[a-z_]:%39[^:]", &start, dev, in, host) < 3) continue;
        int dc = !strcmp(!strcmp(dev, "reset") ? in : dev, "key") ? INPUTHOST_DEV_KEYBOARD : INPUTHOST_DEV_PAD;
        if (!strcmp(dev, "reset")) {
            if (frame == start) {
                ih__bindings_reset(ih, 0, dc);
                ih__log(ih, 2, "[inputhost] %s bindings of player 1 reset to the defaults\n", dc == INPUTHOST_DEV_PAD ? "pad" : "key");
            }
            continue;
        }
        int c = inputhost_control_from_name(ih, in);
        const InputhostControl *ctl = ih__ctl(ih, c);
        if (!ctl || (dc == INPUTHOST_DEV_PAD && ctl->kind != INPUTHOST_CTL_BUTTON)) continue;
        if (frame == start) {
            ih->cap.state = INPUTHOST_CAPTURE_WAITING, ih->cap.player = 0, ih->cap.dev_class = dc, ih->cap.control = c, ih->cap.other = -1;
            ih->cap_deadline = ih__now(ih) + 5000ull * 1000000ull;
            ih__log(ih, 2, "[inputhost] script: capture %s %s\n", dev, in);
        }
        if (frame == start + 90 && strcmp(host, "wait")) {
            if (!strcmp(host, "esc")) ih__capture_take(ih, 0, 41);
            else if (dc == INPUTHOST_DEV_KEYBOARD) ih__capture_take(ih, 0, inputhost_key_from_name(host));
            else {
                int h = inputhost_pad_from_name(host);
                if (h >= INPUTHOST_PADH_LTRIGGER) ih__capture_take(ih, 2, h);
                else if (h >= 0) ih__capture_take(ih, 1, h);
            }
        }
    }
    free(buf);
}

int ih__scripts_frame(InputhostInstance *ih, uint64_t frame) {
    if (!ih->waits_checked) waits_init(ih, frame);
    if (ih->waits) waits_frame(ih, frame);
    int ui = host_script(ih, frame);
    bind_test(ih, frame);
    logical_script(ih, frame);
    return ui;
}
