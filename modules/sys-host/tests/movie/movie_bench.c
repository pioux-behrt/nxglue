// tests/movie/movie_bench.c: decode-only movie bench through the movie HLE's decoder seam (movie_hw.h), the same
// path a game's movie takes (demux, decode on the chosen method, download, NV12 packing into a 256-aligned buffer).
// Not part of `make test`; `make movie-bench` builds movie_bench_<libavcodec major> for each backend (no FFmpeg linked:
// the library chooses and loads it at run time, as in game; the binary must match the major chosen).
//   movie_bench FILE [ORDER=auto|off|method,...] [PACE=1] [THREADS=4] [SECONDS=0 (all)]
// PACE=1 plays at the file's own rate with a 4-frame lead (the HLE's output queue): CPU % of one core over the run
// and late frames (a frame ready after its presentation time = a dropped or late frame in game). PACE=0 decodes flat
// out (decode fps). One result line: "movie-bench method=... frames=... wall_s=... cpu_s=... cpu_pct=... late=...".
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include "syshost_movie.h"
#include "../../src/movie/movie_hw.h"
#include "../../src/movie/movie_backend.h"

static double now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec / 1e9; }
static double cpu(void) {
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6;
}
static void f_log(void *ctx, const char *line) { (void)ctx; fprintf(stderr, "%s\n", line); }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: movie_bench FILE [ORDER] [PACE] [THREADS] [SECONDS]\n"); return 2; }
    const char *file = argv[1], *order = argc > 2 ? argv[2] : "auto";
    int pace = argc > 3 ? atoi(argv[3]) : 1, threads = argc > 4 ? atoi(argv[4]) : 4;
    double limit = argc > 5 ? atof(argv[5]) : 0;
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.log = f_log;
    syshost_movie_init(&h);
    if (!syshost_movie__select()) { fprintf(stderr, "movie-bench: no FFmpeg\n"); return 1; }
    if (syshost_movie__select_major() != LIBAVCODEC_VERSION_MAJOR) {
        fprintf(stderr, "movie-bench: the FFmpeg chosen is libavcodec %u; this is movie_bench_%d\n", syshost_movie__select_major(),
                LIBAVCODEC_VERSION_MAJOR);
        return 3;   // (bench scripts then run the movie_bench_<major> that matches)
    }
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, file, NULL, NULL) < 0 || avformat_find_stream_info(fmt, NULL) < 0) {
        fprintf(stderr, "movie-bench: cannot open %s\n", file);
        return 1;
    }
    int vi = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = (int)i; break; }
    if (vi < 0) { fprintf(stderr, "movie-bench: no video\n"); return 1; }
    AVStream *st = fmt->streams[vi];
    AVCodecParameters *p = st->codecpar;
    double tb = av_q2d(st->time_base), fps = st->avg_frame_rate.num ? av_q2d(st->avg_frame_rate) : 30.0;
    MovieVdec v;
    if (syshost_movie__vdec_open(&v, p, threads, order) < 0) { fprintf(stderr, "movie-bench: no decoder\n"); return 1; }
    int w = p->width, hh = p->height, stride = (w + 255) & ~255, uv_off = stride * ((hh + 15) & ~15);
    uint8_t *nv12 = malloc((size_t)stride * ((hh + 15) & ~15) * 3 / 2);
    struct SwsContext *sws = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    int frames = 0, late = 0;
    double max_late = 0, lead = 4.0 / fps, first_pts = -1;
    double t0 = now(), c0 = cpu();
    bool eof = false;
    while (!eof) {
        if (av_read_frame(fmt, pkt) < 0) { syshost_movie__vdec_send(&v, NULL); eof = true; }
        else if (pkt->stream_index != vi) { av_packet_unref(pkt); continue; }
        else { syshost_movie__vdec_send(&v, pkt); av_packet_unref(pkt); }
        while (syshost_movie__vdec_receive(&v, f) == 0) {
            syshost_movie__frame_nv12(f, nv12, stride, w, hh, uv_off, &sws);
            double pts = f->pts != AV_NOPTS_VALUE ? f->pts * tb : frames / fps;
            if (first_pts < 0) first_pts = pts;
            frames++;
            if (pace) {
                double due = t0 + (pts - first_pts) + lead, t = now();
                if (t > due) { late++; if (t - due > max_late) max_late = t - due; }
                else if (due - t > lead) { struct timespec ts = {0, (long)((due - t - lead) * 1e9)}; nanosleep(&ts, NULL); }
            }
        }
        if (limit > 0 && now() - t0 > limit) break;
    }
    double wall = now() - t0, c = cpu() - c0;
    printf("movie-bench file=%s %dx%d %s method=%s ffmpeg=\"%s\" pace=%d threads=%d frames=%d wall_s=%.2f cpu_s=%.2f "
           "cpu_pct=%.1f decode_fps=%.1f late=%d max_late_ms=%.1f hw_frames=%llu sw_frames=%llu fallbacks=%llu\n",
           file, w, hh, avcodec_get_name(p->codec_id), v.method, syshost_movie__ff_origin(), pace, threads, frames, wall, c,
           wall > 0 ? 100.0 * c / wall : 0, wall > 0 ? frames / wall : 0, late, max_late * 1000, (unsigned long long)v.hw_frames,
           (unsigned long long)v.sw_frames, (unsigned long long)v.fallbacks);
    if (sws) sws_freeContext(sws);
    syshost_movie__vdec_close(&v);
    av_frame_free(&f);
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    free(nv12);
    return 0;
}
