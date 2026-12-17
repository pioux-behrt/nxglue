// tests/capture/overlap.c: the GPU overlap's read and write hazards (NXGLUE_DEBUG_FEATURE=gpu_overlap=1: the game's fence waits
// return one frame / wait group late), as stress fixtures on a real device. A synthetic "game" in indirect.c's form
// (an identity-mapped guest heap, NVN calls by name on a thread of its own, hand-encoded Maxwell), no game data. Every
// frame starts with a busy dispatch (65535 x BUSY_Y one-thread groups, each a RED.ADD on one word) so the GPU is still
// on a frame when the game's wait for it returns. The bug classes are those of totk-pc-recomp PRs #1275 and #1278
// (MIT; their descriptions only, nothing taken): a GPU result the game reads once right after its frame wait, and a
// mirror of guest memory brought up to date before the GPU's write to it had landed.
//   overlap --raw [-v]     (a, read after a GPU write) F frames; each one's last dispatch RED.ADDs 1 into a counter
//       word: after frame k's GPU work it holds k. The game waits on frame k's fence and, at frames 40, 120 and 199 (spaced
//       wider than any read-every-frame window), calls nvnMemoryPoolInvalidateMappedRange on the word and reads it
//       once: it must hold k, as on the console. Every other frame the word is read without an invalidate and only
//       counted (one frame old is the overlap's contract for data read every frame). Exit 0: every read-once exact.
//   overlap --war [-v]     (a, write after a GPU read) F frames; the CPU writes k into a uniform buffer word (the same
//       address every frame) and flushes it; a compute copies the word into out[k] (its own storage binding). The
//       game rewrites the word for k + 1 right after its (early) wait for frame k. Exit 0 after QueueFinish: out[k]
//       == k for every k.
//   overlap --war-ldg [-v] the same, but the compute reads the uniform word as global memory through the uniform
//       buffer's address in its driver constants (c0[0x210]: slot 0's address, low / high), as the console's compiled
//       compute shaders do (they have no constant buffer bindings): SavageWindRecomp PR #1038's class (MIT, its
//       description only). Read in place, the dispatch the GPU runs late sees the CPU's next write; the gmem copies
//       (exec.c gmir_table) copy the dispatch's uniform buffers when it is recorded, so every supported heap mode passes
//       (NXGLUE_DEBUG_TEST=whole_heap=1, debug only, reads them in place and fails: 11-21, RADV).
//   overlap --mirror [-v]  (b, a mirror read before the GPU's write lands) 16 frames, each drawn into a target of its
//       own with DrawElements from one u32 index buffer: odd frames {0, 1, 2} (the full-target triangle), even frames
//       {0, 0, 0} (nothing drawn). The indices are written by the GPU in a submission of their own just before the
//       draw's (odd: a compute's three STGs, even: ClearBuffer), and the draw's submission reads them as index data
//       (region mirrors / copies / in place, as the heap mode gives). --mirror-cpu: the CPU writes the indices and
//       flushes them instead (no GPU write: the same draw path's control). Exit 0 after QueueFinish: odd targets
//       white, even targets the clear colour.
//   The raw case also checks the lag of the reads made every frame: one frame old at most (a result two frames old
//       is a lost writeback, or a wait taken two fences late).
//   overlap --ring [-v]    (b, a CPU write racing the translation) the mirror draw from two index slots on one page,
//       frame k drawing slot k & 1. Right after frame k's submit, before its wait, the CPU writes slot (k + 1) & 1 for
//       the next frame: the slot frame k - 1 drew (its wait has returned), on the page frame k's translation is
//       reading. Exit 0: every target as --mirror's. With --track the fixture reports its own writes as the port's
//       page write tracking (written_pages), so the region mirrors run in their write-tracking mode.
//   overlap --event [-v]   (fences) each frame's command buffer signals an event (nvnCommandBufferSignalEvent,
//       WRITE k, bottom of pipe) after the busy work; after the frame wait the game polls nvnEventGetValue for k
//       (2 s at most). Exit 0: every frame's value seen, never one that goes back.
//   overlap --tex [-v]     (b, a texture copy of pool memory kept after the CPU changed it) a 256x256 RGBA8 texture
//       in the pool, red, sampled by a draw a frame (with a present, so the texture checks run once a frame). At
//       frame TEX_AT the CPU rewrites its memory in place to green except the 8 bytes at every n/4096-th offset
//       (the places a sampled check looks at). Exit 0: every frame from TEX_AT + 8 on (the checks of a texture not
//       seen changing run every 8th frame) green. Run with --track: the page tracking says the pages were written.
// tests/capture/overlap.sh runs each case in the heap modes and with the overlap on and off.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <stdbool.h>
#include <time.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
#include "mx.h"

