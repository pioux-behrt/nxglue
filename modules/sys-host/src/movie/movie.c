// src/movie/movie.c: the SDK movie library on FFmpeg (include/syshost_movie.h): an Android MediaExtractor /
// MediaCodec-style API. One implementation from the 14 port copies of 11-20 (proposal
// proposals/sys-host/20261120-movie-hle-shared.md): the first port copy as base with the signal-outside-the-lock rule (a later copy
// 68bd34a, SavageWind PR #876), the in-flight count of the counting variant without its core-holding wait, the
// Buffer(size_t) storage free (a port), end of stream 0x2000, flush / drained decoders and malloc_trim (a port), direct
// members of the SDK 4 / 7 libraries (two ports), memory sources and every decoded sample format (a port), the
// game's allocator (a port), the RomFS image source (several ports). Per-game behaviour is profile values.
//
// Extractor slots: 2 SetDataSource(path) (new library; old library: profile MOVIE_EX_SLOT2), 3 (MOVIE_EX_SLOT3),
//   4 GetTrackCount(int*), 5 GetTrackConfiguration(int, MediaData*), 6 SelectTrack(int), 8 SeekTo(int64),
//   9 GetSampleTrackIndex(size_t*), 10 Read(Buffer*), 11 Advance(), 12 GetSampleTime(int64*),
//   14 GetCachedDuration (old) / GetBufferedRange (new; old with MOVIE_SLOT14=buffered), 15 SetDataSource(src, path).
// Decoder slots: 2 Configure(MediaData*), 3 RegisterClientEvents(EventType*[4]), 4 GetOutputFormat(MediaData*),
//   5 Start, 6 Stop, 7 Flush, 8 Reset, 9 AcquireInputBufferIndex(int*, int*), 10 GetInputBuffer(int, Buffer*),
//   11 SendInputBufferForDecode(int, int off, int size, int64 time, uint32 flags),
//   12 AcquireOutputBufferIndex(int*, int64*, uint32*, int*), 13 GetOutputBuffer(int, Buffer*),
//   14 (old: counts; new: GetOutputBufferSize), 15 ReleaseOutputBufferIndex(int), 18 GetOutputBufferFormat(int, MediaData*).
// Compiled once per FFmpeg major (movie_bk.h: the public calls here are syshost_movie_<call>_<major>, reached through
// the dispatcher movie_sel.c, which picks the FFmpeg and so the backend).
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "../front/nxglue_envbool.h"
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "../front/nxglue_debug.h"
#ifdef __GLIBC__
#include <malloc.h>
#endif

#include "syshost_movie.h"
#include "movie_ff.h"
#include "movie_hw.h"
#include "movie_zc.h"
#include "movie_tcman.h"
#include "movie_colour.h"
#define NXGLUE_PROFILE_IMPL
#include "../front/nxglue_profile.h"

#define MOVIE_EOS 4u
#define G(a) ((void *)(uintptr_t)(a))

// ------------------------------------------------------------------ host table, profile, locks
static SyshostMovieHost H;
static struct {
    int64_t eos_result;     // MOVIE_EOS_RESULT: the result of a sample call at the end of the stream (0x2000)
    bool nx30;              // MOVIE_BUFFER_LAYOUT=nx30: the game reads movie::Buffer inline (0x30-byte layout)
    bool copy_out;          // MOVIE_OUTPUT=copy: a game-provided output buffer gets the frame copied (tight NV12)
    bool ex_slot2_path;     // MOVIE_EX_SLOT2=path: old Extractor slot 2 is SetDataSource(path)
    bool ex_slot3_mem;      // MOVIE_EX_SLOT3=mem: old Extractor slot 3 is SetDataSource(data, size)
    bool slot14_buffered;   // MOVIE_SLOT14=buffered: old slot 14s are GetBufferedRange / GetOutputBufferSize
    bool out_size_real;     // MOVIE_OUT_SIZE=real: decoder slot 14 answers the real output size + alignment (none: 0, 0)
    bool game_alloc;        // MOVIE_GAME_ALLOC: decoder buffers from the game's allocator (it reads them on the GPU)
    int threads;            // MOVIE_DECODE_THREADS
    bool convert_cpu;       // MOVIE_CONVERT=cpu: texture-mode frames converted to RGBA on the CPU even with upload_nv12
    int colour;             // MOVIE_COLOUR (movie_colour.h): stream (default) / bt601 / stream-hd
    char hwdec[64];         // MOVIE_HWDEC (movie_hw.h): auto / off / a method list; for the start line only
    char skip[128];         // MOVIE_SKIP: a movie path containing this can be skipped with A / B / Plus
} P;
static pthread_once_t g_profile_once = PTHREAD_ONCE_INIT;
static SyshostMovieStats S;
static pthread_mutex_t g_stats_lock = PTHREAD_MUTEX_INITIALIZER;

static void mlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void mlog(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (H.log) H.log(H.ctx, line);
    else fprintf(stderr, "%s\n", line);
}
void syshost_movie__log(const char *fmt, ...) {   // (movie_ff.c, movie_hw.c)
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    mlog("%s", line);
}

// Every library lock goes through lk / ulk: t_locks is how many the calling thread holds (the invariant check).
static _Thread_local int t_locks;
static void lk(pthread_mutex_t *m) { pthread_mutex_lock(m); t_locks++; }
static void ulk(pthread_mutex_t *m) { t_locks--; pthread_mutex_unlock(m); }
static void stat_add(uint64_t *field, uint64_t n) { lk(&g_stats_lock); *field += n; ulk(&g_stats_lock); }

// env SYSHOST_MOVIE_<X>, env <prefix>_MOVIE_<X> (the profile's [port] prefix), profile [hos] MOVIE_<X>, the host's
static const char *setting(const char *x) {
    if (nxglue_debug_is_key(x)) return nxglue_debug_key(x);   // (developer lists)
    char name[96];
    snprintf(name, sizeof name, "SYSHOST_MOVIE_%s", x);
    const char *v = getenv(name);
    if (v && *v) return v;
    const char *pfx = nxglue_profile_get("port", "prefix");
    if (pfx && *pfx) {
        snprintf(name, sizeof name, "%s_MOVIE_%s", pfx, x);
        if ((v = getenv(name)) && *v) return v;
    }
    snprintf(name, sizeof name, "MOVIE_%s", x);
    if ((v = nxglue_profile_get("hos", name)) && *v) return v;
    if (H.setting) {
        snprintf(name, sizeof name, "SYSHOST_MOVIE_%s", x);
        if ((v = H.setting(H.ctx, name)) && *v) return v;
    }
    return NULL;
}
const char *syshost_movie__setting(const char *x) { return setting(x); }
// A port value (the game's movie library facts: BUFFER_LAYOUT, EOS_RESULT, EX_SLOT2, EX_SLOT3, GAME_ALLOC; owner 12-06
// no setenv to configure a library): the port profile [hos] MOVIE_<X>, then the port's compiled profile (the host's
// setting, core/rt NXRT_MOVIE_PROFILE); never the environment.
static const char *port_value(const char *x) {
    char name[96];
    const char *v;
    snprintf(name, sizeof name, "MOVIE_%s", x);
    if ((v = nxglue_profile_get("hos", name)) && *v) return v;
    if (H.setting) {
        snprintf(name, sizeof name, "SYSHOST_MOVIE_%s", x);
        if ((v = H.setting(H.ctx, name)) && *v) return v;
    }
    return NULL;
}
int syshost_movie__profile_use(const char *path) { nxglue_profile_set_tag("[movie]"); return nxglue_profile_use(path); }
// (movie_zc.h) the renderer's render node for a vaapi device, when zero-copy is on
const char *syshost_movie__zc_render_node(void) {
    if (!H.render_node || !syshost_movie__zc_enabled(&H)) return NULL;
    const char *s = H.render_node(H.ctx);
    return s && *s ? s : NULL;
}
static bool setting_is(const char *x, const char *word) { const char *v = setting(x); return v && !strcasecmp(v, word); }
static bool port_is(const char *x, const char *word) { const char *v = port_value(x); return v && !strcasecmp(v, word); }
static void profile_load(void) {
    nxglue_profile_set_tag("[movie]");
    const char *v = port_value("EOS_RESULT");
    P.eos_result = v ? strtoll(v, NULL, 0) : 0x2000;
    P.nx30 = port_is("BUFFER_LAYOUT", "nx30");
    P.copy_out = setting_is("OUTPUT", "copy");
    P.ex_slot2_path = port_is("EX_SLOT2", "path");
    P.ex_slot3_mem = port_is("EX_SLOT3", "mem");
    P.slot14_buffered = setting_is("SLOT14", "buffered");
    P.out_size_real = setting_is("OUT_SIZE", "real");
    P.game_alloc = nxglue_env_bool(port_value("GAME_ALLOC"), false);
    v = setting("NXGLUE_DEBUG_TEST:decode_threads");
    P.threads = v ? atoi(v) : 4;
    if (P.threads < 0 || P.threads > 16) P.threads = 4;
    P.convert_cpu = setting_is("NXGLUE_DEBUG_TEST:convert", "cpu");
    P.colour = setting_is("COLOUR", "bt601") ? MOVIE_COLOUR_OFF : setting_is("COLOUR", "stream-hd") ? MOVIE_COLOUR_HD : MOVIE_COLOUR_STREAM;
    v = setting("NXGLUE_DEBUG_TEST:hwdec");
    snprintf(P.hwdec, sizeof P.hwdec, "%s", v ? v : "auto");
    v = setting("SKIP");
    snprintf(P.skip, sizeof P.skip, "%s", v ? v : "");
    mlog("[movie] sys-host movie HLE v%d (FFmpeg %d backend): eos 0x%llx layout %s output %s ex-slot2 %s ex-slot3 %s slot14 %s out-size %s game-alloc %d "
         "threads %d convert %s colour %s hwdec %s skip '%s'", NXGLUE_ABI, MOVIE_BK - 54, (unsigned long long)P.eos_result, P.nx30 ? "nx30" : "opaque",
         P.copy_out ? "copy" : "pool", P.ex_slot2_path ? "path" : "log", P.ex_slot3_mem ? "mem" : "log",
         P.slot14_buffered ? "buffered" : "cached", P.out_size_real ? "real" : "none", P.game_alloc, P.threads, P.convert_cpu ? "cpu" : "gpu",
         P.colour == MOVIE_COLOUR_OFF ? "bt601" : P.colour == MOVIE_COLOUR_HD ? "stream-hd" : "stream", P.hwdec, P.skip);
}

