// src/movie/movie_ff.h: the movie HLE's FFmpeg, loaded at run time (CONTRACTS 4.14 "FFmpeg at run time"). Every
// FFmpeg function the movie code calls goes through one table, filled when the dispatcher (movie_sel.c) opens this
// backend's FFmpeg: the one already in the process (a port that links it), else a system one, else the bundled one
// (settings MOVIE_FFMPEG, NXGLUE_FFMPEG_DIR, MOVIE_CODEC: movie_sel.c). Compiled once per FFmpeg major (movie_bk.h).
// The library archive itself has no link-time FFmpeg dependency. Public FFmpeg API only (LGPL, dynamic).
// FFmpeg API differences between the majors stay inside version checks in the file that uses them.
// Include it after the FFmpeg headers; MOVIE_FF_NO_REDIRECT (the loader) keeps the real names.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_FF_H
#define SYSHOST_MOVIE_FF_H
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
#include <stdbool.h>
#include <stddef.h>

// X(library, function). Libraries load in this order: avutil, swscale, avcodec, avformat.
#define MOVIE_FF_FUNCS(X) \
    X(avutil, avutil_version) X(avutil, av_frame_alloc) X(avutil, av_frame_clone) X(avutil, av_frame_free) \
    X(avutil, av_frame_unref) X(avutil, av_frame_move_ref) X(avutil, av_frame_copy_props) X(avutil, av_free) \
    X(avutil, av_freep) X(avutil, av_malloc) X(avutil, av_gettime_relative) X(avutil, av_rescale_q) \
    X(avutil, av_strerror) X(avutil, av_hwdevice_find_type_by_name) X(avutil, av_hwdevice_get_type_name) \
    X(avutil, av_hwdevice_ctx_create) X(avutil, av_hwframe_transfer_data) X(avutil, av_buffer_ref) \
    X(avutil, av_buffer_unref) X(avutil, av_get_pix_fmt_name) X(avutil, av_hwframe_map) X(avutil, av_frame_copy) \
    X(avutil, av_buffer_alloc) X(avutil, av_buffer_pool_init) X(avutil, av_buffer_pool_get) X(avutil, av_buffer_pool_uninit) \
    X(avutil, av_image_fill_linesizes) X(avutil, av_image_fill_pointers) \
    X(swscale, swscale_version) X(swscale, sws_getContext) X(swscale, sws_freeContext) X(swscale, sws_scale) \
    X(swscale, sws_getCachedContext) X(swscale, sws_getCoefficients) X(swscale, sws_setColorspaceDetails) \
    X(avcodec, avcodec_default_get_format) \
    X(avcodec, avcodec_version) X(avcodec, av_packet_alloc) X(avcodec, av_packet_free) X(avcodec, av_packet_unref) \
    X(avcodec, av_packet_clone) X(avcodec, avcodec_alloc_context3) X(avcodec, avcodec_find_decoder) \
    X(avcodec, avcodec_find_decoder_by_name) X(avcodec, avcodec_flush_buffers) X(avcodec, avcodec_free_context) \
    X(avcodec, avcodec_open2) X(avcodec, avcodec_parameters_to_context) X(avcodec, avcodec_parameters_alloc) \
    X(avcodec, avcodec_parameters_copy) X(avcodec, avcodec_parameters_free) X(avcodec, avcodec_receive_frame) \
    X(avcodec, avcodec_send_packet) X(avcodec, avcodec_get_hw_config) X(avcodec, avcodec_get_name) \
    X(avcodec, avcodec_descriptor_get_by_name) \
    X(avformat, avformat_version) X(avformat, av_read_frame) X(avformat, av_seek_frame) \
    X(avformat, avformat_alloc_context) X(avformat, avformat_close_input) X(avformat, avformat_find_stream_info) \
    X(avformat, avformat_open_input) X(avformat, avio_alloc_context) X(avformat, avio_context_free) \
    X(avutil, av_opt_set) X(avutil, av_frame_get_buffer) \
    X(avcodec, avcodec_find_encoder_by_name) X(avcodec, avcodec_send_frame) X(avcodec, avcodec_receive_packet) \
    X(avcodec, avcodec_parameters_from_context) X(avcodec, av_packet_rescale_ts) \
    X(avformat, av_guess_format) X(avformat, avformat_alloc_output_context2) X(avformat, avformat_new_stream) \
    X(avformat, avformat_write_header) X(avformat, av_interleaved_write_frame) X(avformat, av_write_trailer) \
    X(avformat, avformat_free_context) X(avformat, avio_open) X(avformat, avio_closep)