#define HEAP_BASE_ADDR 0x2000000000ull
#define HEAP_LEN (64ull << 20)
#define T 16  // the targets' size
#define FRAMES 200
#define MFRAMES 16

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, mode, result = 1, busy_y = 8;
enum { M_RAW, M_WAR, M_MIRROR, M_MIRROR_CPU, M_RING, M_EVENT, M_TEX, M_WAR_LDG };
static int track;  // --track: written_pages from the fixture's own record of its writes (cpu_wrote)
#define TRK_PAGES (HEAP_LEN >> 12)
static uint8_t trk_dirty[TRK_PAGES], trk_seen[TRK_PAGES];
static pthread_mutex_t trk_lock = PTHREAD_MUTEX_INITIALIZER;
static void cpu_wrote(uint64_t a, uint64_t n) {  // (the game's write of [a, a + n), as a page fault would note it)
    pthread_mutex_lock(&trk_lock);
    for (uint64_t p = (a - HEAP_BASE_ADDR) >> 12; p <= (a + n - 1 - HEAP_BASE_ADDR) >> 12; p++) trk_dirty[p] = 1;
    pthread_mutex_unlock(&trk_lock);
}
// (soft tracking's answer: a page never asked about counts as written; afterwards only the pages cpu_wrote noted)
static int written_pages(void *hc, uint32_t region, uint64_t off, uint64_t len, uint64_t *pages, int max, uint64_t *page) {
    (void)hc, (void)region;
    int n = 0;
    pthread_mutex_lock(&trk_lock);
    for (uint64_t p = off >> 12; p < (off + len + 4095) >> 12 && p < TRK_PAGES; p++) {
        if (!trk_seen[p] || trk_dirty[p]) {
            if (n < max) pages[n] = HEAP_BASE_ADDR + (p << 12);
            n++;
        }
        trk_seen[p] = 1, trk_dirty[p] = 0;
    }
    pthread_mutex_unlock(&trk_lock);
    *page = 4096;
    return n < max ? n : max;
}

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "overlap: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "overlap: no entry point %s\n", name); exit(1); }
    uint64_t x[31] = {0};
    static __thread uint8_t v[8 * 16];
    memset(v, 0, sizeof v);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) x[i] = va_arg(ap, uint64_t);
    va_end(ap);
    GfxhostArgs a = {.size = sizeof a, .x = x, .v = v, .inst = inst};
    f(&a);
    return x[0];
}
#define N(name, ...) nvn(#name, NARGS(__VA_ARGS__), __VA_ARGS__)
#define NARGS(...) NARGS_(__VA_ARGS__, 8, 7, 6, 5, 4, 3, 2, 1)
#define NARGS_(a, b, c, d, e, f, g, h, n, ...) n
#define U(v) ((uint64_t)(v))

static uint64_t pmem, poff, pool, dev, q;
static uint64_t palloc(uint64_t n, uint64_t align) {
    poff = (poff + align - 1) & ~(align - 1);
    poff += n;
    return poff - n;
}
static uint64_t pbuf(uint64_t n) { uint64_t a = pmem + palloc(n, 256); memset(P(a), 0, n); return a; }  // (pool memory, zeroed)
static uint64_t obj(void) { return galloc(0x200, 64); }