// ---- guest calls: never with a library lock held (the invariant; counted when broken)
static uint64_t gcall(const SyshostMovieCall *k, uint64_t fn, const uint64_t *a, int n) {
    if (t_locks) {
        S.lock_violations++;   // (a bug of this file: logged, and the call still runs)
        mlog("[movie] BUG: a guest call with %d library lock(s) held", t_locks);
    }
    stat_add(&S.guest_calls, 1);
    if (!fn || !H.guest_call || !k) return 0;
    return H.guest_call(H.ctx, k->cpu, fn, a, n);
}
static uint64_t g_sym_signal, g_sym_clear;
static void guest_event(const SyshostMovieCall *k, uint64_t event, bool set) {
    if (!event) return;
    uint64_t *sym = set ? &g_sym_signal : &g_sym_clear;
    if (!*sym && H.guest_sym)
        *sym = H.guest_sym(H.ctx, set ? "_ZN2nn2os11SignalEventEPNS0_9EventTypeE" : "_ZN2nn2os10ClearEventEPNS0_9EventTypeE");
    gcall(k, *sym, &event, 1);
}

// ------------------------------------------------------------------ MediaData (8-byte handle)
typedef struct { char *key; char *sval; int64_t ival; bool is_str; } MdEntry;
typedef struct { MdEntry e[32]; int n; void *codecpar; } MediaData;

static MediaData *md(uint64_t guest) {
    MediaData **p = G(guest);
    if (!*p) *p = calloc(1, sizeof(MediaData));
    return *p;
}
static void md_clear(MediaData *m) {
    for (int i = 0; i < m->n; i++) { free(m->e[i].key); free(m->e[i].sval); }
    m->n = 0;
    m->codecpar = NULL;
}
static MdEntry *md_slot(MediaData *m, const char *k) {
    for (int i = 0; i < m->n; i++) if (!strcmp(m->e[i].key, k)) return &m->e[i];
    if (m->n == 32) return NULL;
    MdEntry *e = &m->e[m->n++];
    memset(e, 0, sizeof *e);
    e->key = strdup(k);
    return e;
}
static void md_set_int(MediaData *m, const char *k, int64_t v) { MdEntry *e = md_slot(m, k); if (e) { e->ival = v; e->is_str = false; } }
static void md_set_str(MediaData *m, const char *k, const char *v) {
    MdEntry *e = md_slot(m, k);
    if (e) { free(e->sval); e->sval = strdup(v); e->is_str = true; }
}
static const MdEntry *md_find(uint64_t self, uint64_t key, bool str) {
    MediaData *m = md(self);
    const char *k = G(key);
    for (int i = 0; k && i < m->n; i++)
        if (m->e[i].is_str == str && !strcmp(m->e[i].key, k)) return &m->e[i];
    static int nmiss;
    if (nmiss++ < 24) mlog("[movie] MediaData %s %s: absent", str ? "FindString" : "FindInt", k ? k : "(null)");
    return NULL;
}

static void e_md_ctor(uint64_t *x) { *(uint64_t *)G(x[0]) = (uint64_t)(uintptr_t)calloc(1, sizeof(MediaData)); }
static void e_md_copy(uint64_t *x) {
    MediaData *src = md(x[1]), *dst = calloc(1, sizeof(MediaData));
    for (int i = 0; i < src->n; i++) {
        dst->e[i].key = strdup(src->e[i].key);
        dst->e[i].sval = src->e[i].sval ? strdup(src->e[i].sval) : NULL;
        dst->e[i].ival = src->e[i].ival;
        dst->e[i].is_str = src->e[i].is_str;
    }
    dst->n = src->n;
    dst->codecpar = src->codecpar;
    *(uint64_t *)G(x[0]) = (uint64_t)(uintptr_t)dst;
}
static void e_md_dtor(uint64_t *x) {
    MediaData *m = *(MediaData **)G(x[0]);
    if (m) { md_clear(m); free(m); }
    *(uint64_t *)G(x[0]) = 0;
}
static void e_md_find(uint64_t *x, int bits) {
    const MdEntry *e = md_find(x[0], x[1], false);
    if (e && bits == 32) *(int32_t *)G(x[2]) = (int32_t)e->ival;
    if (e && bits == 64) *(int64_t *)G(x[2]) = e->ival;
    x[0] = e != NULL;
}
static void e_md_find_str(uint64_t *x) {
    const MdEntry *e = md_find(x[0], x[1], true);
    if (e) *(uint64_t *)G(x[2]) = (uint64_t)(uintptr_t)e->sval;
    x[0] = e != NULL;
}

// ------------------------------------------------------------------ Buffer
// Our view of a movie::Buffer. Libraries that import every accessor keep the object opaque: it holds MBuffer as it is
// (<= 0x40 bytes). A library read inline by the game (Base(), Data()) gets its real layout (profile
// MOVIE_BUFFER_LAYOUT=nx30, from its accessors): offset @0, size @4, int32 data @8, uint32 data @0xC, owns @0x10,
// capacity @0x18, int64 data @0x20, base @0x28 (0x30 bytes).
typedef struct {
    uint64_t base, capacity;
    int32_t offset, size;
    int64_t i64;
    uint32_t u32;
    int32_t i32;
} MBuffer;
_Static_assert(sizeof(MBuffer) <= 0x40, "movie::Buffer size");
typedef struct {
    int32_t offset, size, i32;
    uint32_t u32;
    uint8_t owns, _pad[7];
    uint64_t capacity;
    int64_t i64;
    uint64_t base;
} NxBuffer;
_Static_assert(sizeof(NxBuffer) == 0x30, "movie::Buffer nx30 layout");

static MBuffer buf_load(uint64_t g) {
    MBuffer b;
    if (!P.nx30) { memcpy(&b, G(g), sizeof b); return b; }
    const NxBuffer *n = G(g);
    b = (MBuffer){.base = n->base, .capacity = n->capacity, .offset = n->offset, .size = n->size, .i64 = n->i64,
                  .u32 = n->u32, .i32 = n->i32};
    return b;
}
static void buf_store(uint64_t g, const MBuffer *b) {
    if (!P.nx30) { memcpy(G(g), b, sizeof *b); return; }
    *(NxBuffer *)G(g) = (NxBuffer){.offset = b->offset, .size = b->size, .i32 = b->i32, .u32 = b->u32,
                                   .capacity = b->capacity, .i64 = b->i64, .base = b->base};
}

// The storage a movie::Buffer(size_t) allocates is the library's: freed with the last Buffer holding it (copies and
// assignments share it). Without this a game's per-frame output buffers leaked (one port: 3 MB a 1080p frame).
typedef struct { uint64_t base; int refs; size_t size; } OwnedBuf;
static OwnedBuf g_owned[256];
static pthread_mutex_t g_owned_lock = PTHREAD_MUTEX_INITIALIZER;
static void owned_ref(uint64_t base, int delta, size_t size) {  // size: a new allocation (delta 1)
    if (!base) return;
    void *drop = NULL;
    bool full = false;
    lk(&g_owned_lock);
    OwnedBuf *hit = NULL, *free_slot = NULL;
    for (int i = 0; i < 256 && !hit; i++) {
        if (g_owned[i].base == base) hit = &g_owned[i];
        else if (!g_owned[i].base && !free_slot) free_slot = &g_owned[i];
    }
    if (size && !hit && free_slot) {
        *free_slot = (OwnedBuf){base, 1, size};
        S.owned_bytes += size;
    } else if (size && !hit) {
        full = true;
    } else if (hit && (hit->refs += delta) <= 0) {
        S.owned_bytes -= hit->size;
        drop = G(hit->base);
        *hit = (OwnedBuf){0};
    }
    ulk(&g_owned_lock);
    free(drop);
    static int n;
    if (full && n++ < 4) mlog("[movie] more than 256 live library buffers: one is not freed");
}

static void e_buf(uint32_t id, uint64_t *x) {
    MBuffer b;
    switch (id) {
    case SYSHOST_MOVIE_BUF_CTOR: buf_store(x[0], &(MBuffer){0}); return;
    case SYSHOST_MOVIE_BUF_CTOR_EXT: buf_store(x[0], &(MBuffer){.base = x[1], .capacity = x[2], .size = (int32_t)x[2]}); return;
    case SYSHOST_MOVIE_BUF_CTOR_ALLOC: {
        uint64_t base = (uint64_t)(uintptr_t)calloc(1, x[1] + 64);
        owned_ref(base, 1, x[1] + 64);
        buf_store(x[0], &(MBuffer){.base = base, .capacity = x[1], .size = (int32_t)x[1]});
        return;
    }
    case SYSHOST_MOVIE_BUF_COPY: b = buf_load(x[1]); owned_ref(b.base, 1, 0); buf_store(x[0], &b); return;
    case SYSHOST_MOVIE_BUF_ASSIGN: {
        if (x[0] == x[1]) return;
        MBuffer old = buf_load(x[0]);
        b = buf_load(x[1]);
        owned_ref(b.base, 1, 0);
        owned_ref(old.base, -1, 0);
        buf_store(x[0], &b);
        return;
    }
    case SYSHOST_MOVIE_BUF_DTOR: b = buf_load(x[0]); owned_ref(b.base, -1, 0); b.base = 0; buf_store(x[0], &b); return;
    case SYSHOST_MOVIE_BUF_BASE: x[0] = buf_load(x[0]).base; return;
    // Data() const (SDK 11.4: a title reads its movie audio samples through it): the bytes in range, base + offset (as Android ABuffer::data)
    case SYSHOST_MOVIE_BUF_DATA: b = buf_load(x[0]); x[0] = b.base ? b.base + (uint64_t)(int64_t)b.offset : 0; return;
    case SYSHOST_MOVIE_BUF_SIZE: x[0] = (uint32_t)buf_load(x[0]).size; return;
    case SYSHOST_MOVIE_BUF_OFFSET: x[0] = (uint32_t)buf_load(x[0]).offset; return;
    case SYSHOST_MOVIE_BUF_CAPACITY: x[0] = buf_load(x[0]).capacity; return;
    case SYSHOST_MOVIE_BUF_GET_I64: x[0] = (uint64_t)buf_load(x[0]).i64; return;
    case SYSHOST_MOVIE_BUF_GET_U32: x[0] = buf_load(x[0]).u32; return;
    }
    b = buf_load(x[0]);
    switch (id) {
    case SYSHOST_MOVIE_BUF_SET_RANGE: b.offset = (int32_t)x[1], b.size = (int32_t)x[2]; break;
    case SYSHOST_MOVIE_BUF_SET_DATA: b.base = x[1], b.capacity = x[2]; break;
    case SYSHOST_MOVIE_BUF_SET_I64: b.i64 = (int64_t)x[1]; break;
    case SYSHOST_MOVIE_BUF_SET_U32: b.u32 = (uint32_t)x[1]; break;
    case SYSHOST_MOVIE_BUF_SET_I32: b.i32 = (int32_t)x[1]; break;
    }
    buf_store(x[0], &b);
}

// The game's allocator for the library's memory: SetAllocator(alloc(size, alignment, user), free, realloc, user).
static uint64_t g_alloc_fn, g_alloc_user;
static void e_set_allocator(uint64_t *x) {
    g_alloc_fn = x[0], g_alloc_user = x[3];
    if (P.game_alloc) mlog("[movie] game allocator %llx (decoder buffers come from it)", (unsigned long long)g_alloc_fn);
}

