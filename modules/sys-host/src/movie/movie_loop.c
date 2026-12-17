// src/movie/movie_loop.c: the host-side looping video player (include/syshost_movie_loop.h, CONTRACTS 4.14.1,
// SYSHOST_MOVIE_VERSION 3). Compiled once per FFmpeg major (movie_bk.h): the public calls are the dispatcher's
// (movie_sel.c), which hands them to the chosen backend's loop_* (movie_backend.h). Uses this backend's FFmpeg table
// (movie_ff.h) and decoder seam (movie_hw.h: hardware first by the device order, software fallback).
// Memory: open reads the file's video packets into memory (they are sent again at every wrap: no seek, no demuxer
// allocations per frame), makes the decoder, one swscale context and three RGBA8 buffers; the worker then allocates
// nothing of its own (swscale is re-made only if the decoder's output format changes, e.g. a hardware fallback).
// Hand-over: a triple buffer. The worker owns `back`, the reader owns `front`, `mid` (index | MID_FRESH) is swapped
// atomically by both, so a frame is never written while the reader holds it and no lock is held across a copy.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "nxplat_thread.h"   // (shared/plat)
#include "nxplat_time.h"
#include "syshost_movie_loop.h"
#include "movie_ff.h"
#include "movie_hw.h"
#include "movie_backend.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define MID_FRESH 4u
#define LOOP_OPEN_WAIT_S 10   // (open waits this long for the first frame: a hardware device can take a second)

typedef struct Loop {
    AVPacket **pk;              // the file's video packets, in file order (pk[0] a key frame)
    int64_t *pts0, *dts0;       // their own timestamps (each wrap adds loop_ts: the decoder sees time go on)
    int npk;
    int64_t loop_ts;            // one loop in the stream's time base
    size_t bytes;
    MovieVdec v;
    bool vopen;
    AVFrame *f;
    struct SwsContext *sws;
    int sws_fmt, sws_w, sws_h;
    int spc, range;             // the stream's colour matrix and range (the RGBA conversion's)
    uint8_t *slot[3];
    uint64_t slot_seq[3];
    uint32_t w, h, stride;
    _Atomic uint32_t mid;       // the middle slot: index | MID_FRESH (a newer frame than the reader's)
    uint32_t back, front;       // the worker's slot, the reader's slot
    uint64_t reader_seq;        // the seq the reader saw last
    int64_t frame_ns;
    pthread_t th;
    bool th_on;
    pthread_mutex_t mu;
    pthread_cond_t cv;          // stop (worker), first frame or error (open)
    bool stop, first;
    _Atomic int err;
    _Atomic uint64_t frames, loops, late;
    char method[24];
    _Atomic uint32_t hw;
} Loop;

static int64_t mono_ns(void) { return (int64_t)nxplat_now_ns(); }

static void loop_free(Loop *L) {
    if (!L) return;
    for (int i = 0; i < L->npk; i++) av_packet_free(&L->pk[i]);
    free(L->pk), free(L->pts0), free(L->dts0);
    if (L->vopen) syshost_movie__vdec_close(&L->v);
    if (L->f) av_frame_free(&L->f);
    if (L->sws) sws_freeContext(L->sws);
    for (int i = 0; i < 3; i++) free(L->slot[i]);
    pthread_mutex_destroy(&L->mu);
    pthread_cond_destroy(&L->cv);
    free(L);
}