// MOV Rd, c[s][off] (sust.c mx_movc)
static uint64_t mx_movc(int d, int s, uint32_t off) {
    return 0x4c98000000000000ull | 0xFull << 39 | (uint64_t)s << 34 | (uint64_t)(off / 4) << 20 | MX_PT | (uint64_t)d;
}
// LDG.E.32 Rd, [Ra + off] (0xeed0..: mx_stg32's fields without the store bit 51; wide address in a, a + 1)
static uint64_t mx_ldg32(int d, int a, int32_t off) {
    return 0xeed0000000000000ull | 4ull << 48 | 1ull << 45 | ((uint64_t)(uint32_t)off & 0xFFFFFF) << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}
// RED.E.ADD.U32 [Ra + imm20], Rb (indirect.c mx_red_add)
static uint64_t mx_red_add(int a, int b, uint32_t imm) {
    return 0xebf8000000000000ull | 1ull << 48 | (uint64_t)imm << 28 | MX_PT | (uint64_t)a << 8 | (uint64_t)b;
}

static uint64_t program(int stages, const uint64_t *b0, uint32_t n0, const uint64_t *b1, uint32_t n1, int compute) {
    uint64_t sd = galloc(32, 16), code[2] = {b0[0], b1 ? b1[0] : 0};
    uint32_t len[2] = {n0, n1};
    for (int s = 0; s < stages; s++) {
        uint64_t ctl = galloc(0x800, 16);
        *(uint32_t *)P(ctl + 0x700) = len[s], *(uint32_t *)P(ctl + 0x6FC) = 0;
        if (compute) { uint32_t *local = P(ctl + 0x748); local[0] = local[1] = local[2] = 1; }
        ((uint64_t *)P(sd))[2 * s] = code[s], ((uint64_t *)P(sd))[2 * s + 1] = ctl;
    }
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(stages), sd);
    return prog;
}
static uint64_t compute(const uint64_t *ins, int k) {
    uint64_t cs = pmem + palloc(0x400, 0x100);
    uint32_t n = mx_compute_blob(P(cs), ins, k);
    return program(1, &cs, n, NULL, 0, 1);
}

static uint64_t texture(int w, int h) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(0));
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}

static uint64_t cbs[4], handles, syncs[2], inc_cs, busy;
static int cbi;
static uint64_t begin(void) {
    uint64_t cb = cbs[cbi++ & 3];
    N(nvnCommandBufferBeginRecording, cb);
    return cb;
}
static void submit(uint64_t cb) {
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
}
// the frame's busy work: RED.ADD 1 by every one of 65535 x busy_y groups into one word
static void busy_work(uint64_t cb) {
    N(nvnCommandBufferBindProgram, cb, inc_cs, U(0x20));
    N(nvnCommandBufferBindStorageBuffer, cb, U(5), U(0), busy, U(256));
    N(nvnCommandBufferDispatchCompute, cb, U(65535), U(busy_y), U(1));
    N(nvnCommandBufferBarrier, cb, U(0x1F));
}
// the game's frame end: a fence, a flush, a wait on it (early with the overlap)
static void frame_wait(int k) {
    uint64_t s = syncs[k & 1];
    N(nvnQueueFenceSync, q, s, U(0), U(0));
    N(nvnQueueFlush, q);
    N(nvnSyncWait, s, U(~0ull));
}

static int run_raw(void) {
    uint64_t counter = pbuf(256);
    static const int at[] = {40, 120, 199};  // (more than ORW_WINDOW = 64 submissions apart: each a read once)
    int bad = 0, stale = 0, reads = 0;
    for (int k = 1; k <= FRAMES; k++) {
        uint64_t cb = begin();
        busy_work(cb);
        N(nvnCommandBufferBindProgram, cb, inc_cs, U(0x20));
        N(nvnCommandBufferBindStorageBuffer, cb, U(5), U(0), counter, U(256));
        N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));
        submit(cb);
        frame_wait(k);
        int once = 0;
        for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) once |= at[i] == k;
        if (once) N(nvnMemoryPoolInvalidateMappedRange, pool, U(counter - pmem), U(4));
        uint32_t v = __atomic_load_n((const uint32_t *)P(counter), __ATOMIC_ACQUIRE);
        if (once) {
            reads++;
            if (v != (uint32_t)k) bad++;
            if (verbose || v != (uint32_t)k)
                fprintf(stderr, "%s: read once after frame %d's wait (invalidated): %u, want %d\n", v == (uint32_t)k ? "overlap" : "FAIL", k, v, k);
        } else if (v != (uint32_t)k) {
            stale++;
            if (v + 1 < (uint32_t)k && bad++ < 8)  // (older than the frame before: more than the overlap's one frame)
                fprintf(stderr, "FAIL: raw: read every frame after frame %d's wait: %u, more than one frame old\n", k, v);
        }
    }
    N(nvnQueueFinish, q);
    uint32_t v = *(const uint32_t *)P(counter);
    fprintf(stderr, "overlap: raw: %d of %d read-every-frame reads one frame (or more) old (the overlap's contract, not checked); "
            "after QueueFinish %u, want %d\n", stale, FRAMES - reads, v, FRAMES);
    if (v != FRAMES) bad++;
    if (!bad) fprintf(stderr, "ok: overlap: raw: %d read-once results exact after their frame wait\n", reads);
    return bad;
}

