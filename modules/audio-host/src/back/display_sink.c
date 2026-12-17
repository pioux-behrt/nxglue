// src/back/display_sink.c: the display rule's facts (owner 12-10: the default Audio output is the audio sink of the
#define _GNU_SOURCE
// display that shows the game window; no audio there = the OS default). The display -> DRM connector -> ALSA card
// (and PCM device) -> sound server sink -> back-end device name, read from the live system on Linux:
//   connector: /sys/class/drm/card*-<name>: status, EDID monitor name (descriptor 0xFC);
//   ALSA: each card's control device: the "ELD" controls (the monitor name the display gave the audio side) and the
//         "... Jack" controls (plugged); kernel interface only (no libasound);
//   sinks: `pactl list sinks` (PulseAudio or pipewire-pulse; LC_ALL=C): serial, description, alsa.card / alsa.device.
// The parsers and the pick are pure (tests/unit/t_out.c); only audiohost__display_sink does I/O. Not Linux: no rule.
// SPDX-License-Identifier: MIT
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "out_internal.h"

// ---- pure parts
static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == '\t')) s[--n] = 0;
    size_t i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) memmove(s, s + i, n - i + 1);
}
// `key = "value"` (pactl's property lines) -> value; 0 = not this key
static int prop(const char *line, const char *key, char *out, size_t n) {
    size_t k = strlen(key);
    if (strncmp(line, key, k) || strncmp(line + k, " = \"", 4)) return 0;
    const char *v = line + k + 4, *e = strrchr(v, '"');
    if (!e || e < v) return 0;
    snprintf(out, n, "%.*s", (int)(e - v), v);
    return 1;
}
int audiohost__pactl_parse(const char *text, AudiohostSinkFact *s, int max) {
    int n = 0;
    char line[512], v[AUDIOHOST_OUT_NAME];
    AudiohostSinkFact *cur = NULL;
    for (const char *p = text; p && *p;) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        snprintf(line, sizeof line, "%.*s", (int)(len < sizeof line ? len : sizeof line - 1), p);
        p = e ? e + 1 : p + len;
        trim(line);
        if (!strncmp(line, "Sink #", 6)) {
            cur = n < max ? &s[n++] : NULL;
            if (cur) memset(cur, 0, sizeof *cur), cur->serial = atoi(line + 6), cur->card = -1, cur->device = -1;
        } else if (!cur) continue;
        else if (!strncmp(line, "Description: ", 13)) snprintf(cur->desc, sizeof cur->desc, "%s", line + 13);
        else if (prop(line, "alsa.card", v, sizeof v)) cur->card = atoi(v);
        else if (prop(line, "alsa.device", v, sizeof v)) cur->device = atoi(v);
        else if (prop(line, "alsa.card_name", v, sizeof v)) snprintf(cur->card_name, sizeof cur->card_name, "%s", v);
    }
    return n;
}

// EDID: the monitor name descriptor (tag 0xFC) of the base block; "" = none
void audiohost__edid_name(const unsigned char *e, size_t n, char *out, size_t on) {
    out[0] = 0;
    if (n < 128) return;
    for (int d = 54; d + 18 <= 126; d += 18) {
        const unsigned char *b = e + d;
        if (b[0] || b[1] || b[3] != 0xFC) continue;
        char t[14];
        int k = 0;
        for (int i = 5; i < 18 && b[i] != 0x0A && b[i]; i++) t[k++] = (char)b[i];
        t[k] = 0;
        trim(t);
        snprintf(out, on, "%s", t);
        return;
    }
}
// ELD (HDMI 1.4 / CEA-861 baseline, after the 4-byte header): byte 4 low 5 bits = monitor name length, name at 20
void audiohost__eld_name(const unsigned char *e, size_t n, char *out, size_t on) {
    out[0] = 0;
    if (n < 20) return;
    size_t mnl = e[4] & 0x1f;
    if (!mnl || 20 + mnl > n) return;
    char t[32];
    snprintf(t, sizeof t, "%.*s", (int)mnl, (const char *)e + 20);
    trim(t);
    snprintf(out, on, "%s", t);
}

