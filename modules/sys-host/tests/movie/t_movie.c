// tests/movie/t_movie.c: the movie HLE's lock rule (include/syshost_movie.h): no library lock is held across a guest
// call, a Stop that races a signal in flight leaves the events cleared, and no guest thread waits on the library while
// holding its core (the 250 ms core-gate escapes). Synthetic: a fake runtime with ONE guest core (a mutex every
// fake guest thread holds while it runs an entry); a guest call is a preemption point that gives the core up, may stay
// descheduled for a while, and takes the core back. No FFmpeg decode, no game. Also: texture-mode frames go to the
// host's upload_nv12 (GPU conversion) and fall back to the CPU path when it declines. SPDX-License-Identifier: MIT
#include "th.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "syshost_movie.h"
#include <libavcodec/avcodec.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../../src/movie/movie_tcman.h"

#define SIG 0x1000u     // fake guest addresses of SignalEvent / ClearEvent
#define CLR 0x2000u
#define PREEMPT_MS 300  // how long a preempted signaller stays off its core (over the runtime's 250 ms gate)

static pthread_mutex_t core = PTHREAD_MUTEX_INITIALIZER;
static atomic_int ev_state[4];          // the four fake EventType objects: 1 = set
static atomic_int preempt_next;         // the next SignalEvent call is descheduled for PREEMPT_MS
static atomic_int in_signal;            // a signaller is off its core inside SignalEvent
static atomic_int ops;                  // guest calls seen
static atomic_long max_hold_us;         // the longest an entry held the core without a guest call or block (stall)
static _Thread_local double t_core_since;   // when this thread last took the core
static uint64_t events[4];

static double now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }
static void core_take(void) { pthread_mutex_lock(&core); t_core_since = now(); }
static void core_give(void) {
    long us = (long)((now() - t_core_since) * 1e6);
    long m = atomic_load(&max_hold_us);
    while (us > m && !atomic_compare_exchange_weak(&max_hold_us, &m, us)) {}
    pthread_mutex_unlock(&core);
}

static uint64_t f_sym(void *ctx, const char *name) {
    (void)ctx;
    return strstr(name, "SignalEvent") ? SIG : strstr(name, "ClearEvent") ? CLR : 0;
}
static int ev_index(uint64_t a) { for (int i = 0; i < 4; i++) if (events[i] == a) return i; return -1; }
static uint64_t f_call(void *ctx, void *cpu, uint64_t fn, const uint64_t *a, int n) {
    (void)ctx, (void)cpu, (void)n;
    atomic_fetch_add(&ops, 1);
    int i = ev_index(a[0]);
    core_give();   // a guest call: the thread may lose its core here
    if (fn == SIG && atomic_exchange(&preempt_next, 0)) {
        atomic_store(&in_signal, 1);
        usleep(PREEMPT_MS * 1000);
        atomic_store(&in_signal, 0);
    }
    core_take();
    if (i >= 0) atomic_store(&ev_state[i], fn == SIG);
    return 0;
}
static uint8_t heap[1 << 20];
static size_t heap_used;
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
static void *f_alloc(void *ctx, uint64_t size) {
    (void)ctx;
    pthread_mutex_lock(&heap_lock);
    void *p = heap_used + size <= sizeof heap ? heap + heap_used : calloc(1, size);
    if (heap_used + size <= sizeof heap) heap_used += (size + 15) & ~15ull;
    pthread_mutex_unlock(&heap_lock);
    return p;
}
static uint64_t f_make_fn(void *ctx, const char *name, uint32_t entry) { (void)ctx, (void)name; return 0x100000u + entry; }
static void f_block_begin(void *ctx) { (void)ctx; core_give(); }
static void f_block_end(void *ctx) { (void)ctx; core_take(); }
static void f_log(void *ctx, const char *line) { (void)ctx; fprintf(stderr, "%s\n", line); }

static void host_init(bool hooks) {
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.guest_sym = f_sym, h.guest_call = f_call, h.make_fn = f_make_fn, h.alloc = f_alloc, h.log = f_log;
    if (hooks) h.block_begin = f_block_begin, h.block_end = f_block_end;
    CHECK(syshost_movie_init(&h) == 0);
}

// one entry on the calling fake guest thread, holding the core like the runtime does
static uint64_t call(uint32_t entry, uint64_t a0, uint64_t a1) {
    uint64_t x[32] = {a0, a1};
    SyshostMovieCall k = {x, NULL};
    core_take();
    syshost_movie_entry(entry, &k);
    core_give();
    return x[0];
}