static int run_war(int ldg) {
    uint64_t ubo = pbuf(256), out = pbuf(4 * FRAMES + 256);
    // the copy: c[3][0x10] (uniform buffer 0) to [c[0][0x310]] (storage buffer 0: compute driver constants)
    uint64_t ins[] = {mx_movc(8, 0, 0x310), mx_movc(9, 0, 0x314), mx_movc(10, 3, 0x10), mx_stg32(10, 8, 0), mx_exit()};
    // (ldg) the same word as global memory: [c[0][0x210] + 0x10] (uniform buffer 0's address in the driver constants)
    uint64_t gins[] = {mx_movc(12, 0, 0x210), mx_movc(13, 0, 0x214), mx_ldg32(10, 12, 0x10),
                       mx_movc(8, 0, 0x310), mx_movc(9, 0, 0x314), mx_stg32(10, 8, 0), mx_exit()};
    uint64_t copy_cs = ldg ? compute(gins, (int)(sizeof gins / sizeof gins[0])) : compute(ins, (int)(sizeof ins / sizeof ins[0]));
    for (int k = 0; k < FRAMES; k++) {
        *(volatile uint32_t *)P(ubo + 0x10) = (uint32_t)k + 1000;  // (right after the previous frame's early wait)
        N(nvnMemoryPoolFlushMappedRange, pool, U(ubo - pmem), U(256));
        uint64_t cb = begin();
        busy_work(cb);
        N(nvnCommandBufferBindProgram, cb, copy_cs, U(0x20));
        N(nvnCommandBufferBindUniformBuffer, cb, U(5), U(0), ubo, U(256));
        N(nvnCommandBufferBindStorageBuffer, cb, U(5), U(0), out + 4 * (uint64_t)k, U(4));
        N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));
        submit(cb);
        frame_wait(k);
    }
    N(nvnQueueFinish, q);
    int bad = 0;
    for (int k = 0; k < FRAMES; k++) {
        uint32_t v = ((const uint32_t *)P(out))[k];
        if (v != (uint32_t)k + 1000 && bad++ < 8) fprintf(stderr, "FAIL: war%s: frame %d's copy %u, want %d (the CPU's next write)\n", ldg ? "-ldg" : "", k, v, k + 1000);
    }
    const char *how = ldg ? "war-ldg" : "war";
    if (bad) fprintf(stderr, "FAIL: %s: %d of %d frames read the uniform word after the CPU rewrote it\n", how, bad, FRAMES);
    else fprintf(stderr, "ok: overlap: %s: %d frames each read their own uniform word\n", how, FRAMES);
    return bad;
}

