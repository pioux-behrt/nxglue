// G0: the quit paths with a fake event source: the outside flag during an event flood, the menu's Quit, a window
// close, the order of the quit sequence, the watchdog. SPDX-License-Identifier: MIT
#include "tu.h"
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t flag_after;      // quit_requested turns true once this many events were delivered
static bool h_flag(void *c) { (void)c; return flag_after && tu_src.delivered >= flag_after; }
static void h_save(void *c) { (void)c; tu_rec('S'); }
static void h_outputs(void *c) { (void)c; tu_rec('O'); }
static void h_backend(void *c) { (void)c; tu_rec('B'); }
static NxglueConfig quit_config(void) {
    NxglueConfig c = tu_config();
    c.hooks.quit_requested = h_flag, c.hooks.quit_save = h_save, c.hooks.quit_stop_outputs = h_outputs, c.hooks.quit_backend = h_backend;
    return c;
}

// CONTRACTS 4.1 + 5: the flag set in the middle of an endless stream ends the drain at that event and the quit
// sequence starts in the same round: bounded by one event, not by the queue.
static void t_quit_flag_in_flood(void) {
    tu_src = (TuSrc){.ev_ns = 100000, .queued = -1, .type = SDL_EVENT_GAMEPAD_AXIS_MOTION};
    NxglueConfig c = quit_config();
    flag_after = 1000;
    tu_start(&c);
    if (!setjmp(tu_jmp)) { nxglue_run(); CHECK(!"nxglue_run returned"); }
    CHECK_EQ(tu_terminated, 1);
    CHECK_EQ(tu_src.delivered, 1000);                  // not one event more after the flag
    CHECK_STR(tu_log, "SOB");
    CHECK(strstr(tu_text, "quit (signal): saving settings, closing the host library, ending the process\n"));
    CHECK(strstr(tu_text, "quit: done in "));
    CHECK(nxglue_quitting());
    // fake time from the flag to the quit: 0 (the same event); from the start: 1000 events
    CHECK_EQ(tu_src.now, 1000 * 100000ull);
}
// The flag with an empty queue: seen after the one wait (<= wait_ms)
static void t_quit_flag_idle(void) {
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 0};
    NxglueConfig c = quit_config();
    tu_start(&c);
    flag_after = 1, tu_src.delivered = 1;              // (already set)
    if (!setjmp(tu_jmp)) { nxglue_run(); CHECK(!"nxglue_run returned"); }
    CHECK_EQ(tu_src.waits, 1);
    CHECK(tu_src.now <= 16000000ull);
    CHECK_STR(tu_log, "SOB");
}
static bool menu_q;
static bool h_menu_quit(void *c) { (void)c; return menu_q; }
static void t_quit_menu(void) {
    tu_src = (TuSrc){.ev_ns = 100000, .queued = -1, .type = SDL_EVENT_GAMEPAD_AXIS_MOTION};   // a held pad: the old starvation case
    NxglueConfig c = quit_config();
    c.hooks.menu_quit = h_menu_quit;
    menu_q = true;
    tu_start(&c);
    if (!setjmp(tu_jmp)) { nxglue_run(); CHECK(!"nxglue_run returned"); }
    CHECK(strstr(tu_text, "quit from the menu\n"));
    CHECK(strstr(tu_text, "quit (menu)"));
    CHECK(tu_src.delivered <= 161);                    // within the first round
    CHECK_STR(tu_log, "SOB");
}
static bool h_filter_all(void *c, const SDL_Event *e) { (void)c, (void)e; return true; }
static void t_quit_window_closed(void) {
    static const uint32_t seq[] = {SDL_EVENT_KEY_DOWN, SDL_EVENT_QUIT};
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 5, .types = seq, .ntypes = 2, .type = SDL_EVENT_KEY_DOWN};
    NxglueConfig c = quit_config();
    c.hooks.event_filter = h_filter_all;               // (a filter that drops everything does not see SDL_EVENT_QUIT)
    tu_start(&c);
    if (!setjmp(tu_jmp)) { nxglue_run(); CHECK(!"nxglue_run returned"); }
    CHECK(strstr(tu_text, "quit (window closed)"));
    CHECK_EQ(tu_src.delivered, 2);
}
// Only the first nxglue_quit runs the sequence
static void t_quit_once(void) {
    NxglueConfig c = quit_config();
    tu_start(&c);
    CHECK(!nxglue_quitting());
    if (!setjmp(tu_jmp)) { nxglue_quit("test"); CHECK(!"nxglue_quit returned"); }
    CHECK_STR(tu_log, "SOB");
    nxglue_quit("again");                              // returns, runs nothing
    CHECK_STR(tu_log, "SOB");
    CHECK_EQ(tu_terminated, 1);
    CHECK(strstr(tu_text, "quit (test)"));
    CHECK(!strstr(tu_text, "again"));
}
// nxglue_quit before nxglue_init does nothing
static void t_quit_before_init(void) {
    nxglue_quit("early");
    CHECK(!nxglue_quitting());
}
// The idle pump (teardown before a reboot): bounded too, and it reads the flag
static void t_idle_pump(void) {
    tu_src = (TuSrc){.ev_ns = 100000, .queued = -1, .type = SDL_EVENT_GAMEPAD_AXIS_MOTION};
    NxglueConfig c = quit_config();
    tu_start(&c);
    nxglue_idle_pump();
    CHECKF(tu_src.delivered >= 150 && tu_src.delivered <= 161, "one pump: %llu events", (unsigned long long)tu_src.delivered);
    CHECK_STR(tu_log, "");                             // no input hooks from the pump, no quit
    flag_after = 1;
    if (!setjmp(tu_jmp)) { nxglue_idle_pump(); CHECK(!"idle pump returned with the flag set"); }
    CHECK(strstr(tu_text, "quit (signal)"));
}