// (worker) the decoded frame f -> RGBA8 in slot s. 0 ok.
static int convert(Loop *L, const AVFrame *f, uint32_t s) {
    if (!L->sws || f->format != L->sws_fmt || f->width != L->sws_w || f->height != L->sws_h) {
        L->sws = sws_getCachedContext(L->sws, f->width, f->height, (enum AVPixelFormat)f->format, (int)L->w, (int)L->h,
                                      AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
        if (!L->sws) return -1;
        L->sws_fmt = f->format, L->sws_w = f->width, L->sws_h = f->height;
        // (the stream's matrix and range: BT.709 unless it says otherwise and is SD; RGBA out is full range)
        int spc = f->colorspace != AVCOL_SPC_UNSPECIFIED ? (int)f->colorspace : L->spc;
        int full = (f->color_range == AVCOL_RANGE_JPEG) || (f->color_range == AVCOL_RANGE_UNSPECIFIED && L->range == AVCOL_RANGE_JPEG);
        const int *coef = sws_getCoefficients(spc == AVCOL_SPC_BT470BG || spc == AVCOL_SPC_SMPTE170M ? SWS_CS_ITU601 : SWS_CS_ITU709);
        sws_setColorspaceDetails(L->sws, coef, full, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
    }
    uint8_t *dst[4] = {L->slot[s], NULL, NULL, NULL};
    int ds[4] = {(int)L->stride, 0, 0, 0};
    return sws_scale(L->sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, ds) == (int)L->h ? 0 : -1;
}

// (worker) wait until t (monotonic ns) or stop; true = stop
static bool wait_until(Loop *L, int64_t t) {
    pthread_mutex_lock(&L->mu);
    while (!L->stop) {
        int64_t now = mono_ns();
        if (now >= t) break;
        struct timespec ts = {(time_t)(t / 1000000000ll), (long)(t % 1000000000ll)};
        pthread_cond_timedwait(&L->cv, &L->mu, &ts);
    }
    bool s = L->stop;
    pthread_mutex_unlock(&L->mu);
    return s;
}

static void fail(Loop *L, int e) {
    pthread_mutex_lock(&L->mu);
    atomic_store(&L->err, e);
    pthread_cond_broadcast(&L->cv);
    pthread_mutex_unlock(&L->mu);
}

static void *worker(void *u) {
    Loop *L = u;
    nxplat_thread_nice(10);   // (this thread only; the screen's thread is not slowed)
    int i = 0;
    uint64_t loops = 0, n = 0;
    int64_t t0 = 0;
    for (;;) {
        pthread_mutex_lock(&L->mu);
        bool s = L->stop;
        pthread_mutex_unlock(&L->mu);
        if (s) break;
        int r = syshost_movie__vdec_receive(&L->v, L->f);
        if (r == 0) {
            if (convert(L, L->f, L->back) < 0) { av_frame_unref(L->f); fail(L, SYSHOST_MOVIE_LOOP_E_DECODER); break; }
            av_frame_unref(L->f);
            // (paced by the frame count at the file's rate; a frame later than one frame time restarts the clock)
            int64_t due = t0 + (int64_t)n * L->frame_ns, now = mono_ns();
            if (!n) t0 = due = now;
            else if (now > due + L->frame_ns) atomic_fetch_add(&L->late, 1), t0 = now - (int64_t)n * L->frame_ns, due = now;
            else if (wait_until(L, due)) break;
            L->slot_seq[L->back] = ++n;
            L->back = atomic_exchange(&L->mid, L->back | MID_FRESH) & 3u;
            atomic_store(&L->frames, n);
            atomic_store(&L->hw, L->v.hw ? 1u : 0u);
            if (n == 1) {
                pthread_mutex_lock(&L->mu);
                L->first = true;
                pthread_cond_broadcast(&L->cv);
                pthread_mutex_unlock(&L->mu);
            }
            continue;
        }
        if (r != AVERROR(EAGAIN)) { fail(L, SYSHOST_MOVIE_LOOP_E_DECODER); break; }
        // the next packet; after the last one the first again (a key frame), later in time by one loop
        AVPacket *p = L->pk[i];
        int64_t add = (int64_t)loops * L->loop_ts;
        p->pts = L->pts0[i] == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : L->pts0[i] + add;
        p->dts = L->dts0[i] == AV_NOPTS_VALUE ? AV_NOPTS_VALUE : L->dts0[i] + add;
        int sr = syshost_movie__vdec_send(&L->v, p);
        if (sr == AVERROR(EAGAIN)) continue;   // (output first: receive again, same packet next)
        if (sr < 0) { fail(L, SYSHOST_MOVIE_LOOP_E_DECODER); break; }
        if (++i == L->npk) i = 0, loops++, atomic_store(&L->loops, loops);
    }
    return NULL;
}

// read the file's video packets; fills L->pk, the timestamps, the decoder's parameters copy and the rate
static int read_file(Loop *L, const char *path, AVCodecParameters **par, double *fps) {
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, path, NULL, NULL) < 0) return SYSHOST_MOVIE_LOOP_E_FILE;
    int rc = SYSHOST_MOVIE_LOOP_E_FILE, vi = -1, cap = 0;
    if (avformat_find_stream_info(fmt, NULL) < 0) goto out;
    for (unsigned k = 0; k < fmt->nb_streams; k++)
        if (fmt->streams[k]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = (int)k; break; }
    if (vi < 0) goto out;
    AVStream *st = fmt->streams[vi];
    *fps = st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0 ? av_q2d(st->avg_frame_rate)
         : st->r_frame_rate.num > 0 && st->r_frame_rate.den > 0 ? av_q2d(st->r_frame_rate) : 24.0;
    if (*fps < 1 || *fps > 240) *fps = 24.0;
    if (!(*par = avcodec_parameters_alloc()) || avcodec_parameters_copy(*par, st->codecpar) < 0) { rc = SYSHOST_MOVIE_LOOP_E_MEMORY; goto out; }
    L->spc = st->codecpar->color_space, L->range = st->codecpar->color_range;
    int64_t lo = INT64_MAX, hi = INT64_MIN, last_dur = 0;
    for (;;) {
        if (L->npk == cap) {
            cap = cap ? cap * 2 : 256;
            AVPacket **np = realloc(L->pk, sizeof *np * (size_t)cap);
            int64_t *a = realloc(L->pts0, sizeof *a * (size_t)cap), *b = a ? realloc(L->dts0, sizeof *b * (size_t)cap) : NULL;
            if (np) L->pk = np;
            if (a) L->pts0 = a;
            if (b) L->dts0 = b;
            if (!np || !a || !b) { rc = SYSHOST_MOVIE_LOOP_E_MEMORY; goto out; }
        }
        AVPacket *p = av_packet_alloc();
        if (!p) { rc = SYSHOST_MOVIE_LOOP_E_MEMORY; goto out; }
        if (av_read_frame(fmt, p) < 0) { av_packet_free(&p); break; }
        if (p->stream_index != vi) { av_packet_free(&p); continue; }
        if (!L->npk && !(p->flags & AV_PKT_FLAG_KEY)) { av_packet_free(&p); goto out; }
        L->bytes += (size_t)p->size;
        if (L->bytes > SYSHOST_MOVIE_LOOP_MAX_BYTES) { av_packet_free(&p); goto out; }
        L->pts0[L->npk] = p->pts, L->dts0[L->npk] = p->dts;
        int64_t t = p->pts != AV_NOPTS_VALUE ? p->pts : p->dts;
        if (t != AV_NOPTS_VALUE) { if (t < lo) lo = t; if (t > hi) hi = t, last_dur = p->duration; }
        L->pk[L->npk++] = p;
    }
    if (!L->npk) goto out;
    AVRational frame_tb = {(int)(1000 + 0.5), (int)(*fps * 1000 + 0.5)};   // (one frame, in seconds)
    if (last_dur <= 0) last_dur = av_rescale_q(1, frame_tb, st->time_base);
    if (last_dur <= 0) last_dur = 1;
    L->loop_ts = hi >= lo ? hi - lo + last_dur : (int64_t)L->npk * last_dur;
    rc = 0;
out:
    avformat_close_input(&fmt);
    return rc;
}