// The back end's device name for sink k: its description, " #2", " #3" ... for a repeated one, in serial order (the
// order the sound server announced them, which is the order SDL added its devices). The two lists must agree in full,
// else -1 (the rule cannot name the device: the OS default).
int audiohost__sink_device(const AudiohostSinkFact *s, int ns, int k, const char (*devs)[AUDIOHOST_OUT_NAME], int ndev,
                           char *out, size_t n) {
    if (ns <= 0 || ns != ndev || k < 0 || k >= ns || ns > 64) return -1;
    int ord[64];
    for (int i = 0; i < ns; i++) ord[i] = i;
    for (int i = 1; i < ns; i++)   // (insertion sort by serial)
        for (int j = i; j > 0 && s[ord[j]].serial < s[ord[j - 1]].serial; j--) { int t = ord[j]; ord[j] = ord[j - 1]; ord[j - 1] = t; }
    int hit = -1;
    for (int i = 0; i < ns; i++) {
        int rep = 1;
        for (int j = 0; j < i; j++) rep += !strcmp(s[ord[j]].desc, s[ord[i]].desc);
        char want[AUDIOHOST_OUT_NAME + 16];
        if (rep == 1) snprintf(want, sizeof want, "%s", s[ord[i]].desc);
        else snprintf(want, sizeof want, "%s #%d", s[ord[i]].desc, rep);
        if (strcmp(want, devs[i])) return -1;
        if (ord[i] == k) hit = i;
    }
    if (hit < 0) return -1;
    snprintf(out, n, "%s", devs[hit]);
    return 0;
}

static void lower(const char *s, char *out, size_t n) {
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) out[i] = (char)tolower((unsigned char)s[i]);
    out[i] = 0;
}
static int ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}
// The sink of the display: the monitor name in an ELD; the one plugged display jack (one display connected); the card
// named after the connector (HDMI-A-2 -> "...hdmi1", DP-1 -> "...dp0": the boards' audio cards). -1 = none.
int audiohost__display_pick(const AudiohostDisplayFact *d, const AudiohostCardFact *c, int nc, const AudiohostSinkFact *s,
                            int ns, char *why, size_t wn) {
    why[0] = 0;
    if (!d->conn[0]) { snprintf(why, wn, "no connector for the display"); return -1; }
    if (d->monitor[0])
        for (int i = 0; i < nc; i++)
            if (c[i].eld_present && !strcasecmp(c[i].eld_monitor, d->monitor))
                for (int k = 0; k < ns; k++)
                    if (s[k].card == c[i].card && (c[i].device < 0 || s[k].device < 0 || s[k].device == c[i].device)) {
                        snprintf(why, wn, "ELD monitor \"%s\"", d->monitor);
                        return k;
                    }
    int digital = !strncmp(d->type, "HDMI", 4) || !strcmp(d->type, "DP");
    if (!digital) { snprintf(why, wn, "connector %s carries no audio", d->conn); return -1; }
    if (d->connected == 1) {   // one display: the one plugged HDMI / DP jack is its sink
        int hit = -1, nhit = 0;
        for (int i = 0; i < nc; i++) {
            if (!c[i].digital || c[i].jack != 1) continue;
            for (int k = 0; k < ns; k++)
                if (s[k].card == c[i].card && (c[i].device < 0 || s[k].device < 0 || s[k].device == c[i].device)) {
                    if (k != hit) nhit++;
                    hit = k;
                    break;
                }
        }
        if (nhit == 1) { snprintf(why, wn, "the one plugged display jack (one display connected)"); return hit; }
    }
    if (d->index > 0) {
        char suf[16], nm[64];
        snprintf(suf, sizeof suf, "%s%d", !strcmp(d->type, "DP") ? "dp" : "hdmi", d->index - 1);
        int hit = -1, nhit = 0;
        for (int k = 0; k < ns; k++) {
            lower(s[k].card_name, nm, sizeof nm);
            if (s[k].card >= 0 && ends_with(nm, suf)) hit = k, nhit++;
        }
        if (nhit == 1) { snprintf(why, wn, "card name %s", s[hit].card_name); return hit; }
    }
    snprintf(why, wn, "no sink matches connector %s", d->conn);
    return -1;
}

// Which connector shows display `name` (SDL's display name: a connector name, or text holding one, or the monitor's
// name): the connector named in it; else the one whose monitor name it holds; else the only connected one.
static int token_in(const char *hay, const char *tok) {
    size_t n = strlen(tok);
    for (const char *p = hay; n && (p = strstr(p, tok)); p++) {
        int l = p == hay || !(isalnum((unsigned char)p[-1]) || p[-1] == '-');
        int r = !(isalnum((unsigned char)p[n]) || p[n] == '-');
        if (l && r) return 1;
    }
    return 0;
}
int audiohost__display_choose(const char *name, const AudiohostDisplayFact *all, int n, AudiohostDisplayFact *out) {
    memset(out, 0, sizeof *out);
    int connected = 0, only = -1;
    for (int i = 0; i < n; i++) if (all[i].connected) connected++, only = i;
    int hit = -1;
    for (int i = 0; i < n && hit < 0 && name; i++) if (token_in(name, all[i].conn)) hit = i;
    for (int i = 0; i < n && hit < 0 && name && *name; i++)   // (Wayland on rock5: SDL says "M27T20", the EDID's own name)
        if (all[i].connected && all[i].monitor[0] && (strstr(name, all[i].monitor) || strstr(all[i].monitor, name))) hit = i;
    if (hit < 0 && connected == 1) hit = only;
    if (hit < 0) return -1;
    *out = all[hit];
    out->connected = connected;
    return 0;
}

