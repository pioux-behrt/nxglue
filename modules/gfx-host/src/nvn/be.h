// SPDX-License-Identifier: MIT
// be.h: the backend seam of the NVN executor (stage 1). Every
// function the backend-neutral front (objects.c, rqueue.c, shader_prep.c, slowframe.c, capture/) calls in the
// renderer backend (vulkan/*.c today; the declarations carried runtime/nvn/metal.m comments from LAS Recomp) is
// declared here (vulkan/exec.c and textures.c still repeat a few of them locally, same prototypes: left so that
// stage 1 changes no object byte, as their __LINE__ values would move). Seams S1-S4 of the map. Functions the
// backend's own files share (renderer_texture_*, renderer_submit, renderer_exec_frame, ...) stay in vulkan/exec_int.h
// and vulkan/vk.h. No Vulkan type crosses this header: textures are NvnTexture, sequence numbers uint64_t.
// Later stages turn these into the be_* interface; stage 1 only gathers them (same names, same prototypes).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct NvnTexture NvnTexture;    // (nvn.h)
typedef struct NvnDescPool NvnDescPool;  // (nvn.h)
typedef struct ShaderRec ShaderRec;      // (shader_prep.h)
typedef struct ShaderBlob ShaderBlob;    // (shader_prep.h)
typedef struct TexBackend TexBackend;    // (the backend's per-texture state: vulkan/vk.h)

#include "be_caps.h"

// ---- lifecycle: device caps (stage 3). Filled once at device init; all 0 (filled false) before. No reader yet.
const BeCaps *be_caps(void);

// ---- S1 core entry: objects.c / rqueue.c call, the backend runs it
void backend_init(void);
void backend_execute(uint64_t handle);            // run a recorded command list
void backend_present(NvnTexture *tex);            // show a texture in the window
void backend_texture_destroyed(NvnTexture *tex);
void backend_texture_reaped(NvnTexture *tex);   // (an ended texture's object is freed: objects.c grave_reap)
// A view naming a texture in another format is told to the backend before the texture is used through it
// (nvn.h nvn_texture_note_view).
void backend_texture_view_format(NvnTexture *tex, uint32_t format);  // (runtime/nvn/metal.m, vulkan/textures.c)
// Quitting: rq_stop, the GPU idle, caches saved - before exit(); idempotent (rqueue.h rq_stop).
void backend_quit(void);
// (backends) called on the render thread
void backend_present_now(NvnTexture *t, uint64_t frame);
void backend_upload_now(NvnTexture *t, int kind, void *data, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off);
void *backend_pool_push(void);       // (Metal) an autorelease pool around each item
void backend_pool_pop(void *p);

// ---- S2 pool mirroring: objects.c to vulkan/pool.c, dmapool.c, exec_mirror.c, textures.c
void backend_pool_entry(NvnDescPool *d, int id, bool sampler);  // (vulkan/pool.c: entry id of a pool changed)
void backend_pool_written(uint64_t addr, uint64_t size);
void backend_pool_invalidate(uint64_t addr, uint64_t size);  // (the game invalidates a range before reading it: GPU overlap read-once results)
void backend_pool_added(uint64_t addr, uint64_t size, uint32_t flags);  // (nvnMemoryPoolInitialize, after the region: vulkan/dmapool.c)
void backend_pool_retired(uint64_t addr, uint64_t size);                // (nvnMemoryPoolFinalize, before the region retires)