int syshost_movie__loop_open(const char *path, uint32_t max_w, uint32_t max_h, void **out) {
    *out = NULL;
    if (!syshost_movie__ff_load()) return SYSHOST_MOVIE_LOOP_E_FFMPEG;
    Loop *L = calloc(1, sizeof *L);
    if (!L) return SYSHOST_MOVIE_LOOP_E_MEMORY;
    pthread_mutex_init(&L->mu, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&L->cv, &ca);
    pthread_condattr_destroy(&ca);
    AVCodecParameters *par = NULL;
    double fps = 24.0;
    int rc = read_file(L, path, &par, &fps);
    if (rc) goto bad;
    // the output size: the video's, fitted into max_w x max_h keeping the aspect (even sides)
    uint32_t sw = (uint32_t)par->width, sh = (uint32_t)par->height;
    if (!sw || !sh || sw > SYSHOST_MOVIE_LOOP_MAX_SIDE || sh > SYSHOST_MOVIE_LOOP_MAX_SIDE) { rc = SYSHOST_MOVIE_LOOP_E_FILE; goto bad; }
    L->w = sw, L->h = sh;
    if ((max_w && L->w > max_w) || (max_h && L->h > max_h)) {
        double k = 1.0;
        if (max_w && sw > max_w) k = (double)max_w / sw;
        if (max_h && sh * k > max_h) k = (double)max_h / sh;
        L->w = (uint32_t)(sw * k) & ~1u, L->h = (uint32_t)(sh * k) & ~1u;
        if (L->w < 2) L->w = 2;
        if (L->h < 2) L->h = 2;
    }
    L->stride = (L->w * 4 + 63) & ~63u;
    for (int i = 0; i < 3; i++)
        if (posix_memalign((void **)&L->slot[i], 64, (size_t)L->stride * L->h)) { L->slot[i] = NULL; rc = SYSHOST_MOVIE_LOOP_E_MEMORY; goto bad; }
    for (int i = 0; i < 3; i++) memset(L->slot[i], 0, (size_t)L->stride * L->h);
    L->back = 0, L->front = 2, L->mid = 1;
    L->frame_ns = (int64_t)(1e9 / fps);
    if (!(L->f = av_frame_alloc())) { rc = SYSHOST_MOVIE_LOOP_E_MEMORY; goto bad; }
    if (syshost_movie__vdec_open(&L->v, par, 1, NULL) < 0) { rc = SYSHOST_MOVIE_LOOP_E_DECODER; goto bad; }
    L->vopen = true;
    snprintf(L->method, sizeof L->method, "%s", L->v.method);
    // (the RGBA conversion's context is made at the first frame, before open returns: convert() also re-makes it if
    // the decoder's output format changes, e.g. a hardware fallback)
    if (pthread_create(&L->th, NULL, worker, L)) { rc = SYSHOST_MOVIE_LOOP_E_MEMORY; goto bad; }
    L->th_on = true;
    {   // the first frame (or the failure) before open returns
        int64_t until = mono_ns() + LOOP_OPEN_WAIT_S * 1000000000ll;
        struct timespec ts = {(time_t)(until / 1000000000ll), (long)(until % 1000000000ll)};
        pthread_mutex_lock(&L->mu);
        while (!L->first && !atomic_load(&L->err))
            if (pthread_cond_timedwait(&L->cv, &L->mu, &ts) == ETIMEDOUT) break;
        bool ok = L->first;
        pthread_mutex_unlock(&L->mu);
        if (!ok) { rc = atomic_load(&L->err) ? atomic_load(&L->err) : SYSHOST_MOVIE_LOOP_E_DECODER; goto bad; }
    }
    syshost_movie__log("[movie] loop: %s, %s %ux%u -> %ux%u at %.3f fps, %d packets (%zu bytes) a loop, decoder %s, ffmpeg %s",
                       path, avcodec_get_name(par->codec_id), sw, sh, L->w, L->h, fps, L->npk, L->bytes, L->method,
                       syshost_movie__ff_origin());
    avcodec_parameters_free(&par);
    *out = L;
    return 0;
bad:
    if (L->th_on) {
        pthread_mutex_lock(&L->mu);
        L->stop = true;
        pthread_cond_broadcast(&L->cv);
        pthread_mutex_unlock(&L->mu);
        pthread_join(L->th, NULL);
    }
    syshost_movie__log("[movie] loop: %s not played (%s)", path,
                       rc == SYSHOST_MOVIE_LOOP_E_FILE ? "no video, not a file we read, or no key frame first" :
                       rc == SYSHOST_MOVIE_LOOP_E_DECODER ? "no decoder, or no first frame" : "out of memory");
    if (par) avcodec_parameters_free(&par);
    loop_free(L);
    return rc;
}

