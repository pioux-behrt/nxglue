// gfx-host frame capture (docs/CAPTURE.md): GFXHOST_CAPTURE=<dir> records, at the NVN API level, what frames N..M
// need to be replayed without the game: every NVN call from the start (name, registers, stack arguments), the
// guest memory the calls and the GPU read (as page deltas, content stored once by hash), the calls the library
// made into guest code, and the presented image of frames N..M as a digest. Backend-neutral: the only backend
// contact is the present hook (cap_backend.c).
//
// Settings (the port's host.setting, environment-style):
//   GFXHOST_CAPTURE=<dir>             on; the file is <dir>/<name>.nvcap, the manifest <dir>/<name>.manifest.tsv
//   GFXHOST_CAPTURE_FRAMES=N..M | N   the frames (presents, from 0) whose images are digested; recording stops
//                                   after M's present (default 0..0)
//   GFXHOST_CAPTURE_GAME=<id>         the game's id for the manifest (title id or port name; default "unknown")
//   GFXHOST_CAPTURE_NAME=<name>       file name (default <game>-f<N>-<M>)
//   GFXHOST_CAPTURE_MODE=full|window  full: memory pools diffed from the first call; window: from frame N on
//                                   (smaller, see CAPTURE.md "Window mode"). Default: full if N == 0, else window
//   GFXHOST_CAPTURE_PIXELS=1          also store the RGBA8 pixels of frames N..M (LPIX; for looking at, not compared)
//
// How memory is found (CAPTURE.md "What is recorded"): before each call, the pages around every argument that
// points into readable memory (1 KiB windows, wider for calls with sized buffers) and, at calls where the GPU or
// the library reads pool memory (submit, present, flushes, texel writes, SetShaders), every page of every live
// memory pool are hashed against a shadow table; changed pages become MEMW records. After the call the same pages
// are hashed again without recording, so what the library itself wrote (object headers, command records, texel
// writes) is never recorded as a guest write. Command memory is excluded: its records hold library pointers.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE  // (process_vm_readv)
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "../nvn/host.h"
#include "capfmt.h"
#include "capture.h"

#ifndef GFXHOST_GIT_COMMIT
#define GFXHOST_GIT_COMMIT "unknown"
#endif
#ifndef SHADER_TRANSLATOR_ID
#define SHADER_TRANSLATOR_ID "unknown"
#endif

typedef struct { const char *name; GfxhostProc fn; } CapProcEntry;  // (host.c's GfxhostProcEntry)
extern const CapProcEntry gfxhost__procs[];
extern const uint32_t gfxhost__n_procs;

static void cap_call(uint32_t i, GfxhostArgs *a);
#include "thunks.inc"

enum { PAGE = 4096, ARG_WINDOW = 1024, CONTROL_BYTES = 0x800 };
enum {  // per-proc behaviour, from the name (classify)
    K_SYNC = 1u << 0,        // the GPU or the library reads pool memory here: diff every pool before, absorb after
    K_POOL_INIT = 1u << 1, K_POOL_FINI = 1u << 2, K_CMDMEM = 1u << 3, K_PRESENT = 1u << 4,
    K_SHADERS16 = 1u << 5, K_SHADERS24 = 1u << 6, K_UPDATE_UB = 1u << 7, K_WRITE_TEXELS = 1u << 8, K_SET_FORMAT = 1u << 9,
};
enum { ST_UNDECIDED = 0, ST_OFF, ST_RECORDING, ST_DONE };

typedef struct { uint64_t obj, base, size; } Pool;
typedef struct { uint64_t lo, hi; uint64_t pool; } Range;
typedef struct { uint64_t page, hash; } Shadow;

static struct {
    int state;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    CapWriter *w;
    char path[1024], mpath[1024], name[256], game[128];
    uint64_t first, last;
    bool window_mode, pixels, pools_on;
    uint64_t seq, frame, calls;
    pid_t pid;
    GfxhostProc real[CAP_MAX_PROCS];
    uint32_t kind[CAP_MAX_PROCS];
    uint64_t count[CAP_MAX_PROCS];
    Pool *pools; uint32_t npools, cpools;
    Range *excl; uint32_t nexcl, cexcl;
    Shadow *sh; uint64_t shcap, shn;
    CapPres *pres; uint8_t *have;  // [last - first + 1]
    uint32_t formats[64]; uint32_t nformats;
    uint64_t memw, memw_bytes, unreadable, zero_hash;
    uint64_t (*orig_call_guest)(void *, void *, uint64_t, const uint64_t *, uint32_t);
    int i_pool_get_mem, i_pool_get_size, i_tex_storage;
} C = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};
static __thread uint32_t t_depth;
static __thread uint64_t t_seq;  // the call this thread is in (for GCAL)

