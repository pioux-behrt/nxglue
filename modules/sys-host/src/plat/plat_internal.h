// sys-host platform layer: what the OS files share (common.c). SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "syshost_plat.h"
#include "../front/nxglue_envbool.h"

// The config syshost_plat_init copied (neutral defaults before it). Strings live in hh_plat_str.
typedef struct {
    uint32_t flags;
    const char *env_prefix, *app_name, *exe_label, *data_dir_name, *bundle_id, *log_name;
    bool (*fault_watch)(uint64_t, uint64_t);
    void (*fault_report)(const char *, uint64_t, uint64_t, uint64_t);
    void (*fatal_trace)(void);
    const char *(*host_fn_name)(uint64_t, uint64_t *);
    const char *(*fatal_extra)(const char *);
    void (*show_fatal)(const char *, const char *);
} HhPlatCfg;
extern HhPlatCfg hh_plat;
extern int hh_plat_log_named;   // SyshostPlatConfig.log_name was given (not the <prefix>.log default)

// getenv("<prefix>_<name>")
const char *hh_plat_env(const char *name);
// "<prefix>_<name>" into buf (for setenv)
void hh_plat_env_name(char *buf, size_t size, const char *name);
// the OS part of syshost_plat_init (after the config is in hh_plat)
void hh_plat_os_init(void);
// the crash handler's callbacks with their defaults
bool hh_plat_fault_watch(uint64_t fa, uint64_t pc);
void hh_plat_fault_report(const char *what, uint64_t fa, uint64_t pc, uint64_t lr) __attribute__((noreturn));
void hh_plat_fatal_trace(void) __attribute__((noreturn));
// The fatal message for log_path (NULL / "": none): "<app> stopped because of an error[:\n\n<last FATAL line>]",
// the port's extra paragraph, "Details: <log>". Then show_fatal(app_name, text) or os_box (NULL: stderr).
void hh_plat_fatal_show(const char *log_path, void (*os_box)(const char *title, const char *text));
// the quit handler (POSIX; SYSHOST_PLAT_F_QUIT_HANDLER)
void hh_plat_quit_handler_install(void);
// Linux: the log file the tee writes ("" when none; governor.c: the restorer's line)
const char *hh_plat_log_path(void);

// The bench uncap (NXGLUE_BENCH=uncap[:<hz>|:immediate], owner 11-25; docs/BENCH-UNCAP in the port contract §4.4): the thread that called
// syshost_plat_thread_realtime (a port's vsync timer, runtime/hle/vi.c) is marked; its syshost_plat_sleep_until_ns then
// waits only until 1 / <hz> (default 1000; immediate: no wait, a yield) after its previous wake, so a
// game that paces itself on the vsync event (nn::vi) or the port's vsync count runs free. Off: one predicted branch on
// a thread-local int. Returns the deadline to use (t itself when off or not the timer thread); *yield_only = 1 for immediate.
void hh_plat_bench_vsync_mark(void);
uint64_t hh_plat_bench_vsync_deadline(uint64_t t, uint64_t now, int *yield_only);
