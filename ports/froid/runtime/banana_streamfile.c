// CStreamedGameFile: the game's constructor races its own file-system worker (a game bug the console's timing hides).
//
// The constructor opens the file, issues get_file_size_async with StaticInit as the completion callback, and only
// then allocates and fills its chunk table (the vector at +0x78 size / +0x80 data, one 16-byte entry per chunk; the
// chunk count is the int at +0). StaticInit runs on the FS worker thread (another core) and indexes that table for
// every chunk. On the console the size query is an IPC round trip to the FS process, far longer than the few
// instructions the constructor still has to run; here the query answers at once, so when the constructing thread
// is held up for a moment (host scheduling, an allocator lock) the callback finds the table pointer still 0 and
// the game dies in RequestFillUnusedChunk (signal 11 accessing 0, about half the runs on a loaded host).
//
// StaticInit is only reached through a function pointer, so it is overridden by address (hle_override): the
// callback waits until the object's table holds all its chunks, then runs the game's own StaticInit. It steps off
// its core gate while it waits. BANANA_STREAMFILE_WAIT=0: no wait (report only), for A/B runs. Game-unique (froid).
// SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>

#include "hle.h"
#include "kernel.h"
#include "nxglue_platform_names.h"
#include "nxglue_port.h"
#include "nxglue_rt_hooks.h"
#include "banana.h"

#define SGF_STATIC_INIT "_ZN17CStreamedGameFile10StaticInitERKN9NGameFile7EResultEPv"
#define SGF_WAIT_MAX_NS 2000000000ull

static GuestFn sgf_orig;

static bool guest_ptr(uint64_t p) { return p >= 0x7000000000ull && p < 0x7800000000ull && !(p & 7); }

// The constructor has filled the chunk table: size == count, and the last entry is the empty one it stores last
// (null pointer + the shared empty control block, the same block as in entry 0).
static bool sgf_ready(uint64_t self, uint64_t *tab_out, int *size_out, int *count_out) {
    int count = __atomic_load_n((int32_t *)(uintptr_t)self, __ATOMIC_SEQ_CST);
    int size = __atomic_load_n((int32_t *)(uintptr_t)(self + 0x78), __ATOMIC_SEQ_CST);
    uint64_t tab = __atomic_load_n((uint64_t *)(uintptr_t)(self + 0x80), __ATOMIC_SEQ_CST);
    *tab_out = tab; *size_out = size; *count_out = count;
    if (count < 1) return true;
    if (!guest_ptr(tab) || size < count) return false;
    const uint64_t *first = (const uint64_t *)(uintptr_t)tab, *last = first + 2 * (uint64_t)(count - 1);
    uint64_t l0 = __atomic_load_n(&last[0], __ATOMIC_SEQ_CST), l1 = __atomic_load_n(&last[1], __ATOMIC_SEQ_CST);
    uint64_t f1 = __atomic_load_n(&first[1], __ATOMIC_SEQ_CST);
    return l0 == 0 && guest_ptr(l1) && l1 == f1;
}

static void sgf_static_init(Cpu *c) {
    static _Atomic int nlog;
    uint64_t result = c->x[0], self = c->x[1], tab;
    int size, count;
    if (guest_ptr(self) && guest_ptr(result & ~7ull) && *(const uint32_t *)(uintptr_t)result == 0 &&
        !sgf_ready(self, &tab, &size, &count)) {
        KThread *t = kernel_current_thread();
        const char *we = nxglue_port_env("STREAMFILE_WAIT");
        bool wait = !we || atoi(we) != 0;
        uint64_t t0 = plat_now_ns(), dt = 0;
        uint64_t tab0 = tab;
        int size0 = size;
        bool ok = false;
        if (wait) {
            nxrt_block_begin();  // (the constructing thread may share this core)
            while (!(ok = sgf_ready(self, &tab, &size, &count)) && !g_rt_unwind &&
                   (dt = plat_now_ns() - t0) < SGF_WAIT_MAX_NS) {
                struct timespec ts = {0, 20000};
                nanosleep(&ts, NULL);
            }
            dt = plat_now_ns() - t0;
            nxrt_gate_reenter();
        }
        if (nlog++ < 32)
            LOG("[streamfile] StaticInit(%llx) on thread %llu before the constructor filled the chunk table "
                "(table %llx, %d of %d chunks): %s %llu us%s\n",
                (unsigned long long)self, t ? (unsigned long long)nxrt_thread_id(t) : 0ull,
                (unsigned long long)tab0, size0, count, wait ? "waited" : "not waiting (BANANA_STREAMFILE_WAIT=0),",
                (unsigned long long)(dt / 1000), wait && !ok ? " - still not filled, going on" : "");
    }
    __attribute__((musttail)) return sgf_orig(c);
}

static const NxrtHookSite k_sites[] = {{.symbol = SGF_STATIC_INIT, .fn = sgf_static_init, .orig = &sgf_orig, .name = "CStreamedGameFile::StaticInit"}};

void banana_streamfile_boot(void) {  // (port.c on_boot, kernel ready; again at an in-place reboot: once)
    if (!sgf_orig) nxrt_hook_sites(k_sites, 1, "streamfile");   // (another game version: no symbol, nothing to do)
}
