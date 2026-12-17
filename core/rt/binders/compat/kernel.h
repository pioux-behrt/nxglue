// compat/kernel.h: the kernel names port services used, over core/rt (outside the ABI; layer rt-binders).
// Not here on purpose: g_klock, kernel_signal, handle_get, kernel_new_handle, KObject and the thread struct. A file
// that signalled under g_klock calls nxrt_event_signal; one that locked g_klock for its own state gets its own mutex;
// a transfer-memory lookup is nxrt_tmem_resolve.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdlib.h>
#include "rt.h"

#ifndef NXRT_COMPAT_CUSTOM_LAYOUT
#define STACK_BASE 0x7200000000ull
#define STACK_SIZE 0x0040000000ull
#endif

typedef NxrtEvent KEvent;
static inline KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable) { return nxrt_event_create(writable, readable); }

// Shared memory with the old callback shape: on_map gets the struct, guest_addr is filled in before it runs.
typedef struct KSharedMem {
    NxrtShmem *s;
    uint64_t size, guest_addr;   // guest_addr: where the guest mapped it (0: not yet)
    void (*on_map)(struct KSharedMem *s);
    void *owner;
} KSharedMem;
static inline void nxrt_compat_shmem_map_(void *user, uint64_t guest_addr, uint64_t size) {
    KSharedMem *k = (KSharedMem *)user;
    (void)size;
    k->guest_addr = guest_addr;
    if (k->on_map) k->on_map(k);
}
static inline KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle) {
    KSharedMem *k = (KSharedMem *)calloc(1, sizeof *k);
    if (!k) return NULL;
    k->size = size;
    k->on_map = on_map;
    k->s = nxrt_shmem_create(size, nxrt_compat_shmem_map_, k, handle);
    return k;
}

static inline KThread *kernel_current_thread(void) { return nxrt_thread_current(); }
static inline void kernel_dump_threads(void) { nxrt_dump_threads(); }
static inline uint64_t kernel_heap_size(void) { return nxrt_heap_size(); }