static const char *setting(const char *k) { return gfxhost__host.setting(gfxhost__host.host_ctx, k); }
static void logf_(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_(int level, const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    gfxhost__host.log(gfxhost__host.host_ctx, level, b);
}

static int proc_index(const char *name) {
    for (uint32_t i = 0; i < gfxhost__n_procs; i++)
        if (!strcmp(gfxhost__procs[i].name, name)) return (int)i;
    return -1;
}
// call an entry point directly (not recorded): getters the capture uses to learn sizes
static uint64_t raw_call(int idx, uint64_t x0) {
    if (idx < 0) return 0;
    uint64_t x[CAP_NX + 22] = {x0};
    uint8_t v[CAP_NV * 16] = {0};
    GfxhostArgs a = {.size = sizeof a, .x = x, .v = v, .inst = gfxhost__inst};
    gfxhost__procs[idx].fn(&a);
    return x[0];
}

// ---- guest memory, read without faulting (unmapped / PROT_NONE pages fail with EFAULT)
static size_t safe_read(uint64_t addr, void *buf, size_t n) {
    struct iovec l = {buf, n}, r = {(void *)(uintptr_t)addr, n};
    ssize_t k = process_vm_readv(C.pid, &l, 1, &r, 1, 0);
    return k < 0 ? 0 : (size_t)k;
}

// ---- shadow table: page -> hash of its contents as last seen (0 = never)
static Shadow *sh_slot(uint64_t page) {
    if ((C.shn + 1) * 2 > C.shcap) {
        uint64_t ncap = C.shcap ? C.shcap * 2 : 1 << 16;
        Shadow *n = calloc(ncap, sizeof *n);
        for (uint64_t i = 0; i < C.shcap; i++)
            if (C.sh[i].page) {
                uint64_t k = (C.sh[i].page / PAGE * 0x9E3779B97F4A7C15ull) & (ncap - 1);
                while (n[k].page) k = (k + 1) & (ncap - 1);
                n[k] = C.sh[i];
            }
        free(C.sh);
        C.sh = n, C.shcap = ncap;
    }
    uint64_t k = (page / PAGE * 0x9E3779B97F4A7C15ull) & (C.shcap - 1);
    while (C.sh[k].page && C.sh[k].page != page) k = (k + 1) & (C.shcap - 1);
    if (!C.sh[k].page) C.sh[k].page = page, C.shn++;
    return &C.sh[k];
}

// one page: record what changed since the shadow (emit) or just take it as seen (absorb). Excluded ranges (command
// memory) are cut out of what is recorded.
static void page_visit(uint64_t page, bool emit) {
    uint8_t buf[PAGE];
    size_t n = safe_read(page, buf, PAGE);
    if (n != PAGE) {  // (argument values that only look like addresses are normal; inside the heap it is not)
        if (emit && gfxhost__heap.reserved_len && page >= gfxhost__heap.guest_base && page < gfxhost__heap.guest_base + gfxhost__heap.reserved_len)
            C.unreadable++;
        return;
    }
    uint64_t h = gfxhost__cap_hash64(buf, PAGE) | 1;  // (never 0)
    Shadow *s = sh_slot(page);
    if (s->hash == h) return;
    bool unseen = !s->hash;
    s->hash = h;
    if (!emit) return;
    // a page first seen all zero: the replayer's memory starts zero there too (fresh mappings), nothing to record
    if (unseen && h == C.zero_hash) return;
    uint64_t lo = page, hi = page + PAGE;
    while (lo < hi) {  // the next piece not covered by an exclusion
        uint64_t end = hi;
        bool cut = false;
        for (uint32_t i = 0; i < C.nexcl; i++) {
            const Range *e = &C.excl[i];
            if (e->lo <= lo && e->hi > lo) { lo = e->hi < hi ? e->hi : hi; cut = true; break; }
            if (e->lo > lo && e->lo < end) end = e->lo;
        }
        if (cut) continue;
        CapMemw m = {.addr = lo, .len = end - lo};
        gfxhost__capw_blob(C.w, buf + (lo - page), end - lo, &m.hash);
        gfxhost__capw_chunk(C.w, CAP_MEMW, &m, sizeof m, NULL, 0);
        C.memw++, C.memw_bytes += m.len;
        lo = end;
    }
}
static void range_visit(uint64_t addr, uint64_t len, bool emit) {
    if (!len || addr < 0x10000 || addr >> 48) return;
    if (len > (64ull << 20)) len = 64ull << 20;
    for (uint64_t p = addr & ~(uint64_t)(PAGE - 1); p < addr + len; p += PAGE) page_visit(p, emit);
}

// ---- what a call reads
typedef struct { uint64_t addr, len; } Win;
enum { MAX_WIN = 64 };
static int call_windows(uint32_t i, const GfxhostArgs *a, const uint64_t stack[8], uint32_t nstack, Win *w) {
    int n = 0;
    for (int r = 0; r < 8; r++) w[n++] = (Win){a->x[r], ARG_WINDOW};
    for (uint32_t k = 0; k < nstack; k++) w[n++] = (Win){stack[k], ARG_WINDOW};
    uint32_t kd = C.kind[i];
    if (kd & (K_SHADERS16 | K_SHADERS24)) {  // NVNshaderData[n]: code (GPU address) + control (CPU pointer)
        uint32_t stride = kd & K_SHADERS16 ? 16 : 24, cnt = (uint32_t)a->x[1];
        for (uint32_t s = 0; s < cnt && s < 6 && n + 2 <= MAX_WIN; s++) {
            uint64_t e[2] = {0};
            if (safe_read(a->x[2] + s * stride, e, 16) != 16) continue;
            if (gfxhost__guest_ilp32) e[1] = (uint32_t)e[1];  // (a 4-byte pointer and padding)
            uint32_t cs[2] = {0};  // control: +0x6FC const size, +0x700 const offset (objects.c set_shaders)
            safe_read(e[1] + 0x6FC, cs, 8);
            w[n++] = (Win){e[1], CONTROL_BYTES};
            w[n++] = (Win){e[0], (uint64_t)cs[1] + cs[0] ? (uint64_t)cs[1] + cs[0] : 0x10000};
        }
    }
    if (kd & K_UPDATE_UB) w[n++] = (Win){a->x[5], a->x[4]};  // (cmd, buffer, size, offset, update size, data)
    if (kd & K_WRITE_TEXELS) w[n++] = (Win){a->x[3], raw_call(C.i_tex_storage, a->x[0])};  // data, at most the storage
    return n;
}
static void pools_visit(bool emit) {
    for (uint32_t p = 0; p < C.npools; p++) range_visit(C.pools[p].base, C.pools[p].size, emit);
}

// ---- recording
static void put_text(uint32_t tag, const char *s) { gfxhost__capw_chunk(C.w, tag, s, strlen(s) + 1, NULL, 0); }

static void pre_call(uint32_t i, GfxhostArgs *a, uint64_t seq) {
    uint64_t stack[8] = {0};
    uint32_t nstack = a->stack ? (uint32_t)(safe_read((uint64_t)(uintptr_t)a->stack, stack, sizeof stack) / 8) : 0;
    if (C.window_mode && !C.pools_on && C.frame >= C.first) {
        C.pools_on = true;
        logf_(2, "[capture] frame %llu: memory pools tracked from here\n", (unsigned long long)C.frame);
    }
    uint32_t kd = C.kind[i];
    if (kd & K_POOL_INIT) {  // (pool, builder): the pool's storage, from the library's own getters
        uint64_t base = raw_call(C.i_pool_get_mem, a->x[1]), size = raw_call(C.i_pool_get_size, a->x[1]);
        if (C.npools == C.cpools) C.pools = realloc(C.pools, (C.cpools = C.cpools ? C.cpools * 2 : 64) * sizeof *C.pools);
        C.pools[C.npools++] = (Pool){a->x[0], base, size};  // (dropped again if Initialize fails: post_call)
    }
    if (kd & K_POOL_FINI)
        for (uint32_t p = 0; p < C.npools; p++)
            if (C.pools[p].obj == a->x[0]) {
                for (uint32_t e = 0; e < C.nexcl;)
                    if (C.excl[e].pool == a->x[0]) C.excl[e] = C.excl[--C.nexcl]; else e++;
                C.pools[p] = C.pools[--C.npools];
                break;
            }
    if (kd & K_CMDMEM)  // (cmd, pool, offset, size): records go there; never recorded as guest writes
        for (uint32_t p = 0; p < C.npools; p++)
            if (C.pools[p].obj == a->x[1]) {
                if (C.nexcl == C.cexcl) C.excl = realloc(C.excl, (C.cexcl = C.cexcl ? C.cexcl * 2 : 64) * sizeof *C.excl);
                C.excl[C.nexcl++] = (Range){C.pools[p].base + a->x[2], C.pools[p].base + a->x[2] + a->x[3], a->x[1]};
                break;
            }
    if ((kd & K_SET_FORMAT) && C.nformats < 64) {
        uint32_t f = (uint32_t)a->x[1], k = 0;
        while (k < C.nformats && C.formats[k] != f) k++;
        if (k == C.nformats) C.formats[C.nformats++] = f;
    }
    Win w[MAX_WIN];
    int nw = call_windows(i, a, stack, nstack, w);
    for (int k = 0; k < nw; k++) range_visit(w[k].addr, w[k].len, true);
    if ((kd & K_SYNC) && C.pools_on) pools_visit(true);
    CapCall cc = {.seq = seq, .proc = i, .thread = (uint32_t)gfxhost__current_thread_id(), .depth = t_depth,
                  .flags = t_depth ? CAP_CALL_NESTED : 0, .stack_len = nstack * 8};
    memcpy(cc.x, a->x, sizeof cc.x);
    if (a->v) memcpy(cc.v, a->v, sizeof cc.v);
    gfxhost__capw_chunk(C.w, CAP_CALL, &cc, sizeof cc, stack, cc.stack_len);
    C.count[i]++, C.calls++;
}

static void finish(void);
static void post_call(uint32_t i, GfxhostArgs *a, uint64_t seq, const uint64_t xin[8]) {
    uint32_t kd = C.kind[i];
    if ((kd & K_POOL_INIT) && !(a->x[0] & 0xff)) C.npools--;  // (Initialize returned false)
    // absorb what the library wrote in the call's own windows (before-call argument values: x0 is a result now)
    GfxhostArgs before = *a;
    uint64_t x[CAP_NX];
    memcpy(x, xin, 8 * sizeof *x);
    x[8] = a->x[8];
    before.x = x;
    uint64_t stack[8] = {0};
    uint32_t nstack = a->stack ? (uint32_t)(safe_read((uint64_t)(uintptr_t)a->stack, stack, sizeof stack) / 8) : 0;
    Win w[MAX_WIN];
    int nw = call_windows(i, &before, stack, nstack, w);
    for (int k = 0; k < nw; k++) range_visit(w[k].addr, w[k].len, false);
    if ((kd & K_SYNC) && C.pools_on) pools_visit(false);
    CapRetv rv = {.seq = seq, .x0 = a->x[0]};
    if (a->v) memcpy(rv.v0, a->v, 16);
    gfxhost__capw_chunk(C.w, CAP_RETV, &rv, sizeof rv, NULL, 0);
    if ((kd & K_PRESENT) && !t_depth) {
        CapFram f = {C.frame, seq};
        gfxhost__capw_chunk(C.w, CAP_FRAM, &f, sizeof f, NULL, 0);
        if (C.frame++ >= C.last) finish();
    }
}

static void cap_call(uint32_t i, GfxhostArgs *a) {
    if (__atomic_load_n(&C.state, __ATOMIC_ACQUIRE) != ST_RECORDING) { C.real[i](a); return; }
    uint64_t xin[8];
    memcpy(xin, a->x, sizeof xin);
    pthread_mutex_lock(&C.mu);
    bool rec = C.state == ST_RECORDING;
    uint64_t seq = C.seq++;
    if (rec) pre_call(i, a, seq);
    pthread_mutex_unlock(&C.mu);
    uint64_t outer = t_seq;
    t_seq = seq;
    C.real[i](a);
    t_seq = outer;
    pthread_mutex_lock(&C.mu);
    if (rec && C.state == ST_RECORDING) post_call(i, a, seq, xin);
    pthread_mutex_unlock(&C.mu);
}

// the library calling guest code (command memory callbacks): the calls made from there are recorded nested
static uint64_t cap_call_guest(void *hc, void *gc, uint64_t addr, const uint64_t *args, uint32_t n) {
    if (__atomic_load_n(&C.state, __ATOMIC_ACQUIRE) != ST_RECORDING) return C.orig_call_guest(hc, gc, addr, args, n);
    CapGcal g = {.seq = t_seq, .addr = addr, .n = n};
    for (uint32_t k = 0; k < n && k < 8; k++) g.args[k] = args[k];
    pthread_mutex_lock(&C.mu);
    if (C.state == ST_RECORDING) gfxhost__capw_chunk(C.w, CAP_GCAL, &g, sizeof g, NULL, 0);
    pthread_mutex_unlock(&C.mu);
    t_depth++;
    uint64_t r = C.orig_call_guest(hc, gc, addr, args, n);
    t_depth--;
    CapGret gr = {t_seq, r};
    pthread_mutex_lock(&C.mu);
    if (C.state == ST_RECORDING) gfxhost__capw_chunk(C.w, CAP_GRET, &gr, sizeof gr, NULL, 0);
    pthread_mutex_unlock(&C.mu);
    return r;
}

// the presented images of frames first..last (cap_backend.c: render thread, in present order)
static void on_image(void *u, uint64_t index, uint32_t fmt, const uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)u;
    pthread_mutex_lock(&C.mu);
    if (index >= C.first && index <= C.last && C.pres) {
        CapPres *p = &C.pres[index - C.first];
        p->frame = index, p->nvn_format = fmt;
        gfxhost__cap_digest(rgba, w, h, &p->d);
        C.have[index - C.first] = 1;
        if (C.pixels && C.w) {
            struct { uint64_t frame; uint32_t w, h; } hd = {index, w, h};
            gfxhost__capw_chunk(C.w, CAP_LPIX, &hd, sizeof hd, rgba, (size_t)w * h * 4);
        }
        pthread_cond_broadcast(&C.cv);
    }
    pthread_mutex_unlock(&C.mu);
}

