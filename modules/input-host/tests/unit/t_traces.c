// tests/unit/t_traces.c: T1 (design 9.1): hand-written traces in tests/traces/<name>.trace replayed through
// inputhost_replay_step on a virtual clock (the Switch layout, policy single), the player state printed after every
// frame line and compared with tests/traces/<name>.golden. One case per trace. TRACE_UPDATE=1 rewrites the goldens
// (make trace-update; review the diff).
// Besides the trace format (inputhost_test.h), comment lines carry the runner's setup and actions:
//   # ini <key> = <value>                    before the first event (inputhost_config_kv)
//   # at <frame> bind <pad|key> <control> <host>   inputhost_bind_set before that frame's inputhost_frame (swaps)
//   # at <frame> reset <pad|key>             inputhost_bind_reset
// SPDX-License-Identifier: MIT
#pragma GCC diagnostic ignored "-Wunused-function"   // (tu.h helpers this file does not use)
#include "tu.h"

#include <dirent.h>

#ifndef TRACE_DIR
#define TRACE_DIR "tests/traces"
#endif

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = NULL;
    size_t cap = 0;
    FILE *m = open_memstream(&buf, &cap);
    char tmp[4096];
    for (size_t k; (k = fread(tmp, 1, sizeof tmp, f)) > 0;) fwrite(tmp, 1, k, m);
    fclose(f);
    fclose(m);
    return buf;
}

static void actions(const char *text, long frame, FILE *out) {
    for (const char *l = text; l && *l;) {
        const char *e = strchr(l, '\n');
        char line[256];
        snprintf(line, sizeof line, "%.*s", (int)(e ? e - l : (long)strlen(l)), l);
        l = e ? e + 1 : NULL;
        long at;
        char verb[16], dev[8], ctl[32], host[32];
        int n = sscanf(line, "# at %ld %15s %7s %31s %31s", &at, verb, dev, ctl, host);
        if (n < 3 || at != frame) continue;
        int cls = !strcmp(dev, "key") ? INPUTHOST_DEV_KEYBOARD : INPUTHOST_DEV_PAD;
        if (!strcmp(verb, "reset")) {
            CHECK_EQ(inputhost_bind_reset(tu.ih, 0, cls), INPUTHOST_OK);
            fprintf(out, "  reset %s\n", dev);
        } else if (!strcmp(verb, "bind") && n == 5) {
            int c = inputhost_control_from_name(tu.ih, ctl);
            int h = cls == INPUTHOST_DEV_PAD ? inputhost_pad_from_name(host) : inputhost_key_from_name(host);
            CHECKF(c >= 0 && h >= 0, "trace action \"%s\": unknown control or host", line);
            CHECK_EQ(inputhost_bind_set(tu.ih, 0, cls, c, h), INPUTHOST_OK);
            fprintf(out, "  bind %s %s %s\n", dev, ctl, host);
        } else {
            CHECKF(0, "trace action \"%s\" not understood", line);
        }
    }
}

static void run_trace(void) {
    const char *name = th__current + 3;   // ("t1_")
    char path[512], gpath[512];
    snprintf(path, sizeof path, "%s/%s.trace", TRACE_DIR, name);
    snprintf(gpath, sizeof gpath, "%s/%s.golden", TRACE_DIR, name);
    char *text = slurp(path);
    CHECKF(text, "no %s", path);
    tu_open_cfg(1, 0, 1, NULL);
    for (const char *l = text; l && *l;) {   // (setup: the ini lines)
        const char *e = strchr(l, '\n');
        char line[256], k[64], v[128];
        snprintf(line, sizeof line, "%.*s", (int)(e ? e - l : (long)strlen(l)), l);
        l = e ? e + 1 : NULL;
        if (sscanf(line, "# ini %63s = %127[^\n]", k, v) == 2) CHECKF(inputhost_config_kv(tu.ih, k, v) == 1, "ini %s: not an input-host key", k);
    }
    InputhostReplay *r = inputhost_replay_open(tu.ih, text);
    CHECKF(r, "%s: not a trace", path);
    char *out = NULL;
    size_t outn = 0;
    FILE *o = open_memstream(&out, &outn);
    fprintf(o, "# T1 golden %s (tests/unit/t_traces.c: the player-1 state after each frame line)\n", name);
    uint64_t t_ms = 0;
    long f;
    while ((f = inputhost_replay_step(r, &t_ms)) >= 0) {
        tu.now = t_ms * 1000000ull;
        actions(text, f, o);
        inputhost_frame(tu.ih, (uint64_t)f);
        InputhostPlayerState s = tu_st();
        InputhostPlayerInfo pi = {sizeof pi};
        CHECK_EQ(inputhost_player_info(tu.ih, 0, &pi), INPUTHOST_OK);
        fprintf(o, "F%ld t=%llu c=%u b=%08x L=%d,%d R=%d,%d T=%d,%d fam=%u pads=%u owner=%s\n", f, (unsigned long long)t_ms,
                s.connected, s.buttons, s.lx, s.ly, s.rx, s.ry, s.lt, s.rt, s.family, pi.device_count, pi.name);
    }
    fclose(o);
    inputhost_replay_close(r);
    CHECKF(!strstr(tu.log, "replay: bad line"), "%s: a line the replay refused:\n%s", path, tu.log);
    tu_close();
    const char *upd = getenv("TRACE_UPDATE");
    if (upd && *upd == '1') {
        FILE *g = fopen(gpath, "wb");
        CHECKF(g, "cannot write %s", gpath);
        fwrite(out, 1, outn, g);
        fclose(g);
        printf("    wrote %s\n", gpath);
    }
    char *g = slurp(gpath);
    CHECKF(g, "no golden %s (make trace-update)", gpath);
    if (strcmp(g, out)) printf("--- want\n%s--- got\n%s", g, out);
    CHECKF(!strcmp(g, out), "%s: the replayed states differ from %s", path, gpath);
    free(g), free(out), free(text);
}

#define MAXT 32
static th_case cases[MAXT];
static char names[MAXT][96];
static int by_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

int main(int argc, char **argv) {
    DIR *d = opendir(TRACE_DIR);
    if (!d) { printf("t_traces: no %s\n", TRACE_DIR); return 1; }
    int n = 0;
    for (struct dirent *e; (e = readdir(d)) && n < MAXT;) {
        size_t l = strlen(e->d_name);
        if (l > 6 && !strcmp(e->d_name + l - 6, ".trace")) snprintf(names[n++], sizeof names[0], "t1_%.*s", (int)(l - 6), e->d_name);
    }
    closedir(d);
    qsort(names, (size_t)n, sizeof names[0], by_name);
    for (int i = 0; i < n; i++) cases[i] = (th_case){names[i], run_trace, "9.1 T1", NULL};
    return th_main(argc, argv, cases, (size_t)n, __FILE__);
}
