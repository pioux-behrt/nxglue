// gfx-host test seams (docs/CONTRACTS.md §4). Compiled into the library only when it is built with GFXHOST_TESTING;
// a release library refuses GfxhostConfig.testing != NULL with GFXHOST_E_UNSUPPORTED. Never used by ports.
// SPDX-License-Identifier: MIT
//
// DRAFT, like gfxhost_next.h.
#pragma once
#ifndef GFXHOST_TESTING
#  error "gfxhost_testing.h is for test builds: define GFXHOST_TESTING"
#endif
#include "gfxhost_next.h"

#ifdef __cplusplus
extern "C" {
#endif

// Fault points. A fault fires on the after_n-th time (0 = the first) the library reaches its point, count times
// (0 = every time from then on).
#define GFXHOST_FAULT_DEVICE_LOST    1u   // the next queue submit reports VK_ERROR_DEVICE_LOST
#define GFXHOST_FAULT_ALLOC          2u   // a host allocation in the library fails (arg: 0 any, else GFXHOST_ROLE_*)
#define GFXHOST_FAULT_VK_ALLOC       3u   // a Vulkan allocation returns VK_ERROR_OUT_OF_DEVICE_MEMORY
#define GFXHOST_FAULT_CACHE_WRITE    4u   // a cache temp-file write fails with EIO
#define GFXHOST_FAULT_DISK_FULL      5u   // a cache temp-file write fails with ENOSPC after arg bytes
#define GFXHOST_FAULT_CACHE_CORRUPT  6u   // the next cache entry read has one bit flipped at byte arg (mod its length)
#define GFXHOST_FAULT_LOCK_BUSY      7u   // taking a cache lock file (flock / LockFileEx) waits arg ms (another process holds it)
#define GFXHOST_FAULT_KILL           8u   // _exit(GFXHOST_KILL_EXIT_CODE) at the kill point given in arg (GFXHOST_KILL_*)
#define GFXHOST_KILL_EXIT_CODE      86u   // not 77 (test harnesses read 77 as "skipped") nor 0 / 1 / 99 (pass, fail,
                                        // hard error): a harness that sees 86 from a kill test treats it as expected
#define GFXHOST_FAULT_PACK_IO        9u   // a pack item read reports a short read

#define GFXHOST_KILL_AFTER_TEMP_WRITE   1u   // cache save: temp file written, not yet renamed
#define GFXHOST_KILL_AFTER_RENAME       2u   // cache save: renamed, lock not yet released
#define GFXHOST_KILL_MID_MERGE          3u   // pipeline cache: after the reload, before the merge
#define GFXHOST_KILL_MID_SEEN_FLUSH     4u   // seen list: half the lines appended
#define GFXHOST_KILL_IN_DESTROY         5u   // gfxhost_destroy: after the threads stopped, before the saves

#define GFXHOST_MAX_FAULTS  64u     // GfxhostTestConfig.fault_count; more: GFXHOST_E_LIMIT at create

typedef struct GfxhostFault {
    uint32_t size;
    uint32_t point;                      // GFXHOST_FAULT_*
    uint32_t after_n;
    uint32_t count;
    uint64_t arg;
} GfxhostFault;

// Clock rule (all builds, stated here for tests): when GfxhostConfig.host->platform overrides now_ns, every time the
// library measures (hook cost and budgets, queue waits, aging, pacing, stats) uses it. A test makes an on_draw
// overrun by advancing its virtual clock past GFXHOST_BUDGET_ON_DRAW_NS inside the callback.

// Frame stepping. With GFXHOST_TEST_MANUAL_RENDER the library starts no render thread: recorded frames wait until
// the test runs them with gfxhost_test_run_frames on its own thread, so recording, execution and present are in one
// deterministic order. Combined with GFXHOST_CFG_SYNC_WORKERS there is no library thread at all (gfxhost_threads
// returns 0 with last_error clear). The no-deadlock rule
// of SYNC_WORKERS (all builds): a wait on a worker job (a BLOCKING pipeline, a CRITICAL build the render thread
// must have) runs that job inline on the waiting thread, so nothing waits for gfxhost_run_jobs.
#define GFXHOST_TEST_MANUAL_RENDER  (1u << 0)

struct GfxhostTestConfig {
    uint32_t size;
    uint32_t force_device_class;         // GFXHOST_DEVCLASS_*, 0 = detect: the device-policy row used
    uint32_t force_perf_tier;            // GFXHOST_TIER_*, 0 = device policy
    uint32_t fault_count;
    const GfxhostFault *faults;            // copied at create
    uint64_t seed;                       // for the library's own randomness (pruning order), 0 = fixed default
    uint32_t flags;                      // GFXHOST_TEST_*
    uint32_t reserved0;
};
typedef struct GfxhostTestConfig GfxhostTestConfig;

// How often each fault point was reached and fired since create.
GFXHOST_API GfxhostResult gfxhost_test_fault_counts(GfxhostInstance *inst, uint32_t point, uint64_t *reached,
                                              uint64_t *fired);

// GFXHOST_TEST_MANUAL_RENDER: execute up to n recorded frames (0 = all recorded so far) on the calling thread,
// including present_record and the present; returns the number run. Without the flag: 0, E_UNSUPPORTED in
// gfxhost_last_error.
GFXHOST_API uint32_t gfxhost_test_run_frames(GfxhostInstance *inst, uint32_t n);

// Visibility. A texture counts as "sampled in the last GFXHOST_VISIBLE_FRAMES frames" when a draw executed in one of
// the last that many executed frames bound it (the natural way: record a draw with it and run the frame). This
// marks it sampled in the frame being executed next, without a draw: GFXHOST_E_NOT_FOUND if no live texture has
// the key.
GFXHOST_API GfxhostResult gfxhost_test_mark_sampled(GfxhostInstance *inst, uint64_t key, uint32_t key_version);

// What the library has made and still holds, process-wide (no instance needed, so a test reads it after a failed
// create or after destroy): F5.8 "nothing is left allocated" / C5 as counts. host_allocs: the library's own host
// allocations still live (the arrays the shared Vulkan setup frees itself are not counted); event_queues: open
// queues; instances: 0 or 1. After gfxhost_destroy, or a failed create, all three return to what they were before
// (0 in a process that never had an instance). Vulkan objects (VkInstance, VkDevice) are counted by the tests
// themselves (tests/util/b2.h interposes vkCreate* / vkDestroy*). OK; E_INVALID: out NULL or out->size too small.
// An observer: it never touches the thread's last error (a test may read the counts between a call and last_error).
typedef struct GfxhostTestLive {
    uint32_t size;
    uint32_t instances;
    uint64_t event_queues;
    uint64_t host_allocs;
    uint64_t bridge_vk;                  // transitional (removed by M1b): 1 once the C0 bridge's NVN core,
                                         // a process singleton, holds the VkInstance and VkDevice of a destroyed
                                         // instance it was attached to; else 0
} GfxhostTestLive;
GFXHOST_API GfxhostResult gfxhost_test_live(GfxhostTestLive *out);

#ifdef __cplusplus
}
#endif