// ---- the live system (Linux)
#if defined(__linux__)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <sound/asound.h>
extern char **environ;

static int read_file(const char *path, unsigned char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t got = 0;
    ssize_t r;
    while (got < cap && (r = read(fd, buf + got, cap - got)) > 0) got += (size_t)r;
    close(fd);
    return (int)got;
}
static int read_connectors(AudiohostDisplayFact *d, int max) {
    DIR *dir = opendir("/sys/class/drm");
    if (!dir) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(dir)) && n < max) {
        const char *dash = strchr(e->d_name, '-');
        if (strncmp(e->d_name, "card", 4) || !dash || strstr(e->d_name, "Writeback")) continue;
        char p[300];
        unsigned char buf[512];
        snprintf(p, sizeof p, "/sys/class/drm/%s/status", e->d_name);
        int k = read_file(p, buf, sizeof buf - 1);
        if (k <= 0) continue;
        buf[k] = 0;
        AudiohostDisplayFact *f = &d[n++];
        memset(f, 0, sizeof *f);
        snprintf(f->conn, sizeof f->conn, "%s", dash + 1);
        f->connected = !strncmp((char *)buf, "connected", 9);
        const char *last = strrchr(f->conn, '-');
        snprintf(f->type, sizeof f->type, "%.*s", last ? (int)(last - f->conn) : 0, f->conn);
        f->index = last ? atoi(last + 1) : 0;
        if (!strcmp(f->type, "HDMI-A") || !strcmp(f->type, "HDMI-B")) snprintf(f->type, sizeof f->type, "HDMI");
        snprintf(p, sizeof p, "/sys/class/drm/%s/edid", e->d_name);
        if (f->connected && (k = read_file(p, buf, sizeof buf)) >= 128) audiohost__edid_name(buf, (size_t)k, f->monitor, sizeof f->monitor);
    }
    closedir(dir);
    return n;
}
// One card's ELD and Jack controls (the kernel's control interface).
static int read_card(int card, AudiohostCardFact *c, int max) {
    char p[64];
    snprintf(p, sizeof p, "/dev/snd/controlC%d", card);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct snd_ctl_elem_list l;
    memset(&l, 0, sizeof l);
    int n = 0;
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) == 0 && l.count > 0 && l.count < 4096) {
        struct snd_ctl_elem_id *ids = calloc(l.count, sizeof *ids);
        l.space = l.count, l.pids = ids;
        if (ids && ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &l) == 0) {
            int digital = 0;
            for (unsigned i = 0; i < l.used; i++) digital |= !strcmp((char *)ids[i].name, "ELD");
            char cn[80] = "";
            {   // the card's name says HDMI / DP for boards whose codec has no ELD control
                struct snd_ctl_card_info ci;
                memset(&ci, 0, sizeof ci);
                if (ioctl(fd, SNDRV_CTL_IOCTL_CARD_INFO, &ci) == 0) lower((char *)ci.name, cn, sizeof cn);
                if (strstr(cn, "hdmi") || strstr(cn, "-dp") || strstr(cn, "displayport")) digital = 1;
            }
            for (unsigned i = 0; i < l.used && n < max; i++) {
                const char *nm = (const char *)ids[i].name;
                int eld = !strcmp(nm, "ELD") && ids[i].iface == SNDRV_CTL_ELEM_IFACE_PCM;
                int jack = ends_with(nm, " Jack") && ids[i].iface == SNDRV_CTL_ELEM_IFACE_CARD;
                if (!eld && !jack) continue;
                struct snd_ctl_elem_value *v = calloc(1, sizeof *v);
                if (!v) continue;
                v->id = ids[i];
                if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, v) == 0) {
                    AudiohostCardFact *f = &c[n++];
                    memset(f, 0, sizeof *f);
                    f->card = card, f->digital = digital, f->jack = -1, f->device = -1;
                    if (eld) {
                        f->device = (int)ids[i].device;
                        audiohost__eld_name(v->value.bytes.data, sizeof v->value.bytes.data, f->eld_monitor, sizeof f->eld_monitor);
                        f->eld_present = f->eld_monitor[0] != 0;
                    } else {
                        f->jack = v->value.integer.value[0] ? 1 : 0;
                        const char *pcm = strstr(nm, "pcm=");   // (HDA: "HDMI/DP,pcm=3 Jack": that PCM device's jack)
                        if (pcm) f->device = atoi(pcm + 4);
                    }
                }
                free(v);
            }
        }
        free(ids);
    }
    close(fd);
    return n;
}
// `pactl list sinks` with LC_ALL=C, at most ~1.5 s; the text in buf ("" on failure)
static int run_pactl(char *buf, size_t cap, char *why, size_t wn) {
    buf[0] = 0;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC)) { snprintf(why, wn, "pipe: %s", strerror(errno)); return -1; }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pfd[1], 1);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    size_t ne = 0;
    while (environ && environ[ne]) ne++;
    char **env = calloc(ne + 2, sizeof *env);
    size_t k = 0;
    for (size_t i = 0; env && i < ne; i++)
        if (strncmp(environ[i], "LC_ALL=", 7) && strncmp(environ[i], "LANGUAGE=", 9)) env[k++] = environ[i];
    if (env) env[k++] = "LC_ALL=C", env[k] = NULL;
    char *argv[] = {"pactl", "list", "sinks", NULL};
    pid_t pid;
    int rc = env ? posix_spawnp(&pid, "pactl", &fa, NULL, argv, env) : ENOMEM;
    posix_spawn_file_actions_destroy(&fa);
    free(env);
    close(pfd[1]);
    if (rc) { close(pfd[0]); snprintf(why, wn, "pactl: %s", strerror(rc)); return -1; }
    size_t got = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long ms = 1500 - (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000);
        struct pollfd pf = {pfd[0], POLLIN, 0};
        if (ms <= 0 || poll(&pf, 1, (int)ms) <= 0) { kill(pid, SIGKILL); got = 0; snprintf(why, wn, "pactl: timed out"); break; }
        ssize_t r = read(pfd[0], buf + got, cap - 1 - got);
        if (r <= 0 || (got += (size_t)r) >= cap - 1) break;
    }
    close(pfd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    buf[got] = 0;
    if (!got) { if (!why[0]) snprintf(why, wn, "pactl: no sinks listed (exit %d)", WIFEXITED(st) ? WEXITSTATUS(st) : -1); return -1; }
    return 0;
}