// movie::CreateVp9DecoderConfigurationData(int width, int height, int frame rate x 1000, MediaData *out) -> bool:
// a title that demuxes its own WebM (the Unity video player, SDK 14) fills the MediaData its VP9 Decoder::Configure
// takes. The codec parameters are ours: one per distinct size, kept for the run (a title configures a few).
static void e_vp9_config(uint64_t *x) {
    static struct { int w, h; AVCodecParameters *p; } pars[8];
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    int w = (int)(int32_t)x[0], h = (int)(int32_t)x[1], mfps = (int)(int32_t)x[2];
    MediaData *m = md(x[3]);
    md_clear(m);
    x[0] = 0;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || !syshost_movie__ff_load()) { mlog("[movie] VP9 configuration %dx%d refused", w, h); return; }
    AVCodecParameters *p = NULL;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < 8 && !p; i++) {
        if (pars[i].p && pars[i].w == w && pars[i].h == h) p = pars[i].p;
        else if (!pars[i].p && (pars[i].p = avcodec_parameters_alloc())) {
            p = pars[i].p, pars[i].w = w, pars[i].h = h;
            p->codec_type = AVMEDIA_TYPE_VIDEO, p->codec_id = AV_CODEC_ID_VP9, p->width = w, p->height = h;
        }
    }
    pthread_mutex_unlock(&lock);
    if (!p) { mlog("[movie] VP9 configuration %dx%d: no slot (8 sizes)", w, h); return; }
    m->codecpar = p;
    md_set_str(m, "mime", "video/x-vnd.on2.vp9");
    md_set_int(m, "width", w);
    md_set_int(m, "height", h);
    md_set_int(m, "frame-rate", mfps >= 1000 ? mfps / 1000 : 30);
    static int nlog;
    if (nlog++ < 8) mlog("[movie] VP9 configuration %dx%d at %d.%03d fps", w, h, mfps / 1000, mfps % 1000);
    x[0] = 1;
}

// ------------------------------------------------------------------ helpers
static uint64_t make_vtable(const uint32_t *entries, int n, const char *prefix) {
    uint64_t *t = H.alloc ? H.alloc(H.ctx, 64 * 8) : calloc(64, 8);
    char name[96];
    for (int i = 0; i < 64; i++) {
        snprintf(name, sizeof name, "<%s slot %d>", prefix, i);
        t[i] = H.make_fn ? H.make_fn(H.ctx, name, i < n ? entries[i] : SYSHOST_MOVIE_N_ENTRIES) : 0;
    }
    return (uint64_t)(uintptr_t)t;
}
static void *self_state(const uint64_t *x) { return G(((uint64_t *)G(x[0]))[1]); }

// ------------------------------------------------------------------ Extractor
// a file in the RomFS image (host romfs_read) or in guest memory, read by FFmpeg through AVIO
typedef struct Src { const uint8_t *mem; uint64_t base, size, pos; AVIOContext *io; } Src;

typedef struct {
    pthread_mutex_t lock;   // FFmpeg's demuxer is not thread-safe; the game reads audio and video from two threads
    AVFormatContext *fmt;
    int map[16], ntracks;   // exposed track -> stream
    uint64_t selected;      // bitmask of streams
    AVPacket *pkt;
    bool have_pkt, eof;
    bool skippable;         // profile MOVIE_SKIP: A / B / Plus end it
    Src *src;
    enum AVCodecID shown_id; // a transcoded copy (MOVIE_TRANSCODE_DIR): the original's video codec, told to the game
} Extractor;

static int src_read(void *opaque, uint8_t *buf, int n) {
    Src *m = opaque;
    if (m->pos >= m->size) return AVERROR_EOF;
    if ((uint64_t)n > m->size - m->pos) n = (int)(m->size - m->pos);
    if (m->mem) { memcpy(buf, m->mem + m->pos, (size_t)n); m->pos += (uint64_t)n; return n; }
    int64_t got = H.romfs_read ? H.romfs_read(H.ctx, buf, (uint64_t)n, m->base + m->pos) : -1;
    if (got < 0) return AVERROR(EIO);
    m->pos += (uint64_t)got;
    return got ? (int)got : AVERROR_EOF;
}
static int64_t src_seek(void *opaque, int64_t off, int whence) {
    Src *m = opaque;
    switch (whence & ~AVSEEK_FORCE) {
    case AVSEEK_SIZE: return (int64_t)m->size;
    case SEEK_SET: break;
    case SEEK_CUR: off += (int64_t)m->pos; break;
    case SEEK_END: off += (int64_t)m->size; break;
    default: return -1;
    }
    if (off < 0 || (uint64_t)off > m->size) return -1;
    return (int64_t)(m->pos = (uint64_t)off);
}
static Src *src_new(const uint8_t *mem, uint64_t base, uint64_t size) {
    if (!syshost_movie__ff_load()) return NULL;
    Src *m = calloc(1, sizeof *m);
    unsigned char *buf = av_malloc(1 << 16);
    if (m && buf) {
        m->mem = mem, m->base = base, m->size = size;
        m->io = avio_alloc_context(buf, 1 << 16, 0, m, src_read, NULL, src_seek);
    }
    if (!m || !m->io) { av_free(buf); free(m); return NULL; }
    return m;
}
// (after avformat_close_input: the format context does not own a custom AVIO context)
static void src_close(Src **pm) {
    Src *m = *pm;
    if (!m) return;
    av_freep(&m->io->buffer);
    avio_context_free(&m->io);
    free(m);
    *pm = NULL;
}
static void ex_close(Extractor *e) {
    if (e->fmt) avformat_close_input(&e->fmt);
    src_close(&e->src);
    if (e->pkt) av_packet_free(&e->pkt);
    e->have_pkt = e->eof = false;
    e->ntracks = 0;
    e->selected = 0;
}

static bool g_skip_held;           // ex_fill: A / B / Plus held at the last look
static double g_skip_pressed_at;   // when they were pressed (0 = not yet)

static void ex_fill(Extractor *e) {
    if (e->skippable && !e->eof && H.buttons) {
        // The game skips such a movie with Plus once it allows skipping; A and B press Plus for it. When the game
        // ignores Plus (a forced first viewing) and the movie still plays half a second after the press, jump to its
        // last half second so it ends the normal way (ending the stream outright makes the game restart it).
        uint64_t b = H.buttons(H.ctx);
        bool now = (b & ((1u << 0) | (1u << 1) | (1u << 10))) != 0;
        if (now && !g_skip_held) {
            mlog("[movie] skippable movie: A/B/+ -> Plus (skip)");
            if ((b & 3) && H.press_plus) H.press_plus(H.ctx);
            if (!g_skip_pressed_at) g_skip_pressed_at = av_gettime_relative() / 1e6;
        }
        g_skip_held = now;
        if (g_skip_pressed_at && av_gettime_relative() / 1e6 - g_skip_pressed_at > 0.5 && e->fmt->duration > 1000000) {
            g_skip_pressed_at = 0;
            if (av_seek_frame(e->fmt, -1, e->fmt->duration - 500000, AVSEEK_FLAG_BACKWARD) >= 0) {
                if (e->have_pkt) { av_packet_unref(e->pkt); e->have_pkt = false; }
                mlog("[movie] skippable movie: still playing -> seek to the end");
            }
            e->skippable = false;
        }
    }
    while (!e->have_pkt && !e->eof) {
        if (av_read_frame(e->fmt, e->pkt) < 0) { e->eof = true; break; }
        if (e->selected & (1ull << e->pkt->stream_index)) e->have_pkt = true;
        else av_packet_unref(e->pkt);
    }
}

// open e->fmt (e->src set = custom AVIO) and map the tracks; x[0] = 0 / 1
static void ex_open(uint64_t *x, Extractor *e, const char *label, const char *rel) {
    stat_add(&S.opens, 1);
    if (!syshost_movie__ff_load()) { mlog("[movie] cannot open %s: no FFmpeg", label); ex_close(e); x[0] = 1; return; }
    if (e->src) {
        if (!e->fmt) e->fmt = avformat_alloc_context();
        e->fmt->pb = e->src->io;
        e->fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    }
    if (avformat_open_input(&e->fmt, e->src ? NULL : label, NULL, NULL) < 0 || avformat_find_stream_info(e->fmt, NULL) < 0) {
        mlog("[movie] cannot open %s", label);
        ex_close(e);   // (a failed open has already freed fmt)
        x[0] = 1;
        return;
    }
    e->pkt = av_packet_alloc();
    e->ntracks = 0;
    e->skippable = rel && P.skip[0] && strstr(rel, P.skip);
    if (e->skippable) g_skip_pressed_at = 0;   // (an earlier press is not for this movie)
    bool audio = !H.movie_audio || H.movie_audio(H.ctx);   // (the player's Movie audio row, NXGLUE_MOVIE_AUDIO)
    for (unsigned i = 0; i < e->fmt->nb_streams && e->ntracks < 16; i++) {
        enum AVMediaType t = e->fmt->streams[i]->codecpar->codec_type;
        if (t == AVMEDIA_TYPE_VIDEO || (t == AVMEDIA_TYPE_AUDIO && audio)) e->map[e->ntracks++] = (int)i;
    }
    x[0] = 0;
}

