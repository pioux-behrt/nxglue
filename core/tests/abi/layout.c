// The public structs' layout, one line per field: make abi-check compares it with tests/abi/layout_lp64.txt.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "nxglue.h"
#define S(T) printf("%s size %zu\n", #T, sizeof(T))
#define F(T, f) printf("%s.%s %zu\n", #T, #f, offsetof(T, f))
int main(void) {
    printf("NXGLUE_ABI %d\n", NXGLUE_ABI);
    S(NxglueHooks);
    F(NxglueHooks, quit_requested); F(NxglueHooks, menu_quit); F(NxglueHooks, reboot_requested);
    F(NxglueHooks, event_filter); F(NxglueHooks, menu_event); F(NxglueHooks, window_event); F(NxglueHooks, input_event);
    F(NxglueHooks, hotplug); F(NxglueHooks, tick); F(NxglueHooks, window_requests); F(NxglueHooks, frame);
    F(NxglueHooks, quit_save); F(NxglueHooks, quit_stop_outputs); F(NxglueHooks, quit_backend); F(NxglueHooks, terminate);
    F(NxglueHooks, log);
    S(NxglueConfig);
    F(NxglueConfig, abi); F(NxglueConfig, app_name); F(NxglueConfig, wait_ms); F(NxglueConfig, drain_ms);
    F(NxglueConfig, quit_watchdog_ms); F(NxglueConfig, ctx); F(NxglueConfig, hooks);
    S(NxglueWindowConfig);
    F(NxglueWindowConfig, flags); F(NxglueWindowConfig, w); F(NxglueWindowConfig, h); F(NxglueWindowConfig, title);
    S(NxglueStats);
    F(NxglueStats, rounds); F(NxglueStats, events); F(NxglueStats, drains_cut); F(NxglueStats, max_round_ns);
    return 0;
}
