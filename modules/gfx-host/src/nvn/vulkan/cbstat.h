// Command-buffer counter (cbstat.c; NXGLUE_DEBUG_LOG=cmdbuf_stats=<seconds>, off by default): live command pools and
// command buffers of the renderer, their begins and resets, the passes begun in them, and the host memory the driver
// takes through the main pool's allocator (where the driver uses it), logged as one [cbstat] line every N seconds.
// Off: each count is one test of a global that is false (no atomics, no allocator, no thread).
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct VkAllocationCallbacks VkAllocationCallbacks;

enum {
    GFXHOST__CBS_POOLS,           // command pools live (made - destroyed)
    GFXHOST__CBS_CBS,             // command buffers live (allocated - freed, a destroyed pool's included)
    GFXHOST__CBS_BEGINS,          // vkBeginCommandBuffer on a recorder buffer (the implicit reset)
    GFXHOST__CBS_RELEASE_RESETS,  // vkResetCommandBuffer with RELEASE_RESOURCES (g_vk.cb_release)
    GFXHOST__CBS_POOL_RESETS,     // vkResetCommandPool
    GFXHOST__CBS_PASSES,          // vkCmdBeginRendering
    GFXHOST__CBS_N
};
extern bool gfxhost__cbstat_on;
extern _Atomic int64_t gfxhost__cbstat[GFXHOST__CBS_N];
static inline void gfxhost__cbstat_add(int k, int64_t n) {
    if (gfxhost__cbstat_on) atomic_fetch_add_explicit(&gfxhost__cbstat[k], n, memory_order_relaxed);
}
// The counting host allocator for the recorder's command pool while the counter is on, else NULL (the driver's own)
const VkAllocationCallbacks *gfxhost__cbstat_alloc(void);
void gfxhost__cbstat_start(void);  // reads NXGLUE_DEBUG_LOG=cmdbuf_stats; before the command pools are made
void gfxhost__cbstat_stop(void);   // stops and joins the logging thread, if it runs