// MOVIE_TRANSCODE_DIR (CONTRACTS 4.14.2): a copy of this movie transcoded at setup for this box, while the manifest's
// size and key still match the original (a RomFS-image source is keyed through romfs_read): host = the copy, tc = the
// original's codec (the game is told that one), e->src closed
static int64_t tc_src_read(void *u, void *dst, uint64_t n, uint64_t off) {
    const Src *m = u;
    return H.romfs_read ? H.romfs_read(H.ctx, dst, n, m->base + off) : -1;
}
static char tc_use_dir[1024];   // syshost_movie_transcode_use (the setup binder's cache folder)
void syshost_movie__tc_use(const char *dir) { snprintf(tc_use_dir, sizeof tc_use_dir, "%s", dir ? dir : ""); }
static void tc_lookup(Extractor *e, const char *rel, char *host, size_t hn, char *tc, size_t tn) {
    e->shown_id = AV_CODEC_ID_NONE;
    if (setting_is("TRANSCODE", "off")) return;
    const char *dir = setting("TRANSCODE_DIR");
    if (!dir || !*dir) dir = tc_use_dir;
    MovieTcEntry t;
    if (!dir || !*dir || !movie_tc_find(dir, rel, &t)) return;
    uint64_t size = 0, key = 0;
    if (e->src) size = e->src->size, key = movie_tc_key(tc_src_read, e->src, size);
    else if (!movie_tc_file_key(host, &size, &key)) return;
    if (size != t.size || key != t.key) {
        mlog("[movie] transcode: %s changed since its copy was made: the original", rel);
        return;
    }
    const AVCodecDescriptor *d = avcodec_descriptor_get_by_name(t.src);
    if (!d) return;
    src_close(&e->src);
    snprintf(host, hn, "%s/%s", dir, t.file);
    snprintf(tc, tn, "%s", t.src);
    e->shown_id = d->id;
}
// SetDataSource(src, const char *path) (path in x2): "rom:/region_common/movie/title.webm" -> <romfs_dir>/region_common/
// movie/title.webm, else the file in the RomFS image
static void ex_set_source(uint64_t *x, Extractor *e) {
    const char *path = G(x[2]);
    const char *rel = path && strstr(path, ":/") ? strstr(path, ":/") + 2 : path;
    while (rel && *rel == '/') rel++;
    char host[1024];
    snprintf(host, sizeof host, "%s/%s", H.romfs_dir ? H.romfs_dir : ".", rel ? rel : "");
    ex_close(e);
    struct stat sb;
    uint64_t start, size;
    if ((!H.romfs_dir || stat(host, &sb) != 0) && rel && H.romfs_find && H.romfs_find(H.ctx, rel, &start, &size) == 0 &&
        (e->src = src_new(NULL, start, size)))
        snprintf(host, sizeof host, "romfs:%s", rel);
    char tc[16] = "";
    if (rel) tc_lookup(e, rel, host, sizeof host, tc, sizeof tc);
    mlog("[movie] open %s -> %s%s%s%s", path ? path : "(null)", host, tc[0] ? " (transcoded from " : "", tc, tc[0] ? ")" : "");
    ex_open(x, e, host, rel);
}
// SetDataSource(const void *data, int size): a movie the game holds in its own memory (it keeps the bytes alive)
static void ex_set_source_mem(uint64_t *x, Extractor *e) {
    const uint8_t *p = G(x[1]);
    uint64_t n = (uint32_t)x[2];
    ex_close(e);
    static int nlog;
    if (nlog++ < 16) mlog("[movie] open memory %#llx, %llu bytes", (unsigned long long)x[1], (unsigned long long)n);
    if (!p || n < 16 || !(e->src = src_new(p, 0, n))) { x[0] = 1; return; }
    ex_open(x, e, "memory", NULL);
}

static void ex_get_track_config(uint64_t *x, Extractor *e) {
    int i = (int)x[1];
    MediaData *m = md(x[2]);
    md_clear(m);
    if (!e->fmt || i < 0 || i >= e->ntracks) { x[0] = 1; return; }
    AVStream *s = e->fmt->streams[e->map[i]];
    AVCodecParameters *p = s->codecpar;
    m->codecpar = p;
    if (p->codec_type == AVMEDIA_TYPE_VIDEO) {
        enum AVCodecID id = e->shown_id ? e->shown_id : p->codec_id;
        md_set_str(m, "mime", id == AV_CODEC_ID_VP9 ? "video/x-vnd.on2.vp9" :
                              id == AV_CODEC_ID_VP8 ? "video/x-vnd.on2.vp8" : "video/avc");
        md_set_int(m, "width", p->width);
        md_set_int(m, "height", p->height);
        int fps = s->avg_frame_rate.den ? s->avg_frame_rate.num / s->avg_frame_rate.den : 30;
        md_set_int(m, "frame-rate", fps ? fps : 30);
    } else {
        md_set_str(m, "mime", p->codec_id == AV_CODEC_ID_VORBIS ? "audio/vorbis" :
                              p->codec_id == AV_CODEC_ID_OPUS ? "audio/opus" : "audio/mp4a-latm");
        md_set_int(m, "sample-rate", p->sample_rate);
        md_set_int(m, "channel-count", p->ch_layout.nb_channels);
    }
    if (e->fmt->duration > 0) md_set_int(m, "durationUs", e->fmt->duration);
    x[0] = 0;
}

// No sample: P.eos_result at the end of the stream (the library's 0x2000: a player tests GetSampleTime for it, and
// with 1 an audio + video movie's end spun forever on its player thread), 1 = not yet.
static bool ex_sample(uint64_t *x, Extractor *e) {
    if (!e->fmt) { x[0] = 1; return false; }
    ex_fill(e);
    if (!e->have_pkt) { x[0] = e->eof ? (uint64_t)P.eos_result : 1; return false; }
    return true;
}

static void ex_call(uint32_t id, uint64_t *x, Extractor *e) {
    switch (id) {
    case SYSHOST_MOVIE_EX_DTOR: ex_close(e); x[0] = 0; return;
    case SYSHOST_MOVIE_EX_SRC: ex_set_source(x, e); return;
    case SYSHOST_MOVIE_EX_SRC_PATH: x[2] = x[1]; ex_set_source(x, e); return;   // (path first)
    case SYSHOST_MOVIE_EX_SRC_MEM: ex_set_source_mem(x, e); return;
    case SYSHOST_MOVIE_EX_TRACK_COUNT: *(int32_t *)G(x[1]) = e->fmt ? e->ntracks : 0; x[0] = 0; return;
    case SYSHOST_MOVIE_EX_TRACK_CONFIG: ex_get_track_config(x, e); return;
    case SYSHOST_MOVIE_EX_SELECT:
        if ((int)x[1] >= 0 && (int)x[1] < e->ntracks) e->selected |= 1ull << e->map[(int)x[1]];
        x[0] = 0;
        return;
    case SYSHOST_MOVIE_EX_SEEK:
        if (!e->fmt) { x[0] = 1; return; }
        if (e->have_pkt) { av_packet_unref(e->pkt); e->have_pkt = false; }
        e->eof = false;
        av_seek_frame(e->fmt, -1, (int64_t)x[1], AVSEEK_FLAG_BACKWARD);
        x[0] = 0;
        return;
    case SYSHOST_MOVIE_EX_SAMPLE_TRACK: {
        if (!ex_sample(x, e)) return;
        uint64_t t = 0;
        for (int i = 0; i < e->ntracks; i++) if (e->map[i] == e->pkt->stream_index) t = (uint64_t)i;
        *(uint64_t *)G(x[1]) = t;
        x[0] = 0;
        return;
    }
    case SYSHOST_MOVIE_EX_READ: {
        MBuffer b = buf_load(x[1]);
        if (!ex_sample(x, e)) return;
        uint32_t n = (uint32_t)e->pkt->size;
        if (n > b.capacity) {
            mlog("[movie] packet %u > buffer %llu", n, (unsigned long long)b.capacity);
            n = (uint32_t)b.capacity;
        }
        memcpy(G(b.base), e->pkt->data, n);
        b.offset = 0;
        b.size = (int32_t)n;
        buf_store(x[1], &b);
        x[0] = 0;
        return;
    }
    case SYSHOST_MOVIE_EX_ADVANCE:
        if (e->have_pkt) { av_packet_unref(e->pkt); e->have_pkt = false; }
        x[0] = 0;
        return;
    case SYSHOST_MOVIE_EX_SAMPLE_TIME: {
        if (!ex_sample(x, e)) return;
        AVStream *s = e->fmt->streams[e->pkt->stream_index];
        int64_t ts = e->pkt->pts != AV_NOPTS_VALUE ? e->pkt->pts : e->pkt->dts;
        *(int64_t *)G(x[1]) = av_rescale_q(ts, s->time_base, (AVRational){1, 1000000});
        x[0] = 0;
        return;
    }
    case SYSHOST_MOVIE_EX_CACHED_DURATION:   // GetCachedDuration(out1, int64 *durationUs): local files are all cached
        if (x[1]) *(int64_t *)G(x[1]) = 1;
        if (x[2]) *(int64_t *)G(x[2]) = e->fmt && e->fmt->duration > 0 ? e->fmt->duration : INT64_MAX / 4;
        x[0] = 0;
        return;
    case SYSHOST_MOVIE_EX_BUFFERED_RANGE:    // GetBufferedRange(int64 *start, int64 *end): all of it
        if (x[1]) *(int64_t *)G(x[1]) = 0;
        if (x[2]) *(int64_t *)G(x[2]) = e->fmt && e->fmt->duration > 0 ? e->fmt->duration : INT64_MAX / 4;
        x[0] = 0;
        return;
    }
}

// Movie objects of this boot (host side; a reboot mid-movie closes them): vtables live in the HLE heap.
static uint64_t g_ex_vt, g_ex_vt2, g_dec_vt, g_dec_vt2;
#define MAX_MOVIE_OBJS 32
static void *g_objs[2][MAX_MOVIE_OBJS];   // [0] Extractor, [1] Decoder
static pthread_mutex_t g_objs_lock = PTHREAD_MUTEX_INITIALIZER;
static void track(int kind, void *p, bool add) {
    lk(&g_objs_lock);
    for (int i = 0; i < MAX_MOVIE_OBJS; i++)
        if (g_objs[kind][i] == (add ? NULL : p)) { g_objs[kind][i] = add ? p : NULL; break; }
    ulk(&g_objs_lock);
}

static void ex_ctor(uint64_t *x, bool v2) {
    lk(&g_objs_lock);
    uint64_t *vt = v2 ? &g_ex_vt2 : &g_ex_vt;
    if (!*vt) {
        uint32_t s2 = v2 || P.ex_slot2_path ? SYSHOST_MOVIE_EX_SRC_PATH : SYSHOST_MOVIE_LOG_SLOT;
        uint32_t s3 = !v2 && P.ex_slot3_mem ? SYSHOST_MOVIE_EX_SRC_MEM : SYSHOST_MOVIE_LOG_SLOT;
        uint32_t s14 = v2 || P.slot14_buffered ? SYSHOST_MOVIE_EX_BUFFERED_RANGE : SYSHOST_MOVIE_EX_CACHED_DURATION;
        const uint32_t f[16] = {SYSHOST_MOVIE_EX_DTOR, SYSHOST_MOVIE_EX_DTOR, s2, s3, SYSHOST_MOVIE_EX_TRACK_COUNT,
                                SYSHOST_MOVIE_EX_TRACK_CONFIG, SYSHOST_MOVIE_EX_SELECT, SYSHOST_MOVIE_LOG_SLOT,
                                SYSHOST_MOVIE_EX_SEEK, SYSHOST_MOVIE_EX_SAMPLE_TRACK, SYSHOST_MOVIE_EX_READ,
                                SYSHOST_MOVIE_EX_ADVANCE, SYSHOST_MOVIE_EX_SAMPLE_TIME, SYSHOST_MOVIE_LOG_SLOT, s14,
                                SYSHOST_MOVIE_EX_SRC};
        *vt = make_vtable(f, 16, v2 ? "Extractor2" : "Extractor");
    }
    uint64_t vtv = *vt;
    ulk(&g_objs_lock);
    uint64_t *self = G(x[0]);
    Extractor *e = calloc(1, sizeof *e);
    pthread_mutex_init(&e->lock, NULL);
    self[0] = vtv;
    self[1] = (uint64_t)(uintptr_t)e;
    track(0, e, true);
}

// ------------------------------------------------------------------ Decoder
#define NIN 4
#define NOUT 6
#define NPENDING 16

typedef struct { int idx; int64_t time; uint32_t flags; } OutReady;

