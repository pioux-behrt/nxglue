// src/movie/movie_zc.h: zero-copy video frames (CONTRACTS 4.14 r20 "zero-copy"). A hardware frame for a texture-mode
// output buffer (VA-API surface: vaExportSurfaceHandle DRM_PRIME_2; DRM-PRIME frame: its AVDRMFrameDescriptor) goes to
// the renderer as DMA-BUF NV12 planes (SyshostMovieHost.present_dmabuf), which imports them and converts on the GPU:
// no av_hwframe_transfer_data, no CPU conversion, no RGBA upload (research/movie-zerocopy-20261122.md: about 92 % less
// CPU a 1080p frame). Decode completion: a sync_file exported from the buffer (DMA_BUF_IOCTL_EXPORT_SYNC_FILE, kernel
// 6.0+) the GPU waits on; without it vaSyncSurface (VA-API) or a poll of the dma-buf (DRM-PRIME) on the CPU. Every
// failure (export, an unknown layout, the renderer declining, too many frames held) converts that frame the old way;
// the reason is logged once a process.
//   MOVIE_ZEROCOPY = auto (default: when the host offers present_dmabuf) | off
//   (tests only: MOVIE_ZC_SELFTEST = 1 | export-fail: software NV12 / YUV420P frames pose as exportable, written into
//   a memfd that stands in for the dma-buf; export-fail: the export fails)
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_ZC_H
#define SYSHOST_MOVIE_ZC_H
#include "syshost_movie.h"
#include "movie_ff.h"
#include <stdbool.h>
#include <stdint.h>

#define MOVIE_ZC_MAX_HELD 4    // frames the renderer may hold at once (all decoders; it releases them as the GPU is done)
#define MOVIE_ZC_EXTRA_HW 10   // extra hwaccel surfaces when zero-copy is on: the 6 output slots + MOVIE_ZC_MAX_HELD

// a VADRMPRIMESurfaceDescriptor or an AVDRMFrameDescriptor, in one shape
typedef struct MovieZcDesc {
    uint32_t nobjects;
    struct { int fd; uint64_t size, modifier; } obj[4];
    uint32_t nlayers;
    struct { uint32_t fourcc, nplanes; struct { uint32_t obj, offset, pitch; } plane[4]; } layer[4];
} MovieZcDesc;

// one decoder's zero-copy state
typedef struct MovieZc {
    int state;            // 0 = no frame yet, 1 = frames go zero-copy, -1 = off for this decoder (z->why)
    char why[160];
    uint64_t frames, fallbacks, declined;
} MovieZc;

// zero-copy may run with this host: it offers present_dmabuf and MOVIE_ZEROCOPY is not off
bool syshost_movie__zc_enabled(const SyshostMovieHost *host);
// f is a frame zero-copy takes: VAAPI or DRM_PRIME (MOVIE_ZC_SELFTEST: also software NV12 / YUV420P)
bool syshost_movie__zc_frame_ok(const AVFrame *f);
// the NV12 planes of a descriptor: one NV12 layer of two planes, or two layers R8 + GR88. 0 ok (out's fds are d's, not
// dup'd; sync_fd -1), -1 with why (another layout: P010, YUV420 three planes, ...; a modifier DRM_FORMAT_MOD_INVALID;
// an object index, pitch or size out of range).
int syshost_movie__zc_planes(const MovieZcDesc *d, uint32_t w, uint32_t h, SyshostDmabufFrame *out, char *why, size_t n);
// f (w x h picture) into the game's texture through host->present_dmabuf. 0 = taken (the renderer holds a reference of
// f until it calls release); else the caller converts this frame itself (z->state -1: it never goes zero-copy again).
int syshost_movie__zc_present(MovieZc *z, const SyshostMovieHost *host, uint64_t tex, const AVFrame *f, uint32_t w, uint32_t h,
                              const char *method);
int syshost_movie__zc_held(void);   // frames the renderer holds now (taken, not released)
// the render node for a vaapi device when zero-copy is on (SyshostMovieHost.render_node); NULL = FFmpeg's default
const char *syshost_movie__zc_render_node(void);
#endif
