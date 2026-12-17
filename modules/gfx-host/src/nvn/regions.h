// Guest memory regions: one per NVN memory pool, with the backing its flags call for and the uses the game puts it
// to. Guest memory outside every pool is never a GPU region.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Backing, from the pool's flags (regions.c region_backing)
enum {
    RGN_DEVICE,       // GPU-only (CPU_NO_ACCESS): device memory, no CPU mirror; contents taken at initialize
    RGN_HOST_COPY,    // CPU_CACHED: host memory, GPU copies through the upload path (pool copy cache)
    RGN_HOST_IMPORT,  // CPU_UNCACHED + GPU access: a host-visible import of this range only
    RGN_SHADER_CODE,  // SHADER_CODE: read by the CPU (translation) only
    RGN_NO_GPU,       // GPU_NO_ACCESS: never GPU-visible
    RGN_BACKINGS
};
// Uses, filled in as the game binds the pool's memory
enum {
    RGN_USE_TEXTURE = 1u << 0, RGN_USE_RT = 1u << 1, RGN_USE_VERTEX = 1u << 2, RGN_USE_INDEX = 1u << 3,
    RGN_USE_UNIFORM = 1u << 4, RGN_USE_STORAGE = 1u << 5, RGN_USE_SHADER = 1u << 6, RGN_USE_COPY_SRC = 1u << 7,
    RGN_USE_COPY_DST = 1u << 8, RGN_USE_DESCRIPTOR = 1u << 9, RGN_USE_EVENT = 1u << 10, RGN_USES = 11
};
typedef struct GfxhostRegion {
    uint64_t lo, hi;      // guest range [lo, hi)
    uint32_t flags;       // NVN memory pool flags
    uint8_t backing;      // RGN_*
    bool live;            // false once the pool is finalized (kept until reset: textures may outlive it)
    uint32_t uses;        // RGN_USE_* (atomic OR)
    uint64_t id;          // order of creation
} GfxhostRegion;

int gfxhost__region_backing(uint32_t pool_flags);
const char *gfxhost__region_backing_name(int backing);
void gfxhost__region_add(uint64_t lo, uint64_t size, uint32_t pool_flags);
void gfxhost__region_retire(uint64_t lo, uint64_t size);
// A copy of the region holding addr; false: none (outside every pool)
bool gfxhost__region_at(uint64_t addr, GfxhostRegion *out);
void gfxhost__region_use(uint64_t addr, uint32_t use);
void gfxhost__region_use_ranges(const void *ranges, uint64_t count, uint32_t use);  // NVNbufferRange[] {addr, size}
void gfxhost__regions_report(const char *why);
// NXGLUE_DEBUG_TEST=whole_heap=1: the LAS Recomp-era whole-heap GPU paths (the heap as one host import, the driver heap, the lazy
// import): debug only, user only (no port default may set it, CONTRACTS §1.14). Unset or 0: off - the GPU sees pool
// ranges only; global memory then goes through the copies of the bound buffers (exec.c gmir_).
bool gfxhost__whole_heap(void);
// The largest memory pool the GPU takes as one region with the whole heap off (CONTRACTS §1.14 r15; the same value
// as GFXHOST_MAX_POOL_REGION_BYTES, checked in src/api/create.c). nvnMemoryPoolInitialize refuses a bigger pool.
#define GFXHOST__MAX_POOL_REGION (2ull << 30)  // (r15: 1 GB; 2 GB for a game's 1245 MB pool)
