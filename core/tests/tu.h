// Shared test helpers: the fake event source (an endless stream, a fake clock that moves per event), a hook recorder,
// and a terminate hook that jumps back into the test. SPDX-License-Identifier: MIT
#pragma once
#include "th.h"   // (first: it sets _GNU_SOURCE)
#include <setjmp.h>
#include <string.h>
#include "nxglue.h"
#include "nxglue_testing.h"

// ---- fake source. Each delivered event costs ev_ns of fake time; wait() with nothing queued costs the whole wait.
typedef struct {
    uint64_t now, ev_ns;
    int64_t queued;          // events ready (-1: endless)
    uint32_t type;           // the type every event has (seq: types[] in order, then `type`)
    const uint32_t *types;
    int ntypes, at;
    uint64_t delivered, waits, polls;
} TuSrc;
static TuSrc tu_src;
static bool tu__next(TuSrc *s, SDL_Event *e) {
    if (s->queued == 0) return false;
    if (s->queued > 0) s->queued--;
    memset(e, 0, sizeof *e);
    e->type = s->at < s->ntypes ? s->types[s->at++] : s->type;
    s->now += s->ev_ns;
    s->delivered++;
    return true;
}
static bool tu_wait(void *u, SDL_Event *e, uint32_t ms) {
    TuSrc *s = u;
    s->waits++;
    if (tu__next(s, e)) return true;
    s->now += (uint64_t)ms * 1000000ull;
    return false;
}
static bool tu_poll(void *u, SDL_Event *e) { TuSrc *s = u; s->polls++; return tu__next(s, e); }
static uint64_t tu_now(void *u) { return ((TuSrc *)u)->now; }

// ---- recorder: one letter per hook call, in order
static char tu_log[4096];
static size_t tu_n;
__attribute__((unused)) static void tu_rec(char c) { if (tu_n + 1 < sizeof tu_log) tu_log[tu_n++] = c, tu_log[tu_n] = 0; }
static char tu_text[4096];   // (the log hook's lines)
static void tu_logline(void *ctx, const char *line) {
    (void)ctx;
    strncat(tu_text, line, sizeof tu_text - strlen(tu_text) - 1);
}

static jmp_buf tu_jmp;
static int tu_terminated;
static void tu_terminate(void) { tu_terminated++; longjmp(tu_jmp, 1); }

static uint64_t tu_rounds;       // (window_requests runs once at the end of every round)
static uint64_t tu_stop_after;   // reboot after this many rounds (0: never)
static void tu_window_requests(void *ctx, SDL_Window *w) { (void)ctx, (void)w; tu_rounds++; }
static int tu_reboot(void *ctx) { (void)ctx; return tu_stop_after && tu_rounds >= tu_stop_after ? 7 : 0; }

static NxglueConfig tu_config(void) {
    NxglueConfig c = {.size = sizeof c, .abi = NXGLUE_ABI, .app_name = "nxglue-test"};
    c.hooks.size = sizeof c.hooks;
    c.hooks.log = tu_logline;
    c.hooks.terminate = tu_terminate;
    c.hooks.window_requests = tu_window_requests;
    c.hooks.reboot_requested = tu_reboot;
    return c;
}
__attribute__((unused)) static void tu_start(const NxglueConfig *c) {
    static const NxglueTestSource src = {.wait = tu_wait, .poll = tu_poll, .now_ns = tu_now, .u = &tu_src};
    CHECK_EQ(nxglue_init(c), NXGLUE_OK);
    nxglue_test_source(&src);
    nxglue_test_no_window(true);
}
