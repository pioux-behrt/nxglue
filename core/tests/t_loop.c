// G0: the loop with a fake event source (no SDL window): the drain bound under an endless event stream, the hook
// order, reboot, init checks. SPDX-License-Identifier: MIT
#include "tu.h"

// CONTRACTS 4.1: with events always queued, a round still ends: at most drain_ms of events, then the checks run.
static void t_drain_bound_flood(void) {
    tu_src = (TuSrc){.ev_ns = 100000, .queued = -1, .type = SDL_EVENT_GAMEPAD_AXIS_MOTION};   // 0.1 ms an event, for ever
    NxglueConfig c = tu_config();
    tu_stop_after = 50;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    NxglueStats st = {.size = sizeof st};
    nxglue_stats(&st);
    CHECK_EQ(tu_rounds, 50);
    EXPECT_EQ(st.drains_cut, 50);                      // every round was cut by the clock, not by an empty queue
    // 16 ms at 0.1 ms an event: 160 events to reach the bound, never a whole extra batch
    CHECKF(tu_src.delivered >= 50 * 150 && tu_src.delivered <= 50 * 161, "events per round: %llu / 50",
           (unsigned long long)tu_src.delivered);
    EXPECT_EQ(st.events, tu_src.delivered);
    CHECKF(st.max_round_ns <= 16100000ull + 100000, "longest round %llu ns", (unsigned long long)st.max_round_ns);
    EXPECT_EQ(tu_src.waits, 50);                       // one wait a round
}
// The bound follows the config
static void t_drain_bound_config(void) {
    tu_src = (TuSrc){.ev_ns = 1000000, .queued = -1, .type = SDL_EVENT_GAMEPAD_AXIS_MOTION};
    NxglueConfig c = tu_config();
    c.drain_ms = 4;
    tu_stop_after = 10;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    CHECKF(tu_src.delivered >= 30 && tu_src.delivered <= 50, "4 ms at 1 ms an event, 10 rounds: %llu", (unsigned long long)tu_src.delivered);
}
// A short queue is drained whole and the round is not counted as cut
static void t_drain_empties_queue(void) {
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 20, .type = SDL_EVENT_KEY_DOWN};
    NxglueConfig c = tu_config();
    tu_stop_after = 3;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    NxglueStats st = {.size = sizeof st};
    nxglue_stats(&st);
    EXPECT_EQ(st.events, 20);
    EXPECT_EQ(st.drains_cut, 0);
    EXPECT_EQ(tu_src.waits, 3);
}

// ---- hook order (CONTRACTS 4.2)
static bool filter_drop, menu_take;
static void h_tick(void *c, bool f) { (void)c, (void)f; tu_rec('t'); }
static bool h_filter(void *c, const SDL_Event *e) { (void)c, (void)e; tu_rec('f'); return filter_drop; }
static bool h_menu(void *c, const SDL_Event *e) { (void)c, (void)e; tu_rec('m'); return menu_take; }
static void h_window(void *c, const SDL_Event *e) { (void)c, (void)e; tu_rec('w'); }
static void h_input(void *c, const SDL_Event *e) { (void)c, (void)e; tu_rec('i'); }
static void h_hotplug(void *c, SDL_JoystickID id, bool added) { (void)c, (void)id; tu_rec(added ? 'A' : 'R'); }
static void h_requests(void *c, SDL_Window *w) { tu_window_requests(c, w); tu_rec('q'); }
static NxglueConfig order_config(void) {
    NxglueConfig c = tu_config();
    c.hooks.tick = h_tick, c.hooks.event_filter = h_filter, c.hooks.menu_event = h_menu, c.hooks.window_event = h_window;
    c.hooks.input_event = h_input, c.hooks.hotplug = h_hotplug, c.hooks.window_requests = h_requests;
    return c;
}
static void t_hook_order(void) {
    static const uint32_t seq[] = {SDL_EVENT_KEY_DOWN, SDL_EVENT_WINDOW_RESIZED, SDL_EVENT_GAMEPAD_ADDED,
                                   SDL_EVENT_GAMEPAD_REMOVED, SDL_EVENT_DISPLAY_ADDED};
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 5, .types = seq, .ntypes = 5};
    NxglueConfig c = order_config();
    tu_stop_after = 1;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    // round: tick; key: t f m i; window: t f m w i; added: t f m i A; removed: t f m i R; display: t f m w i; requests
    CHECK_STR(tu_log, "t" "tfmi" "tfmwi" "tfmiA" "tfmiR" "tfmwi" "q");
}
static void t_filter_drops(void) {
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 2, .type = SDL_EVENT_KEY_DOWN};
    NxglueConfig c = order_config();
    filter_drop = true;
    tu_stop_after = 1;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    CHECK_STR(tu_log, "t" "tf" "tf" "q");
}
static void t_menu_takes(void) {
    static const uint32_t seq[] = {SDL_EVENT_GAMEPAD_ADDED, SDL_EVENT_WINDOW_RESIZED};
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 2, .types = seq, .ntypes = 2};
    NxglueConfig c = order_config();
    menu_take = true;
    tu_stop_after = 1;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    CHECK_STR(tu_log, "t" "tfm" "tfm" "q");
}
// No hooks at all: the loop still turns
static void t_no_hooks(void) {
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 10, .type = SDL_EVENT_KEY_DOWN};
    NxglueConfig c = tu_config();
    c.hooks = (NxglueHooks){.size = sizeof(NxglueHooks), .reboot_requested = tu_reboot, .window_requests = tu_window_requests};
    tu_stop_after = 2;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
}
// The frame hook gets nxglue_presented's count on the caller's thread
static uint64_t seen_frame;
static void h_frame(void *c, uint64_t f) { (void)c; seen_frame = f; }
static void t_frame_hook(void) {
    NxglueConfig c = tu_config();
    c.hooks.frame = h_frame;
    nxglue_presented(5);   // (before init: nothing)
    CHECK_EQ(seen_frame, 0);
    tu_start(&c);
    nxglue_presented(41);
    CHECK_EQ(seen_frame, 41);
}

