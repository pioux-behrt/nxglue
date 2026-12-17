// nxglue_platform_names.h: the plat_* names guest-lifter's runtime and core/rt's compat layer call sys-host's platform
// layer by (syshost_plat.h, CONTRACTS sys-host 4.4). Was each port's runtime/platform.h (identical in every port; shape
// port-skeleton, 12-07): compat/rt.h and the lifter's fnprof part include this one. Names only, no code.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "syshost_plat.h"
#include "syshost_plat_compat.h"

#define plat_reserve_guest       syshost_plat_reserve_guest
#define plat_commit              syshost_plat_commit
#define plat_reset_guest         syshost_plat_reset_guest
#define plat_written_pages       syshost_plat_written_pages
#define plat_os_write            syshost_plat_os_write
#define plat_os_write_begin      syshost_plat_os_write_begin
#define plat_os_write_end        syshost_plat_os_write_end
#define plat_protect             syshost_plat_protect
#define PLAT_PROT_NONE           SYSHOST_PLAT_PROT_NONE
#define PLAT_PROT_READ           SYSHOST_PLAT_PROT_READ
#define PLAT_PROT_RW             SYSHOST_PLAT_PROT_RW
#define PLAT_PAGE                SYSHOST_PLAT_PAGE
#define plat_now_ns              syshost_plat_now_ns
#define plat_sleep_until_ns      syshost_plat_sleep_until_ns
#define plat_thread_realtime     syshost_plat_thread_realtime
#define plat_thread_name         syshost_plat_thread_name
#define plat_thread_guest        syshost_plat_thread_guest
#define plat_thread_perf_core    syshost_plat_thread_perf_core
#define plat_thread_default_core syshost_plat_thread_default_core
#define PLAT_PERF_GAME           SYSHOST_PLAT_PERF_GAME
#define PLAT_PERF_RENDER         SYSHOST_PLAT_PERF_RENDER
#define PLAT_PERF_VSYNC          SYSHOST_PLAT_PERF_VSYNC
#define plat_exe_path            syshost_plat_exe_path
#define plat_terminate           syshost_plat_terminate
#define plat_quit_requested      syshost_plat_quit_requested
#define plat_symbol              syshost_plat_symbol
#define plat_print_backtrace     syshost_plat_print_backtrace
#define plat_fatal_notice        syshost_plat_fatal_notice
#define plat_crash_handler_install   syshost_plat_crash_handler_install
#define plat_crash_handler_uninstall syshost_plat_crash_handler_uninstall

#ifdef __cplusplus
extern "C" {
#endif
// guest-lifter crash callbacks (guestlifter_rt.h), handed to sys-host's crash handler
bool rt_fault_watch(uint64_t fault_addr, uint64_t host_pc);
void rt_fault_report(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr) __attribute__((noreturn));
#ifdef __cplusplus
}
#endif
