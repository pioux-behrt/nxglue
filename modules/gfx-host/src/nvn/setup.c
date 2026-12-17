// gfx-host: the setup / loading screen's run loop (include/gfxhost_setup.h, CONTRACTS §1.21). The port's check, its
// window, its build hook on a thread of ours, its events; the text from setup_core.c, drawn by device.c
// (gfxhost__setup_frame: the HUD's text box on a plain background). Main thread, before the game boots.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "hud_sys.h"
#include "gfxhost_setup.h"
#include "setup_core.h"

// device.c: one window frame with these rows (false: nothing drawn, e.g. no device or a minimised window)
bool gfxhost__setup_frame(const char *const *rows, int nrows, int ncols, int highlight, const char *shot);

static bool port_ok(const GfxhostSetupPort *p) {
    return p && p->size >= sizeof(GfxhostSetupPort) && p->check;
}
static void run_check(const GfxhostSetupPort *p, GfxhostSetupCheck *k) {
    memset(k, 0, sizeof *k);
    k->size = sizeof *k;
    p->check(p->ctx, k);
    k->title_id[sizeof k->title_id - 1] = k->version[sizeof k->version - 1] = k->note[sizeof k->note - 1] = 0;
}
static void log_check(const char *what, const GfxhostSetupCheck *k, uint32_t st) {
    LOG("[setup] %s: %s (dump bits %#x, code %u, title '%s', version '%s', romfs %llu bytes%s%s)\n", what,
        setup_core_state_name(st), k->dump, k->code, k->title_id, k->version, (unsigned long long)k->romfs_bytes,
        k->note[0] ? ", note: " : "", k->note);
}

uint32_t gfxhost_setup_check(struct GfxhostInstance *inst, const GfxhostSetupPort *port, GfxhostSetupCheck *out) {
    (void)inst;
    if (!port_ok(port)) return GFXHOST_SETUP_QUIT;
    GfxhostSetupCheck k;
    run_check(port, &k);
    if (out) *out = k;
    return setup_core_classify(port->build != NULL, &k);
}

// ---- the build, on a thread of its own
typedef struct {
    pthread_mutex_t mu;
    const GfxhostSetupPort *port;
    GfxhostSetupBuildIo io;
    uint32_t done, total;
    int32_t permille;
    char step[64];
    char why[256];
    uint32_t rc;
    int finished;          // 1: the hook returned
} Build;
static Build g_build = {.mu = PTHREAD_MUTEX_INITIALIZER};

static void on_progress(const GfxhostSetupBuildIo *io, uint32_t done, uint32_t total, int32_t permille, const char *step) {
    Build *b = io ? (Build *)io->lib : NULL;
    if (!b) return;
    pthread_mutex_lock(&b->mu);
    b->done = done, b->total = total, b->permille = permille > 1000 ? 1000 : permille;
    if (step) snprintf(b->step, sizeof b->step, "%s", step);
    pthread_mutex_unlock(&b->mu);
}
static void *build_thread(void *arg) {
    gfxhost__thread_name("nvnh-setup");
    Build *b = arg;
    char why[256] = "";
    uint32_t rc = b->port->build(b->port->ctx, &b->io, why, sizeof why);
    pthread_mutex_lock(&b->mu);
    b->rc = rc;
    snprintf(b->why, sizeof b->why, "%s", why);
    b->finished = 1;
    pthread_mutex_unlock(&b->mu);
    return NULL;
}
static bool build_start(const GfxhostSetupPort *p) {
    Build *b = &g_build;
    pthread_mutex_lock(&b->mu);
    if (b->port && !b->finished) { pthread_mutex_unlock(&b->mu); return true; }   // (one at a time: still running)
    b->port = p;
    b->io = (GfxhostSetupBuildIo){.size = sizeof b->io, .progress = on_progress, .lib = b};
    b->done = b->total = 0, b->permille = -1, b->step[0] = b->why[0] = 0, b->rc = 0, b->finished = 0;
    pthread_mutex_unlock(&b->mu);
    pthread_t t;
    if (pthread_create(&t, NULL, build_thread, b) != 0) {
        pthread_mutex_lock(&b->mu);
        b->rc = 1, b->finished = 1;
        snprintf(b->why, sizeof b->why, "could not start the build thread");
        pthread_mutex_unlock(&b->mu);
        return false;
    }
    pthread_detach(t);
    return true;
}

