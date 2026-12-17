// gfx-host: library-owned guest memory (CONTRACTS §1.3). Internal.
// Each region has a CPU-side backing (memfd: the udmabuf-ready one, or anonymous memory where memfd is missing),
// one state byte per host page, and its chunks. How chunks reach the GPU (a buffer per chunk plus a chunk table,
// or one buffer over the whole region) and the chunk size sit behind GfxhostChunkLayout, so a sparse layout can be
// added beside the table without touching commit, tracking or the fault path.
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "gfxhost_next.h"

struct GfxhostInstance;
typedef struct GfxhostGmem GfxhostGmem;

// a host page's state byte: the guest's protection (bits 0-1), committed (bit 2), the tracking state (bits 4-5)
#define GFXHOST__PG_R        1u
#define GFXHOST__PG_W        2u
#define GFXHOST__PG_COMMIT   4u
#define GFXHOST__PG_ST(b)    (((b) >> 4) & 3u)
#define GFXHOST__PG_WITH(b, st) ((uint8_t)(((b) & 0x0fu) | ((st) << 4)))
// CLEAN: write-protected, no write since the last take. OPENING: a fault (or os_write_begin) owns it and is making it
// writable. DIRTY: writable, written (or may be). TAKING: a take owns it and is write-protecting it. Only the owner
// of OPENING / TAKING calls mprotect on the page, so the mapping and the state never disagree once it settles.
enum { GFXHOST__PG_CLEAN = 0, GFXHOST__PG_OPENING = 1, GFXHOST__PG_DIRTY = 2, GFXHOST__PG_TAKING = 3 };

// The GPU layout of a region: how its chunks are presented to the
// GPU, how big they are, and when they get GPU backing. GPU backing follows the NVN memory pools, never the guest
// commit: a chunk is backed when a registered pool covers it and the CPU touched it (the write tracking saw it) or a
// submit references it; chunks no pool covers never are. The fault path never calls in here (lane H).
//  chunk_bytes   the backing granularity (the chunk table's chunks; the sparse layout's bind unit)
//  pool_add      a pool now covers [off, off + len) (no GPU work yet); pool_remove: it went (after the GPU is done)
//  touch         [off, off + len) was reached by the CPU or a submit: the pool-covered chunks there get GPU backing
//  locate        how a GPU range is addressed: its chunk and the offset there (*chunk = UINT32_MAX: one base address,
//                the offset in the region's sparse window), -1 when it straddles chunks or windows (that pool is shadowed)
// Two layouts: the chunk table (gmem.c, "chunks") and the sparse layout (gmem_sparse.c, "sparse"), picked per instance
// at create from GFXHOST_GUEST_LAYOUT (gfxhost__gmem_layout_init).
typedef struct GfxhostChunkLayout {
    const char *name;
    uint64_t (*chunk_bytes)(const GfxhostGmem *g);
    int (*pool_add)(struct GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len);
    void (*pool_remove)(struct GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len);
    int (*touch)(struct GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t len);
    int (*locate)(const GfxhostGmem *g, uint64_t off, uint64_t len, uint32_t *chunk, uint64_t *chunk_off);
} GfxhostChunkLayout;

// (D44) the GPU side of a region: how its chunks become GPU memory, chosen with the CPU
// backing in choose_backing. SHADOW copies (a host-visible buffer per chunk, dirty pages copied in at for_gpu); the
// other three are zero-copy and pin the chunk's pages: UDMABUF (the memfd's pages as a dma-buf), IMPORT (the
// anonymous pages as a host pointer), PLACED (Vulkan memory mapped at the guest address, the pages copied in once)
enum { GFXHOST__GK_NONE = 0, GFXHOST__GK_SHADOW, GFXHOST__GK_UDMABUF, GFXHOST__GK_IMPORT, GFXHOST__GK_PLACED };
// cache maintenance a chunk needs (D45): none (coherent), CPU cache operations on the CPU mapping (DC CVAC / CIVAC on
// arm64: udmabuf and host import, whose CPU mapping isn't a Vulkan one), or vkFlush / vkInvalidateMappedMemoryRanges
enum { GFXHOST__CM_NONE = 0, GFXHOST__CM_CPU, GFXHOST__CM_VK };
typedef struct GfxhostGmemGpu {
    uint32_t kind;                       // GK_*: the region's, or SHADOW where the zero-copy path failed for the chunk
    uint32_t maint;                      // CM_*
    VkDeviceMemory mem;
    VkBuffer buf;
    uint64_t size;
    uint8_t *map;                        // SHADOW: the buffer's mapping; PLACED: the chunk's guest address
    uint32_t sparse_bits;                // (D50) the sparse layout: memory only (no buffer), of these types, bound into
                                         // the region's window; 0: the chunk table (a buffer of its own)
    uint64_t bind;                       // (sparse) the bind's size: size rounded up to the window's sparse block
} GfxhostGmemGpu;