static uint64_t g_self[2];   // the game's Decoder object: vtable, our state
static void make_decoder(void) {
    memset(g_self, 0, sizeof g_self);
    call(SYSHOST_MOVIE_DEC_CTOR, (uint64_t)(uintptr_t)g_self, 0);
    CHECK(g_self[0] != 0 && g_self[1] != 0);
    for (int i = 0; i < 4; i++) events[i] = 0x7000u + 0x40u * (uint64_t)i, atomic_store(&ev_state[i], 0);
    CHECK_EQ(call(SYSHOST_MOVIE_DEC_REGISTER, (uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)events), 0);
    call(SYSHOST_MOVIE_DEC_START, (uint64_t)(uintptr_t)g_self, 0);
    CHECK_EQ(atomic_load(&ev_state[0]), 1);   // Start: input available
}

static void *signaller(void *arg) {   // ReleaseOutputBufferIndex(0): signals "input available"
    (void)arg;
    atomic_store(&preempt_next, 1);
    call(SYSHOST_MOVIE_DEC_RELEASE, (uint64_t)(uintptr_t)g_self, 0);
    return NULL;
}
static void wait_in_signal(void) {
    for (int i = 0; i < 2000 && !atomic_load(&in_signal); i++) usleep(500);
    CHECK(atomic_load(&in_signal));
}
static void stats(SyshostMovieStats *s) { memset(s, 0, sizeof *s); s->size = sizeof *s; syshost_movie_stats(s); }

// A Stop while another thread's SignalEvent is in flight (and that thread is off its core): Stop gives its core back
// while it waits, the signal lands, then every event is clear. No entry holds the core for a stall.
static void t_stop_races_signal(void) {
    host_init(true);
    make_decoder();
    atomic_store(&ev_state[0], 0);
    pthread_t a;
    CHECK(pthread_create(&a, NULL, signaller, NULL) == 0);
    wait_in_signal();
    atomic_store(&max_hold_us, 0);
    double t0 = now();
    call(SYSHOST_MOVIE_DEC_STOP, (uint64_t)(uintptr_t)g_self, 0);
    double stop_s = now() - t0;
    pthread_join(a, NULL);
    for (int i = 0; i < 4; i++) EXPECT_EQ(atomic_load(&ev_state[i]), 0);
    SyshostMovieStats s;
    stats(&s);
    EXPECT_EQ(s.lock_violations, 0);
    EXPECT(s.stop_waits >= 1);
    EXPECT(atomic_load(&max_hold_us) < 50000);   // (core held < 50 ms by any entry, though the signal took 300 ms)
    EXPECT(stop_s >= PREEMPT_MS / 2000.0);        // (Stop did wait for the signal in flight)
    // after Stop nothing signals: a release signals no event
    call(SYSHOST_MOVIE_DEC_RELEASE, (uint64_t)(uintptr_t)g_self, 1);
    EXPECT_EQ(atomic_load(&ev_state[0]), 0);
}

// The same race with no block hooks (a runtime that cannot give the core back): Stop does not wait; the signaller's
// re-check clears the event its late signal set.
static void t_stop_races_signal_no_hooks(void) {
    host_init(false);
    make_decoder();
    atomic_store(&ev_state[0], 0);
    pthread_t a;
    CHECK(pthread_create(&a, NULL, signaller, NULL) == 0);
    wait_in_signal();
    atomic_store(&max_hold_us, 0);
    call(SYSHOST_MOVIE_DEC_STOP, (uint64_t)(uintptr_t)g_self, 0);
    pthread_join(a, NULL);
    for (int i = 0; i < 4; i++) EXPECT_EQ(atomic_load(&ev_state[i]), 0);
    SyshostMovieStats s;
    stats(&s);
    EXPECT_EQ(s.lock_violations, 0);
    EXPECT_EQ(s.stop_waits, 0);
    EXPECT(s.late_clears >= 1);
    EXPECT(atomic_load(&max_hold_us) < 50000);
}

