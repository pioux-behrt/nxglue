// nxglue: init, log, the quit sequence. SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include "nxglue_int.h"

NxglueState nxglue__s = {.fullscreen_req = -1};

void nxglue__log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (nxglue__s.inited && H.log) H.log(CTX, line);
    else fputs(line, stderr);
}
uint64_t nxglue__now(void) {
    return nxglue__s.have_src && nxglue__s.src.now_ns ? nxglue__s.src.now_ns(nxglue__s.src.u) : SDL_GetTicksNS();
}

const char *nxglue_version_string(void) { return NXGLUE_VERSION_STRING; }
const char *nxglue_error(void) { return nxglue__s.err; }

NxglueErr nxglue_init(const NxglueConfig *cfg) {
    NxglueState *s = &nxglue__s;
    if (!cfg || cfg->size < offsetof(NxglueConfig, hooks) + sizeof(uint32_t)) return NXGLUE_E_ARG;
    if (!NXGLUE_ABI_OK(cfg->abi)) return NXGLUE_E_ARG;   // (the one library version, S2L F2)
    if (cfg->hooks.size < 2 * sizeof(uint32_t) || cfg->hooks.reserved || cfg->reserved) return NXGLUE_E_ARG;
    if (s->inited) return NXGLUE_E_STATE;
    // (an older, shorter config or hook table: the fields it does not have read as 0 / NULL)
    memset(&s->cfg, 0, sizeof s->cfg);
    size_t head = offsetof(NxglueConfig, hooks);
    memcpy(&s->cfg, cfg, head);
    size_t hs = cfg->hooks.size < sizeof(NxglueHooks) ? cfg->hooks.size : sizeof(NxglueHooks);
    if (hs > cfg->size - head) hs = cfg->size - head;
    memcpy(&s->cfg.hooks, &cfg->hooks, hs);
    s->cfg.size = sizeof s->cfg, s->cfg.hooks.size = sizeof s->cfg.hooks;
    snprintf(s->name, sizeof s->name, "%s", cfg->app_name ? cfg->app_name : "nxglue");
    s->cfg.app_name = s->name;
    if (!s->cfg.wait_ms) s->cfg.wait_ms = 16;
    if (!s->cfg.drain_ms) s->cfg.drain_ms = 16;
    if (!s->cfg.quit_watchdog_ms) s->cfg.quit_watchdog_ms = 2000;
    s->err[0] = 0;
    atomic_store(&s->fullscreen_req, -1);
    s->inited = true;
    return NXGLUE_OK;
}

static void end_process(void) {
    fflush(NULL);
    if (H.terminate) H.terminate();
    else _exit(0);
}
// A step of the quit sequence that hangs (a driver's teardown, a full disk) must not keep the process: after
// quit_watchdog_ms the process ends anyway. Real time, in short sleeps, so a test reset can disarm it.
static int quit_watchdog(void *arg) {
    unsigned gen = (unsigned)(uintptr_t)arg;
    uint64_t end = SDL_GetTicksNS() + (uint64_t)nxglue__s.cfg.quit_watchdog_ms * 1000000ull;
    while (SDL_GetTicksNS() < end) {
        SDL_DelayNS(5000000);
        if (atomic_load(&nxglue__s.generation) != gen) return 0;
    }
    if (atomic_load(&nxglue__s.generation) != gen) return 0;
    nxglue__log("quit: a step did not finish in %u ms, ending the process\n", nxglue__s.cfg.quit_watchdog_ms);
    end_process();
    return 0;
}
bool nxglue_quitting(void) { return atomic_load(&nxglue__s.quitting); }
void nxglue_quit(const char *why) {
    NxglueState *s = &nxglue__s;
    if (!s->inited || atomic_exchange(&s->quitting, true)) return;   // (only the first call runs the sequence)
    uint64_t t0 = SDL_GetTicksNS();
    nxglue__log("quit (%s): saving settings, closing the host library, ending the process\n", why ? why : "?");
    SDL_Thread *t = SDL_CreateThread(quit_watchdog, "nxglue-quit", (void *)(uintptr_t)atomic_load(&s->generation));
    if (t) SDL_DetachThread(t);
    if (H.quit_save) H.quit_save(CTX);
#ifndef _WIN32
    sync();   // (save data is written as the game writes it: this makes it durable)
#endif
    if (H.quit_stop_outputs) H.quit_stop_outputs(CTX);
    if (H.quit_backend) H.quit_backend(CTX);
    nxglue__log("quit: done in %llu ms\n", (unsigned long long)((SDL_GetTicksNS() - t0) / 1000000));
    end_process();
}

void nxglue_stats(NxglueStats *out) {
    if (!out || out->size < sizeof *out) return;
    out->rounds = atomic_load(&nxglue__s.rounds), out->events = atomic_load(&nxglue__s.events);
    out->drains_cut = atomic_load(&nxglue__s.drains_cut), out->max_round_ns = atomic_load(&nxglue__s.max_round_ns);
}

void nxglue_test_source(const NxglueTestSource *src) {
    nxglue__s.have_src = src != NULL;
    if (src) nxglue__s.src = *src;
}
void nxglue_test_no_window(bool on) { nxglue__s.no_window = on; }
void nxglue_test_reset(void) {
    NxglueState *s = &nxglue__s;
    atomic_fetch_add(&s->generation, 1);
    if (s->window) SDL_DestroyWindow(s->window);
    s->window = NULL;
    s->inited = s->have_src = s->no_window = false;
    atomic_store(&s->quitting, false);
    atomic_store(&s->fullscreen_req, -1);
    atomic_store(&s->rounds, 0), atomic_store(&s->events, 0), atomic_store(&s->drains_cut, 0), atomic_store(&s->max_round_ns, 0);
}
