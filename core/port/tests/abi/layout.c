// The public structs' layout, one line per field: make abi-check compares it with tests/abi/layout_lp64.txt.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "nxglue_port.h"
#define S(T) printf("%s size %zu\n", #T, sizeof(T))
#define F(T, f) printf("%s.%s %zu\n", #T, #f, offsetof(T, f))
int main(void) {
    printf("NXGLUE_ABI %d\n", NXGLUE_ABI);
    S(NxgluePortNames);
    F(NxgluePortNames, env_prefix); F(NxgluePortNames, app_name); F(NxgluePortNames, exe_label);
    F(NxgluePortNames, data_dir_name); F(NxgluePortNames, log_name); F(NxgluePortNames, bundle_id);
    S(NxgluePortSetup);
    F(NxgluePortSetup, romfs_marker); F(NxgluePortSetup, build_seconds);
    S(NxgluePortHooks);
    F(NxgluePortHooks, on_boot);
    S(NxgluePort);
    F(NxgluePort, abi); F(NxgluePort, names); F(NxgluePort, rt); F(NxgluePort, audren_work_buffer);
    F(NxgluePort, mods_note); F(NxgluePort, host_thread_prefix); F(NxgluePort, stdalloc_cap_mb); F(NxgluePort, reserved0);
    F(NxgluePort, setup); F(NxgluePort, hooks); F(NxgluePort, services); F(NxgluePort, input);
    S(NxgluePortInput);
    F(NxgluePortInput, warp_knobs);
    F(NxgluePort, gamedata);
    S(NxgluePortGamedata);
    F(NxgluePortGamedata, romfs_files_min); F(NxgluePortGamedata, reserved); F(NxgluePortGamedata, romfs_expected);
    F(NxgluePortGamedata, romfs_extract); F(NxgluePortGamedata, romfs_file);
    F(NxgluePort, reserved1);
    F(NxgluePort, gfx); F(NxgluePort, warp); F(NxgluePort, on_game_tick); F(NxgluePort, values);
    S(NxgluePortValues);
    F(NxgluePortValues, table); F(NxgluePortValues, ctx); F(NxgluePortValues, anchor); F(NxgluePortValues, value);
    F(NxgluePortValues, apply); F(NxgluePortValues, in_play);
    F(NxgluePort, text_driver); F(NxgluePort, text_layout);
    F(NxgluePort, kernel);
    F(NxgluePort, hook_table);
    F(NxgluePort, catchup); F(NxgluePort, warp_levels);
    S(NxgluePortGfx);
    F(NxgluePortGfx, timing_class); F(NxgluePortGfx, frame_rate_flags); F(NxgluePortGfx, fps_max);
    F(NxgluePortGfx, drs_lever_flags); F(NxgluePortGfx, drs_apply); F(NxgluePortGfx, drs_ctx); F(NxgluePortGfx, pass_rules);
    S(NxgluePortWarp);
    F(NxgluePortWarp, backend); F(NxgluePortWarp, unlocks); F(NxgluePortWarp, nunlocks); F(NxgluePortWarp, arrive_hold);
    F(NxgluePortWarp, arrive_timeout); F(NxgluePortWarp, reserved); F(NxgluePortWarp, files);
    S(NxgluePortWarpFile);
    F(NxgluePortWarpFile, path); F(NxgluePortWarpFile, data); F(NxgluePortWarpFile, size);
    S(NxgluePortCatchup);
    F(NxgluePortCatchup, max_steps); F(NxgluePortCatchup, active); F(NxgluePortCatchup, before_extra); F(NxgluePortCatchup, game_clock);
    S(NxgluePortLink);
    F(NxgluePortLink, cpu); F(NxgluePortLink, preempt_word); F(NxgluePortLink, hle_alloc); F(NxgluePortLink, host_symbol);
    F(NxgluePortLink, stub_symbol); F(NxgluePortLink, entry_args); F(NxgluePortLink, dispatch_init);
    F(NxgluePortLink, guest_heap_prepare); F(NxgluePortLink, fatal_trace); F(NxgluePortLink, fault_watch);
    F(NxgluePortLink, fault_report); F(NxgluePortLink, host_fn_name); F(NxgluePortLink, resets); F(NxgluePortLink, nresets);
    F(NxgluePortLink, guest_abi); F(NxgluePortLink, paths_init); F(NxgluePortLink, data_root); F(NxgluePortLink, resource);
    F(NxgluePortLink, gfxhost_default); F(NxgluePortLink, text_install); F(NxgluePortLink, hooks_install);
    S(NxgluePortRtldPlan);
    return 0;
}
