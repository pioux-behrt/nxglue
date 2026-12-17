// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/rqueue.h (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// The render thread (runtime/nvn/rqueue.c): command lists the game submits are translated and run by a thread of
// our own, so the game's GPU thread goes on with the next frame while this one translates. Off (every call below
// runs the backend directly on the calling thread): NXGLUE_DEBUG_FEATURE=render_thread=0.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "nvn.h"

bool rq_on(void);

// Queue items (the game's threads). Item numbers count up from 1; a fence refers to the item that holds it.
uint64_t rq_submit(uint64_t handle);                     // a recorded command list (nvnQueueSubmitCommands)
void rq_present(NvnTexture *t, uint64_t frame, bool advance);  // show t (the present pass, overlay, shots); advance:
                                                              // a new frame (false: backend_represent's repeat)
void rq_destroy_texture(NvnTexture *t);                  // backend_texture_destroyed + free(t), in queue order
enum { RQ_UPLOAD_RGBA, RQ_UPLOAD_NV12, RQ_UPLOAD_DMABUF };  // (DMABUF: data is textures.c VidFrame, the fds and the release; the kind is its low byte, NV12 carries the colour word in bits 8-16)
void rq_upload(NvnTexture *t, int kind, void *data, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off);  // takes data

// Waiting (any thread): everything up to item q is translated and submitted to the GPU; the returned value is the
// backend's submission number to wait on for the GPU side (renderer_wait_seq).
uint64_t rq_wait_item(uint64_t q);
uint64_t rq_fence_seq(void);  // the item a fence placed now belongs to (the last one queued)
// (NXGLUE_DEBUG_LOG=log_pace) item q's place: items queued after it, not translated yet; true: in the frame being recorded
bool rq_fence_info(uint64_t q, uint64_t *behind, bool *untranslated);
uint64_t rq_current_item(void);  // on the render thread: the item being run; elsewhere 0
// On the render thread: the number of the frame whose work it runs (the presents it has done), as the game thread's
// frame counter was while that work was submitted - the game thread is up to a frame ahead by then. The backends'
// renderer_exec_frame() returns it there, so "once per frame" state in the translation (targets cleared at their
// first use in a frame, the widescreen composite, texture change checks) follows the frame being translated;
// renderer_present_count() stays the game thread's (the HLE hooks compare frames against it).
uint64_t rq_frame(void);
bool rq_present_is_repeat(void);  // (render thread, in backend_present_now) a backend_represent: no new frame
bool rq_game_waiting(void);  // a game thread waits for the render thread (a fence, the queue, a present): frame
                            // interpolation's in-betweens give way
void rq_drain(void);   // every queued item done (QueueFinish; reboot)
void rq_flush(void);   // drain, then the backend's full flush, on the render thread (nvnSyncWait with NXGLUE_DEBUG_TEST=sync_flush)
// Quitting (the window closed, exit()): the render thread stops after the item it runs; true from then on (the
// backends present nothing more). backend_quit: rq_stop, the GPU idle, caches saved - before exit(); idempotent.
void rq_stop(void);
bool rq_stopping(void);
uint32_t gfxhost__rq_run_frames(uint32_t n);  // (manual frames, D16) run queued items up to the n-th present: presents run
void gfxhost__rq_join(void);    // (an owned core, after rq_stop: gfxhost__core_shutdown) the stopped render thread ends and is joined
// Guest waits of an owned core (stage A opens none). open: the calling thread's waits from here
// give up at the deadline (now + timeout_ns; UINT64_MAX - now and more: none) or at the next
// gfxhost__core_cancel_waits (host.h); stop: check that (true once given up); stopped: given up; close: done.
void gfxhost__gw_open(uint64_t timeout_ns);
bool gfxhost__gw_stop(void);
bool gfxhost__gw_stopped(void);
void gfxhost__gw_close(void);
bool gfxhost__rq_item_done(uint64_t q);  // item q has run (translated and submitted)
// backend_quit: be.h

// (backends) called on the render thread: backend_present_now, backend_upload_now, renderer_submit_seq,
// renderer_issued_seq, backend_pool_push / _pop (be.h)

// (hang dump, rqueue.c) this thread is about to wait on `what` (a static string; arg: a number to show with it),
// rq_watch(NULL, 0) when done. Cheap: a few stores into the thread's own slot.
void rq_watch(const char *what, uint64_t arg);
// arms the hang dump's renderer checks (kernel.c's "[hang]"): nvnDeviceInitialize; once (the render thread's start too)
void rq_hang_watch_start(void);

// (pace.c, NXGLUE_DEBUG_LOG=log_pace) per thread, since start: time in rq_wait_item / rq_drain (the game thread waiting for
// translation), waiting for the queue's lock, and the frontend's split of the presenting thread's frame (objects.c,
// the backends' present): in nvnQueueSubmitCommands, in GPU waits (nvnSyncWait / QueueFinish after the queue
// part), in backend_present (without the per-frame hooks), in the per-frame hooks.
extern __thread uint64_t g_rq_wait_ns, g_rq_lock_ns, g_submit_ns, g_gpu_wait_ns, g_present_ns, g_hooks_ns;