#define MOVIE_FF_MEMBER_(lib, fn) __typeof__(&fn) fn;
typedef struct SyshostMovieFF {
    MOVIE_FF_FUNCS(MOVIE_FF_MEMBER_)
} SyshostMovieFF;
#undef MOVIE_FF_MEMBER_

extern SyshostMovieFF syshost_movie__ff;
// true = the table is complete (the dispatcher opened this backend's FFmpeg); false = no usable FFmpeg (logged)
bool syshost_movie__ff_load(void);
// Which FFmpeg the table came from: "process", "system <dir>", "bundled <dir>", "bundled (search path)", or "none".
const char *syshost_movie__ff_origin(void);
// Close the loaded FFmpeg (dlclose what we opened); the dispatcher may then open another.
void syshost_movie__ff_unload(void);
// Shared with movie.c: one log line, and a setting (env SYSHOST_MOVIE_<X>, port prefix, profile [hos] MOVIE_<X>, host).
void syshost_movie__log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *syshost_movie__setting(const char *x);

#ifndef MOVIE_FF_NO_REDIRECT
#define avutil_version syshost_movie__ff.avutil_version
#define av_frame_alloc syshost_movie__ff.av_frame_alloc
#define av_frame_clone syshost_movie__ff.av_frame_clone
#define av_frame_free syshost_movie__ff.av_frame_free
#define av_frame_unref syshost_movie__ff.av_frame_unref
#define av_frame_move_ref syshost_movie__ff.av_frame_move_ref
#define av_frame_copy_props syshost_movie__ff.av_frame_copy_props
#define av_free syshost_movie__ff.av_free
#define av_freep syshost_movie__ff.av_freep
#define av_malloc syshost_movie__ff.av_malloc
#define av_gettime_relative syshost_movie__ff.av_gettime_relative
#define av_rescale_q syshost_movie__ff.av_rescale_q
#define av_strerror syshost_movie__ff.av_strerror
#define av_hwdevice_find_type_by_name syshost_movie__ff.av_hwdevice_find_type_by_name
#define av_hwdevice_get_type_name syshost_movie__ff.av_hwdevice_get_type_name
#define av_hwdevice_ctx_create syshost_movie__ff.av_hwdevice_ctx_create
#define av_hwframe_transfer_data syshost_movie__ff.av_hwframe_transfer_data
#define av_buffer_ref syshost_movie__ff.av_buffer_ref
#define av_buffer_unref syshost_movie__ff.av_buffer_unref
#define av_get_pix_fmt_name syshost_movie__ff.av_get_pix_fmt_name
#define av_hwframe_map syshost_movie__ff.av_hwframe_map
#define av_frame_copy syshost_movie__ff.av_frame_copy
#define av_buffer_alloc syshost_movie__ff.av_buffer_alloc
#define av_buffer_pool_init syshost_movie__ff.av_buffer_pool_init
#define av_buffer_pool_get syshost_movie__ff.av_buffer_pool_get
#define av_buffer_pool_uninit syshost_movie__ff.av_buffer_pool_uninit
#define av_image_fill_linesizes syshost_movie__ff.av_image_fill_linesizes
#define av_image_fill_pointers syshost_movie__ff.av_image_fill_pointers
#define swscale_version syshost_movie__ff.swscale_version
#define sws_getContext syshost_movie__ff.sws_getContext
#define sws_freeContext syshost_movie__ff.sws_freeContext
#define sws_scale syshost_movie__ff.sws_scale
#define sws_getCachedContext syshost_movie__ff.sws_getCachedContext
#define sws_getCoefficients syshost_movie__ff.sws_getCoefficients
#define sws_setColorspaceDetails syshost_movie__ff.sws_setColorspaceDetails
#define avcodec_default_get_format syshost_movie__ff.avcodec_default_get_format
#define avcodec_version syshost_movie__ff.avcodec_version
#define av_packet_alloc syshost_movie__ff.av_packet_alloc
#define av_packet_free syshost_movie__ff.av_packet_free
#define av_packet_unref syshost_movie__ff.av_packet_unref
#define av_packet_clone syshost_movie__ff.av_packet_clone
#define avcodec_alloc_context3 syshost_movie__ff.avcodec_alloc_context3
#define avcodec_find_decoder syshost_movie__ff.avcodec_find_decoder
#define avcodec_find_decoder_by_name syshost_movie__ff.avcodec_find_decoder_by_name
#define avcodec_flush_buffers syshost_movie__ff.avcodec_flush_buffers
#define avcodec_free_context syshost_movie__ff.avcodec_free_context
#define avcodec_open2 syshost_movie__ff.avcodec_open2
#define avcodec_parameters_to_context syshost_movie__ff.avcodec_parameters_to_context
#define avcodec_parameters_alloc syshost_movie__ff.avcodec_parameters_alloc
#define avcodec_parameters_copy syshost_movie__ff.avcodec_parameters_copy
#define avcodec_parameters_free syshost_movie__ff.avcodec_parameters_free
#define avcodec_receive_frame syshost_movie__ff.avcodec_receive_frame
#define avcodec_send_packet syshost_movie__ff.avcodec_send_packet
#define avcodec_get_hw_config syshost_movie__ff.avcodec_get_hw_config
#define avcodec_get_name syshost_movie__ff.avcodec_get_name
#define avcodec_descriptor_get_by_name syshost_movie__ff.avcodec_descriptor_get_by_name
#define avformat_version syshost_movie__ff.avformat_version
#define av_read_frame syshost_movie__ff.av_read_frame
#define av_seek_frame syshost_movie__ff.av_seek_frame
#define avformat_alloc_context syshost_movie__ff.avformat_alloc_context
#define avformat_close_input syshost_movie__ff.avformat_close_input
#define avformat_find_stream_info syshost_movie__ff.avformat_find_stream_info
#define avformat_open_input syshost_movie__ff.avformat_open_input
#define avio_alloc_context syshost_movie__ff.avio_alloc_context
#define avio_context_free syshost_movie__ff.avio_context_free
#define av_opt_set syshost_movie__ff.av_opt_set
#define av_frame_get_buffer syshost_movie__ff.av_frame_get_buffer
#define avcodec_find_encoder_by_name syshost_movie__ff.avcodec_find_encoder_by_name
#define avcodec_send_frame syshost_movie__ff.avcodec_send_frame
#define avcodec_receive_packet syshost_movie__ff.avcodec_receive_packet
#define avcodec_parameters_from_context syshost_movie__ff.avcodec_parameters_from_context
#define av_packet_rescale_ts syshost_movie__ff.av_packet_rescale_ts
#define av_guess_format syshost_movie__ff.av_guess_format
#define avformat_alloc_output_context2 syshost_movie__ff.avformat_alloc_output_context2
#define avformat_new_stream syshost_movie__ff.avformat_new_stream
#define avformat_write_header syshost_movie__ff.avformat_write_header
#define av_interleaved_write_frame syshost_movie__ff.av_interleaved_write_frame
#define av_write_trailer syshost_movie__ff.av_write_trailer
#define avformat_free_context syshost_movie__ff.avformat_free_context
#define avio_open syshost_movie__ff.avio_open
#define avio_closep syshost_movie__ff.avio_closep
#endif
#endif