// ---- manifest: which subsystems the capture exercises, from the calls it holds (tools/capture/capidx.py reads it)
static const struct { const char *prefix, *subsystem; } subsys[] = {
    // (first match wins: the longer prefixes first)
    {"nvnCommandBufferDrawElements", "index"}, {"nvnCommandBufferDraw", "draw"}, {"nvnCommandBufferMultiDraw", "draw"}, {"nvnCommandBufferDispatch", "compute"},
    {"nvnCommandBufferCopy", "copy"}, {"nvnCommandBufferClear", "clear"}, {"nvnCommandBufferDownsample", "downsample"},
    {"nvnCommandBufferTiledDownsample", "downsample"}, {"nvnCommandBufferBindStorageBuffer", "storage"},
    {"nvnCommandBufferBindUniformBuffer", "uniform"}, {"nvnCommandBufferUpdateUniformBuffer", "uniform"},
    {"nvnCommandBufferBindVertex", "vertex"}, {"nvnCommandBufferBindIndex", "index"},
    {"nvnCommandBufferBindTexture", "texture"}, {"nvnCommandBufferBindSeparate", "texture"},
    {"nvnCommandBufferBindImage", "image"}, {"nvnCommandBufferSetRenderTargets", "rendertarget"},
    {"nvnCommandBufferBindBlendState", "state"}, {"nvnCommandBufferBindColorState", "state"},
    {"nvnCommandBufferBindDepthStencilState", "state"}, {"nvnCommandBufferBindPolygonState", "state"},
    {"nvnCommandBufferBindMultisampleState", "msaa"}, {"nvnCommandBufferResolveDepthBuffer", "msaa"},
    {"nvnCommandBufferReportCounter", "query"}, {"nvnCommandBufferResetCounter", "query"},
    {"nvnCommandBufferBeginTransformFeedback", "xfb"}, {"nvnCommandBufferBindTransformFeedback", "xfb"},
    {"nvnCommandBufferFenceSync", "sync"}, {"nvnCommandBufferWaitSync", "sync"}, {"nvnCommandBufferSignalEvent", "sync"},
    {"nvnCommandBufferWaitEvent", "sync"}, {"nvnCommandBufferCallCommands", "cmdbuf"}, {"nvnCommandBufferCopyCommands", "cmdbuf"},
    {"nvnCommandBuffer", "cmdbuf"}, {"nvnProgram", "shader"}, {"nvnTexturePool", "texture"}, {"nvnTextureView", "texture"},
    {"nvnTexture", "texture"}, {"nvnSampler", "sampler"}, {"nvnMemoryPool", "pool"}, {"nvnBuffer", "pool"},
    {"nvnSync", "sync"}, {"nvnEvent", "sync"}, {"nvnWindow", "present"}, {"nvnQueuePresentTexture", "present"},
    {"nvnQueueAcquireTexture", "present"}, {"nvnQueue", "queue"}, {"nvnDevice", "device"},
    {"nvnVertex", "vertex"}, {"nvnBlendState", "state"}, {"nvnColorState", "state"}, {"nvnChannelMaskState", "state"},
    {"nvnDepthStencilState", "state"}, {"nvnPolygonState", "state"}, {"nvnMultisampleState", "msaa"},
};
static const char *subsystem_of(const char *name);
const char *gfxhost__cap_subsystem_of(const char *name);  // (also the C0 bridge's usage rows)
const char *gfxhost__cap_subsystem_of(const char *name) { return subsystem_of(name); }
static const char *subsystem_of(const char *name) {
    for (size_t k = 0; k < sizeof subsys / sizeof *subsys; k++)
        if (!strncmp(name, subsys[k].prefix, strlen(subsys[k].prefix))) return subsys[k].subsystem;
    return "other";
}
// format classes the translator / texture paths care about (formats.c numbering)
static const char *format_class(uint32_t f) {
    if (f >= 0x41 && f <= 0x50) return "fmt-bc";
    if (f >= 0x79 && f <= 0x94) return "fmt-astc";
    if (f >= 0x31 && f <= 0x36) return "fmt-depth";
    return NULL;
}
static void manifest(char **out) {
    size_t len = 0;
    FILE *m = open_memstream(out, &len);
    fprintf(m, "# gfx-host capture manifest (docs/CAPTURE.md \"Index\"): key<TAB>value\n");
    fprintf(m, "capture\t%s\nformat\tGFXHOSTCAP %u.%u\ngame\t%s\nframes\t%llu..%llu\nmode\t%s\n", C.name, CAP_VERSION_MAJOR,
            CAP_VERSION_MINOR, C.game, (unsigned long long)C.first, (unsigned long long)C.last, C.window_mode ? "window" : "full");
    fprintf(m, "calls\t%llu\nmemw\t%llu\nmemw_bytes\t%llu\nfile_bytes\t%llu\n", (unsigned long long)C.calls,
            (unsigned long long)C.memw, (unsigned long long)C.memw_bytes, (unsigned long long)gfxhost__capw_bytes(C.w));
    fprintf(m, "commit\t%s\ntranslator\t%s\n", GFXHOST_GIT_COMMIT, SHADER_TRANSLATOR_ID);
    // subsystems: each once, in table order
    fprintf(m, "subsystems\t");
    const char *seen[64];
    int ns = 0;
    for (uint32_t i = 0; i < gfxhost__n_procs && i < CAP_MAX_PROCS; i++) {
        if (!C.count[i]) continue;
        const char *s = subsystem_of(gfxhost__procs[i].name);
        int k = 0;
        while (k < ns && strcmp(seen[k], s)) k++;
        if (k == ns && ns < 64) seen[ns++] = s;
    }
    for (uint32_t f = 0; f < C.nformats; f++) {
        const char *s = format_class(C.formats[f]);
        int k = 0;
        while (s && k < ns && strcmp(seen[k], s)) k++;
        if (s && k == ns && ns < 64) seen[ns++] = s;
    }
    for (int k = 0; k < ns; k++) fprintf(m, "%s%s", k ? "," : "", seen[k]);
    fprintf(m, "\nformats\t");
    for (uint32_t f = 0; f < C.nformats; f++) fprintf(m, "%s%#x", f ? "," : "", C.formats[f]);
    fputc('\n', m);
    for (uint32_t i = 0; i < gfxhost__n_procs && i < CAP_MAX_PROCS; i++)
        if (C.count[i]) fprintf(m, "proc\t%s\t%llu\n", gfxhost__procs[i].name, (unsigned long long)C.count[i]);
    for (uint64_t f = C.first; f <= C.last; f++) {
        const CapPres *p = &C.pres[f - C.first];
        if (!C.have[f - C.first]) { fprintf(m, "digest\t%llu\tmissing\n", (unsigned long long)f); continue; }
        char ex[33];
        gfxhost__cap_hash_hex(&p->d.exact, ex);
        fprintf(m, "digest\t%llu\t%ux%u\t%s\n", (unsigned long long)f, p->d.w, p->d.h, ex);
    }
    fclose(m);
}

