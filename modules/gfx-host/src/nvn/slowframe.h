// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/slowframe.h (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Slow-frame log (slowframe.c): every presented frame that took longer than NXGLUE_DEBUG_TEST=slow_frame_ms (default 50; 0 =
// off) from the previous present gets one "[slow]" line in the log saying what the renderer did in that time:
//   [slow] frame 4123 83 ms in Field: 3 pipelines built (41 ms, 1 from cache), 2 programs compiled (12 ms),
//          2 shaders translated (3 ms), 12 texture uploads 4.1 MB, 5 full texture hashes, 9 submissions,
//          gpu wait 2 ms, render cpu 18 ms, game cpu 11 ms
// At most 20 lines a minute; the slow frames past that, and those during loads (not in play, or within 2 s of a
// level change), are only counted, in one summary line per minute. Normal frames cost a few counter reads.
//
// The counts are what happened between the two presents, on any thread: builds finish on worker threads, the render
// thread translates the game's command lists, the game thread presents. Builds are counted (and timed) when they
// finish; "from cache": pipelines the driver's cache (Vulkan) or the shader archive (Metal) had.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "maxwell/shader.h"

// (the backends, any thread) events, counted
void slow_note_build(const char *what, uint64_t ns);  // what: "pipeline ..." (graphics / compute pipeline), else a
                                                      // program's shaders compiled (SPIR-V modules / MSL libraries)
void slow_note_cache_hit(void);                       // a pipeline build the driver's / archive's cache served
void slow_note_upload(uint64_t bytes);                // a texture's contents uploaded (guest bytes)
void slow_note_full_hash(void);                       // a texture's contents hashed in full
// maxwell_translate, counted and timed (the backends call this instead)
ShaderInfo *slow_translate(const uint8_t *code, size_t max_size, int stage, const ShaderKey *key);

// (each backend) its own running totals: renderer_slow_counters (be.h)
#include "be.h"

// (pace.c) once per presented frame on the presenting (game) thread, with the present's time and that thread's CPU
// time, both read there already
void slow_frame_present(uint64_t now_ns, uint64_t thread_cpu_ns);

// Per-frame trace (NXGLUE_DEBUG_LOG=frametrace=<path>, default off): one CSV row per presented frame, written on the game
// thread at the end of its present (after the pacer): the time since the previous row and where it went (game thread
// CPU, render thread CPU, GPU waits, waits for the render thread, vsync / pacer waits, the present call), what the
// renderer did in it (pipelines built, programs compiled, shaders translated, texture uploads, full hashes, heap
// imports, submissions), the present interval the game asked for, and the process's page faults. Columns: the CSV
// header. tools/frametrace-report.sh reads it: fps, 1% / 0.1% lows, percentiles, hitch counts, a cause per hitch, and
// a baseline compare (exit 1 when worse). Off: one predicted branch per present.
void frametrace_present(uint64_t now_ns);