// While a signaller is off its core inside SignalEvent, the other decoder calls (the game's render thread polling
// for output, the decoder thread asking for input) run at once: no library lock is held across the guest call.
static void *poller(void *arg) {
    long *worst = arg;
    for (int i = 0; i < 40; i++) {
        uint64_t idx[2] = {0}, t = 0;
        uint64_t x[32] = {(uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)idx, (uint64_t)(uintptr_t)&t};
        SyshostMovieCall k = {x, NULL};
        double t0 = now();
        core_take();
        syshost_movie_entry(i & 1 ? SYSHOST_MOVIE_DEC_ACQ_OUT : SYSHOST_MOVIE_DEC_ACQ_IN, &k);
        core_give();
        long us = (long)((now() - t0) * 1e6);
        if (us > *worst) *worst = us;
        usleep(5000);
    }
    return NULL;
}
static void t_no_stall_while_signalling(void) {
    host_init(true);
    make_decoder();
    pthread_t a, p;
    long worst = 0;
    CHECK(pthread_create(&a, NULL, signaller, NULL) == 0);
    wait_in_signal();
    atomic_store(&max_hold_us, 0);
    CHECK(pthread_create(&p, NULL, poller, &worst) == 0);
    pthread_join(p, NULL);
    pthread_join(a, NULL);
    EXPECT(worst < 50000);   // (each poll < 50 ms while the signal is off its core for 300 ms)
    EXPECT(atomic_load(&max_hold_us) < 50000);
    SyshostMovieStats s;
    stats(&s);
    EXPECT_EQ(s.lock_violations, 0);
    call(SYSHOST_MOVIE_DEC_DTOR, (uint64_t)(uintptr_t)g_self, 0);
    for (int i = 0; i < 4; i++) EXPECT_EQ(atomic_load(&ev_state[i]), 0);
}

// movie::Buffer(size_t) storage is freed with the last Buffer holding it (copies share it)
static void t_buffer_storage_freed(void) {
    host_init(true);
    uint64_t b1[8] = {0}, b2[8] = {0}, b3[8] = {0};
    SyshostMovieStats s0, s;
    stats(&s0);
    call(SYSHOST_MOVIE_BUF_CTOR_ALLOC, (uint64_t)(uintptr_t)b1, 4096);
    call(SYSHOST_MOVIE_BUF_COPY, (uint64_t)(uintptr_t)b2, (uint64_t)(uintptr_t)b1);
    call(SYSHOST_MOVIE_BUF_CTOR, (uint64_t)(uintptr_t)b3, 0);
    call(SYSHOST_MOVIE_BUF_ASSIGN, (uint64_t)(uintptr_t)b3, (uint64_t)(uintptr_t)b2);
    stats(&s);
    EXPECT_EQ(s.owned_bytes - s0.owned_bytes, 4096 + 64);
    EXPECT_EQ(call(SYSHOST_MOVIE_BUF_CAPACITY, (uint64_t)(uintptr_t)b3, 0), 4096);
    // Data() = Base() + Offset(): offset 0, then SetRange(16, 32)
    uint64_t base3 = call(SYSHOST_MOVIE_BUF_BASE, (uint64_t)(uintptr_t)b3, 0);
    CHECK(base3 != 0);
    EXPECT_EQ(call(SYSHOST_MOVIE_BUF_DATA, (uint64_t)(uintptr_t)b3, 0), base3);
    {
        uint64_t xr[32] = {(uint64_t)(uintptr_t)b3, 16, 32};
        SyshostMovieCall kr = {xr, NULL};
        syshost_movie_entry(SYSHOST_MOVIE_BUF_SET_RANGE, &kr);
    }
    EXPECT_EQ(call(SYSHOST_MOVIE_BUF_DATA, (uint64_t)(uintptr_t)b3, 0), base3 + 16);
    call(SYSHOST_MOVIE_BUF_DTOR, (uint64_t)(uintptr_t)b1, 0);
    call(SYSHOST_MOVIE_BUF_DTOR, (uint64_t)(uintptr_t)b2, 0);
    stats(&s);
    EXPECT_EQ(s.owned_bytes - s0.owned_bytes, 4096 + 64);   // (b3 still holds it)
    call(SYSHOST_MOVIE_BUF_DTOR, (uint64_t)(uintptr_t)b3, 0);
    stats(&s);
    EXPECT_EQ(s.owned_bytes, s0.owned_bytes);
}