// after frame `last` was presented (under C.mu): the live digests, the manifest, END
static void finish(void) {
    if (C.state != ST_RECORDING) return;
    __atomic_store_n(&C.state, ST_DONE, __ATOMIC_RELEASE);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 30;  // (the render thread presents behind the game thread)
    for (;;) {
        bool all = true;
        for (uint64_t f = C.first; f <= C.last; f++) all &= C.have[f - C.first] != 0;
        if (all || pthread_cond_timedwait(&C.cv, &C.mu, &until) == ETIMEDOUT) break;
    }
    for (uint64_t f = C.first; f <= C.last; f++)
        if (C.have[f - C.first]) gfxhost__capw_chunk(C.w, CAP_PRES, &C.pres[f - C.first], sizeof(CapPres), NULL, 0);
        else logf_(1, "[capture] frame %llu: no presented image (not a colour texture, or it never ran)\n", (unsigned long long)f);
    gfxhost__cap_image_sink(NULL, NULL, 0, 0);
    char *man = NULL;
    manifest(&man);
    put_text(CAP_MANI, man);
    uint64_t hits, blobs = gfxhost__capw_blob_count(C.w, &hits), bytes = gfxhost__capw_bytes(C.w);
    bool ok = gfxhost__capw_close(C.w);
    C.w = NULL;
    FILE *mf = fopen(C.mpath, "w");
    if (mf) { fputs(man, mf); fclose(mf); }
    free(man);
    logf_(ok ? 2 : 0, "[capture] %s %s: %llu calls, %llu memory writes (%llu KB), %llu blobs (%llu deduplicated), %llu MB%s\n",
          ok ? "wrote" : "FAILED writing", C.path, (unsigned long long)C.calls, (unsigned long long)C.memw,
          (unsigned long long)(C.memw_bytes >> 10), (unsigned long long)blobs, (unsigned long long)hits,
          (unsigned long long)(bytes >> 20), C.unreadable ? " (some heap pages unreadable)" : "");
}
static void at_exit(void) {
    pthread_mutex_lock(&C.mu);
    if (C.state == ST_RECORDING) {
        logf_(1, "[capture] the process ended at frame %llu, before frame %llu: closing the capture as it is\n",
              (unsigned long long)C.frame, (unsigned long long)C.last);
        finish();
    }
    pthread_mutex_unlock(&C.mu);
}

