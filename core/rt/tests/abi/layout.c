// The public structs' layout, one line per field: make abi-check compares it with tests/abi/layout_lp64.txt.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "nxglue_rt.h"
#include "nxglue_cheats.h"
#define S(T) printf("%s size %zu\n", #T, sizeof(T))
#define F(T, f) printf("%s.%s %zu\n", #T, #f, offsetof(T, f))
int main(void) {
    printf("NXGLUE_ABI %d\n", NXGLUE_ABI);
    S(NxrtLayout);
    F(NxrtLayout, guest_lo); F(NxrtLayout, hle_base); F(NxrtLayout, tls_base); F(NxrtLayout, hle_heap); F(NxrtLayout, alias_base);
    F(NxrtLayout, stack_base); F(NxrtLayout, heap_base); F(NxrtLayout, heap_max); F(NxrtLayout, addr_bits);
    S(NxrtBuildId); F(NxrtBuildId, version); F(NxrtBuildId, flags); F(NxrtBuildId, tag);
    S(NxrtModuleSpec); F(NxrtModuleSpec, base); F(NxrtModuleSpec, flags);
    S(NxrtGame);
    F(NxrtGame, abi); F(NxrtGame, title_id); F(NxrtGame, builds); F(NxrtGame, nbuilds); F(NxrtGame, guest_bits);
    F(NxrtGame, layout); F(NxrtGame, modules); F(NxrtGame, nmodules); F(NxrtGame, entry_nargs);
    F(NxrtGame, entry_symbol); F(NxrtGame, flags); F(NxrtGame, gate_cores); F(NxrtGame, gate_give_up_ms);
    F(NxrtGame, host_stack_bytes); F(NxrtGame, fiber_host_stack_bytes); F(NxrtGame, gamelib_name);
    F(NxrtGame, gamelib_entry); F(NxrtGame, gamelib_id); F(NxrtGame, app_memory_bytes);
    F(NxrtGame, thread_name_prefix); F(NxrtGame, main_thread_name);
    S(NxrtThreadStart); F(NxrtThreadStart, sp); F(NxrtThreadStart, tls); F(NxrtThreadStart, args); F(NxrtThreadStart, nargs);
    S(NxrtCtxInfo);
    S(NxrtCpuOps);
    F(NxrtCpuOps, abi); F(NxrtCpuOps, ctx_size); F(NxrtCpuOps, ctx_align); F(NxrtCpuOps, ctx_init); F(NxrtCpuOps, ctx_run);
    F(NxrtCpuOps, ctx_inherit); F(NxrtCpuOps, ctx_describe); F(NxrtCpuOps, ctx_print_chain); F(NxrtCpuOps, thread_enter);
    F(NxrtCpuOps, thread_leave); F(NxrtCpuOps, ctx_result); F(NxrtCpuOps, preempt_changed); F(NxrtCpuOps, ctx_regs); S(NxrtCtxRegs);
    S(NxrtHost);
    F(NxrtHost, abi); F(NxrtHost, ctx); F(NxrtHost, log); F(NxrtHost, fatal); F(NxrtHost, env); F(NxrtHost, now_ns);
    F(NxrtHost, commit); F(NxrtHost, reset_guest); F(NxrtHost, thread_name); F(NxrtHost, thread_class); F(NxrtHost, quit);
    F(NxrtHost, quitting); F(NxrtHost, host_symbol); F(NxrtHost, stub_symbol); F(NxrtHost, module_lifted);
    F(NxrtHost, resource_path); F(NxrtHost, entry_args); F(NxrtHost, on_boot); F(NxrtHost, on_thread_start);
    F(NxrtHost, mod_off); F(NxrtHost, mod_set_off); F(NxrtHost, hle_alloc);
    S(NxrtSdkRow); F(NxrtSdkRow, name); F(NxrtSdkRow, family); F(NxrtSdkRow, tier); F(NxrtSdkRow, sig); F(NxrtSdkRow, fn);
    S(NxrtSdkSlot); F(NxrtSdkSlot, env); F(NxrtSdkSlot, skip); F(NxrtSdkSlot, twin);
    S(NxrtSdkPlanEntry); F(NxrtSdkPlanEntry, sig_hash); F(NxrtSdkPlanEntry, tier); F(NxrtSdkPlanEntry, family);
    S(NxrtSdkPlan); F(NxrtSdkPlan, entries); F(NxrtSdkPlan, slots); F(NxrtSdkPlan, generator);
    S(NxrtSvcOverride); F(NxrtSvcOverride, fn);
    S(NxrtServiceDef); F(NxrtServiceDef, handler);
    S(NxrtIpcBuf); S(NxrtIpcReq);
    F(NxrtIpcReq, type); F(NxrtIpcReq, cmd); F(NxrtIpcReq, data); F(NxrtIpcReq, data_size); F(NxrtIpcReq, pid);
    F(NxrtIpcReq, copy_handles); F(NxrtIpcReq, move_handles); F(NxrtIpcReq, ncopy); F(NxrtIpcReq, nmove); F(NxrtIpcReq, x);
    F(NxrtIpcReq, a); F(NxrtIpcReq, b); F(NxrtIpcReq, c); F(NxrtIpcReq, nx); F(NxrtIpcReq, nc); F(NxrtIpcReq, domain_obj);
    F(NxrtIpcReq, domain_in_objs); F(NxrtIpcReq, ndomain_in);
    S(NxrtIpcResp);
    F(NxrtIpcResp, result); F(NxrtIpcResp, data); F(NxrtIpcResp, data_size); F(NxrtIpcResp, copy_handles);
    F(NxrtIpcResp, move_handles); F(NxrtIpcResp, ncopy); F(NxrtIpcResp, nmove); F(NxrtIpcResp, objects); F(NxrtIpcResp, nobjects);
    S(NxrtService);
    F(NxrtService, handler); F(NxrtService, state); F(NxrtService, refs); F(NxrtService, on_close); F(NxrtService, provider);
    F(NxrtService, object); F(NxrtService, flags);
    S(NxrtProvider);
    F(NxrtProvider, ctx); F(NxrtProvider, name); F(NxrtProvider, open); F(NxrtProvider, request); F(NxrtProvider, release);
    F(NxrtProvider, reset);
    S(NxrtConfig);
    F(NxrtConfig, abi); F(NxrtConfig, profile); F(NxrtConfig, cpu); F(NxrtConfig, host); F(NxrtConfig, data_root);
    F(NxrtConfig, preempt_word); F(NxrtConfig, resets); F(NxrtConfig, nresets); F(NxrtConfig, svc_overrides);
    F(NxrtConfig, nsvc_overrides); F(NxrtConfig, services); F(NxrtConfig, nservices); F(NxrtConfig, idle);
    S(NxrtModule);
    F(NxrtModule, name); F(NxrtModule, build_id); F(NxrtModule, base); F(NxrtModule, bytes); F(NxrtModule, text_off);
    F(NxrtModule, ro_off); F(NxrtModule, data_off); F(NxrtModule, dynamic); F(NxrtModule, init); F(NxrtModule, init_array);
    F(NxrtModule, fini_array); F(NxrtModule, symtab); F(NxrtModule, strtab); F(NxrtModule, nsyms);
    S(NxrtGamelibModule); S(NxrtGamelibTables); F(NxrtGamelibTables, id); F(NxrtGamelibTables, nmodules); F(NxrtGamelibTables, modules);
    S(NxrtModInfo); F(NxrtModInfo, name); F(NxrtModInfo, on); F(NxrtModInfo, files); F(NxrtModInfo, skipped);
    S(NxrtModFile); F(NxrtModFile, host); F(NxrtModFile, size); F(NxrtModFile, mod); F(NxrtModFile, used);
    S(NxrtStats);
    F(NxrtStats, svcs); F(NxrtStats, threads_created); F(NxrtStats, threads_reaped); F(NxrtStats, threads_freed);
    F(NxrtStats, threads_live); F(NxrtStats, gate_give_ups); F(NxrtStats, handles_live); F(NxrtStats, regions);
    F(NxrtStats, tls_slots_live); F(NxrtStats, hle_heap_bytes); F(NxrtStats, perm_ignored); F(NxrtStats, dead_signals);
    F(NxrtStats, boots); F(NxrtStats, ipc_requests); F(NxrtStats, sessions_live); F(NxrtStats, ipc_stubbed);
    F(NxrtStats, ipc_limit_errors); F(NxrtStats, fibers_live);
    S(NxrtCheatPort); F(NxrtCheatPort, ctx); F(NxrtCheatPort, build_id); F(NxrtCheatPort, build_id_len); F(NxrtCheatPort, main_base);
    F(NxrtCheatPort, anchor); F(NxrtCheatPort, value); F(NxrtCheatPort, apply); F(NxrtCheatPort, in_play);
    // (r8, CONTRACTS 15) the neutral kernel
    S(NxrtKobjKind); F(NxrtKobjKind, name); F(NxrtKobjKind, ready); F(NxrtKobjKind, acquire); F(NxrtKobjKind, destroy);
    S(NxrtThreadSpec); F(NxrtThreadSpec, entry); F(NxrtThreadSpec, stack_top); F(NxrtThreadSpec, args); F(NxrtThreadSpec, nargs);
    F(NxrtThreadSpec, prio); F(NxrtThreadSpec, core);
    S(NxrtThreadInfo); F(NxrtThreadInfo, id); F(NxrtThreadInfo, tls); F(NxrtThreadInfo, prio); F(NxrtThreadInfo, core);
    F(NxrtThreadInfo, started); F(NxrtThreadInfo, finished);
    S(NxrtPersonality); F(NxrtPersonality, name); F(NxrtPersonality, fns); F(NxrtPersonality, nfns); F(NxrtPersonality, gate_cores);
    F(NxrtPersonality, unknown); F(NxrtPersonality, gate_give_up_ms);
    S(NxrtGateInfo); F(NxrtGateInfo, cores); F(NxrtGateInfo, give_up_ms); F(NxrtGateInfo, on);

    return 0;
}