typedef struct {
    MovieVdec vd;           // the decoder seam (movie_hw.h): hardware first, software fallback; vd.ctx NULL = none
    bool open;
    AVFrame *frame;
    AVPacket *pkt;
    bool video;
    uint64_t events[4];     // input available, output available, format changed, error
    uint8_t *in_mem[NIN];
    uint32_t in_cap;
    bool in_busy[NIN];
    uint8_t *out_mem[NOUT];
    uint32_t out_cap, out_size[NOUT];
    uint32_t out_colour[NOUT];   // the frame's colour word (movie_colour.h), per output slot
    uint32_t colour_logged;      // the word last logged + 1 (0 = none yet)
    bool out_busy[NOUT];
    OutReady ready[NOUT];
    int nready;
    int width, height, stride, sample_rate, channels;
    struct SwsContext *sws;
    uint32_t sws_colour;           // the colour word d->sws converts with
    struct SwsContext *sws_nv12;   // (decoded formats other than YUV420P / NV12 -> NV12)
    uint64_t hw_seen, sw_seen, fb_seen;   // vd counters already added to the stats
    uint8_t *rgba;
    AVFrame *pending[NPENDING];
    // zero-copy (movie_zc.h): zc_on = the host offers present_dmabuf (the seam then hands out hardware frames, vd.keep_hw);
    // tex_seen = the game used a texture-mode output buffer; out_hw = a slot's hardware frame (not converted: presented
    // at GetOutputBuffer, or converted there by slot_nv12); zc_shown = it went into the texture
    bool zc_on, tex_seen;
    MovieZc zc;
    AVFrame *out_hw[NOUT];
    bool zc_shown[NOUT];
    int64_t pending_time[NPENDING];
    int npending;
    bool eos_pending;
    int64_t eos_time;
    bool drained;           // an end-of-stream packet went to FFmpeg: it takes no more until avcodec_flush_buffers
    bool stopped;           // Stop / destroyed: no more events (dec_stop)
    int signalling;         // dec_signal calls between their check and their guest call (under lock)
    pthread_cond_t sig_idle;
    pthread_mutex_t lock;
} Decoder;

// Input / output buffers live in guest-visible memory only a reboot frees: buffers of destroyed decoders are kept for
// the next movie (an attract loop replays its movie, ~37 MB of buffers per showing).
static struct { uint8_t *mem; uint32_t size; } g_pool[64];
static int g_npool;
static pthread_mutex_t g_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *buf_get(const SyshostMovieCall *k, uint32_t size) {
    lk(&g_pool_lock);
    for (int i = 0; i < g_npool; i++)
        if (g_pool[i].size == size) {
            uint8_t *m = g_pool[i].mem;
            g_pool[i] = g_pool[--g_npool];
            ulk(&g_pool_lock);
            return m;
        }
    ulk(&g_pool_lock);
    if (P.game_alloc && g_alloc_fn) {   // (profile MOVIE_GAME_ALLOC: the game reads them as GPU memory)
        uint64_t a[3] = {size, 0x1000, g_alloc_user};
        uint8_t *m = G(gcall(k, g_alloc_fn, a, 3));
        if (m) { memset(m, 0, size); return m; }
    }
    return H.alloc ? H.alloc(H.ctx, size) : calloc(1, size);
}
static void buf_put(uint8_t *m, uint32_t size) {
    if (!m) return;
    lk(&g_pool_lock);
    if (g_npool < 64) g_pool[g_npool].mem = m, g_pool[g_npool++].size = size;
    ulk(&g_pool_lock);
}

// Signal one of the game's decoder events unless the decoder was stopped. The guest call runs with NO lock held (the
// library invariant): a signaller that loses its core inside it would otherwise block every thread that wants d->lock
// while they hold their cores (one port: 1 fps on PanVK, the 250 ms core-gate escapes). The call is counted in
// d->signalling so a Stop can wait for it (with its core given back); a Stop that did not wait (no block hooks) is
// caught by the re-check after the call, which clears the event again.
static void dec_signal(const SyshostMovieCall *k, Decoder *d, int i) {
    lk(&d->lock);
    uint64_t ev = d->stopped ? 0 : d->events[i];
    if (ev) d->signalling++;
    ulk(&d->lock);
    if (!ev) return;
    guest_event(k, ev, true);
    lk(&d->lock);
    bool stopped = d->stopped;
    if (--d->signalling == 0) pthread_cond_broadcast(&d->sig_idle);
    ulk(&d->lock);
    if (stopped) { guest_event(k, ev, false); stat_add(&S.late_clears, 1); }
}

static void dec_configure(uint64_t *x, const SyshostMovieCall *k, Decoder *d) {
    MediaData *m = md(x[1]);
    AVCodecParameters *p = m->codecpar;
    if (!p) { mlog("[movie] Configure without codec parameters"); x[0] = 1; return; }
    MovieVdec vd;
    if (!syshost_movie__ff_load()) { x[0] = 1; return; }
    bool zc_on = p->codec_type == AVMEDIA_TYPE_VIDEO && syshost_movie__zc_enabled(&H);
    if (syshost_movie__vdec_open_ex(&vd, p, P.threads, NULL, zc_on ? MOVIE_ZC_EXTRA_HW : 0) < 0) {
        mlog("[movie] cannot open a decoder for %s", avcodec_get_name(p->codec_id));
        x[0] = 1;
        return;
    }
    bool video = p->codec_type == AVMEDIA_TYPE_VIDEO;
    int stride = (p->width + 255) & ~255;
    uint32_t in_cap = video ? 4u << 20 : 256u << 10;
    uint32_t out_cap = video ? (uint32_t)(stride * ((p->height + 15) & ~15) * 3 / 2) : 64u << 10;
    uint8_t *in[NIN], *out[NOUT];
    for (int i = 0; i < NIN; i++) in[i] = buf_get(k, in_cap);   // (no lock: buf_get may call the game's allocator)
    for (int i = 0; i < NOUT; i++) out[i] = buf_get(k, out_cap);
    lk(&d->lock);
    if (d->open) syshost_movie__vdec_close(&d->vd);   // (a second Configure)
    d->vd = vd;
    for (int i = 0; i < NOUT; i++) { if (d->out_hw[i]) av_frame_free(&d->out_hw[i]); d->zc_shown[i] = false; }
    d->zc_on = zc_on;
    d->vd.keep_hw = zc_on;
    memset(&d->zc, 0, sizeof d->zc);
    d->open = true;
    d->hw_seen = d->sw_seen = d->fb_seen = 0;
    if (!d->frame) d->frame = av_frame_alloc();
    if (!d->pkt) d->pkt = av_packet_alloc();
    if (d->vd.ctx) d->vd.ctx->opaque = &d->vd;   // (the seam's get_format finds its decoder here, not in the local)
    d->video = video;
    d->width = p->width, d->height = p->height, d->stride = stride;
    d->sample_rate = p->sample_rate;
    d->channels = p->ch_layout.nb_channels;
    d->in_cap = in_cap, d->out_cap = out_cap;
    memcpy(d->in_mem, in, sizeof in);
    memcpy(d->out_mem, out, sizeof out);
    ulk(&d->lock);
    mlog("[movie] decoder %s (%s) configured: %dx%d %d Hz %d ch", avcodec_get_name(p->codec_id), d->vd.method, d->width, d->height, d->sample_rate, d->channels);
    x[0] = 0;
}

static void dec_output_format(Decoder *d, MediaData *m, bool tight) {
    md_clear(m);
    if (d->video) {
        int y_stride = tight ? d->width : d->stride, uv_off = tight ? d->width * d->height : d->stride * ((d->height + 15) & ~15);
        md_set_str(m, "mime", "video/raw");
        md_set_int(m, "width", d->width);
        md_set_int(m, "height", d->height);
        md_set_int(m, "nv12-y-stride", y_stride);
        md_set_int(m, "nv12-y-offset", 0);
        md_set_int(m, "nv12-uv-offset", uv_off);
        md_set_int(m, "nv12-colorspace", 0);
        if (tight) {   // (the SDK 4 client's own buffers: NV12 packed tight)
            md_set_int(m, "stride", d->width);
            md_set_int(m, "slice-height", d->height);
            md_set_int(m, "nv12-uv-stride", d->width);
            md_set_int(m, "nv12-width", d->width);
            md_set_int(m, "nv12-height", d->height);
        }
    } else {
        md_set_str(m, "mime", "audio/raw");
        md_set_int(m, "sample-rate", d->sample_rate);
        md_set_int(m, "channel-count", d->channels);
    }
}

// Stop. A player stops both decoders, deletes them, nulls its pointers and only then tells its decoder thread to
// exit: an event of ours still set by then wakes that thread into a virtual call through the null decoder. A stopped
// hardware decoder signals nothing: stop signalling, let signals in flight land, then clear what is set. The wait for
// a signal in flight gives the core back first (block_begin): the signaller may be waiting for a core.
static void dec_stop(const SyshostMovieCall *k, Decoder *d) {
    lk(&d->lock);
    bool first = !d->stopped;
    d->stopped = true;
    uint64_t ev[4];
    memcpy(ev, d->events, sizeof ev);
    bool wait = d->signalling > 0 && H.block_begin && H.block_end;
    ulk(&d->lock);
    if (wait) {
        stat_add(&S.stop_waits, 1);
        H.block_begin(H.ctx);
        lk(&d->lock);
        while (d->signalling) pthread_cond_wait(&d->sig_idle, &d->lock);
        ulk(&d->lock);
        H.block_end(H.ctx);
    }
    if (first) {
        mlog("[movie] decoder %s stopped", d->video ? "video" : "audio");
        for (int i = 0; i < 4; i++) guest_event(k, ev[i], false);
    }
}

static void movie_stats_line(const char *tag) {
    SyshostMovieStats s = {.size = sizeof(SyshostMovieStats)};
    syshost_movie_stats(&s);
    mlog("[movie] %sacq_in %llu send %llu frames %llu acq_out %llu get_out %llu rel_out %llu flush %llu opens %llu "
         "library buffers %llu KB stop waits %llu late clears %llu tex gpu %llu cpu %llu video frames hw %llu sw %llu hw fallbacks %llu zero-copy %llu (fallbacks %llu)", tag, (unsigned long long)s.acq_in,
         (unsigned long long)s.sends, (unsigned long long)s.frames, (unsigned long long)s.acq_out,
         (unsigned long long)s.get_out, (unsigned long long)s.rel_out, (unsigned long long)s.flushes,
         (unsigned long long)s.opens, (unsigned long long)(s.owned_bytes >> 10), (unsigned long long)s.stop_waits,
         (unsigned long long)s.late_clears, (unsigned long long)s.tex_gpu, (unsigned long long)s.tex_cpu,
         (unsigned long long)s.hw_frames, (unsigned long long)s.sw_frames, (unsigned long long)s.hw_fallbacks, (unsigned long long)s.zc_frames, (unsigned long long)s.zc_fallbacks);
}

