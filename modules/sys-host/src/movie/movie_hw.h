// src/movie/movie_hw.h: the movie HLE's decoder seam (CONTRACTS 4.14 "hardware decode"). One video or audio
// decoder that tries hardware first, in an order from the device (device facts, read live) or the setting
// MOVIE_HWDEC, and falls back to software: at open, and later if the hardware fails before its first frame (the
// packets so far are replayed; the next method is tried first) or after it (the packets since the last key frame
// already shown are replayed into software and the frames already shown dropped, so the movie goes on with no gap;
// past the history caps, software from the next key frame). Frames come out as software frames
// (hardware frames are mapped with av_hwframe_map, else copied into a reused buffer pool: no per-frame allocation of
// a frame-sized buffer); syshost_movie__frame_nv12 packs them for the
// game. Methods: rkmpp and v4l2m2m are FFmpeg wrapper decoders (<codec>_rkmpp, <codec>_v4l2m2m); vaapi, vulkan,
// v4l2request, drm, cuda ... are hwaccels on FFmpeg's own decoder (any av_hwdevice type name works).
//   MOVIE_HWDEC = auto (default: the device order below) | off (software only; also 0 / no / software / sw) |
//                 a ','-list of methods, tried in order
//   MOVIE_HWDEC_DEVICE = the device for hwaccels (e.g. /dev/dri/renderD129); empty = FFmpeg's default
//   MOVIE_HWDEC_DOWNLOAD = map (default: av_hwframe_map READ; a method that cannot map copies) | direct (map READ +
//                 DIRECT: the driver's own view of the surface, if it has one; else as map) | copy (always copy)
//   (tests only: method "selftest" with MOVIE_HWDEC_SELFTEST=N is the software decoder posing as hardware that fails
//   at its frame N, 0 = before its first frame: the fallback path without hardware; MOVIE_HWDEC_FAIL_AT=N makes any
//   hardware method fail at its frame N, for board checks of the fallback)
// Device order (syshost_movie__hw_order): Rockchip RK35xx rkmpp, v4l2request, v4l2m2m; Qualcomm v4l2m2m,
// v4l2request; other device-tree boards v4l2request, v4l2m2m, vulkan; PCs (no device tree) vulkan, vaapi, cuda (NVDEC): measured 11-22, VA-API download costs more CPU than Vulkan.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_HW_H
#define SYSHOST_MOVIE_HW_H
#include "movie_ff.h"
#include <stdbool.h>
#include <stdint.h>

// compressed history while on hardware (replayed into software on failure): every packet until the first frame, then
// the packets since the newest key frame whose picture was handed out. Over a cap the history is dropped and starts
// again at the next key frame (key frames are read from the packets: the game's input carries no key flag).
#define MOVIE_VDEC_HIST_MAX 2048              // packets
#define MOVIE_VDEC_HIST_BYTES (64u << 20)     // compressed bytes (a 1080p60 movie at 10 Mb/s: about 50 s)
#define MOVIE_VDEC_REPLAY_Q 32                // frames a replay may queue ahead of vdec_receive (newer than the last shown)

typedef struct MovieHistPkt { AVPacket *pkt; bool key; } MovieHistPkt;

typedef struct MovieVdec {
    AVCodecContext *ctx;
    AVCodecParameters *par;      // our copy (a software reopen needs it after the demuxer is gone)
    int threads;                 // software decode threads
    char method[24];             // "software", "vaapi", "rkmpp", ...
    bool hw;                     // ctx decodes on hardware
    bool hwaccel;                // ... as a hwaccel (frames carry hw_frames_ctx) rather than a wrapper decoder
    bool got_frame;              // the current ctx has produced a frame
    bool sw_fmt_warned;
    enum AVPixelFormat hw_fmt;
    AVBufferRef *dev;
    AVFrame *tmp;
    MovieHistPkt *hist;
    int nhist, hist_cap;
    size_t hist_bytes;
    bool hist_full;              // the history is incomplete (over a cap): no replay until it restarts at a key frame
    AVFrame *rq[MOVIE_VDEC_REPLAY_Q];   // frames a replay decoded, returned by vdec_receive before the decoder's own
    int nrq;
    bool eos;                    // end of stream sent (a replay ends with it too)
    uint64_t replays;            // fallbacks after the first frame that replayed from a key frame (no gap)
    int64_t last_pts;            // after a fallback: drop replayed frames up to here
    bool drop_until_pts;
    uint64_t hw_frames, sw_frames, fallbacks;
    int selftest_fail_at;        // (tests: method "selftest" = software posing as hardware that fails at frame N)
    int ctx_frames;              // frames from the current ctx
    char rest[160];              // the methods after the current one (tried next if it fails before its first frame)
    bool declined;               // get_format: the hwaccel did not take this stream (reopen as real software)
    // (zero-copy, movie_zc.h) keep_hw: VAAPI / DRM_PRIME frames come out of vdec_receive as they are (the caller downloads
    // them with vdec_download when they do not go zero-copy); extra_hw: extra hwaccel surfaces (the frames kept)
    bool keep_hw;
    int extra_hw;
    // the download of hardware frames (dl_frame): a map where the method can (out then refers to the hardware frame
    // until its next unref), else a copy into buffers from dl_pool (sized from the frames: no ~3 MB malloc per frame,
    // which with sys-host's fixed M_MMAP_THRESHOLD is an mmap + page faults + munmap every frame)
    int dl_map;                  // 1 map (or untried), 0 copy only (a map failed, or MOVIE_HWDEC_DOWNLOAD=copy)
    int dl_map_flags;            // AV_HWFRAME_MAP_* for the map
    bool out_mapped;             // the last frame out of vdec_receive is a map
    AVBufferPool *dl_pool;
    int dl_fmt, dl_w, dl_h, dl_ls[4];
    size_t dl_size;
    uint64_t dl_maps, dl_copies; // frames mapped / copied (stats)
} MovieVdec;

