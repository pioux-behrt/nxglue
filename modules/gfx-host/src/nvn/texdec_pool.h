// SPDX-License-Identifier: MIT
// texdec_pool.h: the CPU block decodes (texdec.c: ASTC, BC) on worker threads, off the render thread
// (NXGLUE_DEBUG_TUNE=texdec_async, textures.c). A job is one level of one layer (all its
// 3D slices): the render thread has already deswizzled the guest's blocks into job->blocks; the pool cuts the level into
// horizontal strips of block rows (TDP_STRIP_TEXELS each) and decodes them on its threads into job->out with the same
// texdec_decode_part as the inline path, so the result is bit-identical. A thread that waits for a job decodes queued
// strips itself meanwhile (tdp_wait), so waiting never costs more than decoding inline.
// No GPU and no Vulkan here: tests/core/t_core_texdecpool.c builds it alone.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "texdec.h"

#define TDP_STRIP_TEXELS (256u * 1024u)  // texels per strip (~1-3 ms of ASTC decode on one core)
#define TDP_MAX_THREADS 16

typedef struct TdpJob TdpJob;
typedef struct TdpPart { TdpJob *job; uint32_t z, y0, y1; struct TdpPart *next; } TdpPart;  // y0, y1 in texel rows
struct TdpJob {
    TexDec dc;
    uint8_t *blocks;       // nd slices of row-major blocks, bslice bytes each (the job owns it: tdp_job_free)
    uint8_t *out;          // nd slices of w x h decoded texels, slice bytes each (the job owns it)
    uint32_t w, h, nd;
    uint64_t bslice, slice;
    TdpPart *parts;
    uint32_t nparts;
    uint32_t parts_left;   // (atomic) strips not decoded yet
    uint64_t ns;           // (atomic) decode time summed over the strips
    uint64_t t_submit, t_done;  // (texdec_now_ns) submitted / last strip done
    size_t blocks_cap;     // blocks came from tdp_buf_get with this size (0: malloc'd, freed with free)
    size_t job_cap, out_cap, parts_cap;  // (this file: the job, out and parts from tdp_buf_get)
};

// Threads: n workers (1..TDP_MAX_THREADS), started once; later calls return the running count. 0: none started.
int tdp_start(int n);
int tdp_threads(void);
// a job for blocks (nd slices of bslice bytes, malloc'd: the job takes it); out is allocated here (slice * nd bytes)
TdpJob *tdp_job_new(const TexDec *dc, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t nd, uint64_t bslice);
void tdp_submit(TdpJob *j);
bool tdp_done(const TdpJob *j);
void tdp_wait(TdpJob *j);         // returns once every strip of j is decoded; the caller decodes queued strips meanwhile
bool tdp_help_one(void);          // decode one queued strip on the calling thread: false when the queue is empty
void tdp_job_free(TdpJob *j);     // (a done job; counts the upload in texdec_stats)
// statistics: jobs and strips submitted, strips the waiting thread decoded itself
typedef struct { uint64_t jobs, parts, helped; } TdpStats;
TdpStats tdp_stats(void);
// as tdp_wait, but gives up at deadline (texdec_now_ns clock): false if j is not done by then
bool tdp_wait_until(TdpJob *j, uint64_t deadline_ns);
// Reused buffers (R0, research/optimization-rereview-20261125.md 2b.3: no malloc per upload after warm-up). get: at least n
// bytes, best fit from the cache (at most twice n), else malloc; *cap = its size (give it back with it). put: back to the
// cache (TDP_BUF_SLOTS buffers, TDP_BUF_KEEP bytes in all), else free. NULL is ignored. Thread safe.
#define TDP_BUF_SLOTS 64
#define TDP_BUF_KEEP (64ull << 20)
void *tdp_buf_get(size_t n, size_t *cap);
void tdp_buf_put(void *p, size_t cap);
typedef struct { uint64_t gets, hits, puts, kept, bytes; } TdpBufStats;
TdpBufStats tdp_buf_stats(void);