// (int *index, int *remaining). Without a buffer, remaining = 0 too: a player loops while remaining > 0 and sets it
// to 0 only before its first call. After end of stream no input until a Flush (as MediaCodec): a player fed EOS
// inputs in a busy loop once its movies ended.
static void dec_acquire_input(uint64_t *x, Decoder *d) {
    stat_add(&S.acq_in, 1);
    if (x[2]) *(int32_t *)G(x[2]) = 0;
    lk(&d->lock);
    int out_free = 0;
    for (int i = 0; i < NOUT; i++) if (!d->out_busy[i]) out_free++;
    if (d->drained || out_free < 2 || d->npending) { ulk(&d->lock); x[0] = 1; return; }   // (backpressure)
    int idx = -1, free_n = 0;
    for (int i = 0; i < NIN; i++)
        if (!d->in_busy[i]) { if (idx < 0) idx = i; else free_n++; }
    if (idx >= 0) d->in_busy[idx] = true;
    ulk(&d->lock);
    if (idx < 0) { x[0] = 1; return; }
    *(int32_t *)G(x[1]) = idx;
    if (x[2]) *(int32_t *)G(x[2]) = free_n;
    x[0] = 0;
}

// a frame zero-copy may take (caller holds d->lock): texture mode seen, zero-copy not off, a hardware frame (movie_zc.h)
static bool zc_keep(const Decoder *d, const AVFrame *f) {
    return d->zc_on && d->tex_seen && d->zc.state >= 0 && syshost_movie__zc_frame_ok(f);
}

// a decoded frame into a free output slot (NULL frame + MOVIE_EOS: the end marker); caller holds d->lock
static bool emit_frame(Decoder *d, AVFrame *f, int64_t time, uint32_t flags) {
    int slot = -1;
    for (int i = 0; i < NOUT; i++) if (!d->out_busy[i]) { slot = i; break; }
    if (slot < 0) return false;
    uint8_t *o = d->out_mem[slot];
    uint32_t size = 0;
    if (flags & MOVIE_EOS) {
        size = 0;
    } else if (d->video) {
        int h = d->height, w = d->width, uv_off = d->stride * ((h + 15) & ~15);
        if (zc_keep(d, f) && (d->out_hw[slot] = av_frame_clone(f)) != NULL) {
            d->zc_shown[slot] = false;   // (a hardware frame kept: presented or converted at GetOutputBuffer)
        } else if (f->hw_frames_ctx && syshost_movie__vdec_download(&d->vd, f) < 0) {
            static int nfail;
            if (nfail++ < 4) mlog("[movie] a hardware frame could not be downloaded");
        } else if (syshost_movie__frame_nv12(f, o, d->stride, w, h, uv_off, &d->sws_nv12) < 0) {
            static int nbad;
            if (nbad++ < 4) mlog("[movie] cannot convert a %s frame to NV12", av_get_pix_fmt_name((enum AVPixelFormat)f->format) ?
                                 av_get_pix_fmt_name((enum AVPixelFormat)f->format) : "?");
        }
        size = (uint32_t)(uv_off + d->stride * (h / 2));
    } else {
        // decoded samples (planar or interleaved float / s16) -> interleaved s16. FFmpeg reorders Vorbis 5.1 to
        // FL FR FC LFE BL BR; the game expects Vorbis order (FL FC FR BL BR LFE) and reorders itself.
        int ch = f->ch_layout.nb_channels, n = f->nb_samples;
        int16_t *out = (int16_t *)o;
        if (ch <= 0) ch = 1;
        if ((uint32_t)(n * ch * 2) > d->out_cap) n = (int)(d->out_cap / (uint32_t)(ch * 2));
        static const int vorbis51[6] = {0, 2, 1, 4, 5, 3};
        bool native = ch == 6 && d->vd.par && d->vd.par->codec_id == AV_CODEC_ID_VORBIS;
        for (int i = 0; i < n; i++)
            for (int c = 0; c < ch; c++) {
                int src = native ? vorbis51[c] : c;
                float s;
                switch (f->format) {
                case AV_SAMPLE_FMT_FLTP: s = ((const float *)f->data[src])[i]; break;
                case AV_SAMPLE_FMT_FLT: s = ((const float *)f->data[0])[i * ch + src]; break;
                case AV_SAMPLE_FMT_S16P: s = ((const int16_t *)f->data[src])[i] / 32768.0f; break;
                case AV_SAMPLE_FMT_S16: s = ((const int16_t *)f->data[0])[i * ch + src] / 32768.0f; break;
                default: s = 0.0f; break;
                }
                if (s > 1.0f) s = 1.0f;
                if (s < -1.0f) s = -1.0f;
                out[i * ch + c] = (int16_t)(s * 32767.0f);
            }
        size = (uint32_t)(n * ch * 2);
    }
    d->out_busy[slot] = true;
    d->out_size[slot] = size;
    if (d->video && !(flags & MOVIE_EOS)) {
        // the stream's colour description: the frame's, else the decoder's, else the container's (CONTRACTS 4.14 v3)
        const AVCodecContext *c = d->vd.ctx;
        const AVCodecParameters *par = d->vd.par;
        int spc[3] = {f->colorspace, c ? c->colorspace : 2, par ? par->color_space : 2};
        int rg[3] = {f->color_range, c ? c->color_range : 0, par ? par->color_range : 0};
        uint32_t cw = movie_colour_word(P.colour, spc, rg, d->height);
        d->out_colour[slot] = cw;
        if (d->colour_logged != cw + 1) {
            mlog("[movie] video colour %s (stream: matrix %d range %d, decoder %d %d, container %d %d)%s",
                 movie_colour_name(cw), spc[0], rg[0], spc[1], rg[1], spc[2], rg[2], P.colour == MOVIE_COLOUR_OFF ? " (MOVIE_COLOUR=bt601)" : "");
            d->colour_logged = cw + 1;
        }
    }
    d->ready[d->nready++] = (OutReady){slot, time, flags};
    return true;
}

// queued frames (and a pending end-of-stream marker) into free output slots; caller holds d->lock
static bool flush_pending(Decoder *d) {
    bool any = false;
    while (d->npending && emit_frame(d, d->pending[0], d->pending_time[0], 0)) {
        av_frame_free(&d->pending[0]);
        memmove(d->pending, d->pending + 1, (size_t)(d->npending - 1) * sizeof d->pending[0]);
        memmove(d->pending_time, d->pending_time + 1, (size_t)(d->npending - 1) * sizeof d->pending_time[0]);
        d->npending--;
        any = true;
    }
    if (!d->npending && d->eos_pending && emit_frame(d, NULL, d->eos_time, MOVIE_EOS)) {
        d->eos_pending = false;
        any = true;
    }
    return any;
}

static void dec_send_input(uint64_t *x, const SyshostMovieCall *k, Decoder *d) {
    stat_add(&S.sends, 1);
    int idx = (int)x[1], off = (int)x[2], size = (int)x[3];
    int64_t time = (int64_t)x[4];
    uint32_t flags = (uint32_t)x[5];
    uint64_t frames = 0;
    lk(&d->lock);
    if (d->open && size > 0 && idx >= 0 && idx < NIN) {
        if (d->drained) {   // data after end of stream with no Flush (a looping player seeks back and feeds on)
            syshost_movie__vdec_flush(&d->vd);
            d->drained = false;
        }
        av_packet_unref(d->pkt);
        d->pkt->data = d->in_mem[idx] + off;
        d->pkt->size = size;
        d->pkt->pts = time;
        syshost_movie__vdec_send(&d->vd, d->pkt);
    }
    if (d->open && (flags & MOVIE_EOS)) syshost_movie__vdec_send(&d->vd, NULL), d->drained = true;
    bool produced = false;
    while (d->open && syshost_movie__vdec_receive(&d->vd, d->frame) == 0) {
        // (zero-copy on: a hardware frame it will not take, or one that waits in the queue, is downloaded here, as
        // vdec_receive does with zero-copy off; a failed download goes on in software and drops the frame)
        if (d->frame->hw_frames_ctx && (d->npending || !zc_keep(d, d->frame)) && syshost_movie__vdec_download(&d->vd, d->frame) < 0)
            continue;
        int64_t t = d->frame->pts != AV_NOPTS_VALUE ? d->frame->pts : time;
        if (d->npending || !emit_frame(d, d->frame, t, 0)) {   // (keep order: behind anything pending)
            if (d->frame->hw_frames_ctx && syshost_movie__vdec_download(&d->vd, d->frame) < 0) continue;
            if (d->npending < NPENDING) {
                d->pending[d->npending] = syshost_movie__vdec_keep(&d->vd, d->frame);   // (a map is copied)
                d->pending_time[d->npending++] = t;
            } else {
                static int nfull;
                if (nfull++ < 8) mlog("[movie] output queue full, dropping a frame");
            }
        }
        frames++;
        produced = true;
    }
    if (flags & MOVIE_EOS) { d->eos_pending = true; d->eos_time = time; }
    produced |= flush_pending(d);
    if (idx >= 0 && idx < NIN) d->in_busy[idx] = false;
    uint64_t dhw = d->vd.hw_frames - d->hw_seen, dsw = d->vd.sw_frames - d->sw_seen, dfb = d->vd.fallbacks - d->fb_seen;
    d->hw_seen = d->vd.hw_frames, d->sw_seen = d->vd.sw_frames, d->fb_seen = d->vd.fallbacks;
    bool video = d->video;
    ulk(&d->lock);
    if (video && (dhw || dsw || dfb)) {
        lk(&g_stats_lock);
        S.hw_frames += dhw, S.sw_frames += dsw, S.hw_fallbacks += dfb;
        ulk(&g_stats_lock);
    }
    if (frames) {
        lk(&g_stats_lock);
        uint64_t before = S.frames;
        S.frames += frames;
        bool line = before / 1200 != S.frames / 1200;   // (one line per 1200 frames)
        ulk(&g_stats_lock);
        if (line) movie_stats_line("");
    }
    dec_signal(k, d, 0);
    if (produced) dec_signal(k, d, 1);
    x[0] = 0;
}

static void dec_acquire_output(uint64_t *x, Decoder *d) {
    stat_add(&S.acq_out, 1);
    lk(&d->lock);
    if (!d->nready) { ulk(&d->lock); x[0] = 1; return; }
    OutReady r = d->ready[0];
    memmove(d->ready, d->ready + 1, (size_t)--d->nready * sizeof *d->ready);
    int remaining = d->nready;
    ulk(&d->lock);
    *(int32_t *)G(x[1]) = r.idx;
    if (x[2]) *(int64_t *)G(x[2]) = r.time;
    if (x[3]) *(uint32_t *)G(x[3]) = r.flags;
    if (x[4]) *(int32_t *)G(x[4]) = remaining;
    x[0] = 0;
}

// the frame in slot i packed tight (Y width x height, then UV width x height / 2) at dst; bytes written (0 = none)
static size_t copy_tight(Decoder *d, int i, uint8_t *dst, uint64_t cap) {
    int w = d->width, h = d->height, uv_off = d->stride * ((h + 15) & ~15);
    size_t need = (size_t)w * h + (size_t)w * (h / 2);
    const uint8_t *src = d->out_mem[i];
    if (!d->out_size[i] || !dst || !src || cap < need) return 0;
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * w, src + (size_t)y * d->stride, (size_t)w);
    for (int y = 0; y < h / 2; y++) memcpy(dst + (size_t)w * h + (size_t)y * w, src + uv_off + (size_t)y * d->stride, (size_t)w);
    return need;
}