// open a decoder for p; video tries the hardware order (cfg_order NULL = the MOVIE_HWDEC setting), audio is software.
// 0 ok (v->method names the decoder), <0 no decoder. Logs one "[movie] video decoder: ..." line.
int syshost_movie__vdec_open(MovieVdec *v, const AVCodecParameters *p, int threads, const char *cfg_order);
// ... with extra_hw extra hwaccel surfaces (AVCodecContext.extra_hw_frames: frames the caller keeps; 0 = none)
int syshost_movie__vdec_open_ex(MovieVdec *v, const AVCodecParameters *p, int threads, const char *cfg_order, int extra_hw);
// send one packet (NULL = end of stream); 0 or an AVERROR. A hardware error switches to software.
int syshost_movie__vdec_send(MovieVdec *v, const AVPacket *pkt);
// the next frame in out: a software frame (v->keep_hw: VAAPI / DRM_PRIME hardware frames stay hardware frames); 0,
// AVERROR(EAGAIN), AVERROR_EOF or an error
int syshost_movie__vdec_receive(MovieVdec *v, AVFrame *out);
// a hardware frame from vdec_receive (keep_hw) -> a software frame in place (other frames: unchanged). 0 ok; <0 = the
// download failed: the decoder goes on in software (as a failed download inside vdec_receive) and f is unreferenced.
int syshost_movie__vdec_download(MovieVdec *v, AVFrame *f);
void syshost_movie__vdec_flush(MovieVdec *v);
// a reference to f (the last frame out of vdec_receive) to keep past the next receive: a clone, or for a mapped
// frame a copy into the pool (a held map would pin one of the decoder's surfaces); NULL = no memory
AVFrame *syshost_movie__vdec_keep(MovieVdec *v, const AVFrame *f);
void syshost_movie__vdec_close(MovieVdec *v);

// is this packet a key frame (decoding can start here)? 1 yes, 0 no, -1 not known for this codec. H.264 (IDR) and HEVC
// (IRAP), Annex B or length-prefixed (nal_len 1-4; 0 = Annex B), VP8, VP9; other codecs -1.
int syshost_movie__pkt_key(enum AVCodecID id, const uint8_t *d, int size, int nal_len);

// the device order for a /proc/device-tree/compatible string (NUL-separated entries; NULL or "" = a PC)
void syshost_movie__hw_order_for(const char *compat, size_t len, char *out, size_t n);
// the order for this machine (reads /proc/device-tree/compatible)
void syshost_movie__hw_order(char *out, size_t n);
// usable hardware decode with the loaded FFmpeg: for EVERY codec of codecs (','-list of FFmpeg codec names; NULL =
// "h264,vp9") the first method of this machine's order (MOVIE_HWDEC) that this FFmpeg has for it and whose device is
// there (wrapper decoders: the node; hwaccels: the device opens), as "h264 rkmpp, vp9 rkmpp"; "" = some codec has none.
// skipped = "codec method (why), ..." (movie_backend.h hw_usable)
void syshost_movie__hw_usable(const char *codecs, char *out, size_t n, char *skipped, size_t sn);
// a decoded software frame -> NV12 at dst (Y rows of `stride` bytes, the UV plane at dst + uv_off); YUV420P/J and
// NV12 are copied, other formats go through swscale (*sws is created / reused, the caller frees it). 0 ok.
int syshost_movie__frame_nv12(const AVFrame *f, uint8_t *dst, int stride, int w, int h, int uv_off, struct SwsContext **sws);
#endif