int syshost_movie__loop_frame(void *u, const uint8_t **rgba, uint32_t *w, uint32_t *h, uint32_t *stride, uint64_t *seq) {
    Loop *L = u;
    int e = atomic_load(&L->err);
    if (e) return e;
    if (atomic_load(&L->mid) & MID_FRESH) L->front = atomic_exchange(&L->mid, L->front) & 3u;
    uint64_t s = L->slot_seq[L->front];
    if (rgba) *rgba = L->slot[L->front];
    if (w) *w = L->w;
    if (h) *h = L->h;
    if (stride) *stride = L->stride;
    if (seq) *seq = s;
    int fresh = s != L->reader_seq;
    L->reader_seq = s;
    return fresh;
}

void syshost_movie__loop_close(void *u) {
    Loop *L = u;
    if (!L) return;
    pthread_mutex_lock(&L->mu);
    L->stop = true;
    pthread_cond_broadcast(&L->cv);
    pthread_mutex_unlock(&L->mu);
    if (L->th_on) pthread_join(L->th, NULL);
    syshost_movie__log("[movie] loop: closed after %llu frames, %llu loops, %llu late, decoder %s",
                       (unsigned long long)atomic_load(&L->frames), (unsigned long long)atomic_load(&L->loops),
                       (unsigned long long)atomic_load(&L->late), L->v.method);
    loop_free(L);
}

int syshost_movie__loop_stats(void *u, SyshostMovieLoopStats *o) {
    Loop *L = u;
    SyshostMovieLoopStats s = {.size = sizeof s, .w = L->w, .h = L->h, .frames = atomic_load(&L->frames),
                               .loops = atomic_load(&L->loops), .late = atomic_load(&L->late), .packets = (uint32_t)L->npk,
                               .hw = atomic_load(&L->hw)};
    snprintf(s.method, sizeof s.method, "%s", L->method);
    memcpy(o, &s, o->size < sizeof s ? o->size : sizeof s);
    o->size = o->size < sizeof s ? o->size : (uint32_t)sizeof s;
    return 0;
}