// slot i's kept hardware frame (zero-copy) into its NV12 bytes, for a reader that does not take dma-bufs
static void slot_nv12(Decoder *d, int i) {
    lk(&d->lock);
    AVFrame *f = d->out_hw[i];
    d->out_hw[i] = NULL;
    if (f) {
        int h = d->height, w = d->width, uv_off = d->stride * ((h + 15) & ~15);
        if (syshost_movie__vdec_download(&d->vd, f) == 0)
            syshost_movie__frame_nv12(f, d->out_mem[i], d->stride, w, h, uv_off, &d->sws_nv12);
        av_frame_free(&f);
    }
    ulk(&d->lock);
}

static void dec_get_output_buffer(uint64_t *x, Decoder *d) {
    stat_add(&S.get_out, 1);
    int i = (int)x[1];
    MBuffer b = buf_load(x[2]);
    if (i < 0 || i >= NOUT) { x[0] = 1; return; }
    if (d->video && b.base && b.capacity == 8) {
        // texture output mode: the buffer points at the game's NVNtexture; write RGBA into it
        uint64_t tex = *(uint64_t *)G(b.base);
        int w = d->width, h = d->height;
        d->tex_seen = true;   // (zero-copy may take the next frames)
        if (d->out_hw[i]) {
            if (d->zc_shown[i]) { x[0] = 0; return; }   // (already in the texture)
            if (syshost_movie__zc_present(&d->zc, &H, tex, d->out_hw[i], (uint32_t)w, (uint32_t)h, d->vd.method) == 0) {
                d->zc_shown[i] = true;
                stat_add(&S.zc_frames, 1);
                x[0] = 0;
                return;
            }
            stat_add(&S.zc_fallbacks, 1);
            slot_nv12(d, i);   // (this frame the old way: downloaded, converted, uploaded)
        }
        // The NV12 planes to the host, which converts them on the GPU: half the bytes of RGBA and no swscale pass.
        // A 1080p frame cost the game thread most of a frame on mid-range CPUs (idea from LASRecomp b09f34f, MIT:
        // "decoded frames are converted to RGBA on the GPU").
        uint32_t uv_off = (uint32_t)(d->stride * ((h + 15) & ~15));
        uint32_t cw = d->out_colour[i];
        // (version 3) the colour word with the planes; a host without upload_nv12_cs converts every frame as BT.601
        // limited, as before (its own choice: the library does not move those frames to the CPU path)
        int took = 0;
        if (!P.convert_cpu && H.upload_nv12_cs)
            took = H.upload_nv12_cs(H.ctx, tex, d->out_mem[i], (uint32_t)w, (uint32_t)h, (uint32_t)d->stride, uv_off, cw);
        else if (!P.convert_cpu && H.upload_nv12)
            took = H.upload_nv12(H.ctx, tex, d->out_mem[i], (uint32_t)w, (uint32_t)h, (uint32_t)d->stride, uv_off);
        if (took) {
            stat_add(&S.tex_gpu, 1);
            x[0] = 0;
            return;
        }
        stat_add(&S.tex_cpu, 1);
        if (!d->sws) d->sws = sws_getContext(w, h, AV_PIX_FMT_NV12, w, h, AV_PIX_FMT_RGBA, MOVIE_COLOUR_SWS_FLAGS, NULL, NULL, NULL), d->sws_colour = 0;
        if (d->sws && d->sws_colour != cw && movie_colour_sws(d->sws, cw) == 0) d->sws_colour = cw;
        if (!d->rgba) d->rgba = malloc((size_t)w * h * 4);
        const uint8_t *src[2] = {d->out_mem[i], d->out_mem[i] + uv_off};
        int src_stride[2] = {d->stride, d->stride};
        uint8_t *dst[1] = {d->rgba};
        int dst_stride[1] = {w * 4};
        if (d->sws && d->rgba) {
            sws_scale(d->sws, src, src_stride, 0, h, dst, dst_stride);
            if (H.upload_rgba) H.upload_rgba(H.ctx, tex, d->rgba, (uint32_t)w, (uint32_t)h, (uint32_t)w * 4);
        }
        x[0] = 0;
        return;
    }
    if (d->out_hw[i]) slot_nv12(d, i);   // (a buffer reader: the bytes)
    size_t need = (size_t)d->width * d->height * 3 / 2;
    if (P.copy_out && d->video && b.base && (P.nx30 || b.capacity >= need)) {
        // the game points the buffer at its own (GPU) memory and draws from it: copy the frame there
        size_t n = copy_tight(d, i, (uint8_t *)G(b.base + (uint64_t)b.offset), b.capacity);
        b.size = (int32_t)n;
        buf_store(x[2], &b);
        x[0] = 0;
        return;
    }
    buf_store(x[2], &(MBuffer){.base = (uint64_t)(uintptr_t)d->out_mem[i], .capacity = d->out_cap,
                               .size = (int32_t)d->out_size[i]});
    x[0] = 0;
}

// SDK 4 GetOutputBuffer(int index, Buffer *, MediaData *): the client owns its buffers; copy and describe the frame
static void dec_copy_output(uint64_t *x, Decoder *d) {
    stat_add(&S.get_out, 1);
    int i = (int)x[1];
    if (i < 0 || i >= NOUT || !x[2]) { x[0] = 1; return; }
    if (x[3]) dec_output_format(d, md(x[3]), true);
    MBuffer b = buf_load(x[2]);
    size_t n;
    if (d->video) {
        if (d->out_hw[i]) slot_nv12(d, i);
        n = copy_tight(d, i, G(b.base), b.capacity);
        static int nlog;
        if (!n && d->out_size[i] && nlog++ < 4) mlog("[movie] output buffer %llu bytes: too small for the frame", (unsigned long long)b.capacity);
    } else {
        n = d->out_size[i] > b.capacity ? (size_t)b.capacity : d->out_size[i];
        if (n && b.base && d->out_mem[i]) memcpy(G(b.base), d->out_mem[i], n);
    }
    b.offset = 0;
    b.size = (int32_t)n;
    buf_store(x[2], &b);
    x[0] = 0;
}

static void dec_release_output(uint64_t *x, const SyshostMovieCall *k, Decoder *d) {
    stat_add(&S.rel_out, 1);
    dec_signal(k, d, 0);   // input may be accepted again
    int i = (int)x[1];
    lk(&d->lock);
    if (i >= 0 && i < NOUT) {
        d->out_busy[i] = false;
        if (d->out_hw[i]) av_frame_free(&d->out_hw[i]);   // (zero-copy: the renderer holds its own reference)
        d->zc_shown[i] = false;
    }
    bool produced = flush_pending(d);
    ulk(&d->lock);
    if (produced) dec_signal(k, d, 1);
    x[0] = 0;
}

// Flush / Reset (slots 7, 8): MediaCodec-style, every buffer goes back to the decoder and FFmpeg starts over, so a
// player that seeks back to loop gets frames again
static void dec_flush(const SyshostMovieCall *k, Decoder *d) {
    stat_add(&S.flushes, 1);
    lk(&d->lock);
    if (d->open) syshost_movie__vdec_flush(&d->vd);
    d->drained = d->eos_pending = false;
    for (int i = 0; i < d->npending; i++) av_frame_free(&d->pending[i]);
    d->npending = d->nready = 0;
    for (int i = 0; i < NIN; i++) d->in_busy[i] = false;
    for (int i = 0; i < NOUT; i++) {
        d->out_busy[i] = false;
        if (d->out_hw[i]) av_frame_free(&d->out_hw[i]);
        d->zc_shown[i] = false;
    }
    ulk(&d->lock);
    dec_signal(k, d, 0);
}

static void dec_dtor(const SyshostMovieCall *k, Decoder *d) {
    dec_stop(k, d);
    lk(&d->lock);
    if (d->open) syshost_movie__vdec_close(&d->vd), d->open = false;
    for (int i = 0; i < NIN; i++) buf_put(d->in_mem[i], d->in_cap), d->in_mem[i] = NULL;
    for (int i = 0; i < NOUT; i++) buf_put(d->out_mem[i], d->out_cap), d->out_mem[i] = NULL;
    for (int i = 0; i < NOUT; i++) if (d->out_hw[i]) av_frame_free(&d->out_hw[i]);
    for (int i = 0; i < d->npending; i++) av_frame_free(&d->pending[i]);
    d->npending = d->nready = 0;
    if (d->frame) av_frame_free(&d->frame);   // (NULL: never configured, FFmpeg maybe never loaded)
    if (d->pkt) av_packet_free(&d->pkt);
    if (d->sws) sws_freeContext(d->sws), d->sws = NULL;
    if (d->sws_nv12) sws_freeContext(d->sws_nv12), d->sws_nv12 = NULL;
    free(d->rgba), d->rgba = NULL;
    ulk(&d->lock);
    track(1, d, false);   // (d itself stays: the game's object may still point at it)
#ifdef __GLIBC__
    malloc_trim(0);   // FFmpeg's frame threads free into per-thread arenas that keep the memory (~20 MB a showing)
#endif
}

static void dec_ctor(uint64_t *x, bool v2) {
    lk(&g_objs_lock);
    uint64_t *vt = v2 ? &g_dec_vt2 : &g_dec_vt;
    if (!*vt) {
        uint32_t s14 = v2 || P.slot14_buffered ? SYSHOST_MOVIE_DEC_OUT_SIZE : SYSHOST_MOVIE_DEC_COUNTS;
        const uint32_t f[19] = {SYSHOST_MOVIE_DEC_DTOR, SYSHOST_MOVIE_DEC_DTOR, SYSHOST_MOVIE_DEC_CONFIGURE,
                                SYSHOST_MOVIE_DEC_REGISTER, SYSHOST_MOVIE_DEC_OUT_FORMAT, SYSHOST_MOVIE_DEC_START,
                                SYSHOST_MOVIE_DEC_STOP, SYSHOST_MOVIE_DEC_FLUSH, SYSHOST_MOVIE_DEC_FLUSH,
                                SYSHOST_MOVIE_DEC_ACQ_IN, SYSHOST_MOVIE_DEC_GET_IN, SYSHOST_MOVIE_DEC_SEND,
                                SYSHOST_MOVIE_DEC_ACQ_OUT, SYSHOST_MOVIE_DEC_GET_OUT, s14, SYSHOST_MOVIE_DEC_RELEASE,
                                SYSHOST_MOVIE_OK, SYSHOST_MOVIE_LOG_SLOT, SYSHOST_MOVIE_DEC_OUT_BUF_FORMAT};
        *vt = make_vtable(f, 19, v2 ? "Decoder2" : "Decoder");
    }
    uint64_t vtv = *vt;
    ulk(&g_objs_lock);
    uint64_t *self = G(x[0]);
    Decoder *d = calloc(1, sizeof *d);
    pthread_mutex_init(&d->lock, NULL);
    pthread_cond_init(&d->sig_idle, NULL);
    track(1, d, true);
    self[0] = vtv;
    self[1] = (uint64_t)(uintptr_t)d;
}