static int run_mirror(int how) {  // 0: the GPU writes the indices, 1: the CPU, 2: the CPU, a ring of two slots (--ring)
    // the index buffer shares a page with other pool data the CPU writes now and then (a region's mirror covers both)
    int cpu = how != 0;
    uint64_t page = pbuf(4096), slot[2] = {page + 0x100, page + 0x200}, idx = slot[0], other = page;
    const char *name = how == 2 ? "ring" : how ? "mirror-cpu" : "mirror";
    uint64_t sto[] = {mx_movc(8, 0, 0x310), mx_movc(9, 0, 0x314), mx_mov32i(10, 0), mx_mov32i(11, 1), mx_mov32i(12, 2),
                      mx_stg32(10, 8, 0), mx_stg32(11, 8, 4), mx_stg32(12, 8, 8), mx_exit()};
    uint64_t store_cs = compute(sto, (int)(sizeof sto / sizeof sto[0]));
    uint64_t fs_i[] = {mx_mov32i(0, 0x3f800000u), mx_mov32i(1, 0x3f800000u), mx_mov32i(2, 0x3f800000u), mx_mov32i(3, 0x3f800000u), mx_exit()};
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = mx_vs_fullscreen(P(vs)), fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fs_i, 5, 0xF);
    uint64_t prog = program(2, &vs, vs_n, &fs, fs_n, 0);
    uint64_t rt[MFRAMES], out[MFRAMES], attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8), clear = galloc(16, 16),
             region = galloc(24, 8);
    for (int k = 0; k < MFRAMES; k++) rt[k] = texture(T, T), out[k] = pbuf(T * T * 4);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexStreamStateSetDefaults, streams);
    float *cc = P(clear);
    cc[0] = cc[1] = cc[2] = 0, cc[3] = 1;
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = T, rg[4] = T, rg[5] = 1;
    memset(P(slot[0]), 0, 12), memset(P(slot[1]), 0, 12);
    for (int k = 0; k < MFRAMES; k++) {
        int lit = k & 1;
        if (how == 2) idx = slot[k & 1];
        uint32_t *ix = P(idx);
        *(volatile uint32_t *)P(other) = (uint32_t)k;  // (the CPU's write on the page: the mirror is looked at)
        cpu_wrote(other, 4);
        N(nvnMemoryPoolFlushMappedRange, pool, U(other - pmem), U(4));
        if (how == 1) {
            ix[0] = 0, ix[1] = lit ? 1 : 0, ix[2] = lit ? 2 : 0;
            cpu_wrote(idx, 12);
            N(nvnMemoryPoolFlushMappedRange, pool, U(idx - pmem), U(12));
        } else if (how == 2) {  // (slot k & 1 was written right after frame k - 1's submit)
        } else {  // the GPU's write, a submission of its own
            uint64_t cb = begin();
            busy_work(cb);
            if (lit) {
                N(nvnCommandBufferBindProgram, cb, store_cs, U(0x20));
                N(nvnCommandBufferBindStorageBuffer, cb, U(5), U(0), idx, U(12));
                N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));
            } else N(nvnCommandBufferClearBuffer, cb, idx, U(12), U(0));
            N(nvnCommandBufferBarrier, cb, U(0x1F));
            submit(cb);
        }
        uint64_t cb = begin();
        N(nvnCommandBufferBindProgram, cb, prog, U(3));
        N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
        N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
        *(uint64_t *)P(rtp) = rt[k];
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
        N(nvnCommandBufferDrawElements, cb, U(4), U(2), U(3), idx);  // (triangles, u32, 3 indices)
        submit(cb);
        if (how == 2) {  // the next frame's slot, at once: frame k - 1 drew it (its wait returned), frame k is being translated
            uint32_t *nx = P(slot[(k + 1) & 1]);
            int nl = (k + 1) & 1;
            nx[0] = 0, nx[1] = nl ? 1 : 0, nx[2] = nl ? 2 : 0;
            cpu_wrote(slot[(k + 1) & 1], 12);
            N(nvnMemoryPoolFlushMappedRange, pool, U(slot[(k + 1) & 1] - pmem), U(12));
        }
        frame_wait(k);
    }
    N(nvnQueueFinish, q);
    uint64_t cb = begin();
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < MFRAMES; k++) N(nvnCommandBufferCopyTextureToBuffer, cb, rt[k], U(0), region, out[k], U(0));
    submit(cb);
    N(nvnQueueFinish, q);
    int bad = 0;
    for (int k = 0; k < MFRAMES; k++) {
        uint32_t got = ((const uint32_t *)P(out[k]))[(T / 2) * T + T / 2], want = (k & 1) ? 0xffffffffu : 0xff000000u;
        if (got != want) bad++;
        if (verbose || got != want)
            fprintf(stderr, "%s: %s: frame %d (indices %s): centre %08x, want %08x\n", got == want ? "overlap" : "FAIL",
                    name, k, (k & 1) ? "{0,1,2}" : "{0,0,0}", got, want);
    }
    if (!bad) fprintf(stderr, "ok: overlap: %s: %d frames drew the indices %s wrote just before%s\n", name, MFRAMES,
                      cpu ? "the CPU" : "the GPU", how == 2 ? " (a slot of a ring, written while the frame before was translated)" : "");
    return bad;
}