typedef struct GfxhostGmemChunk {
    uint32_t pools;                      // registered pools covering it
    uint32_t backed;                     // has GPU backing (the table's entry is valid; sparse: bound or its bind queued)
    uint32_t touched;                    // (D50) a take found a page of it written (the CPU touched it since create)
    GfxhostGmemGpu *gpu;                 // (D44) the chunk's GPU memory and buffer while backed (NULL: no device)
} GfxhostGmemChunk;

// (D50) the sparse layout of a GPU region: windows of 1 << win_shift bytes over it (the last one shorter), each one
// sparse buffer (SPARSE_BINDING | SPARSE_RESIDENCY, shader device address); the chunks' memory is bound into them
#define GFXHOST__SPARSE_WINDOWS 8u // 8 x 2 GiB: the translator's 32-bit word index reaches 16 GiB
typedef struct GfxhostGmemWindow {
    VkBuffer buf;
    VkDeviceAddress addr;
    uint64_t size;
} GfxhostGmemWindow;
typedef struct GfxhostGmemSparse {
    uint32_t nwin, win_shift;
    GfxhostGmemWindow win[GFXHOST__SPARSE_WINDOWS];
    uint32_t mem_bits;                   // the memory types a window takes
    uint64_t align;                      // its sparse block (the bind granularity)
    VkExternalMemoryHandleTypeFlags ext; // the imports it takes (dma-buf: udmabuf; host allocation: import)
    // (D52) stats, under the region's mu
    uint64_t binds, unbinds;             // chunk binds / unbinds queued
    uint64_t unbound_refs;               // chunks a submit or a buffer lookup reached that no pool covers (never bound)
    uint64_t bound_bytes, bound_peak;    // bytes bound now / at most
} GfxhostGmemSparse;
enum { GFXHOST__GL_CHUNKS = 0, GFXHOST__GL_SPARSE = 1 };   // the instance's layout (GFXHOST_GUEST_LAYOUT, D50)

// (D51) the binds of every sparse region, batched per submit on the sparse-binding queue (inst->gm_sq)
typedef struct GfxhostGmemSparseOp {
    uint32_t region, chunk;
    VkDeviceMemory mem;                  // VK_NULL_HANDLE: unbind
    uint64_t size;                       // the bind's size (the chunk rounded up to the sparse block)
} GfxhostGmemSparseOp;
typedef struct GfxhostGmemSparseFree {
    VkDeviceMemory mem;
    uint64_t value;                      // freed once the timeline reaches it (its unbind has run)
} GfxhostGmemSparseFree;
typedef struct GfxhostGmemSparseQ {
    int on;                              // the instance's layout is sparse
    pthread_mutex_t mu;                  // ops, frees, value; taken after a region's mu, before submit_mu
    VkQueue q;
    int shared;                          // q is the main queue (vkQueueBindSparse under inst->submit_mu)
    VkSemaphore sem;                     // timeline: each batch signals the next value
    uint64_t value;                      // the value of the last batch submitted (0: none yet)
    GfxhostGmemSparseOp *ops;
    uint32_t nops, cops;
    GfxhostGmemSparseFree *frees;
    uint32_t nfree, cfree;
    uint64_t batches, waits;             // (D52) batches submitted; submits that waited on one
} GfxhostGmemSparseQ;

enum { GFXHOST__BK_NONE = 0, GFXHOST__BK_MEMFD, GFXHOST__BK_ANON };
// (D43) how writes are tracked: write-protection with mprotect and gfxhost_handle_fault, or userfaultfd's
// asynchronous write-protect read back with PAGEMAP_SCAN (no fault reaches the port's handler)
enum { GFXHOST__TR_NONE = 0, GFXHOST__TR_MPROTECT, GFXHOST__TR_UFFD };