// MediaData round trip and the entry names
static void t_mediadata_and_names(void) {
    host_init(true);
    uint64_t m = 0, out = 0;
    call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m, 0);
    CHECK(m != 0);
    uint64_t x[32] = {(uint64_t)(uintptr_t)&m, (uint64_t)(uintptr_t)"width", (uint64_t)(uintptr_t)&out};
    SyshostMovieCall k = {x, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_MD_FIND_I32, &k);
    EXPECT_EQ(x[0], 0);   // (absent)
    call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m, 0);
    EXPECT_EQ(m, 0);
    EXPECT_STR(syshost_movie_entry_name(SYSHOST_MOVIE_DEC_STOP), "DEC_STOP");
    EXPECT(syshost_movie_entry_name(SYSHOST_MOVIE_N_ENTRIES) == NULL);
    EXPECT(atomic_load(&ops) == 0);   // (no guest call for MediaData / Buffer)
}

// Texture-mode output (a Buffer of capacity 8 holding the game's NVNtexture): the NV12 planes go to upload_nv12 when
// the host has it and takes the frame; upload_rgba only when it declines or is absent (CONTRACTS 4.14 version 2).
typedef struct { char *key; char *sval; int64_t ival; bool is_str; } T_MdEntry;   // (mirror of src/movie MediaData)
typedef struct { T_MdEntry e[32]; int n; void *codecpar; } T_MediaData;
static int n_rgba, n_nv12, nv12_ret;
static uint32_t nv12_w, nv12_h, nv12_stride, nv12_uv;
static uint64_t nv12_tex;
static void f_rgba(void *ctx, uint64_t tex, const void *p, uint32_t w, uint32_t h, uint32_t stride) {
    (void)ctx, (void)tex, (void)p, (void)w, (void)h, (void)stride;
    n_rgba++;
}
static int f_nv12(void *ctx, uint64_t tex, const void *p, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off) {
    (void)ctx, (void)p;
    n_nv12++, nv12_tex = tex, nv12_w = w, nv12_h = h, nv12_stride = stride, nv12_uv = uv_off;
    return nv12_ret;
}
static int n_nv12_cs;
static uint32_t nv12_cs_word;
static int f_nv12_cs(void *ctx, uint64_t tex, const void *p, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                     uint32_t colour) {
    (void)ctx, (void)p;
    n_nv12_cs++, nv12_cs_word = colour, nv12_tex = tex, nv12_w = w, nv12_h = h, nv12_stride = stride, nv12_uv = uv_off;
    return nv12_ret;
}
// version 3: a host with upload_nv12_cs gets every texture-mode frame there (with the frame's colour word), never in
// upload_nv12; declined -> the CPU path, as version 2. (The words per stream: t_movie_colour_<major>.)
static void t_texture_output_nv12_cs(void) {
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.guest_sym = f_sym, h.guest_call = f_call, h.make_fn = f_make_fn, h.alloc = f_alloc, h.log = f_log;
    h.block_begin = f_block_begin, h.block_end = f_block_end, h.upload_rgba = f_rgba;
    h.upload_nv12 = f_nv12, h.upload_nv12_cs = f_nv12_cs;
    CHECK(syshost_movie_init(&h) == 0);
    make_decoder();
    AVCodecParameters *par = avcodec_parameters_alloc();
    par->codec_type = AVMEDIA_TYPE_VIDEO, par->codec_id = AV_CODEC_ID_VP9, par->width = 64, par->height = 36;
    uint64_t m = 0;
    call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m, 0);
    ((T_MediaData *)(uintptr_t)m)->codecpar = par;
    CHECK_EQ(call(SYSHOST_MOVIE_DEC_CONFIGURE, (uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)&m), 0);
    uint64_t tex = 0xabc000, buf[8] = {(uint64_t)(uintptr_t)&tex, 8};
    n_rgba = n_nv12 = n_nv12_cs = 0, nv12_ret = 1, nv12_cs_word = 0xffff;
    uint64_t x[32] = {(uint64_t)(uintptr_t)g_self, 0, (uint64_t)(uintptr_t)buf};
    SyshostMovieCall k = {x, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_DEC_GET_OUT, &k);
    EXPECT_EQ(x[0], 0);
    EXPECT_EQ(n_nv12_cs, 1);
    EXPECT_EQ(n_nv12, 0);
    EXPECT_EQ(n_rgba, 0);
    EXPECT_EQ(nv12_cs_word, 0);   // (no frame decoded into the slot: the default word)
    EXPECT_EQ(nv12_tex, tex);
    EXPECT_EQ(nv12_uv, 256 * 48);
    nv12_ret = 0;
    x[0] = (uint64_t)(uintptr_t)g_self, x[1] = 0, x[2] = (uint64_t)(uintptr_t)buf;
    syshost_movie_entry(SYSHOST_MOVIE_DEC_GET_OUT, &k);
    EXPECT_EQ(n_nv12_cs, 2);
    EXPECT_EQ(n_nv12, 0);
    EXPECT_EQ(n_rgba, 1);
    call(SYSHOST_MOVIE_DEC_STOP, (uint64_t)(uintptr_t)g_self, 0);
    call(SYSHOST_MOVIE_DEC_DTOR, (uint64_t)(uintptr_t)g_self, 0);
    ((T_MediaData *)(uintptr_t)m)->codecpar = NULL;
    call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m, 0);
    avcodec_parameters_free(&par);
}
static void t_texture_output_nv12(void) {
    for (int with_nv12 = 1; with_nv12 >= 0; with_nv12--) {
        SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
        h.guest_sym = f_sym, h.guest_call = f_call, h.make_fn = f_make_fn, h.alloc = f_alloc, h.log = f_log;
        h.block_begin = f_block_begin, h.block_end = f_block_end, h.upload_rgba = f_rgba;
        if (with_nv12) h.upload_nv12 = f_nv12;
        CHECK(syshost_movie_init(&h) == 0);
        make_decoder();
        AVCodecParameters *par = avcodec_parameters_alloc();
        par->codec_type = AVMEDIA_TYPE_VIDEO, par->codec_id = AV_CODEC_ID_VP9, par->width = 64, par->height = 36;
        uint64_t m = 0;
        call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m, 0);
        ((T_MediaData *)(uintptr_t)m)->codecpar = par;
        CHECK_EQ(call(SYSHOST_MOVIE_DEC_CONFIGURE, (uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)&m), 0);
        uint64_t tex = 0xabc000, buf[8] = {(uint64_t)(uintptr_t)&tex, 8};   // (MBuffer: base, capacity)
        SyshostMovieStats s0, s;
        stats(&s0);
        n_rgba = n_nv12 = 0, nv12_ret = 1;
        uint64_t x[32] = {(uint64_t)(uintptr_t)g_self, 0, (uint64_t)(uintptr_t)buf};
        SyshostMovieCall k = {x, NULL};
        syshost_movie_entry(SYSHOST_MOVIE_DEC_GET_OUT, &k);
        EXPECT_EQ(x[0], 0);
        EXPECT_EQ(n_nv12, with_nv12);
        EXPECT_EQ(n_rgba, with_nv12 ? 0 : 1);
        if (with_nv12) {
            EXPECT_EQ(nv12_tex, tex);
            EXPECT_EQ(nv12_w, 64);
            EXPECT_EQ(nv12_h, 36);
            EXPECT_EQ(nv12_stride, 256);
            EXPECT_EQ(nv12_uv, 256 * 48);   // (uv at stride x height rounded up to 16)
            nv12_ret = 0;   // the host declines (a format it does not convert into): the CPU path
            x[0] = (uint64_t)(uintptr_t)g_self, x[1] = 0, x[2] = (uint64_t)(uintptr_t)buf;
            syshost_movie_entry(SYSHOST_MOVIE_DEC_GET_OUT, &k);
            EXPECT_EQ(n_nv12, 2);
            EXPECT_EQ(n_rgba, 1);
        }
        stats(&s);
        EXPECT_EQ(s.tex_gpu - s0.tex_gpu, (uint64_t)with_nv12);
        EXPECT_EQ(s.tex_cpu - s0.tex_cpu, 1);
        call(SYSHOST_MOVIE_DEC_STOP, (uint64_t)(uintptr_t)g_self, 0);
        call(SYSHOST_MOVIE_DEC_DTOR, (uint64_t)(uintptr_t)g_self, 0);
        ((T_MediaData *)(uintptr_t)m)->codecpar = NULL;
        call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m, 0);
        avcodec_parameters_free(&par);
    }
}

