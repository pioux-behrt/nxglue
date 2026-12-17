// include/syshost_movie_transcode.h: the per-box movie transcode (CONTRACTS 4.14.2; owner rule 11-22, proposal
// proposals/sys-host/20261122-movie-h264-transcode.md). At setup, once per box: movies whose codec has no hardware
// decode here, where another codec has one (H.264 with no hardware path but VP9 with one: stock Fedora Mesa / Intel
// drivers; VP9 with none but H.264 with one: some ARM boards), are transcoded into the port's cache folder. The
// movie HLE then opens the cached copy (setting MOVIE_TRANSCODE_DIR = the same folder), the original otherwise. The
// originals are never written. Frame count, timestamps and audio are kept (checked after each file).
// Part of libsyshost_movie.a. SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_TRANSCODE_H
#define SYSHOST_MOVIE_TRANSCODE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct SyshostMovieTranscode {
    uint32_t size;          // sizeof(SyshostMovieTranscode)
    const char *romfs_dir;  // the game's extracted romfs/ folder (read only)
    const char *out_dir;    // the cache folder (created; the port's data folder, e.g. <data>/movie-transcode)
    void *user;
    // optional: done <= total, in microseconds of movie; step = the file being transcoded
    void (*progress)(void *user, uint64_t done, uint64_t total, const char *step);
    int (*cancelled)(void *user);              // optional: non-zero = stop (polled per packet)
    void (*log)(void *user, const char *line); // optional: one line, no newline; NULL = stderr
} SyshostMovieTranscode;

// results: >= 0 = the number of movies transcoded (run) or still to transcode (plan); 0 also when the rule says
// nothing to do on this box (the reason is logged and in why)
#define SYSHOST_MOVIE_TC_E_INVALID   -1   // bad arguments
#define SYSHOST_MOVIE_TC_E_FFMPEG    -2   // no FFmpeg (movies are not played either)
#define SYSHOST_MOVIE_TC_E_NOTOOL    -3   // movies need it, but no loaded FFmpeg has a decoder + encoder + muxer for it
#define SYSHOST_MOVIE_TC_E_CANCELLED -4
#define SYSHOST_MOVIE_TC_E_FAILED    -5   // a file failed (why says which); files done before it stay in the cache

// Dry run: probe this box, scan the romfs, count the movies that need a transcode and are not in the cache yet.
// Setup's needed(): > 0 = run the phase.
int syshost_movie_transcode_plan(const SyshostMovieTranscode *t, char *why, size_t n);
// Transcode them (the cache's manifest is rewritten after every file, so a cancelled run resumes).
int syshost_movie_transcode_run(const SyshostMovieTranscode *t, char *why, size_t n);
// The cache folder the movie HLE opens transcoded copies from at run time (core/binders/nxglue_setup.h calls it with its
// phase's out_dir before the game boots; a typed value, never the environment: owner 12-06). NULL or "" = none. The
// setting MOVIE_TRANSCODE_DIR (the player's / a test's override) wins; MOVIE_TRANSCODE=off turns the lookup off.
void syshost_movie_transcode_use(const char *dir);

#ifdef __cplusplus
}
#endif
#endif
