// src/movie/movie_ff.c: one backend's FFmpeg, loaded at run time (movie_ff.h), and the backend table
// (movie_backend.h, syshost_movie_bk_<major>). Compiled once per FFmpeg major (movie_bk.h). Which FFmpeg a process
// uses is the dispatcher's choice (movie_sel.c: the process's own, a system one with usable hardware decode, the
// bundled one); this file opens what it is told to. The major of each of the four libraries must match the headers
// this was compiled with (an FFmpeg major changes struct layouts); a different major is never loaded.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#define MOVIE_FF_NO_REDIRECT
#include "movie_ff.h"
#include "movie_hw.h"
#include "movie_backend.h"
#include "nxplat_dl.h"     // (shared/plat)
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

_Static_assert(LIBAVCODEC_VERSION_MAJOR == MOVIE_BK, "movie_ff.c: the FFmpeg headers are not this backend's major");

SyshostMovieFF syshost_movie__ff;

enum { L_AVUTIL, L_SWSCALE, L_AVCODEC, L_AVFORMAT, L_N };
#define IDX_avutil L_AVUTIL
#define IDX_swscale L_SWSCALE
#define IDX_avcodec L_AVCODEC
#define IDX_avformat L_AVFORMAT
static const char *const k_name[L_N] = {"avutil", "swscale", "avcodec", "avformat"};
static const unsigned k_major[L_N] = {LIBAVUTIL_VERSION_MAJOR, LIBSWSCALE_VERSION_MAJOR, LIBAVCODEC_VERSION_MAJOR,
                                      LIBAVFORMAT_VERSION_MAJOR};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_state;            // 0 not tried, 1 loaded, -1 failed
static void *g_h[L_N];         // what we dlopen'ed (NULL: process symbols)
static char g_origin[320] = "none";


static void close_all(void *h[L_N]) {
    for (int i = L_N - 1; i >= 0; i--)
        if (h[i]) nxplat_dl_close(h[i]), h[i] = NULL;
}

// the table from handles h (NULL = the process); checks every symbol and the four majors
static bool fill(void *const h[L_N], char *why, size_t n) {
    SyshostMovieFF t;
#define X(lib, fn) \
    *(void **)&t.fn = nxplat_dl_sym(h[IDX_##lib] ? h[IDX_##lib] : NULL, #fn); \
    if (!t.fn) { snprintf(why, n, "no symbol %s", #fn); return false; }
    MOVIE_FF_FUNCS(X)
#undef X
    unsigned v[L_N] = {t.avutil_version(), t.swscale_version(), t.avcodec_version(), t.avformat_version()};
    for (int i = 0; i < L_N; i++)
        if (v[i] >> 16 != k_major[i]) {
            snprintf(why, n, "lib%s %u.%u.%u, the movie code needs major %u", k_name[i], v[i] >> 16, (v[i] >> 8) & 255,
                     v[i] & 255, k_major[i]);
            return false;
        }
    syshost_movie__ff = t;
    return true;
}

// dlopen the four libraries from dir (NULL = by soname, the normal search path)
static bool open_dir(const char *dir, void *h[L_N], char *why, size_t n) {
    for (int i = 0; i < L_N; i++) {
        char path[512], f[64];
        nxplat_dl_role_name(k_name[i], (int)k_major[i], f, sizeof f);
        if (dir) snprintf(path, sizeof path, "%s/%s", dir, f);
        else snprintf(path, sizeof path, "%s", f);
        if (dir && access(path, R_OK) != 0) { snprintf(why, n, "no %.200s", path); close_all(h); return false; }
        h[i] = nxplat_dl_open(path, NXPLAT_DL_LOCAL);
        if (!h[i]) { const char *e = nxplat_dl_error(); snprintf(why, n, "%.200s", e ? e : path); close_all(h); return false; }
    }
    if (!fill(h, why, n)) { close_all(h); return false; }
    return true;
}

// ------------------------------------------------------------------ the dispatcher's calls (movie_backend.h)
static bool bk_open(const char *kind, const char *where, char *why, size_t n) {
    pthread_mutex_lock(&g_lock);
    close_all(g_h);
    memset(&syshost_movie__ff, 0, sizeof syshost_movie__ff);
    g_state = 0;
    snprintf(g_origin, sizeof g_origin, "none");
    void *h[L_N] = {0};
    bool ok;
    if (where && !strcmp(where, "process")) {   // (a port links FFmpeg: use that one, two cannot coexist)
        ok = fill(h, why, n);
        if (ok) snprintf(g_origin, sizeof g_origin, "process");
    } else {
        ok = open_dir(where, h, why, n);
        if (ok && where) snprintf(g_origin, sizeof g_origin, "%s %.256s", kind, where);
        else if (ok) {
            NxplatDlInfo info;
            const char *at = nxplat_dl_addr((void *)syshost_movie__ff.avcodec_version, &info) == 0 && info.module ? info.module : "(search path)";
            snprintf(g_origin, sizeof g_origin, "%s %.256s", kind, at);
        }
    }
    if (ok) memcpy(g_h, h, sizeof h), g_state = 1;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

// (the dispatcher opened this backend's FFmpeg, or nothing usable was found: then the movie calls say "no FFmpeg")
bool syshost_movie__ff_load(void) {
    pthread_mutex_lock(&g_lock);
    bool ok = g_state > 0;
    pthread_mutex_unlock(&g_lock);
    return ok;
}

const char *syshost_movie__ff_origin(void) { return g_origin; }

void syshost_movie__ff_unload(void) {
    pthread_mutex_lock(&g_lock);
    close_all(g_h);
    memset(&syshost_movie__ff, 0, sizeof syshost_movie__ff);
    snprintf(g_origin, sizeof g_origin, "none");
    g_state = 0;
    pthread_mutex_unlock(&g_lock);
}

static unsigned bk_version(void) { return syshost_movie__ff_load() ? syshost_movie__ff.avcodec_version() : 0; }

const SyshostMovieBackend syshost_movie_bk = {
    .major = MOVIE_BK,
    .ffmpeg = MOVIE_BK - 54,
    .headers = LIBAVCODEC_IDENT,
    .init = syshost_movie_init,
    .entry = syshost_movie_entry,
    .entry_name = syshost_movie_entry_name,
    .reset = syshost_movie_reset,
    .stats = syshost_movie_stats,
    .summary = syshost_movie_summary,
    .ff_open = bk_open,
    .ff_close = syshost_movie__ff_unload,
    .ff_origin = syshost_movie__ff_origin,
    .ff_version = bk_version,
    .hw_usable = syshost_movie__hw_usable,
    .loop_open = syshost_movie__loop_open,
    .loop_frame = syshost_movie__loop_frame,
    .loop_close = syshost_movie__loop_close,
    .loop_stats = syshost_movie__loop_stats,
    .profile_use = syshost_movie__profile_use,
    .tc_probe = syshost_movie__tc_probe,
    .tc_can = syshost_movie__tc_can,
    .tc_file = syshost_movie__tc_file,
    .tc_use = syshost_movie__tc_use,
};
