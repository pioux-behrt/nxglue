// SPDX-License-Identifier: MIT
// Shader preparation guards (proposals/gfx-host/20261212-pp-guards.md; design from a clean-room report of how an
// on-device shader host protects its preparing step, research/cleanroom/peanuts-shader-ondevice-20261212.md):
//
// - in-flight guard: every build the preparation starts (a record's translation on the preparing thread, its program
//   compile, pipeline and compute builds on the workers) writes its record key into a slot of a tiny file
//   (cache/shader_inflight.bin) and clears it when the build returns. A slot still set at the next preparation means
//   the last run died in that build (a driver crash, or the system killing it for memory). One record in flight: it
//   goes to the skip list and is left to first use ("[shader] guard: ..." line). Several (builds at once): each is a
//   suspect, built alone and first at the next preparation, so the one that ends a run again is then the only one in
//   flight; suspects a whole preparation built are cleared. A clean quit clears the slots.
// - heavy list: a record whose build took >= SHADER_GUARD_HEAVY_MS on this driver is kept; the next preparation
//   does those records first and one at a time (nothing else of the preparation builds beside them).
// - memory gate: the preparation's builds at once follow the memory left (MemAvailable, the process's cgroup limit,
//   the memory-map count against vm.max_map_count), and stop under a floor until memory is back.
//
// The skip and heavy lists are one per-driver file in the port's cache folder (cache/shader_guard.txt, never shipped):
// another GPU or driver starts both empty; a new library build empties the skip list (its records are tried again).
// NXGLUE_DEBUG_FEATURE=shader_guard=0 turns the in-flight guard and both lists off (the memory gate stays).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SHADER_GUARD_FILE "cache/shader_guard.txt"
#define SHADER_GUARD_MAGIC "# gfxhost shader guard 1"
#define SHADER_INFLIGHT_FILE "cache/shader_inflight.bin"
#define SHADER_GUARD_SLOTS 64       // builds in flight at once that the guard tracks (more: not tracked)
#define SHADER_GUARD_SKIP_MAX 256   // skip list entries (the oldest go first)
#define SHADER_GUARD_HEAVY_MAX 1024 // heavy list entries
#define SHADER_GUARD_HEAVY_MS 1000  // a build this long or longer is heavy

// A record's key: kind 'G' (vs + fs) or 'C' (vs = the compute shader); never 0
uint64_t shader_guard_key(char kind, uint64_t vs, uint64_t fs);
bool shader_guard_on(void);  // NXGLUE_DEBUG_FEATURE=shader_guard (default on)
// (the preparation, once the GPU device exists; once per process, later calls do nothing) loads the lists for this
// driver (driver: the pipeline cache's tag) and library (lib: its build id), moves the last run's in-flight records
// into the skip list or the suspects (logged), clears the slots.
void shader_guard_open(const char *driver, const char *lib);
bool shader_guard_skipped(uint64_t key);
uint32_t shader_guard_heavy_ms(uint64_t key);  // its longest build on this driver (0: not heavy)
bool shader_guard_suspect(uint64_t key);       // built alone and first (one of several in flight when a run died)
void shader_guard_suspects_done(void);         // (a preparation ran through) the suspects built fine: cleared
int shader_guard_suspect_count(void);
int shader_guard_heavy_count(void);
int shader_guard_skip_count(void);
// The record key the preparing thread builds now (set by shader_prep around renderer_prepare_ex; the backend's
// preparation jobs take it with them to the workers). 0: not a preparation build
extern __thread uint64_t shader_guard_cur;
// A build of key starts / ends (any thread); begin returns its slot (-1: not tracked: key 0, guard off or not open,
// every slot taken). NXGLUE_DEBUG_TEST=prep_crash=<n> (test): the n-th tracked build crashes the process (SIGSEGV)
// after its slot is written, as a driver crash in that compile would.
int shader_guard_begin(uint64_t key);
void shader_guard_end(int slot);
// A build of key took ms (the build itself, not its waits): >= SHADER_GUARD_HEAVY_MS keeps it in the heavy list
void shader_guard_build_ms(uint64_t key, uint32_t ms);
void shader_guard_save(void);        // (the lists, when they changed; atomically)
void shader_guard_clean_exit(void);  // (a clean quit, after the builds stopped) no slot means a crash any more

// ---- memory gate
typedef struct ShaderMem {
    int64_t avail_mb;    // MemAvailable, or the cgroup's room when that is less (-1: unknown)
    int64_t cg_room_mb;  // the cgroup limit minus its use, plus its inactive file pages (-1: no limit)
    int64_t maps, map_max;  // the process's memory maps and vm.max_map_count (-1: unknown)
} ShaderMem;
// (pure, tested) MemAvailable from /proc/meminfo's text in MB (-1: not there)
int64_t shader_mem_meminfo_mb(const char *text);
// (pure, tested) the builds allowed at once: cap when memory is plentiful (or unknown), fewer as it runs short
// (per_build_mb each above the floor, at least 1), 0 under floor_mb (pause); the map count limits it the same way
// (SHADER_MEM_MAPS_RESERVE kept free, SHADER_MEM_MAPS_PER_BUILD for each)
#define SHADER_MEM_FLOOR_MB 1024  // under this much available, no build is queued (the step pauses)
#define SHADER_MEM_BUILD_MB 256   // what each build at once counts above the floor
#define SHADER_MEM_MAPS_RESERVE 4096
#define SHADER_MEM_MAPS_PER_BUILD 2048
int shader_mem_slots(const ShaderMem *m, int cap, int64_t floor_mb, int64_t per_build_mb);
void shader_mem_read(ShaderMem *m);  // (Linux /proc and /sys/fs/cgroup; elsewhere all unknown)
// (the preparing thread) the builds allowed now, out of cap: read at most every 500 ms; logs a pause under the
// floor (SHADER_MEM_FLOOR_MB), its end, and a changed limit (at most every 10 s)
int shader_memgate(int cap);
