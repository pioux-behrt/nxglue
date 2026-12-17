// tests/movie/t_movie_loop.c: the host-side loop player (include/syshost_movie_loop.h, CONTRACTS 4.14.1) through its
// public calls only: no FFmpeg header, none linked; the dispatcher loads the FFmpeg of T_FFMPEG_DIR (one run per
// backend major, `make test-movie`). Clip: tests/movie/data/clip-vp9-gop8.webm (128x72, 48 frames, key frame every 8,
// hidden alt-ref frames; synthetic testsrc2). Software decode (MOVIE_HWDEC=off): the pictures are exact.
// The allocation check counts every malloc / calloc / realloc / posix_memalign / aligned_alloc / memalign of the
// process (this file defines them; -rdynamic binds the dlopen'ed FFmpeg to them too) during the second loop.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "th.h"
#include "syshost_movie_loop.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <time.h>
#include "../../src/front/nxglue_debug.h"

unsigned syshost_movie__select_major(void);   // (movie_backend.h's test hook: 0 = no FFmpeg chosen)

// ---- the counting allocator
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);
extern void __libc_free(void *);
#define BIG_BYTES 4096u   // (a frame-sized buffer of the test clip: RGBA 36864 B, a chroma plane 2304 B... the luma 9216 B)
static atomic_int g_on;
static atomic_ulong g_calls, g_big;
static atomic_size_t g_max;
static void note(size_t n) {
    if (!atomic_load_explicit(&g_on, memory_order_relaxed)) return;
    atomic_fetch_add(&g_calls, 1);
    if (n >= BIG_BYTES) atomic_fetch_add(&g_big, 1);
    size_t m = atomic_load(&g_max);
    while (n > m && !atomic_compare_exchange_weak(&g_max, &m, n)) {}
}
void *malloc(size_t n) { note(n); return __libc_malloc(n); }
void *calloc(size_t a, size_t b) { note(a * b); return __libc_calloc(a, b); }
void *realloc(void *p, size_t n) { note(n); return __libc_realloc(p, n); }
void free(void *p) { __libc_free(p); }
void *memalign(size_t a, size_t n) { note(n); return __libc_memalign(a, n); }
void *aligned_alloc(size_t a, size_t n) { note(n); return __libc_memalign(a, n); }
int posix_memalign(void **p, size_t a, size_t n) {
    note(n);
    void *r = __libc_memalign(a, n);
    if (!r) return ENOMEM;
    *p = r;
    return 0;
}

// ---- helpers
static void use_ffmpeg(void) {
    const char *d = getenv("T_FFMPEG_DIR");
    if (!d || !*d) TH_SKIP("T_FFMPEG_DIR not set");
    setenv("SYSHOST_MOVIE_FFMPEG", "bundled", 1);
    setenv("NXGLUE_FFMPEG_DIR", d, 1);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec", "off");
}
static const char *clip(char *buf, size_t n) {
    const char *d = getenv("T_MOVIE_DATA");
    snprintf(buf, n, "%s/clip-vp9-gop8.webm", d && *d ? d : "tests/movie/data");
    return buf;
}
static void nap_ms(int ms) { struct timespec ts = {0, ms * 1000000L}; nanosleep(&ts, NULL); }
static SyshostMovieLoopStats stats(SyshostMovieLoop *l) {
    SyshostMovieLoopStats s = {.size = sizeof s};
    CHECK(syshost_movie_loop_stats(l, &s) == 0);
    return s;
}

// a missing file, a file that is not a video, bad arguments: an error, nothing chosen or left running
static void t_loop_fallback_inputs(void) {
    use_ffmpeg();
    SyshostMovieLoop *l = (SyshostMovieLoop *)1;
    char p[512];
    snprintf(p, sizeof p, "%s/none.webm", th_tmpdir());
    CHECK(syshost_movie_loop_open(p, 0, 0, &l) == SYSHOST_MOVIE_LOOP_E_FILE && l == NULL);
    CHECK(syshost_movie__select_major() == 0);   // (a missing file never loads FFmpeg)
    snprintf(p, sizeof p, "%s/notes.webm", th_tmpdir());
    FILE *f = fopen(p, "w");
    CHECK(f);
    fputs("not a video\n", f);
    fclose(f);
    CHECK(syshost_movie_loop_open(p, 0, 0, &l) == SYSHOST_MOVIE_LOOP_E_FILE && l == NULL);
    CHECK(syshost_movie__select_major() == 0);   // (the failed open forgot the choice it made)
    CHECK(syshost_movie_loop_open(NULL, 0, 0, &l) == SYSHOST_MOVIE_LOOP_E_INVALID);
    CHECK(syshost_movie_loop_open(clip(p, sizeof p), 0, 0, NULL) == SYSHOST_MOVIE_LOOP_E_INVALID);
    CHECK(syshost_movie_loop_open(clip(p, sizeof p), 99999, 0, &l) == SYSHOST_MOVIE_LOOP_E_INVALID);
    CHECK(syshost_movie_loop_frame(NULL, NULL, NULL, NULL, NULL, NULL) == SYSHOST_MOVIE_LOOP_E_INVALID);
    syshost_movie_loop_close(NULL);
    setenv("SYSHOST_MOVIE_FFMPEG", "off", 1);   // (no FFmpeg: E_FFMPEG, the caller's fallback)
    CHECK(syshost_movie_loop_open(clip(p, sizeof p), 0, 0, &l) == SYSHOST_MOVIE_LOOP_E_FFMPEG && l == NULL);
}