// The last non-empty line of a log (its last 4 KB) that is not one of ours ("[setup] ..."), printable characters only
static void log_tail(const char *path, char *out, size_t n) {
    out[0] = 0;
    if (!path || !*path) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char buf[4097];
    size_t len = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        long end = ftell(f), from = end > 4096 ? end - 4096 : 0;
        if (end >= 0 && fseek(f, from, SEEK_SET) == 0) len = fread(buf, 1, 4096, f);
    }
    fclose(f);
    buf[len] = 0;
    char *s = NULL;
    for (;;) {
        while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ')) buf[--len] = 0;
        if (!len) return;
        s = strrchr(buf, '\n');
        s = s ? s + 1 : buf;
        if (strncmp(s, "[setup]", 7)) break;
        if (s == buf) return;
        len = (size_t)(s - buf), buf[len] = 0;
    }
    size_t k = 0;
    for (; *s && k + 1 < n; s++) out[k++] = (*s >= 32 && *s < 127) ? *s : ' ';
    out[k] = 0;
}

static void enter(SetupCore *c, const GfxhostSetupPort *p, uint32_t st) {
    setup_core_enter(c, st);
    LOG("[setup] screen: %s\n", setup_core_state_name(st));
    if (p->on_state) p->on_state(p->ctx, st);
}