// ---- real time, in a child process: the watchdog and the default terminate
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void h_backend_hangs(void *c) { (void)c; for (;;) sleep(10); }
static void term_42(void) { _exit(42); }
// CONTRACTS 5: a quit step that never returns: the process ends by quit_watchdog_ms
static void t_quit_watchdog(void) {
    double t0 = now_s();
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        NxglueConfig c = quit_config();
        c.hooks.quit_backend = h_backend_hangs, c.hooks.terminate = term_42, c.quit_watchdog_ms = 150;
        if (nxglue_init(&c) != NXGLUE_OK) _exit(1);
        nxglue_quit("test");
        _exit(2);
    }
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    double dt = now_s() - t0;
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 42);
    CHECKF(dt >= 0.14 && dt < 1.0, "watchdog ended the process after %.3f s (150 ms asked)", dt);
}
// No terminate hook: _exit(0), and atexit handlers do not run
static void at_exit_bad(void) { _exit(3); }
static void t_quit_default_terminate(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        atexit(at_exit_bad);
        NxglueConfig c = quit_config();
        c.hooks.terminate = NULL;
        if (nxglue_init(&c) != NXGLUE_OK) _exit(1);
        nxglue_quit("test");
        _exit(2);
    }
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static const th_case cases[] = {
    TH_CASE(t_quit_flag_in_flood, "CONTRACTS 4.1, 5"), TH_CASE(t_quit_flag_idle, "CONTRACTS 4.1"),
    TH_CASE(t_quit_menu, "CONTRACTS 4.3"), TH_CASE(t_quit_window_closed, "CONTRACTS 4.2"),
    TH_CASE(t_quit_once, "CONTRACTS 5"), TH_CASE(t_quit_before_init, "CONTRACTS 5"), TH_CASE(t_idle_pump, "CONTRACTS 4.4"),
    TH_CASE(t_quit_watchdog, "CONTRACTS 5"), TH_CASE(t_quit_default_terminate, "CONTRACTS 5"),
};
TH_MAIN(cases)