static uint32_t classify(const char *n) {
    uint32_t k = 0;
    static const char *const sync[] = {"nvnQueueSubmitCommands", "nvnQueuePresentTexture", "nvnQueueFlush", "nvnQueueFinish",
                                       "nvnMemoryPoolFlushMappedRange", "nvnBufferFlushMappedRange", "nvnTextureFlushTexels",
                                       "nvnTextureWriteTexels", "nvnTextureWriteTexelsStrided", "nvnProgramSetShaders",
                                       "nvnProgramSetShadersExt", "nvnSyncWait", "nvnQueueWaitSync"};
    for (size_t i = 0; i < sizeof sync / sizeof *sync; i++) if (!strcmp(n, sync[i])) k |= K_SYNC;
    if (!strcmp(n, "nvnMemoryPoolInitialize")) k |= K_POOL_INIT;
    if (!strcmp(n, "nvnMemoryPoolFinalize")) k |= K_POOL_FINI;
    if (!strcmp(n, "nvnCommandBufferAddCommandMemory")) k |= K_CMDMEM;
    if (!strcmp(n, "nvnQueuePresentTexture")) k |= K_PRESENT;
    if (!strcmp(n, "nvnProgramSetShaders")) k |= K_SHADERS16;
    if (!strcmp(n, "nvnProgramSetShadersExt")) k |= K_SHADERS24;
    if (!strcmp(n, "nvnCommandBufferUpdateUniformBuffer")) k |= K_UPDATE_UB;
    if (!strcmp(n, "nvnTextureWriteTexels") || !strcmp(n, "nvnTextureWriteTexelsStrided")) k |= K_WRITE_TEXELS;
    if (!strcmp(n, "nvnTextureBuilderSetFormat")) k |= K_SET_FORMAT;
    return k;
}