// MOVIE_OUTPUT=copy: the output format describes the tight layout the frame is copied in (Big Appetite reads
// nv12-uv-offset); the pool layout otherwise (stride 256, height rounded up to 16)
static int64_t fmt_int(uint64_t m, const char *key) {
    int32_t out = -1;
    uint64_t x[32] = {(uint64_t)(uintptr_t)&m, (uint64_t)(uintptr_t)key, (uint64_t)(uintptr_t)&out};
    SyshostMovieCall k = {x, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_MD_FIND_I32, &k);
    return x[0] ? out : -1;   // (x[0]: found)
}
static void out_format(bool copy) {
    if (copy) setenv("SYSHOST_MOVIE_OUTPUT", "copy", 1);
    host_init(true);
    make_decoder();
    AVCodecParameters *par = avcodec_parameters_alloc();
    par->codec_type = AVMEDIA_TYPE_VIDEO, par->codec_id = AV_CODEC_ID_VP9, par->width = 64, par->height = 36;
    uint64_t m = 0, f = 0;
    call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m, 0);
    call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&f, 0);
    ((T_MediaData *)(uintptr_t)m)->codecpar = par;
    CHECK_EQ(call(SYSHOST_MOVIE_DEC_CONFIGURE, (uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)&m), 0);
    call(SYSHOST_MOVIE_DEC_OUT_FORMAT, (uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)&f);
    EXPECT_EQ(fmt_int(f, "width"), 64);
    EXPECT_EQ(fmt_int(f, "nv12-y-stride"), copy ? 64 : 256);
    EXPECT_EQ(fmt_int(f, "nv12-uv-offset"), copy ? 64 * 36 : 256 * 48);
    call(SYSHOST_MOVIE_DEC_STOP, (uint64_t)(uintptr_t)g_self, 0);
    call(SYSHOST_MOVIE_DEC_DTOR, (uint64_t)(uintptr_t)g_self, 0);
    ((T_MediaData *)(uintptr_t)m)->codecpar = NULL;
    call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m, 0);
    call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&f, 0);
    avcodec_parameters_free(&par);
}
static void t_out_format_pool(void) { out_format(false); }
static void t_out_format_copy(void) { out_format(true); }

