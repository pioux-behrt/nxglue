// src/movie/movie_backend.h: one FFmpeg-major backend of the movie HLE, as the dispatcher (movie_sel.c) sees it
// (CONTRACTS 4.14 "FFmpeg at run time", r19). No FFmpeg types: the dispatcher is compiled without FFmpeg headers.
// Backends: syshost_movie_bk_<libavcodec major> (movie_bk.h), defined in movie_ff.c.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_BACKEND_H
#define SYSHOST_MOVIE_BACKEND_H
#include "syshost_movie.h"
#include "syshost_movie_loop.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// the per-box transcode's progress and cancel (movie_tc.c; done / total in microseconds of the file)
typedef struct MovieTcIo {
    void *u;
    int (*cancelled)(void *u);
    void (*progress)(void *u, uint64_t done, uint64_t total);
} MovieTcIo;

typedef struct SyshostMovieBackend {
    unsigned major;        // libavcodec major its code was compiled for (61 FFmpeg 7, 62 FFmpeg 8, 63 FFmpeg 9)
    unsigned ffmpeg;       // the FFmpeg release major (major - 54)
    const char *headers;   // libavcodec version of the headers it was compiled against ("Lavc62.11.100")
    // the movie HLE itself (movie.c of this major)
    int (*init)(const SyshostMovieHost *host);
    void (*entry)(uint32_t id, const SyshostMovieCall *k);
    const char *(*entry_name)(uint32_t entry);
    void (*reset)(void);
    void (*stats)(SyshostMovieStats *out);
    void (*summary)(void);
    // its FFmpeg (movie_ff.c): open from `where` = a folder, NULL (the sonames through the search path) or "process"
    // (the symbols already in the process); kind ("system", "bundled", "process") names the origin. Every library must
    // have this backend's major. true = open (the previous one of this backend is closed first); why = the reason not.
    bool (*ff_open)(const char *kind, const char *where, char *why, size_t n);
    void (*ff_close)(void);
    const char *(*ff_origin)(void);
    unsigned (*ff_version)(void);   // avcodec_version() of the open FFmpeg, 0 = none
    // after ff_open: for EVERY codec of `codecs` (','-list of FFmpeg codec names; each is decoded by that FFmpeg's own decoder for it) the first usable method of this
    // machine's order (MOVIE_HWDEC), as "h264 rkmpp, vp9 rkmpp"; "" = some codec has none. skipped gets
    // "codec method (why), ..." for the ones not usable. Opens (and frees) a hardware device for hwaccel methods.
    void (*hw_usable)(const char *codecs, char *out, size_t n, char *skipped, size_t sn);
    // the host-side loop player (movie_loop.c of this major; syshost_movie_loop.h, SYSHOST_MOVIE_VERSION 3): the
    // public calls with the backend's own loop object (void *) in place of SyshostMovieLoop
    int (*loop_open)(const char *path, uint32_t max_w, uint32_t max_h, void **out);
    int (*loop_frame)(void *loop, const uint8_t **rgba, uint32_t *w, uint32_t *h, uint32_t *stride, uint64_t *seq);
    void (*loop_close)(void *loop);
    int (*loop_stats)(void *loop, SyshostMovieLoopStats *out);
    // the backend's own profile reader (movie.c): nxglue_profile_use (syshost_movie_profile_use)
    int (*profile_use)(const char *path);
    // the per-box transcode (movie_tc.c of this major; CONTRACTS 4.14.2), after ff_open: a file's video codec (FFmpeg
    // name) and duration; whether this FFmpeg can transcode src -> target (enc = the encoder it would use); one file.
    // 0 ok, -1 no (why says why).
    int (*tc_probe)(const char *path, char *codec, size_t n, uint64_t *dur_us);
    int (*tc_can)(const char *src_codec, const char *target, char *enc, size_t en, char *why, size_t wn);
    int (*tc_file)(const char *src, const char *dst, const char *enc, const MovieTcIo *io, uint64_t *frames, char *why, size_t wn);
    void (*tc_use)(const char *dir);   // syshost_movie_transcode_use: the setup binder cache folder (movie.c of this major)
} SyshostMovieBackend;

// movie_loop.c (each backend's; movie_bk.h renames them per major)
int syshost_movie__loop_open(const char *path, uint32_t max_w, uint32_t max_h, void **out);
int syshost_movie__loop_frame(void *loop, const uint8_t **rgba, uint32_t *w, uint32_t *h, uint32_t *stride, uint64_t *seq);
void syshost_movie__loop_close(void *loop);
int syshost_movie__loop_stats(void *loop, SyshostMovieLoopStats *out);
// movie.c (each backend's; movie_bk.h renames it per major)
int syshost_movie__profile_use(const char *path);
// movie_tc.c (each backend's)
int syshost_movie__tc_probe(const char *path, char *codec, size_t n, uint64_t *dur_us);
int syshost_movie__tc_can(const char *src_codec, const char *target, char *enc, size_t en, char *why, size_t wn);
int syshost_movie__tc_file(const char *src, const char *dst, const char *enc, const MovieTcIo *io, uint64_t *frames, char *why, size_t wn);
void syshost_movie__tc_use(const char *dir);   // movie.c (each backend)

// the dispatcher's test hooks (movie_sel.c): forget the choice (closing what was opened), choose again now, and which
// backend was chosen (its libavcodec major; 0 = none yet)
void syshost_movie__select_reset(void);
bool syshost_movie__select(void);
unsigned syshost_movie__select_major(void);
#endif