// MOVIE_OUT_SIZE=real: the most bytes one output buffer of this decoder holds, for a game that sizes its own buffers by
// slot 14. Audio: the codec's largest decoded packet (Vorbis 4096 samples = half the largest block, Opus 5760 = 120 ms at
// 48 kHz, AAC 2048 with SBR, else 8192) x channels x 2 (s16), never more than our output buffer (emit_frame stops there).
// Video: the frame as GetOutputBuffer gives it (tight NV12 with MOVIE_OUTPUT=copy, else our pool layout).
// (Cut and Thrust's movie audio thread sizes its AudioOut buffers from it: with 0 its resample loop made no progress
// and spun holding the movie lock, research/estoc-movie-audio-20261210.md.)
static int32_t dec_real_out_size(const Decoder *d) {
    if (d->video) return (int32_t)(P.copy_out ? (uint32_t)(d->width * d->height * 3 / 2) : d->out_cap);
    enum AVCodecID c = d->vd.par ? d->vd.par->codec_id : AV_CODEC_ID_NONE;
    uint32_t n = c == AV_CODEC_ID_VORBIS ? 4096 : c == AV_CODEC_ID_OPUS ? 5760 : c == AV_CODEC_ID_AAC ? 2048 : 8192;
    uint32_t bytes = n * (uint32_t)(d->channels > 0 ? d->channels : 2) * 2;
    return (int32_t)(bytes < d->out_cap ? bytes : d->out_cap);
}

static void dec_call(uint32_t id, uint64_t *x, const SyshostMovieCall *k, Decoder *d) {
    switch (id) {
    case SYSHOST_MOVIE_DEC_DTOR: dec_dtor(k, d); break;
    case SYSHOST_MOVIE_DEC_CONFIGURE: dec_configure(x, k, d); return;
    case SYSHOST_MOVIE_DEC_REGISTER:
        lk(&d->lock);
        memcpy(d->events, G(x[1]), sizeof d->events);
        ulk(&d->lock);
        break;
    // (MOVIE_OUTPUT=copy: the frame goes into the game's own buffer packed tight, so the layout it is told is the tight
    // one too. Big Appetite reads nv12-uv-offset and places the UV plane there in a width x height x 3 / 2 buffer: with
    // the pool layout's offset, stride x height rounded up, its chroma came from the wrong rows.)
    case SYSHOST_MOVIE_DEC_OUT_FORMAT: dec_output_format(d, md(x[1]), P.copy_out); break;
    case SYSHOST_MOVIE_DEC_OUT_BUF_FORMAT: dec_output_format(d, md(x[2]), P.copy_out); break;
    case SYSHOST_MOVIE_DEC_START:
        lk(&d->lock);
        d->stopped = false;
        ulk(&d->lock);
        dec_signal(k, d, 0);   // all input buffers are free
        break;
    case SYSHOST_MOVIE_DEC_STOP: dec_stop(k, d); break;
    case SYSHOST_MOVIE_DEC_FLUSH: dec_flush(k, d); break;
    case SYSHOST_MOVIE_DEC_ACQ_IN: dec_acquire_input(x, d); return;
    case SYSHOST_MOVIE_DEC_GET_IN:
        if ((int)x[1] < 0 || (int)x[1] >= NIN) { x[0] = 1; return; }
        buf_store(x[2], &(MBuffer){.base = (uint64_t)(uintptr_t)d->in_mem[(int)x[1]], .capacity = d->in_cap});
        break;
    case SYSHOST_MOVIE_DEC_SEND: dec_send_input(x, k, d); return;
    case SYSHOST_MOVIE_DEC_ACQ_OUT: dec_acquire_output(x, d); return;
    case SYSHOST_MOVIE_DEC_GET_OUT: dec_get_output_buffer(x, d); return;
    case SYSHOST_MOVIE_DEC_COPY_OUT: dec_copy_output(x, d); return;
    case SYSHOST_MOVIE_DEC_RELEASE: dec_release_output(x, k, d); return;
    // slot 14 queried after Configure. Profile MOVIE_OUT_SIZE=real (either slot 14): GetOutputBufferSize(int *size,
    // int *alignment) = dec_real_out_size and 4096 (a game memaligns its buffers with them). Default none: 0, 0.
    case SYSHOST_MOVIE_DEC_COUNTS:   // (old slot 14: (int *, int64 *))
    case SYSHOST_MOVIE_DEC_OUT_SIZE:   // (new slot 14: GetOutputBufferSize(int *, int *); none = the library's own buffers)
        if (P.out_size_real) {
            if (x[1]) *(int32_t *)G(x[1]) = dec_real_out_size(d);
            if (x[2]) *(int32_t *)G(x[2]) = 4096;
        } else {
            if (x[1]) *(int32_t *)G(x[1]) = 0;
            if (x[2]) {
                if (id == SYSHOST_MOVIE_DEC_COUNTS) *(int64_t *)G(x[2]) = 0;
                else *(int32_t *)G(x[2]) = 0;
            }
        }
        break;
    case SYSHOST_MOVIE_DEC_COPY_OUT_SIZE: {   // (SDK 4: (int *size, int *mode): how large the client makes its buffers)
        int ch = d->channels > 0 ? d->channels : 2;
        int32_t bytes = d->video ? d->width * d->height * 3 / 2 : 2048 * ch * 2;   // (AAC: 1024 samples, 2048 with SBR)
        if (x[1]) *(int32_t *)G(x[1]) = bytes;
        if (x[2]) *(int32_t *)G(x[2]) = 1;   // (CPU memory)
        break;
    }
    }
    x[0] = 0;
}

// ------------------------------------------------------------------ the public calls
int syshost_movie_init(const SyshostMovieHost *host) {
    if (!host || host->size < offsetof(SyshostMovieHost, block_begin)) return -1;
    SyshostMovieHost h = {0};
    memcpy(&h, host, host->size < sizeof h ? host->size : sizeof h);
    H = h;
    pthread_once(&g_profile_once, profile_load);
    return 0;
}

static const char *const g_entry_names[] = {
#define SYSHOST_MOVIE_NAME_(id) #id,
    SYSHOST_MOVIE_ENTRIES(SYSHOST_MOVIE_NAME_)
#undef SYSHOST_MOVIE_NAME_
};
const char *syshost_movie_entry_name(uint32_t entry) { return entry < SYSHOST_MOVIE_N_ENTRIES ? g_entry_names[entry] : NULL; }

void syshost_movie_entry(uint32_t id, const SyshostMovieCall *k) {
    pthread_once(&g_profile_once, profile_load);
    uint64_t *x = k->x;
    if (id >= SYSHOST_MOVIE_BUF_CTOR && id <= SYSHOST_MOVIE_BUF_SET_I32) { e_buf(id, x); return; }
    if (id >= SYSHOST_MOVIE_EX_DTOR && id <= SYSHOST_MOVIE_EX_BUFFERED_RANGE) {
        Extractor *e = self_state(x);
        if (!e) { x[0] = id == SYSHOST_MOVIE_EX_DTOR ? 0 : 1; return; }
        lk(&e->lock);
        ex_call(id, x, e);
        ulk(&e->lock);
        if (id == SYSHOST_MOVIE_EX_DTOR) track(0, e, false);
        return;
    }
    if (id >= SYSHOST_MOVIE_DEC_DTOR && id <= SYSHOST_MOVIE_DEC_COPY_OUT_SIZE) {
        Decoder *d = self_state(x);
        if (!d) { x[0] = id == SYSHOST_MOVIE_DEC_DTOR ? 0 : 1; return; }
        dec_call(id, x, k, d);
        return;
    }
    switch (id) {
    case SYSHOST_MOVIE_MD_CTOR: e_md_ctor(x); return;
    case SYSHOST_MOVIE_MD_COPY: e_md_copy(x); return;
    case SYSHOST_MOVIE_MD_DTOR: e_md_dtor(x); return;
    case SYSHOST_MOVIE_MD_CLEAR: md_clear(md(x[0])); return;
    case SYSHOST_MOVIE_MD_FIND_I32: e_md_find(x, 32); return;
    case SYSHOST_MOVIE_MD_FIND_I64: e_md_find(x, 64); return;
    case SYSHOST_MOVIE_MD_FIND_STR: e_md_find_str(x); return;
    case SYSHOST_MOVIE_SET_ALLOCATOR: e_set_allocator(x); return;
    case SYSHOST_MOVIE_NOP: return;
    case SYSHOST_MOVIE_GET_THREAD_PRIO: x[0] = 16; return;
    case SYSHOST_MOVIE_OK: x[0] = 0; return;
    case SYSHOST_MOVIE_VP9_CONFIG: e_vp9_config(x); return;
    case SYSHOST_MOVIE_LOG_SLOT: {
        static int n;
        if (n++ < 20) mlog("[movie] unimplemented virtual (lr=%llx)", (unsigned long long)x[30]);
        x[0] = 0;
        return;
    }
    case SYSHOST_MOVIE_EX_CTOR: ex_ctor(x, false); return;
    case SYSHOST_MOVIE_EX_CTOR2: ex_ctor(x, true); return;
    case SYSHOST_MOVIE_DEC_CTOR: dec_ctor(x, false); return;
    case SYSHOST_MOVIE_DEC_CTOR2: dec_ctor(x, true); return;
    }
}

void syshost_movie_reset(void) {
    lk(&g_objs_lock);
    for (int i = 0; i < MAX_MOVIE_OBJS; i++) {
        Extractor *e = g_objs[0][i];
        if (e) ex_close(e);
        Decoder *d = g_objs[1][i];
        if (d && d->open) syshost_movie__vdec_close(&d->vd), d->open = false;
        g_objs[0][i] = g_objs[1][i] = NULL;
    }
    g_ex_vt = g_dec_vt = g_ex_vt2 = g_dec_vt2 = 0;
    ulk(&g_objs_lock);
    lk(&g_pool_lock);
    g_npool = 0;   // (the HLE heap starts over)
    ulk(&g_pool_lock);
    g_skip_held = false, g_skip_pressed_at = 0;
    g_alloc_fn = g_alloc_user = 0;
    g_sym_signal = g_sym_clear = 0;   // (the next boot's module may load elsewhere)
}

void syshost_movie_stats(SyshostMovieStats *out) {
    if (!out || out->size < sizeof(uint32_t)) return;
    uint32_t n = out->size < sizeof S ? out->size : (uint32_t)sizeof S;
    lk(&g_stats_lock);
    SyshostMovieStats s = S;
    ulk(&g_stats_lock);
    s.size = n;
    memcpy(out, &s, n);
}

void syshost_movie_summary(void) { movie_stats_line("summary: "); }
