// src/movie/movie_bk.h: per-FFmpeg-major names (CONTRACTS 4.14 "FFmpeg at run time", r19). movie.c, movie_ff.c and
// movie_hw.c are compiled once per FFmpeg major, each time against that major's headers (an FFmpeg major changes struct
// layouts and enum values, so one build cannot drive two majors). The Makefile force-includes this file with
// -DMOVIE_BK=<libavcodec major> (61 = FFmpeg 7, 62 = FFmpeg 8, 63 = FFmpeg 9): every global of those files gets the
// suffix _<major>, so all backends link into one archive. MOVIE_BK_IMPL (the backend sources only) also renames the
// public calls, which then belong to the dispatcher (movie_sel.c); a test compiled with this file but without
// MOVIE_BK_IMPL reaches one backend's internals and the dispatcher's public calls.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_BK_H
#define SYSHOST_MOVIE_BK_H
#ifndef MOVIE_BK
#error "movie_bk.h: MOVIE_BK (the libavcodec major of this backend) is not set"
#endif
#define MOVIE_BK_CAT2_(a, b) a##_##b
#define MOVIE_BK_CAT_(a, b) MOVIE_BK_CAT2_(a, b)
#define MOVIE_BK_NAME(x) MOVIE_BK_CAT_(x, MOVIE_BK)

#define syshost_movie_bk MOVIE_BK_NAME(syshost_movie_bk)
#define syshost_movie__ff MOVIE_BK_NAME(syshost_movie__ff)
#define syshost_movie__ff_load MOVIE_BK_NAME(syshost_movie__ff_load)
#define syshost_movie__ff_origin MOVIE_BK_NAME(syshost_movie__ff_origin)
#define syshost_movie__ff_unload MOVIE_BK_NAME(syshost_movie__ff_unload)
#define syshost_movie__log MOVIE_BK_NAME(syshost_movie__log)
#define syshost_movie__setting MOVIE_BK_NAME(syshost_movie__setting)
#define syshost_movie__vdec_open MOVIE_BK_NAME(syshost_movie__vdec_open)
#define syshost_movie__vdec_send MOVIE_BK_NAME(syshost_movie__vdec_send)
#define syshost_movie__vdec_receive MOVIE_BK_NAME(syshost_movie__vdec_receive)
#define syshost_movie__vdec_flush MOVIE_BK_NAME(syshost_movie__vdec_flush)
#define syshost_movie__vdec_close MOVIE_BK_NAME(syshost_movie__vdec_close)
#define syshost_movie__vdec_keep MOVIE_BK_NAME(syshost_movie__vdec_keep)
#define syshost_movie__hw_order_for MOVIE_BK_NAME(syshost_movie__hw_order_for)
#define syshost_movie__hw_order MOVIE_BK_NAME(syshost_movie__hw_order)
#define syshost_movie__hw_usable MOVIE_BK_NAME(syshost_movie__hw_usable)
#define syshost_movie__frame_nv12 MOVIE_BK_NAME(syshost_movie__frame_nv12)
#define syshost_movie__vdec_open_ex MOVIE_BK_NAME(syshost_movie__vdec_open_ex)
#define syshost_movie__vdec_download MOVIE_BK_NAME(syshost_movie__vdec_download)
#define syshost_movie__zc_enabled MOVIE_BK_NAME(syshost_movie__zc_enabled)
#define syshost_movie__zc_frame_ok MOVIE_BK_NAME(syshost_movie__zc_frame_ok)
#define syshost_movie__zc_planes MOVIE_BK_NAME(syshost_movie__zc_planes)
#define syshost_movie__zc_present MOVIE_BK_NAME(syshost_movie__zc_present)
#define syshost_movie__zc_held MOVIE_BK_NAME(syshost_movie__zc_held)
#define syshost_movie__zc_render_node MOVIE_BK_NAME(syshost_movie__zc_render_node)
#define syshost_movie__pkt_key MOVIE_BK_NAME(syshost_movie__pkt_key)
#define syshost_movie__loop_open MOVIE_BK_NAME(syshost_movie__loop_open)
#define syshost_movie__loop_frame MOVIE_BK_NAME(syshost_movie__loop_frame)
#define syshost_movie__loop_close MOVIE_BK_NAME(syshost_movie__loop_close)
#define syshost_movie__loop_stats MOVIE_BK_NAME(syshost_movie__loop_stats)
#define syshost_movie__profile_use MOVIE_BK_NAME(syshost_movie__profile_use)
#define syshost_movie__tc_probe MOVIE_BK_NAME(syshost_movie__tc_probe)
#define syshost_movie__tc_can MOVIE_BK_NAME(syshost_movie__tc_can)
#define syshost_movie__tc_file MOVIE_BK_NAME(syshost_movie__tc_file)
#define syshost_movie__tc_use MOVIE_BK_NAME(syshost_movie__tc_use)

#ifdef MOVIE_BK_IMPL
#define syshost_movie_init MOVIE_BK_NAME(syshost_movie_init)
#define syshost_movie_entry MOVIE_BK_NAME(syshost_movie_entry)
#define syshost_movie_entry_name MOVIE_BK_NAME(syshost_movie_entry_name)
#define syshost_movie_reset MOVIE_BK_NAME(syshost_movie_reset)
#define syshost_movie_stats MOVIE_BK_NAME(syshost_movie_stats)
#define syshost_movie_summary MOVIE_BK_NAME(syshost_movie_summary)
#endif
#endif