struct GfxhostGmem {
    const GfxhostGuestRegion *r;         // the instance's copy of the region
    uint8_t *base;
    uint64_t len, hpage;
    uint32_t hshift;
    uint32_t backing;                    // GFXHOST__BK_*: probed at the first commit
    uint32_t gkind;                      // (D44) GFXHOST__GK_*: chosen with the backing (GPU regions)
    int udmabuf_dev;                     // GK_UDMABUF: /dev/udmabuf
    uint64_t *scratch;                   // a page bitmap for for_gpu (GPU regions)
    uint64_t fallbacks;                  // chunks that fell back to SHADOW
    uint32_t track;                      // GFXHOST__TR_* (tracked regions): chosen with the backing (D43)
    int uffd, pagemap;                   // TR_UFFD: the userfaultfd (async write-protect) and /proc/self/pagemap
    int fd;                              // the memfd (-1: none)
    int tracked;                         // GFXHOST_MEM_GPU and not PORT_BACKED: writes tracked per host page
    int inited, touched;                 // touched: a commit mapped the backing (destroy makes it PROT_NONE again)
    _Atomic uint8_t *pg;
    uint64_t npg;
    pthread_mutex_t mu;                  // commit / decommit / protect / alias / zero / take, per region
    const GfxhostChunkLayout *layout;
    GfxhostGmemSparse *sp;               // (D50) the sparse layout's windows; NULL: the chunk table
    uint64_t chunk;
    uint32_t nchunks;
    GfxhostGmemChunk *chunks;
    _Atomic uint32_t os_writes;          // open os_write pairs over this region: a take leaves pages writable
    // (D42) hot pages, under mu (only the take reads or writes them): per host page, bit 7 = hot (left writable and
    // reported by every take), bits 0-6 = the takes in a row that found it written (cold) or the takes since it
    // became hot
    uint8_t *heat;
    uint64_t hot;                        // pages hot now
    uint64_t heated, cooled;             // pages that became hot / were re-protected after GFXHOST__HOT_HOLD takes
};
// (D42) a page written in GFXHOST__HOT_AFTER takes in a row stays writable and counts as written at every take; after
// GFXHOST__HOT_HOLD takes it is protected again, and heats again if the writes go on
#define GFXHOST__HOT_AFTER 4u
#define GFXHOST__HOT_HOLD  120u
#define GFXHOST__HOT       0x80u

// (D44, gmem_gpu.c) a chunk's GPU memory: made when the layout backs the chunk, freed when its last pool goes (the
// CPU-side contents stay: a placed chunk's pages are copied back to anonymous memory first) or at device teardown.
// Under g->mu. back: 0 done (perhaps as SHADOW), -1 no device or out of memory.
struct GfxhostInstance;
int gfxhost__gmem_gpu_back(struct GfxhostInstance *inst, GfxhostGmem *g, uint32_t c);
void gfxhost__gmem_gpu_unback(struct GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, int teardown);
// the chunk's pages are pinned to GPU memory (any kind but SHADOW): decommit and zero write zeros instead of giving the
// pages back, and a commit there maps nothing new
int gfxhost__gmem_pinned(const GfxhostGmem *g, uint64_t page);
// cache maintenance for [p, p + n) of a host range: clean (to the GPU) or clean + invalidate (from the GPU)
void gfxhost__gmem_cpu_cache(void *p, uint64_t n, int invalidate);
// (D45) the library wrote [off, off + n) of a backed chunk's memory itself (decommit's zeros): cleaned out of the CPU
// caches or flushed so the GPU reads it; the shadow copy too
// (D46) placed maps keep their pages when a protection change splits them (checked once per device; 0: back_placed
// shadows instead)
int gfxhost__gmem_placed_split_ok(GfxhostInstance *inst);
void gfxhost__gmem_gpu_wrote(GfxhostInstance *inst, GfxhostGmem *g, uint64_t off, uint64_t n);
// (gmem.c, for gmem_gpu.c; under g->mu) own pages [p0, p1): each committed page's state saved in saved[p - p0] and
// made TAKING (a fault on it waits), committed runs mapped read/write; release puts the states back (writable pages
// as DIRTY when dirty: the library wrote them, or a write may have slipped past) and the protections
void gfxhost__gmem_own(GfxhostGmem *g, uint64_t p0, uint64_t p1, uint8_t *saved);
void gfxhost__gmem_release(struct GfxhostInstance *inst, GfxhostGmem *g, uint64_t p0, uint64_t p1, const uint8_t *saved, int dirty);
// a fresh mapping replaced [a, a + n): userfaultfd tracking registers it again (or falls back); untrack: from now on
// mprotect (a driver mapping userfaultfd can't take)
void gfxhost__gmem_retrack(struct GfxhostInstance *inst, GfxhostGmem *g, void *a, uint64_t n);
void gfxhost__gmem_untrack(struct GfxhostInstance *inst, GfxhostGmem *g, const char *why);
// the GPU objects of every backed chunk, at device teardown (vk_down), before vkDestroyDevice
void gfxhost__gmem_gpu_fini(struct GfxhostInstance *inst);