// (fences) a GPU-signalled event, polled by the CPU after the frame wait
#define EFRAMES 60
static int run_event(void) {
    uint64_t eb = obj(), ev = obj(), eoff = palloc(256, 256);
    memset(P(pmem + eoff), 0, 256);
    N(nvnEventBuilderSetDefaults, eb);
    N(nvnEventBuilderSetStorage, eb, pool, U(eoff));
    N(nvnEventInitialize, ev, eb);
    int bad = 0, polled = 0;
    uint32_t last = 0;
    for (int k = 1; k <= EFRAMES && !bad; k++) {
        uint64_t cb = begin();
        busy_work(cb);
        N(nvnCommandBufferSignalEvent, cb, ev, U(0), U(2), U(0), U(k));  // (WRITE, bottom of pipe, value k)
        submit(cb);
        frame_wait(k);
        uint32_t v = (uint32_t)N(nvnEventGetValue, ev);
        struct timespec t0, t1, nap = {0, 100000};
        clock_gettime(CLOCK_MONOTONIC, &t0);
        if (v != (uint32_t)k) polled++;
        while (v != (uint32_t)k) {  // (the GPU may be a frame behind the wait: polled, as a game spins on an event)
            nanosleep(&nap, NULL);
            v = (uint32_t)N(nvnEventGetValue, ev);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            if ((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec) > 2000000000ll) break;
        }
        if (v < last) { bad++; fprintf(stderr, "FAIL: event: frame %d: %u after %u (went back)\n", k, v, last); }
        if (v != (uint32_t)k) { bad++; fprintf(stderr, "FAIL: event: frame %d's signal never seen in 2 s (value %u)\n", k, v); }
        else if (verbose) fprintf(stderr, "overlap: event: frame %d: %u\n", k, v);
        last = v;
    }
    N(nvnQueueFinish, q);
    if (!bad) fprintf(stderr, "ok: overlap: event: %d frames' GPU signals seen after their wait (%d polled for)\n", EFRAMES, polled);
    return bad;
}

// (b) a texture copy of pool memory: changed in place by the CPU where a sampled check does not look
#define TFRAMES 24
#define TEX_AT 4
#define TW 256
static uint64_t mx_texb_2d_lz(int d, int a, int b) {  // (bindless.c's: TEX.B.LZ 2D RGBA, handle in Rb)
    return 0xdeb8000000000000ull | 1ull << 37 | 0xFull << 31 | 2ull << 28 | (uint64_t)b << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}