static void begin(const char *dir) {
    C.pid = getpid();
    const char *fr = setting("GFXHOST_CAPTURE_FRAMES"), *g = setting("GFXHOST_CAPTURE_GAME"), *nm = setting("GFXHOST_CAPTURE_NAME");
    const char *mode = setting("GFXHOST_CAPTURE_MODE"), *px = setting("GFXHOST_CAPTURE_PIXELS");
    unsigned long long a = 0, b = 0;
    if (fr && sscanf(fr, "%llu..%llu", &a, &b) < 2) b = a;
    if (b < a) b = a;
    C.first = a, C.last = b;
    snprintf(C.game, sizeof C.game, "%s", g && *g ? g : "unknown");
    if (nm && *nm) snprintf(C.name, sizeof C.name, "%s", nm);
    else snprintf(C.name, sizeof C.name, "%s-f%llu-%llu", C.game, a, b);
    C.window_mode = mode ? !strcmp(mode, "window") : a > 0;
    C.pools_on = !C.window_mode;
    C.pixels = px && atoi(px);
    if (gfxhost__n_procs > CAP_MAX_PROCS) {
        logf_(0, "[capture] %u entry points, the thunk table has %u (tools/capture/gen_thunks.py): not capturing\n",
              gfxhost__n_procs, CAP_MAX_PROCS);
        C.state = ST_OFF;
        return;
    }
    mkdir(dir, 0755);
    snprintf(C.path, sizeof C.path, "%s/%s.nvcap", dir, C.name);
    snprintf(C.mpath, sizeof C.mpath, "%s/%s.manifest.tsv", dir, C.name);
    if (!(C.w = gfxhost__capw_open(C.path))) {
        logf_(0, "[capture] cannot write %s: %s\n", C.path, strerror(errno));
        C.state = ST_OFF;
        return;
    }
    static const uint8_t zero[PAGE];
    C.zero_hash = gfxhost__cap_hash64(zero, PAGE) | 1;
    C.pres = calloc(b - a + 1, sizeof *C.pres);
    C.have = calloc(b - a + 1, 1);
    for (uint32_t i = 0; i < gfxhost__n_procs; i++) C.kind[i] = classify(gfxhost__procs[i].name);
    C.i_pool_get_mem = proc_index("nvnMemoryPoolBuilderGetMemory");
    C.i_pool_get_size = proc_index("nvnMemoryPoolBuilderGetSize");
    C.i_tex_storage = proc_index("nvnTextureGetStorageSize");
    // HEAD: what was captured and under which settings (the replayer applies the determinism ones)
    char *head = NULL;
    size_t hl = 0;
    FILE *h = open_memstream(&head, &hl);
    time_t now = time(NULL);
    char when[32];
    strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", gmtime(&now));
    fprintf(h, "game\t%s\nname\t%s\nframes\t%llu..%llu\nmode\t%s\ncreated\t%s\ncommit\t%s\ntranslator\t%s\nbuild\t%s\n",
            C.game, C.name, a, b, C.window_mode ? "window" : "full", when, GFXHOST_GIT_COMMIT, SHADER_TRANSLATOR_ID,
            gfxhost__build_id() ? gfxhost__build_id() : "");
#if defined(__aarch64__)
    fprintf(h, "arch\taarch64\n");
#elif defined(__x86_64__)
    fprintf(h, "arch\tx86_64\n");
#endif
    static const char *const knobs[] = {"NXGLUE_DEBUG_FEATURE:scale", "NXGLUE_DEBUG_FEATURE:render_thread", "NXGLUE_DEBUG_FEATURE:sync_shaders",
                                        "NXGLUE_DEBUG_TEST:sync_submit", "NXGLUE_DEBUG_FEATURE:sync_all", "NXGLUE_DEBUG_TEST:replay_window", "NXGLUE_DEBUG_TEST:scale",
                                        "NXGLUE_DEBUG_FEATURE:varying_compact", "NXGLUE_DEBUG_TUNE:compact_varyings"};  // (a forced row replays forced)
    for (size_t k = 0; k < sizeof knobs / sizeof *knobs; k++)
        if (setting(knobs[k])) fprintf(h, "setting\t%s=%s\n", knobs[k], setting(knobs[k]));
    for (uint32_t o = GFXHOST_OPT_RES_MODE; o <= GFXHOST_OPT_SCREEN_FILTER; o++)  // (the options the core reads; the AO setting is LAS Recomp's plugin's since M1b)
        fprintf(h, "option\t%u=%d\n", o, gfxhost__option(o));
    fclose(h);
    put_text(CAP_HEAD, head);
    free(head);
    // LAYT: a replayer whose view of a call differs refuses the file
    uint64_t nh = 0;
    for (uint32_t i = 0; i < gfxhost__n_procs; i++) nh ^= gfxhost__cap_hash64(gfxhost__procs[i].name, strlen(gfxhost__procs[i].name)) + i;
    char layt[256];
    snprintf(layt, sizeof layt, "capfmt\t%u\nargs\tnx=%d nv=%d vbytes=16 stack=%d\npage\t%d\nprocs\t%u %016llx\n",
             CAP_VERSION_MAJOR, CAP_NX, CAP_NV, CAP_STACK_MAX, PAGE, gfxhost__n_procs, (unsigned long long)nh);
    put_text(CAP_LAYT, layt);
    // NAME: the table (CALL.proc indexes it; the replayer maps by name)
    size_t nl = 4;
    for (uint32_t i = 0; i < gfxhost__n_procs; i++) nl += strlen(gfxhost__procs[i].name) + 1;
    char *names = malloc(nl), *p = names + 4;
    memcpy(names, &gfxhost__n_procs, 4);
    for (uint32_t i = 0; i < gfxhost__n_procs; i++) { size_t l = strlen(gfxhost__procs[i].name) + 1; memcpy(p, gfxhost__procs[i].name, l); p += l; }
    gfxhost__capw_chunk(C.w, CAP_NAME, names, nl, NULL, 0);
    free(names);
    // REGN: the port's heap (stage A: the only region the core uses); other pages are placed on demand
    if (gfxhost__heap.reserved_len) {
        CapRegion r = {gfxhost__heap.id, gfxhost__heap.kind, gfxhost__heap.flags, 0, gfxhost__heap.guest_base, gfxhost__heap.reserved_len,
                       gfxhost__heap.committed_len ? gfxhost__heap.committed_len : gfxhost__heap_size()};
        gfxhost__capw_chunk(C.w, CAP_REGN, &r, sizeof r, NULL, 0);
    }
    C.orig_call_guest = gfxhost__host.call_guest;
    gfxhost__host.call_guest = cap_call_guest;
    gfxhost__cap_image_sink(on_image, NULL, a, b);
    gfxhost__on_exit(at_exit);
    __atomic_store_n(&C.state, ST_RECORDING, __ATOMIC_RELEASE);
    logf_(2, "[capture] recording into %s: frames %llu..%llu, %s mode\n", C.path, a, b, C.window_mode ? "window" : "full");
}

GfxhostProc gfxhost__cap_wrap(uint32_t index, GfxhostProc fn) {
    if (__atomic_load_n(&C.state, __ATOMIC_ACQUIRE) == ST_UNDECIDED) {
        pthread_mutex_lock(&C.mu);
        if (C.state == ST_UNDECIDED) {
            const char *dir = setting("GFXHOST_CAPTURE");
            if (dir && *dir) begin(dir);
            else C.state = ST_OFF;
        }
        pthread_mutex_unlock(&C.mu);
    }
    int s = __atomic_load_n(&C.state, __ATOMIC_ACQUIRE);
    if (s == ST_OFF || index >= CAP_MAX_PROCS) return fn;
    C.real[index] = fn;
    return cap_thunks[index];
}
bool gfxhost__cap_recording(void) { return __atomic_load_n(&C.state, __ATOMIC_ACQUIRE) == ST_RECORDING; }