// Decoder slot 14 (old: counts, new: GetOutputBufferSize) on an audio decoder: 0, 0 by default; MOVIE_OUT_SIZE=real
// gives the largest decoded packet (AAC: 2048 samples with SBR x 2 ch x s16) and a 4096 alignment (Cut and Thrust sizes its
// AudioOut buffers from it; with 0 its movie audio thread spun)
static void out_size(bool real) {
    if (real) setenv("SYSHOST_MOVIE_OUT_SIZE", "real", 1);
    host_init(true);
    make_decoder();
    AVCodecParameters *par = avcodec_parameters_alloc();
    par->codec_type = AVMEDIA_TYPE_AUDIO, par->codec_id = AV_CODEC_ID_AAC, par->sample_rate = 48000;
    av_channel_layout_default(&par->ch_layout, 2);
    uint64_t m = 0;
    call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m, 0);
    ((T_MediaData *)(uintptr_t)m)->codecpar = par;
    CHECK_EQ(call(SYSHOST_MOVIE_DEC_CONFIGURE, (uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)&m), 0);
    const uint32_t slots[2] = {SYSHOST_MOVIE_DEC_COUNTS, SYSHOST_MOVIE_DEC_OUT_SIZE};
    for (int i = 0; i < 2; i++) {
        int32_t size = -1;
        int64_t align = -1;   // (the old slot's second pointer is an int64 *)
        uint64_t x[32] = {(uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)&size, (uint64_t)(uintptr_t)&align};
        SyshostMovieCall k = {x, NULL};
        syshost_movie_entry(slots[i], &k);
        EXPECT_EQ(x[0], 0);
        EXPECT_EQ(size, real ? 2048 * 2 * 2 : 0);
        EXPECT_EQ((int32_t)align, real ? 4096 : 0);
    }
    call(SYSHOST_MOVIE_DEC_STOP, (uint64_t)(uintptr_t)g_self, 0);
    call(SYSHOST_MOVIE_DEC_DTOR, (uint64_t)(uintptr_t)g_self, 0);
    ((T_MediaData *)(uintptr_t)m)->codecpar = NULL;
    call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m, 0);
    avcodec_parameters_free(&par);
}
static void t_out_size_none(void) { out_size(false); }
static void t_out_size_real(void) { out_size(true); }