// ---- init (CONTRACTS 2)
static void t_init_checks(void) {
    NxglueConfig c = tu_config();
    CHECK_EQ(nxglue_init(NULL), NXGLUE_E_ARG);
    c.abi = 0;
    CHECK_EQ(nxglue_init(&c), NXGLUE_E_ARG);
    c.abi = NXGLUE_ABI + 1;
    CHECK_EQ(nxglue_init(&c), NXGLUE_E_ARG);
    c.abi = NXGLUE_ABI, c.size = 4;
    CHECK_EQ(nxglue_init(&c), NXGLUE_E_ARG);
    c.size = sizeof c, c.hooks.size = 0;
    CHECK_EQ(nxglue_init(&c), NXGLUE_E_ARG);
    c.hooks.size = sizeof c.hooks, c.reserved = 1;
    CHECK_EQ(nxglue_init(&c), NXGLUE_E_ARG);
    c.reserved = 0;
    CHECK_EQ(nxglue_window_open(NULL), NXGLUE_E_STATE);    // before init
    CHECK_EQ(nxglue_run(), -1);
    CHECK_EQ(nxglue_init(&c), NXGLUE_OK);
    CHECK_EQ(nxglue_init(&c), NXGLUE_E_STATE);         // once
    CHECK_EQ(nxglue_run(), -1);                        // no window yet
    CHECK(nxglue_window() == NULL);
    CHECK_STR(nxglue_version_string(), NXGLUE_VERSION_STRING);
}
// A hook table from an older, shorter header: the hooks it does not have are not called
static int reboot_calls;
static int h_reboot_second(void *c) { (void)c; return ++reboot_calls >= 2 ? 9 : 0; }
static void t_short_hooks(void) {
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 2, .type = SDL_EVENT_WINDOW_RESIZED};
    NxglueConfig c = order_config();
    c.hooks.reboot_requested = h_reboot_second;
    c.hooks.size = offsetof(NxglueHooks, window_event);   // the table ends after menu_event
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 9);
    CHECK_STR(tu_log, "fm" "fm");                      // no tick, window, input or window_requests call
}

static const th_case cases[] = {
    TH_CASE(t_drain_bound_flood, "CONTRACTS 4.1"), TH_CASE(t_drain_bound_config, "CONTRACTS 4.1"),
    TH_CASE(t_drain_empties_queue, "CONTRACTS 4.1"), TH_CASE(t_hook_order, "CONTRACTS 4.2"),
    TH_CASE(t_filter_drops, "CONTRACTS 4.2"), TH_CASE(t_menu_takes, "CONTRACTS 4.2"), TH_CASE(t_no_hooks, "CONTRACTS 4"),
    TH_CASE(t_frame_hook, "CONTRACTS 3"), TH_CASE(t_init_checks, "CONTRACTS 2"), TH_CASE(t_short_hooks, "CONTRACTS 2"),
};
TH_MAIN(cases)