// ---- (D50-D52, gmem_sparse.c) the sparse layout
extern const GfxhostChunkLayout gfxhost__gmem_sparse_layout;
// create, before the device: does this instance ask for sparse buffers (GFXHOST_GUEST_LAYOUT=sparse and a GPU region)?
int gfxhost__gmem_want_sparse(struct GfxhostInstance *inst);
// create, after the device: the layout of every GPU region (the windows made, the chunks sized); anything missing or
// failing keeps the chunk table for all of them, logged. Nothing is mapped yet.
void gfxhost__gmem_layout_init(struct GfxhostInstance *inst);
// (under g->mu) chunk c's memory into its window / out of it, queued for the next batch; an unbind hands the memory to
// the queue, which frees it once the unbind has run
void gfxhost__gmem_sparse_bind(struct GfxhostInstance *inst, GfxhostGmem *g, uint32_t c);
void gfxhost__gmem_sparse_unbind(struct GfxhostInstance *inst, GfxhostGmem *g, uint32_t c, VkDeviceMemory mem);
// (under g->mu, for_gpu) chunks a pool covers and the CPU has touched, not yet backed: backed and bound now
uint32_t gfxhost__gmem_sparse_back_touched(struct GfxhostInstance *inst, GfxhostGmem *g);
// Before a GPU submit (lost.c): the queued binds go out in one vkQueueBindSparse that signals the next timeline value,
// and memory whose unbind has run is freed. 1: the submit waits on *sem >= *value; 0: nothing to wait for; -1: the
// bind failed (device lost: logged and entered).
int gfxhost__gmem_sparse_flush(struct GfxhostInstance *inst, VkSemaphore *sem, uint64_t *value);
// the windows' device addresses as the base-address form's uniform (D53): out[4k] / [4k + 1] = window k's address
// (low, high), out[2] = log2 of the window's 32-bit words; 4 * GFXHOST__SPARSE_WINDOWS words. Windows, or -1
int gfxhost__gmem_sparse_bases(struct GfxhostInstance *inst, uint32_t id, uint32_t *out);
typedef struct GfxhostGmemLayoutStats {
    uint32_t layout;                     // GFXHOST__GL_*
    uint64_t chunk_bytes, binds, unbinds, unbound_refs, bound_bytes, bound_peak, batches, waits;
} GfxhostGmemLayoutStats;
int gfxhost__gmem_layout_stats(struct GfxhostInstance *inst, uint32_t id, GfxhostGmemLayoutStats *out);
// (gmem.c, under g->mu) the region's backing chosen now if it isn't yet (its first commit does it otherwise)
int gfxhost__gmem_backing(struct GfxhostInstance *inst, GfxhostGmem *g);
#ifdef GFXHOST_TESTING
extern uint32_t gfxhost__gmem_test_win_shift;   // (white-box) windows of at most 1 << this bytes; 0: the device's
#endif
// device teardown, after the chunks: pending frees, the windows, the semaphore
void gfxhost__gmem_sparse_fini(struct GfxhostInstance *inst);

#define GFXHOST__MAX_ALIASES 32u
typedef struct GfxhostGmemAlias {
    uint32_t src, dst;                   // region indexes
    uint64_t src_off, len;
    uint8_t *host;                       // the alias mapping
    _Atomic uint32_t live;               // published (read by the fault path)
} GfxhostGmemAlias;
