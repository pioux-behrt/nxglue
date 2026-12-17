// G0 with real SDL (dummy video driver, no display needed): the window, and the 2026-11-16 bug as a test: a thread
// floods SDL's queue the way a streaming pad does, SIGINT sets a flag (the test's stand-in for sys-host's handler),
// and the process must end within a bound. SPDX-License-Identifier: MIT
#include "tu.h"
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static NxglueConfig sdl_config(void) { return tu_config(); }
static NxglueWindowConfig win = {.size = sizeof win, .flags = NXGLUE_WIN_HIDDEN | NXGLUE_WIN_NO_VULKAN | NXGLUE_WIN_NO_GAMEPAD};
static void t_window(void) {
    NxglueConfig c = sdl_config();
    win.w = 640, win.h = 360;
    CHECK_EQ(nxglue_init(&c), NXGLUE_OK);
    CHECKF(nxglue_window_open(&win) == NXGLUE_OK, "%s", nxglue_error());
    CHECK(nxglue_window() != NULL);
    CHECK_EQ(nxglue_window_open(NULL), NXGLUE_OK);         // again: nothing changes
    CHECK_STR(SDL_GetWindowTitle(nxglue_window()), "nxglue-test");
    int w = 0, h = 0;
    CHECK(!nxglue_pixel_size(&w, &h));                 // not fullscreen: SDL's own answer
    CHECK_EQ(w, 640); CHECK_EQ(h, 360);
    uint32_t disp = 99;
    CHECK(nxglue_refresh_hz(&disp) > 1.0);
    nxglue_request_fullscreen(true);                   // (hidden window: the request is taken and dropped)
    tu_stop_after = 2;
    CHECK_EQ(nxglue_run(), 7);                         // the real source, an empty queue: two waits
    CHECK(!(SDL_GetWindowFlags(nxglue_window()) & SDL_WINDOW_FULLSCREEN));
}
static void t_save_png(void) {
    NxglueConfig c = sdl_config();
    CHECK_EQ(nxglue_init(&c), NXGLUE_OK);
    uint8_t px[4 * 4 * 4];
    memset(px, 0x80, sizeof px);
    char path[600];
    snprintf(path, sizeof path, "%s/a.png", th_tmpdir());
    const char *why = "?";
    CHECKF(nxglue_save_png(path, px, 4, 4, &why), "%s", why);
    CHECK(access(path, R_OK) == 0);
}

// ---- the flood
static volatile sig_atomic_t g_sig;
static void on_sig(int s) { g_sig = s; }
static bool h_sig(void *c) { (void)c; return g_sig != 0; }
static void term_7(void) { _exit(7); }
static volatile int flood_on = 1;
static uint32_t flood_type;
static void *flood(void *arg) {   // as many events as SDL takes: far beyond a pad's 250 a second
    (void)arg;
    while (flood_on) {
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = flood_type;
        if (!SDL_PushEvent(&e)) sched_yield();         // (the queue is full: the loop cannot keep up, which is the point)
    }
    return NULL;
}
static uint64_t in_events;
// (an input layer's work per event: 20 us, so the pushing thread outruns the loop as a streaming pad's handler would)
static void h_input_count(void *c, const SDL_Event *e) { (void)c, (void)e; in_events++; SDL_DelayPrecise(20000); }
static int flood_child(bool with_idle_pump) {
    signal(SIGINT, on_sig);
    NxglueConfig c = sdl_config();
    c.hooks.quit_requested = h_sig, c.hooks.terminate = term_7, c.hooks.input_event = h_input_count;
    c.hooks.reboot_requested = NULL, c.hooks.log = NULL;
    if (nxglue_init(&c) != NXGLUE_OK || nxglue_window_open(&win) != NXGLUE_OK) return 1;
    flood_type = SDL_RegisterEvents(1);
    pthread_t t;
    if (pthread_create(&t, NULL, flood, NULL)) return 1;
    if (with_idle_pump) for (;;) nxglue_idle_pump();
    nxglue_run();
    return 2;
}
static void flood_case(bool idle) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) _exit(flood_child(idle));
    usleep(400000);                                    // the loop is turning under the flood
    CHECK_EQ(waitpid(pid, NULL, WNOHANG), 0);          // (and has not ended on its own)
    double t0 = now_s();
    kill(pid, SIGINT);
    int st = 0;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        if (now_s() - t0 > 3.0) { kill(pid, SIGKILL); waitpid(pid, &st, 0); CHECK(!"no exit 3 s after SIGINT under an event flood"); }
        usleep(1000);
    }
    double dt = now_s() - t0;
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 7);
    // the bound: the event in hand, then the quit sequence (no hooks here): well under wait_ms + drain_ms
    CHECKF(dt < 0.25, "quit took %.3f s after SIGINT", dt);
    printf("    quit %.1f ms after SIGINT (%s)\n", dt * 1e3, idle ? "idle pump" : "loop");
}
static void t_flood_sigint_quits(void) { flood_case(false); }
static void t_flood_sigint_quits_idle_pump(void) { flood_case(true); }
// Under the same flood the checks still run every round: rounds keep completing
static void t_flood_rounds_turn(void) {
    NxglueConfig c = sdl_config();
    c.hooks.input_event = h_input_count;
    CHECK_EQ(nxglue_init(&c), NXGLUE_OK);
    CHECKF(nxglue_window_open(&win) == NXGLUE_OK, "%s", nxglue_error());
    flood_type = SDL_RegisterEvents(1);
    pthread_t t;
    CHECK(!pthread_create(&t, NULL, flood, NULL));
    tu_stop_after = 20;
    double t0 = now_s();
    CHECK_EQ(nxglue_run(), 7);
    double dt = now_s() - t0;
    flood_on = 0;
    pthread_join(t, NULL);
    NxglueStats st = {.size = sizeof st};
    nxglue_stats(&st);
    CHECKF(dt < 20 * 0.040, "20 rounds took %.3f s", dt);   // each round: <= 16 ms wait + 16 ms drain (+ slack)
    CHECKF(st.drains_cut >= 15, "only %llu of 20 drains were cut: the flood did not keep the queue full", (unsigned long long)st.drains_cut);
    CHECKF(st.max_round_ns < 60000000ull, "longest round %llu ns", (unsigned long long)st.max_round_ns);
    printf("    20 rounds in %.0f ms, %llu events, longest round %.1f ms\n", dt * 1e3, (unsigned long long)st.events, st.max_round_ns / 1e6);
}

static const th_case cases[] = {
    TH_CASE(t_window, "CONTRACTS 2, 6"), TH_CASE(t_save_png, "CONTRACTS 6"),
    TH_CASE(t_flood_rounds_turn, "CONTRACTS 4.1"), TH_CASE(t_flood_sigint_quits, "CONTRACTS 4.1, 5"),
    TH_CASE(t_flood_sigint_quits_idle_pump, "CONTRACTS 4.4"),
};
TH_MAIN(cases)