uint32_t gfxhost_setup_run(struct GfxhostInstance *inst, const GfxhostSetupPort *port) {
    (void)inst;
    if (!port_ok(port) || !port->open_window || !port->poll) {
        LOG("[setup] gfxhost_setup_run: a port of a wrong size, or without check / open_window / poll\n");
        return GFXHOST_SETUP_QUIT;
    }
    static SetupCore c;   // (big: the paths and the text)
    setup_core_init(&c, port);
    run_check(port, &c.check);
    uint32_t st = setup_core_classify(c.has_build, &c.check);
    log_check("check", &c.check, st);
    if (st == GFXHOST_SETUP_READY) return GFXHOST_SETUP_READY;

    SetupScriptStep script[SETUP_SCRIPT_MAX];
    int nscript = setup_script_parse(gfxhost__getenv("NXGLUE_DEBUG_SCRIPT:setup_script"), script, SETUP_SCRIPT_MAX), iscript = 0;
    if (nscript < 0) LOG("[setup] NXGLUE_DEBUG_SCRIPT=setup_script=%s: not <ms>:<action>,... (ignored)\n", gfxhost__getenv("NXGLUE_DEBUG_SCRIPT:setup_script")), nscript = 0;
    const char *shots = gfxhost__getenv("NXGLUE_DEBUG_SHOT:setup_shots");
    port->open_window(port->ctx);
    enter(&c, port, st);
    uint64_t t0 = gfxhost__now_ns(), last_scan = t0, last_tail = 0, build_t0 = 0, last_build_log = 0;
    uint32_t script_release = 0, screen_frames = 0, nshot = 0, last_logged_done = ~0u;
    uint32_t prev_state = ~0u;
    int prev_paths = -1, prev_cursor = -1;
    char prev_step[64] = "";
    for (;;) {
        uint64_t now = gfxhost__now_ns();
        if (c.state == GFXHOST_SETUP_NEED_BUILD) {
            enter(&c, port, GFXHOST_SETUP_BUILDING);
            build_t0 = now, last_build_log = now, last_logged_done = ~0u;
            LOG("[setup] build started\n");
            build_start(port);
        }
        // input: the port's events, then the script's steps that are due
        GfxhostSetupInput in = {.size = sizeof in};
        in.pad.size = sizeof in.pad;
        port->poll(port->ctx, &in);
        in.pad.buttons |= script_release, script_release = 0;   // (a scripted button: held one poll, then released)
        while (iscript < nscript && (now - t0) / 1000000ull >= script[iscript].ms) {
            LOG("[setup] script at %u ms: keys %#x buttons %#x\n", script[iscript].ms, script[iscript].keys, script[iscript].buttons);
            in.keys |= script[iscript].keys;
            in.pad.buttons |= script[iscript].buttons;
            script_release = 0;
            iscript++;
        }
        if (in.closed) {
            LOG("[setup] window closed\n");
            enter(&c, port, GFXHOST_SETUP_QUIT);
            return GFXHOST_SETUP_QUIT;
        }
        int act = setup_core_input(&c, in.pad.buttons, in.pad.ly, in.keys);
        if (act == SETUP_ACT_QUIT) {
            LOG("[setup] quit%s\n", c.state == GFXHOST_SETUP_BUILDING ? " (the build is left running until the process ends)" : "");
            enter(&c, port, GFXHOST_SETUP_QUIT);
            return GFXHOST_SETUP_QUIT;
        }
        bool rescan = act == SETUP_ACT_RETRY;
        if (c.state == GFXHOST_SETUP_MISSING && !(port->flags & GFXHOST_SETUP_F_NO_RESCAN) && now - last_scan > 5000000000ull)
            rescan = true;
        if (rescan) {
            last_scan = now;
            bool quiet = act != SETUP_ACT_RETRY;
            uint32_t was = c.state;
            run_check(port, &c.check);
            uint32_t ns = setup_core_classify(c.has_build, &c.check);
            if (!quiet || ns != was) log_check(quiet ? "check (every 5 s)" : "check again", &c.check, ns);
            if (ns == GFXHOST_SETUP_READY) { enter(&c, port, GFXHOST_SETUP_READY); return GFXHOST_SETUP_READY; }
            // (asked: the screen again, even the same one; on the error screen NEED_BUILD builds again)
            if (!quiet || ns != was) enter(&c, port, ns);
        }
        if (c.state == GFXHOST_SETUP_BUILDING) {
            Build *b = &g_build;
            pthread_mutex_lock(&b->mu);
            c.done = b->done, c.total = b->total, c.permille = b->permille;
            snprintf(c.step, sizeof c.step, "%s", b->step);
            int fin = b->finished;
            uint32_t rc = b->rc;
            if (fin) snprintf(c.why, sizeof c.why, "%s", b->why[0] ? b->why : "the build failed");
            pthread_mutex_unlock(&b->mu);
            c.build_ms = (now - build_t0) / 1000000ull;
            if (now - last_tail > 500000000ull) last_tail = now, log_tail(port->log_path, c.tail, sizeof c.tail);
            if ((c.step[0] && strcmp(prev_step, c.step)) || (c.done != last_logged_done && now - last_build_log > 5000000000ull)) {
                LOG("[setup] building %u/%u: %s (%llu s)\n", c.done, c.total, c.step, (unsigned long long)(c.build_ms / 1000));
                snprintf(prev_step, sizeof prev_step, "%s", c.step);
                last_build_log = now, last_logged_done = c.done;
            }
            if (fin) {
                LOG("[setup] build %s after %llu s%s%s\n", rc ? "FAILED" : "done", (unsigned long long)(c.build_ms / 1000),
                    rc ? ": " : "", rc ? c.why : "");
                log_tail(port->log_path, c.tail, sizeof c.tail);
                if (rc) enter(&c, port, GFXHOST_SETUP_FAILED);
                else {
                    run_check(port, &c.check);
                    uint32_t ns = setup_core_classify(c.has_build, &c.check);
                    log_check("check after the build", &c.check, ns);
                    if (ns == GFXHOST_SETUP_READY) { enter(&c, port, GFXHOST_SETUP_READY); return GFXHOST_SETUP_READY; }
                    if (ns == GFXHOST_SETUP_NEED_BUILD) {   // (built, but the check still says no: never loop)
                        snprintf(c.why, sizeof c.why, "the build finished, but the game code is still missing or stale");
                        enter(&c, port, GFXHOST_SETUP_FAILED);
                    } else enter(&c, port, ns);
                }
            }
        }
        // the screen: logged whole when it changes (state, paths view, cursor), a shot of each new screen
        SetupText t;
        setup_core_text(&c, &t);
        bool new_screen = c.state != prev_state || (int)c.paths != prev_paths;
        if (new_screen) screen_frames = 0;
        if (new_screen || c.cursor != prev_cursor) {
            for (int r = 0; r < t.nrows; r++) LOG("[setup] |%s%s\n", r == t.highlight ? "*" : " ", t.rows[r]);
            prev_state = c.state, prev_paths = c.paths, prev_cursor = c.cursor;
        }
        const char *rows[SETUP_ROWS];
        for (int r = 0; r < t.nrows; r++) rows[r] = t.rows[r];
        char shot[1100], *sp = NULL;
        if (shots && *shots && ++screen_frames == 10) {
            snprintf(shot, sizeof shot, "%s/setup-%02u-%s%s.png", shots, nshot++, setup_core_state_name(c.state), c.paths ? "-paths" : "");
            sp = shot;
        }
        if (!gfxhost__setup_frame(rows, t.nrows, t.ncols, t.highlight, sp)) gfxhost__sleep_ms(16);
        uint64_t spent = gfxhost__now_ns() - now;
        if (spent < 33000000ull) gfxhost__sleep_ms((uint32_t)((33000000ull - spent) / 1000000ull));
    }
}
