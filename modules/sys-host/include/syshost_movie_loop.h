// sys-host: the host-side looping video player (CONTRACTS 4.14.1, SYSHOST_MOVIE_VERSION 3). A video file played
// on a loop for the host's own screens (the AAA theme's setup / loading background), decoded with the movie HLE's
// FFmpeg and decoder seam (libsyshost_movie.a: FFmpeg loaded at run time, hardware first by the device order,
// software fallback). Not a guest movie: no SDK entry, no audio (a file's audio streams are ignored).
// The file is read into memory once and its packets are kept (a short clip: the AAA loop is 4.2 MB); a worker thread
// (nice +10, one decode thread) decodes them at the file's frame rate, converts each frame to RGBA8 in one of three
// buffers made at open, and after the last packet starts again at the first (it must be a key frame), so the loop
// wraps with no seek and no decoder reset. Nothing frame-sized is allocated after open; our code allocates nothing
// after open (FFmpeg's own small reference objects are FFmpeg's).
// Calls: any one thread for a given loop (the setup binder's main thread). The FFmpeg choice (movie_sel.c) is the
// same as for movies: when no movie has chosen one yet, the first open chooses it, and the last close forgets that
// choice again (a game's first movie then chooses with the game's host table).
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_LOOP_H
#define SYSHOST_MOVIE_LOOP_H
#include <stdint.h>
// (no include of syshost_movie.h: this header belongs to the sys-host layer, tools/layers.tsv; the version number
// SYSHOST_MOVIE_VERSION that names these calls is there: 3 the loop player, 4 syshost_movie_profile_use)
#ifndef SYSHOST_MOVIE_API
#define SYSHOST_MOVIE_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SyshostMovieLoop SyshostMovieLoop;

#define SYSHOST_MOVIE_LOOP_OK          0
#define SYSHOST_MOVIE_LOOP_E_INVALID  -1   // NULL path / out, max_w or max_h over 8192
#define SYSHOST_MOVIE_LOOP_E_FILE     -2   // the file does not open, has no video stream, or its first packet is not a key frame
#define SYSHOST_MOVIE_LOOP_E_FFMPEG   -3   // no usable FFmpeg (MOVIE_FFMPEG off, none found)
#define SYSHOST_MOVIE_LOOP_E_DECODER  -4   // no decoder for the stream, or the first frame did not decode
#define SYSHOST_MOVIE_LOOP_E_MEMORY   -5
#define SYSHOST_MOVIE_LOOP_MAX_SIDE  8192u
#define SYSHOST_MOVIE_LOOP_MAX_BYTES (64u << 20)   // the file's packets kept in memory: a longer clip fails with E_FILE

// Open path and start playing it. The frames are scaled (bilinear, keeping the aspect) to fit max_w x max_h when the
// video is larger (0: no limit). Blocks until the first frame is decoded (so a file that does not decode fails here,
// not later). One "[movie] loop: ..." log line (the file, its size and rate, the decoder, the FFmpeg). 0 or E_*.
SYSHOST_MOVIE_API int syshost_movie_loop_open(const char *path, uint32_t max_w, uint32_t max_h, SyshostMovieLoop **out);
// The newest decoded frame: RGBA8 (sRGB-encoded, rows top-down), *stride bytes per row, valid until the next call
// on this loop or its close. *seq rises by one per frame decoded (1 = the first; it never goes back at the wrap).
// Returns 1 when *seq differs from the previous call's, 0 when it is the same frame again, < 0 (E_*) after a decode
// failure (the worker stopped; the caller falls back).
SYSHOST_MOVIE_API int syshost_movie_loop_frame(SyshostMovieLoop *loop, const uint8_t **rgba, uint32_t *w, uint32_t *h,
                                               uint32_t *stride, uint64_t *seq);
// Stop the worker and free everything (NULL: nothing). One "[movie] loop: closed ..." line (frames, loops, late).
SYSHOST_MOVIE_API void syshost_movie_loop_close(SyshostMovieLoop *loop);

typedef struct SyshostMovieLoopStats {
    uint32_t size;          // sizeof(SyshostMovieLoopStats)
    uint32_t w, h;          // the output size
    uint64_t frames;        // decoded and published
    uint64_t loops;         // wraps done
    uint64_t late;          // frames published after their time (the decoder fell behind)
    uint32_t packets;       // packets per loop
    uint32_t hw;            // 1: decoding on hardware now
    char method[24];        // the decoder method ("software", "rkmpp", "vaapi", ...)
} SyshostMovieLoopStats;
// Counters for tests and the log. 0 or E_INVALID.
SYSHOST_MOVIE_API int syshost_movie_loop_stats(SyshostMovieLoop *loop, SyshostMovieLoopStats *out);

// (SYSHOST_MOVIE_VERSION 4) the port profile file of this run (shared/profile: an app of many port units gives the
// selected unit's) for this archive's own readers (the FFmpeg choice and every backend's [hos] MOVIE_* lookups). Call it
// before any other call of the archive (NXGLUE_PROFILE still wins). path NULL = the default (nxglue.profile beside the
// executable), "none" = no profile. 0 ok; -1 a reader had already read its file (nothing changed there, logged); -2
// the path is too long.
SYSHOST_MOVIE_API int syshost_movie_profile_use(const char *path);

#ifdef __cplusplus
}
#endif
#endif