// CreateVp9DecoderConfigurationData (a title that demuxes its own WebM): a VP9 MediaData that Configure takes
static void t_vp9_config(void) {
    host_init(true);
    uint64_t m = 0, m2 = 0;
    call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m, 0);
    call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m2, 0);
    uint64_t x[32] = {1920, 1080, 29970, (uint64_t)(uintptr_t)&m};
    SyshostMovieCall k = {x, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_VP9_CONFIG, &k);
    EXPECT_EQ(x[0], 1);   // (bool: configured)
    AVCodecParameters *par = ((T_MediaData *)(uintptr_t)m)->codecpar;
    CHECK(par != NULL);
    EXPECT_EQ(par->codec_id, AV_CODEC_ID_VP9);
    EXPECT_EQ(par->width, 1920);
    EXPECT_EQ(par->height, 1080);
    int32_t v = 0;
    uint64_t y[32] = {(uint64_t)(uintptr_t)&m, (uint64_t)(uintptr_t)"frame-rate", (uint64_t)(uintptr_t)&v};
    SyshostMovieCall ky = {y, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_MD_FIND_I32, &ky);
    EXPECT_EQ(y[0], 1);
    EXPECT_EQ(v, 29);
    uint64_t z[32] = {1920, 1080, 30000, (uint64_t)(uintptr_t)&m2};   // the same size: the same parameters
    SyshostMovieCall kz = {z, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_VP9_CONFIG, &kz);
    EXPECT_EQ(z[0], 1);
    EXPECT(((T_MediaData *)(uintptr_t)m2)->codecpar == par);
    uint64_t bad[32] = {0, 1080, 30000, (uint64_t)(uintptr_t)&m2};   // a zero width: refused, MediaData cleared
    SyshostMovieCall kb = {bad, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_VP9_CONFIG, &kb);
    EXPECT_EQ(bad[0], 0);
    EXPECT(((T_MediaData *)(uintptr_t)m2)->codecpar == NULL);
    make_decoder();
    CHECK_EQ(call(SYSHOST_MOVIE_DEC_CONFIGURE, (uint64_t)(uintptr_t)g_self, (uint64_t)(uintptr_t)&m), 0);
    call(SYSHOST_MOVIE_DEC_STOP, (uint64_t)(uintptr_t)g_self, 0);
    call(SYSHOST_MOVIE_DEC_DTOR, (uint64_t)(uintptr_t)g_self, 0);
    call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m, 0);
    call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m2, 0);
    EXPECT_STR(syshost_movie_entry_name(SYSHOST_MOVIE_VP9_CONFIG), "VP9_CONFIG");
}
// MOVIE_TRANSCODE_DIR (CONTRACTS 4.14.2): a movie with a cached transcode whose manifest size + key match opens the
// copy (here the VP9 clip standing in for a transcode of the H.264 clip) and the game is still told "video/avc"; a
// changed original (key mismatch) or no setting opens the original
static uint64_t call3(uint32_t entry, uint64_t a0, uint64_t a1, uint64_t a2) {
    uint64_t x[32] = {a0, a1, a2};
    SyshostMovieCall k = {x, NULL};
    core_take();
    syshost_movie_entry(entry, &k);
    core_give();
    return x[0];
}
static const char *fmt_str(uint64_t m, const char *key) {
    const char *out = NULL;
    uint64_t x[32] = {(uint64_t)(uintptr_t)&m, (uint64_t)(uintptr_t)key, (uint64_t)(uintptr_t)&out};
    SyshostMovieCall k = {x, NULL};
    syshost_movie_entry(SYSHOST_MOVIE_MD_FIND_STR, &k);
    return x[0] ? out : "";
}
static int open_clip(const char *path, const char **mime) {   // the video track's codec id as FFmpeg demuxes it
    uint64_t self[2] = {0}, m = 0;
    call(SYSHOST_MOVIE_EX_CTOR, (uint64_t)(uintptr_t)self, 0);
    CHECK(self[1] != 0);
    int id = -1;
    if (call(SYSHOST_MOVIE_EX_SRC_PATH, (uint64_t)(uintptr_t)self, (uint64_t)(uintptr_t)path) == 0) {
        call(SYSHOST_MOVIE_MD_CTOR, (uint64_t)(uintptr_t)&m, 0);
        if (call3(SYSHOST_MOVIE_EX_TRACK_CONFIG, (uint64_t)(uintptr_t)self, 0, (uint64_t)(uintptr_t)&m) == 0) {
            const AVCodecParameters *p = ((T_MediaData *)(uintptr_t)m)->codecpar;
            id = p ? (int)p->codec_id : -1;
            static char keep[64];
            snprintf(keep, sizeof keep, "%s", fmt_str(m, "mime"));
            *mime = keep;
        }
        ((T_MediaData *)(uintptr_t)m)->codecpar = NULL;
        call(SYSHOST_MOVIE_MD_DTOR, (uint64_t)(uintptr_t)&m, 0);
    }
    call(SYSHOST_MOVIE_EX_DTOR, (uint64_t)(uintptr_t)self, 0);
    return id;
}
static void write_manifest(const char *dir, uint64_t key_delta) {
    MovieTcEntry e = {0};
    CHECK(movie_tc_file_key("tests/movie/data/clip-h264.mp4", &e.size, &e.key));
    e.key += key_delta;
    snprintf(e.rel, sizeof e.rel, "clip-h264.mp4");
    snprintf(e.src, sizeof e.src, "h264");
    snprintf(e.dst, sizeof e.dst, "vp9");
    snprintf(e.file, sizeof e.file, "sub/clip-h264.mp4");
    e.frames = 12;
    char p[600];
    snprintf(p, sizeof p, "%s/" MOVIE_TC_MANIFEST, dir);
    FILE *f = fopen(p, "w");
    CHECK(f != NULL);
    movie_tc_print(f, &e);
    fclose(f);
}
static void t_transcode_lookup(void) {
    char dir[] = "/tmp/t_movie_tc.XXXXXX", p[600], cmd[1400];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(p, sizeof p, "%s/sub", dir);
    CHECK(mkdir(p, 0755) == 0);
    snprintf(cmd, sizeof cmd, "cp tests/movie/data/clip-vp9.webm %s/sub/clip-h264.mp4", dir);
    CHECK(system(cmd) == 0);
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.guest_sym = f_sym, h.guest_call = f_call, h.make_fn = f_make_fn, h.alloc = f_alloc, h.log = f_log;
    h.romfs_dir = "tests/movie/data";
    CHECK(syshost_movie_init(&h) == 0);
    const char *mime = "";
    EXPECT_EQ(open_clip("rom:/clip-h264.mp4", &mime), AV_CODEC_ID_H264);   // no setting: the original
    EXPECT(!strcmp(mime, "video/avc"));
    setenv("SYSHOST_MOVIE_TRANSCODE_DIR", dir, 1);
    write_manifest(dir, 0);
    EXPECT_EQ(open_clip("rom:/clip-h264.mp4", &mime), AV_CODEC_ID_VP9);    // the copy
    EXPECT(!strcmp(mime, "video/avc"));                                     // ... told as the original's codec
    EXPECT_EQ(open_clip("rom:/clip-vp9.webm", &mime), AV_CODEC_ID_VP9);    // not in the manifest
    EXPECT(!strcmp(mime, "video/x-vnd.on2.vp9"));
    write_manifest(dir, 1);
    EXPECT_EQ(open_clip("rom:/clip-h264.mp4", &mime), AV_CODEC_ID_H264);   // the original changed: the original
    unsetenv("SYSHOST_MOVIE_TRANSCODE_DIR");
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    CHECK(system(cmd) == 0);
}