// ---- S3 shader prepare (shader_prep.c)
// Backend (runtime/nvn/renderer.m, runtime/nvn/vulkan/exec.c): build what the record describes through the draw
// path's own code and keep it for the game. Called on one thread, while no game runs; builds may finish later
// (renderer_prepare_pending). false: not built (the backend can't, or the translation failed).
bool renderer_prepare_begin(void);
bool renderer_prepare(const ShaderRec *r, const ShaderBlob *vs, const ShaderBlob *fs);
int renderer_prepare_pending(void);
// The same, with pipeline false: the program alone (its keys from the record's attributes and targets), no pipeline
bool renderer_prepare_ex(const ShaderRec *r, const ShaderBlob *vs, const ShaderBlob *fs, bool pipeline);
uint64_t renderer_prepare_worker_ns(void);  // worker time the preparation's builds took so far (ns)
uint8_t renderer_record_flags(void);        // SR_* flags a record of a draw made now carries (origin, depth mode)
void renderer_prepare_end(void);  // all builds done (e.g. keep the pipeline cache)
void renderer_prepare_save(void);  // keep the pipeline cache now (the install step, every few hundred records: resumable)
// The driver's identity the pipeline cache is kept for (its tag, pcache_tag.h); false: no device yet
bool renderer_driver_key(char *out, size_t n);
uint64_t renderer_cache_bytes(void);        // the pipeline cache's size now (bytes; 0: none)
// (the install step) cpu_count - 1 builders while on (want > 0: that many); off: back to the game's pool. Returns the builders.
int renderer_prepare_builders(bool on, int want);

// ---- S4 sync: submission numbers (objects.c fences and SyncWaits, rqueue.c)
uint64_t renderer_submit_seq(void);  // the backend's latest GPU submission number (handed to the driver)
// ... the latest it queued: the Vulkan backend's recorder thread (record.c) may still hold the last ones; waited for by
// renderer_wait_seq, which first waits for the recorder (the Metal backend: the same as renderer_submit_seq)
uint64_t renderer_issued_seq(void);
uint64_t renderer_fence_seq(void);         // the submission a fence placed now belongs to
void renderer_wait_seq(uint64_t seq);      // the GPU is done with submission seq (its bookkeeping, the writes visible)
void renderer_sync(void);                  // the GPU idle
void renderer_flush(void);                 // finish all recorded GPU work
void renderer_fence_group(void);           // (overlap: the SyncWaits after this are a new wait group)
void renderer_events_done(void);           // the GPU's signals whose submission is done land in guest memory first

// ---- S4 queries and textures (core to vulkan/exec.c, textures.c)
bool renderer_is_gpu_owned(NvnTexture *t);
void renderer_mark_gpu_owned(NvnTexture *t);
bool renderer_origin_lower_left(void);
const char *renderer_stats(void);
bool renderer_format_is_depth(uint32_t f);
bool renderer_format_has_stencil(uint32_t f);
uint64_t renderer_present_count(void);     // the game thread's frame (the HLE hooks')
// (each backend) its own running totals: GPU submissions, time any thread waited for the GPU (ns), guest heap ranges
// imported as GPU buffers (Vulkan's lazy heap; Metal shares the heap once at start: 0)
void renderer_slow_counters(uint64_t *submits, uint64_t *gpu_wait_ns, uint64_t *imports);
// (capture/cap_backend.c) the texture drawn into RGBA8 by the backend's own present shader, handed to sink
void renderer_read_texture_tex(TexBackend *b, const char *path, void (*sink)(void *u, const uint8_t *rgba, uint32_t w, uint32_t h),
                               void *u);
// Decoded video as DMA-BUF NV12 (sys-host movie zero-copy, textures.c; CONTRACTS §1.35, optional: the core/rt binder
// declares both weak). 0: taken, release(arg) runs exactly once when the GPU no longer reads the planes (or the frame
// was dropped); 1: not now; -1: never for this stream. The fds and sync_fd stay the caller's (dup'd when kept).
int renderer_upload_dmabuf(NvnTexture *t, uint32_t w, uint32_t h, const int fd[2], const uint32_t offset[2],
                           const uint32_t pitch[2], const uint64_t modifier[2], uint64_t key, int sync_fd,
                           void (*release)(void *arg), void *arg);
int renderer_render_node(char *out, size_t n);  // the device's DRM render node path; 0 ok, -1 unknown
