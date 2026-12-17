// core/port: the entry's state that the rest of the runtime reads: the reboot request (D13 test reboots), the
// counters line (D11), the quit sequence's port steps (D1), the knob lookup (D10) and the runtime's old names for
// them (compat: rt_request_reboot, rt_reboot_requested, reboot_test_frame, rt_rumble_stop_hook, g_romfs_dir; the
// port's rt_port.h and gfx-host glue still call those; each goes when its caller moves). SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "nxglue_debug.h"

#include "nxglue.h"
#include "port_int.h"

static const NxgluePort *g_port;
static const NxgluePortLink *g_link;
static char g_setup_lib[1200];

void nxglue_port__set(const NxgluePort *p, const NxgluePortLink *link) { g_port = p, g_link = link; }
const NxgluePort *nxglue_port_profile(void) { return g_port; }
const NxgluePortLink *nxglue_port__link(void) { return g_link; }

// ---- the knobs (D10)
const char *(*nxglue_port__cfg_env)(const char *suffix);
const char *nxglue_port_knob_name(const NxgluePort *p, const char *suffix, char *buf, size_t n) {
    snprintf(buf, n, "%s_%s", p && p->names.env_prefix ? p->names.env_prefix : "NXGLUE", suffix);
    return buf;
}
void nxglue_port__set_setup_gamelib(const char *lib) { snprintf(g_setup_lib, sizeof g_setup_lib, "%s", lib ? lib : ""); }
const char *nxglue_port_setup_gamelib(void) { return g_setup_lib[0] ? g_setup_lib : NULL; }
const char *nxglue_port_env(const char *suffix) {
    if (nxglue_debug_is_key(suffix)) {   // (a developer list entry: no port spelling, no ini)
        const char *d = nxglue_debug_key(suffix);
        if ((!d || !*d) && !strcmp(suffix, "NXGLUE_DEBUG_TEST:game_lib")) return nxglue_port_setup_gamelib();
        return d && *d ? d : NULL;
    }
    const char *v = NULL;
    if (nxglue_port__cfg_env) v = nxglue_port__cfg_env(suffix);
    if (!v || !*v) {
        char name[128];
        v = getenv(nxglue_port_knob_name(g_port, suffix, name, sizeof name));
    }
    if ((!v || !*v) && !strcmp(suffix, "NXGLUE_DEBUG_TEST:game_lib")) return nxglue_port_setup_gamelib();
    return v && *v ? v : NULL;
}

// core/rt compat's ENV(name) on the defaults: "<P>_X" or "X" (r2)
const char *nxglue_port_env_named(const char *name) {
    if (!name) return NULL;
    const char *pre = g_port && g_port->names.env_prefix ? g_port->names.env_prefix : "";
    size_t pl = strlen(pre);
    if (pl && !strncmp(name, pre, pl) && name[pl] == '_') name += pl + 1;
    return nxglue_port_env(name);
}

// ---- in-place reboot: the menu (any thread) asks, the window loop returns, the entry tears the game down and boots
static _Atomic int g_reboot;
void nxglue_port_request_reboot(int kind) {
    fprintf(stderr, "[reboot] requested\n");
    g_reboot = kind;
}
int nxglue_port_reboot_requested(void) { return g_reboot; }
void nxglue_port__reboot_done(void) { g_reboot = NXGLUE_PORT_REBOOT_NONE; }
// <P>_REBOOT_AT=<frame>[,...] (test): restart the game in place at that presented frame (frames count on)
void nxglue_port_reboot_test_frame(uint64_t frame) {
    static const char *next;
    static int init;
    if (!init) {
        char name[128];
        init = 1;
        next = getenv(nxglue_port_knob_name(g_port, "REBOOT_AT", name, sizeof name));
    }
    if (!next || !*next || (long)frame < atol(next)) return;
    next = strchr(next, ',');
    if (next) next++;
    nxglue_port_request_reboot(NXGLUE_PORT_REBOOT_GAME);
}

// ---- the counters line (quit, and after each teardown): smokes check gate_give_ups 0 and the thread counts
void nxglue_port_log_stats(const char *when) {
    NxrtStats st = {.size = sizeof st};
    nxrt_stats(&st);
    fprintf(stderr,
            "[nxrt] stats %s: boots %llu svcs %llu ipc %llu threads created %llu reaped %llu live %llu gate_give_ups %llu "
            "handles %llu sessions %llu dead_signals %llu ipc_stubbed %llu ipc_limit_errors %llu\n", when,
            (unsigned long long)st.boots, (unsigned long long)st.svcs, (unsigned long long)st.ipc_requests,
            (unsigned long long)st.threads_created, (unsigned long long)st.threads_reaped, (unsigned long long)st.threads_live,
            (unsigned long long)st.gate_give_ups, (unsigned long long)st.handles_live, (unsigned long long)st.sessions_live,
            (unsigned long long)st.dead_signals, (unsigned long long)st.ipc_stubbed, (unsigned long long)st.ipc_limit_errors);
}

// the effective settings layer (port.c: the port's or the library default; tests: unset, the port's)
const NxgluePortSettings *nxglue_port__settings;

// ---- D1: the port steps of nxglue's quit sequence (save, outputs; nxglue then runs gfx-host's quit and terminates)
void (*rt_rumble_stop_hook)(bool fatal);   // set by the port's input glue once a gamepad opened
static void q_save(void *ctx) {
    (void)ctx;
    nxglue_port_log_stats("at quit");
    const NxgluePortSettings *st = nxglue_port__settings;
    if (st && st->save) st->save();
    if (nxglue_port__quit_cleanup) nxglue_port__quit_cleanup();   // (the warp-files run folder)
}
void (*nxglue_port__quit_cleanup)(void);
static void q_outputs(void *ctx) { (void)ctx; if (rt_rumble_stop_hook) rt_rumble_stop_hook(false); }
void nxglue_port_bind_quit(struct NxglueHooks *hooks) {
    hooks->quit_save = q_save;
    hooks->quit_stop_outputs = q_outputs;
}

// ---- compat: the runtime's old names (rt_port.h / gfx-host glue of the ports)
const char *g_romfs_dir;   // <root>/romfs: the entry sets it before the first boot
void rt_request_reboot(int kind);
int rt_reboot_requested(void);
void reboot_test_frame(uint64_t frame);
void rt_request_reboot(int kind) { nxglue_port_request_reboot(kind); }
int rt_reboot_requested(void) { return nxglue_port_reboot_requested(); }
void reboot_test_frame(uint64_t frame) { nxglue_port_reboot_test_frame(frame); }