int audiohost__display_sink(const char *display, const char (*devs)[AUDIOHOST_OUT_NAME], int ndev, char *out, size_t on,
                            char *why, size_t wn) {
    out[0] = 0, why[0] = 0;
    AudiohostDisplayFact conns[16], d;
    int nconn = read_connectors(conns, 16);
    if (audiohost__display_choose(display, conns, nconn, &d)) {
        snprintf(why, wn, "display \"%s\": no DRM connector found (%d listed)", display ? display : "", nconn);
        return -1;
    }
    size_t cap = 256 * 1024;
    char *text = malloc(cap);
    AudiohostSinkFact *s = calloc(64, sizeof *s);
    AudiohostCardFact *c = calloc(64, sizeof *c);
    int rc = -1;
    char w[160] = "";
    if (!text || !s || !c) snprintf(why, wn, "out of memory");
    else if (run_pactl(text, cap, w, sizeof w)) snprintf(why, wn, "connector %s: %s", d.conn, w);
    else {
        int ns = audiohost__pactl_parse(text, s, 64), nc = 0;
        int seen[32] = {0};
        for (int k = 0; k < ns; k++)
            if (s[k].card >= 0 && s[k].card < 32 && !seen[s[k].card]) seen[s[k].card] = 1, nc += read_card(s[k].card, c + nc, 64 - nc);
        int k = audiohost__display_pick(&d, c, nc, s, ns, w, sizeof w);
        if (k < 0) snprintf(why, wn, "connector %s%s%s%s: %s", d.conn, d.monitor[0] ? " (\"" : "", d.monitor, d.monitor[0] ? "\")" : "", w);
        else if (audiohost__sink_device(s, ns, k, devs, ndev, out, on))
            snprintf(why, wn, "connector %s -> card %s (%s), but the sound server's %d sinks and the %d devices differ", d.conn,
                     s[k].card_name, w, ns, ndev);
        else {
            snprintf(why, wn, "connector %s%s%s%s -> card %s device %d (%s)", d.conn, d.monitor[0] ? " (\"" : "", d.monitor,
                     d.monitor[0] ? "\")" : "", s[k].card_name, s[k].device, w);
            rc = 0;
        }
    }
    free(text), free(s), free(c);
    return rc;
}
#else
int audiohost__display_sink(const char *display, const char (*devs)[AUDIOHOST_OUT_NAME], int ndev, char *out, size_t on,
                            char *why, size_t wn) {
    (void)display, (void)devs, (void)ndev;
    out[0] = 0;
    snprintf(why, wn, "not on this OS yet");
    (void)on;
    return -1;
}
#endif