// the loop wraps: over two loops the frame count is twice the file's, seq rises by one per frame and never goes
// back, and the first frame of the second loop is the first frame's picture again
static void t_loop_wrap(void) {
    use_ffmpeg();
    char p[512];
    SyshostMovieLoop *l = NULL;
    CHECK(syshost_movie_loop_open(clip(p, sizeof p), 0, 0, &l) == 0 && l);
    CHECK(syshost_movie__select_major() != 0);
    SyshostMovieLoopStats s = stats(l);
    CHECK(s.w == 128 && s.h == 72 && s.packets == 48 && !s.hw && !strcmp(s.method, "software"));
    const uint32_t P = s.packets;
    static uint8_t first[128 * 72 * 4], second[128 * 72 * 4], wrap[128 * 72 * 4];
    bool got1 = false, got2 = false, gotw = false;
    uint64_t last = 0, seen = 0;
    for (int ms = 0; ms < 30000; ms++) {
        const uint8_t *px;
        uint32_t w, h, stride;
        uint64_t seq;
        int r = syshost_movie_loop_frame(l, &px, &w, &h, &stride, &seq);
        CHECK(r >= 0);
        CHECK(w == 128 && h == 72 && stride >= 512 && seq >= last);
        if (r == 1) {
            CHECK(seq > last);
            seen++, last = seq;
            for (uint32_t y = 0; y < h; y++) {
                uint8_t *dst = seq == 1 ? first : seq == 2 ? second : seq == P + 1 ? wrap : NULL;
                if (dst) memcpy(dst + y * 512, px + (size_t)y * stride, 512);
            }
            got1 |= seq == 1, got2 |= seq == 2, gotw |= seq == P + 1;
        } else CHECK(seq == last);
        if (last >= 2 * P + 1) break;
        nap_ms(1);
    }
    s = stats(l);
    printf("loop-wrap frames=%llu loops=%llu late=%llu seen=%llu\n", (unsigned long long)s.frames, (unsigned long long)s.loops,
           (unsigned long long)s.late, (unsigned long long)seen);
    CHECK(last >= 2 * P + 1 && s.frames >= 2 * P + 1 && s.loops >= 2);
    CHECK(got1 && got2 && gotw);
    CHECK(memcmp(first, second, sizeof first) != 0);   // (the pattern moves: the next check means something)
    CHECK(memcmp(first, wrap, sizeof first) == 0);      // (the wrap shows frame 0 again)
    EXPECT(seen >= 2 * P);                              // (polled every ms at the clip's rate: no frame missed)
    syshost_movie_loop_close(l);
    CHECK(syshost_movie__select_major() == 0);          // (the last close forgets the choice the open made)
}

// no allocation of a frame-sized buffer (>= 4 KiB) anywhere in the process during the second loop; the count of small
// ones (FFmpeg's own reference objects) is printed
static void t_loop_no_frame_allocs(void) {
    use_ffmpeg();
    char p[512];
    SyshostMovieLoop *l = NULL;
    CHECK(syshost_movie_loop_open(clip(p, sizeof p), 0, 0, &l) == 0);
    const uint64_t P = stats(l).packets;
    for (int ms = 0; ms < 20000 && stats(l).frames < P + 1; ms++) nap_ms(1);
    uint64_t f0 = stats(l).frames;
    atomic_store(&g_calls, 0), atomic_store(&g_big, 0), atomic_store(&g_max, 0);
    atomic_store(&g_on, 1);
    for (int ms = 0; ms < 20000 && stats(l).frames < f0 + P; ms++) {
        const uint8_t *px;
        syshost_movie_loop_frame(l, &px, NULL, NULL, NULL, NULL);
        nap_ms(1);
    }
    atomic_store(&g_on, 0);
    uint64_t df = stats(l).frames - f0;
    printf("loop-allocs frames=%llu calls=%lu big=%lu max_bytes=%zu (calls per frame %.1f)\n", (unsigned long long)df,
           atomic_load(&g_calls), atomic_load(&g_big), atomic_load(&g_max), df ? (double)atomic_load(&g_calls) / (double)df : 0.0);
    CHECK(df >= P);
    CHECK(atomic_load(&g_big) == 0);
    syshost_movie_loop_close(l);
}

// a size limit scales the frames down, keeping the aspect
static void t_loop_scaled(void) {
    use_ffmpeg();
    char p[512];
    SyshostMovieLoop *l = NULL;
    CHECK(syshost_movie_loop_open(clip(p, sizeof p), 64, 64, &l) == 0);
    const uint8_t *px = NULL;
    uint32_t w = 0, h = 0, stride = 0;
    uint64_t seq = 0;
    CHECK(syshost_movie_loop_frame(l, &px, &w, &h, &stride, &seq) == 1 && seq >= 1 && px);
    CHECK(w == 64 && h == 36 && stride >= 256);
    syshost_movie_loop_close(l);
}

static const th_case cases[] = {
    TH_CASE(t_loop_fallback_inputs, "CONTRACTS 4.14.1 errors (the caller's fallback)"),
    TH_CASE(t_loop_wrap, "CONTRACTS 4.14.1 the wrap"),
    TH_CASE(t_loop_no_frame_allocs, "CONTRACTS 4.14.1 no frame-sized allocation after open"),
    TH_CASE(t_loop_scaled, "CONTRACTS 4.14.1 max size"),
};
TH_MAIN(cases)