static int run_tex(void) {
    uint64_t wtex[2], wtexp = galloc(16, 8), widx = galloc(8, 8), wb = obj(), win = obj();
    for (int i = 0; i < 2; i++) {
        uint64_t tb = obj();
        wtex[i] = obj();
        N(nvnTextureBuilderSetDevice, tb, dev);
        N(nvnTextureBuilderSetDefaults, tb);
        N(nvnTextureBuilderSetFlags, tb, U(1));  // display
        N(nvnTextureBuilderSetSize2D, tb, U(T), U(T));
        N(nvnTextureBuilderSetFormat, tb, U(0x25));
        N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
        N(nvnTextureInitialize, wtex[i], tb);
        ((uint64_t *)P(wtexp))[i] = wtex[i];
    }
    N(nvnWindowBuilderSetDevice, wb, dev);
    N(nvnWindowBuilderSetDefaults, wb);
    N(nvnWindowBuilderSetTextures, wb, U(2), wtexp);
    N(nvnWindowInitialize, win, wb);
    uint64_t tb = obj(), tex = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(0));
    N(nvnTextureBuilderSetSize2D, tb, U(TW), U(TW));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8
    uint64_t sz = N(nvnTextureBuilderGetStorageSize, tb), toff = palloc(sz, 0x1000), tmem = pmem + toff;
    N(nvnTextureBuilderSetStorage, tb, pool, toff);
    N(nvnTextureInitialize, tex, tb);
    for (uint64_t o = 0; o < sz; o += 4) *(uint32_t *)P(tmem + o) = 0xff0000ffu;  // red (ABGR)
    cpu_wrote(tmem, sz);
    N(nvnMemoryPoolFlushMappedRange, pool, U(toff), U(sz));
    uint64_t tpool = obj(), spool = obj(), sb = obj();
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnSamplerPoolInitialize, spool, pool, palloc(512 * 32, 32), U(512));
    N(nvnTexturePoolRegisterTexture, tpool, U(300), tex, U(0));
    N(nvnSamplerBuilderSetDevice, sb, dev);
    N(nvnSamplerBuilderSetDefaults, sb);
    N(nvnSamplerPoolRegisterSamplerBuilder, spool, U(300), sb);
    uint64_t ubo = pbuf(256);
    *(uint32_t *)P(ubo + 0x10) = (uint32_t)N(nvnDeviceGetTextureHandle, dev, U(300), U(300));
    N(nvnMemoryPoolFlushMappedRange, pool, U(ubo - pmem), U(256));
    // texel (132, 128): byte 16 of its row in a block-linear GOB, offset 32 in the GOB - not one a sampled check reads
    uint64_t fs_i[] = {mx_mov32i(4, 0x3f048000u), mx_mov32i(5, 0x3f008000u), mx_movc(6, 3, 0x10), mx_texb_2d_lz(0, 4, 6), mx_exit()};
    uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
    uint32_t vs_n = mx_vs_fullscreen(P(vs)), fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fs_i, 5, 0xF);
    uint64_t prog = program(2, &vs, vs_n, &fs, fs_n, 0);
    uint64_t rt[TFRAMES], out[TFRAMES], attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8), clear = galloc(16, 16),
             region = galloc(24, 8);
    for (int k = 0; k < TFRAMES; k++) rt[k] = texture(T, T), out[k] = pbuf(T * T * 4);
    N(nvnVertexAttribStateSetDefaults, attrs);
    N(nvnVertexStreamStateSetDefaults, streams);
    float *cc = P(clear);
    cc[0] = cc[1] = cc[2] = 0, cc[3] = 1;
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = T, rg[4] = T, rg[5] = 1;
    uint64_t step = sz / 4096;  // (textures.c's sampled check, over 64 KB: 8 bytes at every step-th offset)
    for (int k = 0; k < TFRAMES; k++) {
        if (k == TEX_AT) {  // green everywhere a sampled check does not look; written in place, flushed
            for (uint64_t o = 0; o < sz; o += 4)
                if (o % step >= 8) *(uint32_t *)P(tmem + o) = 0xff00ff00u;
            cpu_wrote(tmem, sz);
            N(nvnMemoryPoolFlushMappedRange, pool, U(toff), U(sz));
        }
        N(nvnWindowAcquireTexture, win, U(0), widx);
        int32_t wi = *(int32_t *)P(widx);
        uint64_t cb = begin();
        N(nvnCommandBufferSetTexturePool, cb, tpool);
        N(nvnCommandBufferSetSamplerPool, cb, spool);
        N(nvnCommandBufferBindProgram, cb, prog, U(3));
        N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
        N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
        N(nvnCommandBufferBindUniformBuffer, cb, U(1), U(0), ubo, U(256));  // fragment stage, c[3]
        *(uint64_t *)P(rtp) = rt[k];
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferClearColor, cb, U(0), clear, U(0xF));
        N(nvnCommandBufferDrawArrays, cb, U(4), U(0), U(3));
        submit(cb);
        N(nvnQueuePresentTexture, q, win, U(wi));
        frame_wait(k);
    }
    N(nvnQueueFinish, q);
    uint64_t cb = begin();
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < TFRAMES; k++) N(nvnCommandBufferCopyTextureToBuffer, cb, rt[k], U(0), region, out[k], U(0));
    submit(cb);
    N(nvnQueueFinish, q);
    int bad = 0, first = -1;
    for (int k = 0; k < TFRAMES; k++) {
        uint32_t got = ((const uint32_t *)P(out[k]))[(T / 2) * T + T / 2];
        if (got == 0xff00ff00u && first < 0) first = k;
        bool ok = k < TEX_AT ? got == 0xff0000ffu : k >= TEX_AT + 8 ? got == 0xff00ff00u : (got == 0xff0000ffu || got == 0xff00ff00u);
        if (!ok) bad++;
        if (verbose || !ok)
            fprintf(stderr, "%s: tex: frame %d: centre %08x, want %s\n", ok ? "overlap" : "FAIL", k, got,
                    k < TEX_AT ? "ff0000ff (red)" : k >= TEX_AT + 8 ? "ff00ff00 (green: the CPU's change)" : "red or green");
    }
    if (!bad) fprintf(stderr, "ok: overlap: tex: the CPU's in-place change drawn from frame %d (changed at %d, %llu-byte texture)\n", first,
                      TEX_AT, (unsigned long long)sz);
    else fprintf(stderr, "FAIL: tex: %d frames drew the texture's old contents after the CPU changed it (first green: %d)\n", bad, first);
    return bad;
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj();
    dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "overlap: device\n"); exit(1); }
    uint64_t qb = obj();
    q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    pmem = galloc(pool_size, 0x1000);
    uint64_t pb = obj();
    pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetFlags, pb, U(0x24));  // CPU_CACHED | GPU_CACHED: the game invalidates before it reads
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);
    handles = galloc(8, 8);
    for (int i = 0; i < 4; i++) {
        cbs[i] = obj();
        N(nvnCommandBufferInitialize, cbs[i], dev);
        N(nvnCommandBufferAddCommandMemory, cbs[i], pool, palloc(0x40000, 0x1000), U(0x40000));
    }
    for (int i = 0; i < 2; i++) syncs[i] = obj(), N(nvnSyncInitialize, syncs[i], dev);
    busy = pbuf(256);
    uint64_t inc[] = {mx_movc(8, 0, 0x310), mx_movc(9, 0, 0x314), mx_mov32i(10, 1), mx_red_add(8, 10, 0), mx_exit()};
    inc_cs = compute(inc, (int)(sizeof inc / sizeof inc[0]));
    int bad = mode == M_RAW ? run_raw() : mode == M_WAR ? run_war(0) : mode == M_WAR_LDG ? run_war(1) : mode == M_EVENT ? run_event() : mode == M_TEX ? run_tex()
            : run_mirror(mode == M_RING ? 2 : mode == M_MIRROR_CPU);
    result = bad != 0;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "--raw")) mode = M_RAW;
        else if (!strcmp(argv[i], "--war")) mode = M_WAR;
        else if (!strcmp(argv[i], "--war-ldg")) mode = M_WAR_LDG;
        else if (!strcmp(argv[i], "--mirror")) mode = M_MIRROR;
        else if (!strcmp(argv[i], "--mirror-cpu")) mode = M_MIRROR_CPU;
        else if (!strcmp(argv[i], "--ring")) mode = M_RING;
        else if (!strcmp(argv[i], "--event")) mode = M_EVENT;
        else if (!strcmp(argv[i], "--tex")) mode = M_TEX;
        else if (!strcmp(argv[i], "--track")) track = 1;
        else if (!strcmp(argv[i], "--busy") && i + 1 < argc) busy_y = atoi(argv[++i]);
    }
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("overlap: heap"); return 1; }
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size, .terminate = terminate};
    GfxhostGuestRegion r = {.size = sizeof r, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = HEAP_BASE_ADDR,
                            .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = p};
    if (track) h.written_pages = written_pages, r.track_page = 4096, r.flags |= GFXHOST_MEM_WRITES_TRACKED;  // (--track: the fixture's own write record)
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &r});
    pthread_t t;
    pthread_create(&t, NULL, game, NULL);
    null_port_run();
    pthread_join(t, NULL);
    return result;
}
