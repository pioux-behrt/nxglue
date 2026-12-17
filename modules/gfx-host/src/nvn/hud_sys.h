// The debug HUD's OS readings (hud_sys.c): per-thread CPU clocks and the CPU / GPU frequency and temperature from sysfs.
// Linux only; elsewhere every call is a no-op that reports "not known" (-1). Called from the render thread (vulkan/hud.c)
// except hud_sys_note_lib_thread, which any library thread calls once at its start.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "hud_text.h"

// The calling thread belongs to the library (recorder, translator, workers, savers): it is never "the game thread"
void gfxhost__hud_sys_note_lib_thread(void);
// Names the calling thread (comm, at most 15 chars; "nvnh-*" = a library helper). Once at the start of a helper thread: a thread
// made by a guest thread otherwise inherits the guest name (g82p30c1) and reads as a game thread in busy lines.
#ifdef __linux__
#include <sys/prctl.h>
static inline void gfxhost__thread_name(const char *name) { prctl(PR_SET_NAME, name, 0, 0, 0); }
#else
static inline void gfxhost__thread_name(const char *name) { (void)name; }
#endif
// The calling thread's CPU time so far, ns (CLOCK_THREAD_CPUTIME_ID); -1 not known
int64_t gfxhost__hud_sys_self_cpu_ns(void);
// Picks the game thread from what the guest's threads used since the last call: the one named by `name` (a part of its
// thread name; NXGLUE_HUD_GAME_THREAD) if any matches, else the heaviest thread that is not the library's, not the calling
// (present) thread and not named "nvnh-*". Call about every 0.5 s. Sticky: a new thread must use 1.5 times the old one's CPU.
void gfxhost__hud_sys_pick_game(const char *name);
// The CPU time of the picked game thread so far, ns; -1 when there is none yet, or right after the pick changed
int64_t gfxhost__hud_sys_game_cpu_ns(void);
// The picked thread's name, for the log ("" when none)
const char *gfxhost__hud_sys_game_name(void);
// CPU GHz (the fastest core), GPU MHz and a temperature in C (the GPU's, else the CPU's) from sysfs; -1 each when absent. Reads
// a few files: call at most once a second.
// Since overlay v3 (the hud-clocks note, owner 11-14): cpu_ghz is the clock of the core the game thread last ran on when
// there is a game thread (else the fastest core's); also the system memory (ram_total_mb).
void gfxhost__hud_sys_clocks(HudInfo *info);
// Every cpufreq policy's cores, clock and governor and the GPU's devfreq governor, "cpu0-3 1.8 GHz schedutil, cpu4-7 2.4 GHz
// performance, gpu 1000 MHz simple_ondemand" (for the log: vulkan/hud.c writes it when the governors change). Returns the
// length; *ngov the parts. Reads a few files: at most once a second.
int gfxhost__hud_sys_govs(char *out, size_t cap, int *ngov);
// The bench uncap's busy text (CONTRACTS §1.22): every thread's CPU since the last call; the `top` busiest (at most 16) as
// "comm:<CPU ms per wall second>" then "total:<ms>" into out; *max_ms = the busiest one's (-1 not known). Returns how many
// threads it named (0 off Linux). At most once a second.
int gfxhost__hud_sys_bench_busy(char *out, size_t cap, double wall_s, int top, double *max_ms);