static const th_case cases[] = {
    TH_CASE(t_stop_races_signal, "CONTRACTS 4.14 lock rule"),
    TH_CASE(t_stop_races_signal_no_hooks, "CONTRACTS 4.14 lock rule"),
    TH_CASE(t_no_stall_while_signalling, "CONTRACTS 4.14 lock rule"),
    TH_CASE(t_buffer_storage_freed, "CONTRACTS 4.14 Buffer"),
    TH_CASE(t_mediadata_and_names, "CONTRACTS 4.14"),
    TH_CASE(t_texture_output_nv12, "CONTRACTS 4.14 version 2 upload_nv12"),
    TH_CASE(t_out_format_pool, "CONTRACTS 4.14 MOVIE_OUTPUT"),
    TH_CASE(t_out_format_copy, "CONTRACTS 4.14 MOVIE_OUTPUT=copy"),
    TH_CASE(t_out_size_none, "CONTRACTS 4.14 MOVIE_OUT_SIZE"),
    TH_CASE(t_out_size_real, "CONTRACTS 4.14 MOVIE_OUT_SIZE=real"),
    TH_CASE(t_vp9_config, "CONTRACTS 4.14 CreateVp9DecoderConfigurationData"),
    TH_CASE(t_transcode_lookup, "CONTRACTS 4.14.2 MOVIE_TRANSCODE_DIR"),
    TH_CASE(t_texture_output_nv12_cs, "CONTRACTS 4.14 upload_nv12_cs"),
};
TH_MAIN(cases)
