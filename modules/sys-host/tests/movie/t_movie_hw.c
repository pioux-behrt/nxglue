// tests/movie/t_movie_hw.c: the movie HLE's FFmpeg choice and decoder seam (src/movie/movie_sel.c, movie_ff.h,
// movie_hw.h, CONTRACTS 4.14 r19). Built once per backend (t_movie_hw_<libavcodec major>, -DMOVIE_BK and movie_bk.h:
// this file drives that backend's seam, and the dispatcher's public calls), WITHOUT linking FFmpeg: the library loads
// that major at run time from T_FFMPEG_DIR (a lib/ folder of that major the Makefile passes). Runs on any box: no test needs a hardware decoder (the "selftest" method is the
// software decoder posing as failing hardware). Clips: tests/movie/data/clip-{vp9.webm,h264.mp4}, 128x72, 12 frames,
// key frame every 4, and clip-{vp9-gop8.webm,h264-gop8.mp4}, 128x72, 48 frames, key frame every 8 (libvpx-vp9 with
// hidden alt-ref frames; OpenH264 baseline, length-prefixed), synthetic (FFmpeg's testsrc2 pattern; no game data). SPDX-License-Identifier: MIT
#include "th.h"
#include <stdbool.h>
#include <stdint.h>
#include "syshost_movie.h"
#include "../../src/movie/movie_hw.h"
#include "../../src/movie/movie_zc.h"
#include <fcntl.h>
#include <sys/mman.h>
#include "../../src/movie/movie_backend.h"
#include "../../src/front/nxglue_debug.h"

static char g_log[16384];
static void f_log(void *ctx, const char *line) {
    (void)ctx;
    size_t l = strlen(g_log);
    snprintf(g_log + l, sizeof g_log - l, "%s\n", line);
    fprintf(stderr, "%s\n", line);
}
static void host_init(void) {
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.log = f_log;
    CHECK(syshost_movie_init(&h) == 0);
    g_log[0] = 0;
}
static const char *ffdir(void) {
    const char *d = getenv("T_FFMPEG_DIR");
    if (!d || !*d) TH_SKIP("T_FFMPEG_DIR not set");
    return d;
}
static void load_bundled(void) {
    setenv("SYSHOST_MOVIE_FFMPEG", "bundled", 1);
    setenv("NXGLUE_FFMPEG_DIR", ffdir(), 1);
    syshost_movie__select_reset();
    CHECK(syshost_movie__select());
    CHECK(syshost_movie__select_major() == LIBAVCODEC_VERSION_MAJOR);
}
static const char *clip(const char *name) {
    static char p[1024];
    const char *d = getenv("T_MOVIE_DATA");
    snprintf(p, sizeof p, "%s/%s", d && *d ? d : "tests/movie/data", name);
    return p;
}

// decode every video frame of a clip through the seam; frames, an NV12 checksum and the method
typedef struct { int frames; uint64_t sum; char method[24]; uint64_t hw, sw, fb, replays; bool pts_increasing; int max_hist; } Run;
// max_pkts: end of stream after that many video packets (0 = all); corrupt_at: that video packet (1-based) is
// overwritten with 0xff bytes (0 = none). Packets go in without their key flag, as the game sends them.
static int g_threads = 2;   // (software decode threads of the next decode)
static Run decode_ex(const char *file, const char *order, int max_pkts, int corrupt_at) {
    Run r = {.pts_increasing = true};
    AVFormatContext *fmt = NULL;
    CHECK(avformat_open_input(&fmt, file, NULL, NULL) == 0);
    CHECK(avformat_find_stream_info(fmt, NULL) >= 0);
    int vi = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = (int)i; break; }
    CHECK(vi >= 0);
    AVCodecParameters *p = fmt->streams[vi]->codecpar;
    MovieVdec v;
    CHECK(syshost_movie__vdec_open(&v, p, g_threads, order) == 0);
    snprintf(r.method, sizeof r.method, "%s", v.method);
    int w = p->width, h = p->height, stride = (w + 255) & ~255, uv_off = stride * ((h + 15) & ~15);
    uint8_t *nv12 = calloc(1, (size_t)stride * ((h + 15) & ~15) * 3 / 2);
    struct SwsContext *sws = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    int64_t last = INT64_MIN;
    bool eof = false;
    int npkt = 0;
    while (!eof) {
        if ((max_pkts && npkt >= max_pkts) || av_read_frame(fmt, pkt) < 0) { syshost_movie__vdec_send(&v, NULL); eof = true; }
        else if (pkt->stream_index != vi) { av_packet_unref(pkt); continue; }
        else {
            if (++npkt == corrupt_at) memset(pkt->data, 0xff, (size_t)pkt->size);
            pkt->flags = 0;
            syshost_movie__vdec_send(&v, pkt);
            av_packet_unref(pkt);
            if (v.nhist > r.max_hist) r.max_hist = v.nhist;
        }
        while (syshost_movie__vdec_receive(&v, f) == 0) {
            CHECK(syshost_movie__frame_nv12(f, nv12, stride, w, h, uv_off, &sws) == 0);
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) r.sum = r.sum * 31 + nv12[y * stride + x];
            for (int y = 0; y < h / 2; y++)
                for (int x = 0; x < w; x++) r.sum = r.sum * 31 + nv12[uv_off + y * stride + x];
            if (f->pts != AV_NOPTS_VALUE) { if (f->pts <= last) r.pts_increasing = false; last = f->pts; }
            r.frames++;
        }
    }
    r.hw = v.hw_frames, r.sw = v.sw_frames, r.fb = v.fallbacks, r.replays = v.replays;
    if (sws) sws_freeContext(sws);
    syshost_movie__vdec_close(&v);
    av_frame_free(&f);
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    free(nv12);
    return r;
}
static Run decode(const char *file, const char *order) { return decode_ex(file, order, 0, 0); }

// device facts -> order (no FFmpeg)
static void t_order_from_device_facts(void) {
    char o[160];
    static const char rk[] = "radxa,rock-5b\0rockchip,rk3588";
    syshost_movie__hw_order_for(rk, sizeof rk, o, sizeof o);
    EXPECT_STR(o, "rkmpp,v4l2request,v4l2m2m");
    static const char qc[] = "radxa,dragon-q6a\0qcom,qcm6490";
    syshost_movie__hw_order_for(qc, sizeof qc, o, sizeof o);
    EXPECT_STR(o, "v4l2m2m,v4l2request");
    static const char aw[] = "pine64,pinephone\0allwinner,sun50i-a64";
    syshost_movie__hw_order_for(aw, sizeof aw, o, sizeof o);
    EXPECT_STR(o, "v4l2request,v4l2m2m,vulkan");
    syshost_movie__hw_order_for(NULL, 0, o, sizeof o);
    EXPECT_STR(o, "vulkan,vaapi,cuda");
}

// the bundled FFmpeg loads by folder; the process had none linked
static void t_load_bundled_dir(void) {
    host_init();
    load_bundled();
    EXPECT(!strncmp(syshost_movie__ff_origin(), "bundled ", 8));
    EXPECT(strstr(g_log, "[movie] ffmpeg: bundled") != NULL);
}

// a "system" folder with a broken library of our major is reported and skipped; auto goes on to the bundled one
static void t_load_skips_broken_system(void) {
    host_init();
    char dir[512], path[600];
    snprintf(dir, sizeof dir, "%s", th_tmpdir());
    snprintf(path, sizeof path, "%s/libavcodec.so.%d", dir, LIBAVCODEC_VERSION_MAJOR);
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    fputs("not an ELF file\n", fp);
    fclose(fp);
    snprintf(path, sizeof path, "%s/libavutil.so.%d", dir, LIBAVUTIL_VERSION_MAJOR);
    fp = fopen(path, "w");
    CHECK(fp != NULL);
    fputs("not an ELF file\n", fp);
    fclose(fp);
    setenv("SYSHOST_MOVIE_FFMPEG", "auto", 1);
    setenv("NXGLUE_FFMPEG_SYSTEM_DIRS", dir, 1);
    setenv("NXGLUE_FFMPEG_DIR", ffdir(), 1);
    syshost_movie__select_reset();
    CHECK(syshost_movie__select());
    EXPECT(strstr(g_log, "not used") != NULL);
    EXPECT_EQ(syshost_movie__select_major(), LIBAVCODEC_VERSION_MAJOR);
    EXPECT(!strncmp(syshost_movie__ff_origin(), "bundled ", 8));
}

// auto keeps a same-major system FFmpeg only when it has a hardware decoder for this device (the T_FFMPEG_DIR build
// stands in for the system one here)
static void t_load_auto_system_rule(void) {
    host_init();
    setenv("SYSHOST_MOVIE_FFMPEG", "auto", 1);
    setenv("NXGLUE_FFMPEG_SYSTEM_DIRS", ffdir(), 1);
    setenv("NXGLUE_FFMPEG_DIR", ffdir(), 1);
    syshost_movie__select_reset();
    CHECK(syshost_movie__select());
    char offers[160], skipped[400];
    syshost_movie__hw_usable(NULL, offers, sizeof offers, skipped, sizeof skipped);
    fprintf(stderr, "usable '%s' skipped '%s' origin '%s'\n", offers, skipped, syshost_movie__ff_origin());
    if (offers[0]) EXPECT(!strncmp(syshost_movie__ff_origin(), "system ", 7));
    else EXPECT(!strncmp(syshost_movie__ff_origin(), "bundled ", 8));
    EXPECT(strstr(g_log, offers[0] ? "hardware decode here" : "no usable hardware decoder") != NULL);
    // system only: kept with no hardware too
    setenv("SYSHOST_MOVIE_FFMPEG", "system", 1);
    syshost_movie__select_reset();
    CHECK(syshost_movie__select());
    EXPECT(!strncmp(syshost_movie__ff_origin(), "system ", 7));
    EXPECT_EQ(syshost_movie__select_major(), LIBAVCODEC_VERSION_MAJOR);
    unsetenv("NXGLUE_FFMPEG_SYSTEM_DIRS");
}

// usable hardware: a method list with only unusable methods gives none, with a reason for each; MOVIE_CODEC narrows
// the codecs (a codec FFmpeg does not know has no method)
static void t_hw_usable_reasons(void) {
    host_init();
    load_bundled();
    char out[160], skipped[400];
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec", "nosuchmethod,vaapi");   // (vaapi on a device that is not there: never usable)
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_device", "/nonexistent/renderD999");
    syshost_movie__hw_usable("h264,vp9", out, sizeof out, skipped, sizeof skipped);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_device", NULL);
    EXPECT_STR(out, "");
    EXPECT(strstr(skipped, "h264 nosuchmethod (not in this FFmpeg)") != NULL);
    EXPECT(strstr(skipped, "vp9 vaapi (") != NULL);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec", "off");
    syshost_movie__hw_usable(NULL, out, sizeof out, skipped, sizeof skipped);
    EXPECT_STR(out, "");
    EXPECT_STR(skipped, "");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec", NULL);
    syshost_movie__hw_usable("nosuchcodec", out, sizeof out, skipped, sizeof skipped);
    EXPECT_STR(out, "");
    EXPECT(strstr(skipped, "nosuchcodec (unknown codec)") != NULL);
}

// MOVIE_FFMPEG=off: no FFmpeg, the movie calls say so; a folder with no FFmpeg of any major we have is quiet
static void t_select_off_and_empty(void) {
    host_init();
    setenv("SYSHOST_MOVIE_FFMPEG", "off", 1);
    syshost_movie__select_reset();
    EXPECT(!syshost_movie__select());
    EXPECT(strstr(g_log, "[movie] ffmpeg: none (MOVIE_FFMPEG=off)") != NULL);
    EXPECT(!syshost_movie__ff_load());
    g_log[0] = 0;
    setenv("SYSHOST_MOVIE_FFMPEG", "system", 1);
    setenv("NXGLUE_FFMPEG_SYSTEM_DIRS", th_tmpdir(), 1);
    syshost_movie__select_reset();
    EXPECT(!syshost_movie__select());
    EXPECT(strstr(g_log, "none loaded") != NULL);
    unsetenv("NXGLUE_FFMPEG_SYSTEM_DIRS");
}

// MOVIE_HWDEC=off: software; auto gives the same frames (hardware where there is some, else software)
static void t_decode_off_vs_auto(void) {
    host_init();
    load_bundled();
    char files[2][1024];
    snprintf(files[0], sizeof files[0], "%s", clip("clip-vp9.webm"));
    snprintf(files[1], sizeof files[1], "%s", clip("clip-h264.mp4"));
    for (int i = 0; i < 2; i++) {
        Run off = decode(files[i], "off");
        EXPECT_STR(off.method, "software");
        EXPECT_EQ(off.frames, 12);
        EXPECT_EQ(off.hw, 0);
        EXPECT(off.pts_increasing);
        Run au = decode(files[i], "auto");
        fprintf(stderr, "%s: auto -> %s (hw %llu sw %llu)\n", files[i], au.method, (unsigned long long)au.hw,
                (unsigned long long)au.sw);
        EXPECT_EQ(au.frames, 12);
        if (!strcmp(au.method, "software")) EXPECT_EQ(au.sum, off.sum);
    }
    EXPECT(strstr(g_log, "[movie] video decoder: software") != NULL);
}

// methods that cannot work here are skipped with a reason, then software
static void t_unusable_methods_fall_back(void) {
    host_init();
    load_bundled();
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_device", "/nonexistent/renderD999");
    Run r = decode(clip("clip-vp9.webm"), "nosuchmethod,vaapi,rkmpp");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_device", NULL);
    EXPECT_STR(r.method, "software");
    EXPECT_EQ(r.frames, 12);
    EXPECT(strstr(g_log, "nosuchmethod (unknown method)") != NULL);
    EXPECT(strstr(g_log, "vaapi (") != NULL);
    EXPECT(strstr(g_log, "rkmpp (") != NULL);
}

// hardware that fails before its first frame: the packets so far are replayed into software, no frame is lost
static void t_fallback_before_first_frame(void) {
    host_init();
    load_bundled();
    Run ref = decode(clip("clip-vp9.webm"), "off");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", "0");
    Run r = decode(clip("clip-vp9.webm"), "selftest");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", NULL);
    EXPECT_STR(r.method, "selftest");
    EXPECT_EQ(r.fb, 1);
    EXPECT_EQ(r.frames, 12);
    EXPECT_EQ(r.sum, ref.sum);
    EXPECT(strstr(g_log, "replaying the stream so far") != NULL);
}

// a method that fails before its first frame hands the stream to the next method of the order, then to software
static void t_fallback_next_method(void) {
    host_init();
    load_bundled();
    Run ref = decode(clip("clip-h264.mp4"), "off");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", "0");
    Run r = decode(clip("clip-h264.mp4"), "selftest,nosuchmethod,selftest");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", NULL);
    EXPECT_EQ(r.fb, 2);
    EXPECT_EQ(r.frames, 12);
    EXPECT_EQ(r.sum, ref.sum);
    EXPECT(strstr(g_log, "trying selftest; skipped nosuchmethod (unknown method)") != NULL);
}

// hardware that fails mid-stream: the packets since the last key frame shown are replayed into software, so every
// frame comes out once, the same as an uninterrupted decode
static void t_fallback_mid_stream(void) {
    host_init();
    load_bundled();
    Run ref = decode(clip("clip-vp9.webm"), "off");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", "2");
    Run r = decode(clip("clip-vp9.webm"), "selftest");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", NULL);
    EXPECT_EQ(r.fb, 1);
    EXPECT_EQ(r.replays, 1);
    EXPECT(r.pts_increasing);
    EXPECT_EQ(r.frames, 12);
    EXPECT_EQ(r.sum, ref.sum);
    EXPECT(strstr(g_log, "selftest failed") != NULL);
    EXPECT(strstr(g_log, "replaying from the last key frame") != NULL);
}

// key frames read from the packets (the game's input has no key flag): agree with the demuxer's flags on both clips,
// Annex B and length-prefixed H.264, VP8; unknown codecs say -1
static void t_pkt_key(void) {
    host_init();
    load_bundled();
    const char *files[] = {"clip-vp9-gop8.webm", "clip-h264-gop8.mp4", "clip-vp9.webm", "clip-h264.mp4"};
    for (int k = 0; k < 4; k++) {
        AVFormatContext *fmt = NULL;
        CHECK(avformat_open_input(&fmt, clip(files[k]), NULL, NULL) == 0);
        CHECK(avformat_find_stream_info(fmt, NULL) >= 0);
        AVCodecParameters *p = fmt->streams[0]->codecpar;
        int nal_len = p->extradata_size > 4 && p->extradata[0] == 1 ? (p->extradata[4] & 3) + 1 : 0;
        AVPacket *pkt = av_packet_alloc();
        int keys = 0, n = 0;
        while (av_read_frame(fmt, pkt) >= 0) {
            int want = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
            EXPECT_EQ(k * 10000 + n * 10 + syshost_movie__pkt_key(p->codec_id, pkt->data, pkt->size, nal_len), k * 10000 + n * 10 + want);   // (file, packet)
            keys += want, n++;
            av_packet_unref(pkt);
        }
        EXPECT(keys >= 2 && keys < n);
        av_packet_free(&pkt);
        avformat_close_input(&fmt);
    }
    static const uint8_t idr[] = {0, 0, 0, 1, 0x67, 0x42, 0, 0, 1, 0x68, 0xce, 0, 0, 1, 0x65, 0x88};
    static const uint8_t non_idr[] = {0, 0, 1, 0x09, 0xf0, 0, 0, 1, 0x41, 0x9a};
    static const uint8_t len_idr[] = {0, 0, 0, 2, 0x06, 0x05, 0, 0, 0, 2, 0x65, 0x88};
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_H264, idr, sizeof idr, 4), 1);   // (Annex B in a length-prefixed stream)
    static uint8_t len_trail[4 + 0x105] = {0, 0, 1, 0x05, 0x41};   // (length 0x105 then a non-IDR slice: not a start code + IDR)
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_H264, len_trail, sizeof len_trail, 4), 0);
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_H264, non_idr, sizeof non_idr, 0), 0);
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_H264, len_idr, sizeof len_idr, 4), 1);
    static const uint8_t hevc_idr[] = {0, 0, 1, 0x26, 0x01, 0xaf}, hevc_trail[] = {0, 0, 1, 0x02, 0x01, 0xd0};
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_HEVC, hevc_idr, sizeof hevc_idr, 0), 1);
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_HEVC, hevc_trail, sizeof hevc_trail, 0), 0);
    static const uint8_t vp8_key[] = {0x50, 0x42, 0x00}, vp8_inter[] = {0x31, 0x02, 0x00};
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_VP8, vp8_key, 3, 0), 1);
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_VP8, vp8_inter, 3, 0), 0);
    static const uint8_t vp9_existing[] = {0x88};   // (marker 2, profile 0, show_existing_frame 1)
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_VP9, vp9_existing, 1, 0), 0);
    EXPECT_EQ(syshost_movie__pkt_key(AV_CODEC_ID_AV1, idr, sizeof idr, 0), -1);
}

// replay from the last key frame at every failure point of a 48-frame clip with a key frame every 8, VP9 (hidden
// alt-ref frames) and H.264: every frame once, the same pixels as an uninterrupted decode; the history stays bounded
static void t_replay_every_position(void) {
    host_init();
    load_bundled();
    const char *files[] = {"clip-vp9-gop8.webm", "clip-h264-gop8.mp4", "clip-vp9-gop8.webm"};
    for (int k = 0; k < 3; k++) {
        g_threads = k == 2 ? 8 : 2;   // (8 frame threads: a replay must resend a packet the threads answered EAGAIN to)
        Run ref = decode(clip(files[k]), "off");
        EXPECT_EQ(ref.frames, 48);
        static const int at[] = {1, 3, 7, 8, 9, 15, 16, 23, 31, 40, 47};
        for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
            char n[16];
            snprintf(n, sizeof n, "%d", at[i]);
            nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", n);
            Run r = decode(clip(files[k]), "selftest");
            EXPECT_EQ(r.fb, 1);
            EXPECT_EQ(r.replays, 1);
            EXPECT(r.pts_increasing);
            EXPECT_EQ(k * 100000 + at[i] * 1000 + r.frames, k * 100000 + at[i] * 1000 + ref.frames);   // (file, position)
            EXPECT_EQ(r.sum, ref.sum);
            EXPECT(r.max_hist <= 2 * 8 + 4);   // (trimmed at each key frame shown: never the whole clip)
        }
        nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", "1000");   // (no failure: the history is still trimmed)
        Run r = decode(clip(files[k]), "selftest");
        EXPECT_EQ(r.fb, 0);
        EXPECT(r.max_hist <= 2 * 8 + 4);
        nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", NULL);
    }
    g_threads = 2;
}

// a truncated stream (end of stream mid group) and a corrupt packet: the replay gives what software alone gives for
// the same packets, with no frame twice and no hang
static void t_replay_truncated_and_corrupt(void) {
    host_init();
    load_bundled();
    Run ref = decode_ex(clip("clip-h264-gop8.mp4"), "off", 21, 0);
    EXPECT_EQ(ref.frames, 21);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", "18");
    Run r = decode_ex(clip("clip-h264-gop8.mp4"), "selftest", 21, 0);
    EXPECT_EQ(r.fb, 1);
    EXPECT_EQ(r.frames, ref.frames);
    EXPECT_EQ(r.sum, ref.sum);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", NULL);

    Run cref = decode_ex(clip("clip-vp9-gop8.webm"), "off", 0, 12);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", "1000");   // (only the corrupt packet fails the "hardware")
    Run c = decode_ex(clip("clip-vp9-gop8.webm"), "selftest", 0, 12);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwdec_selftest", NULL);
    EXPECT_EQ(c.fb, 1);
    EXPECT(c.pts_increasing);
    EXPECT_EQ(c.frames, cref.frames);
    EXPECT_EQ(c.sum, cref.sum);
    EXPECT(cref.frames >= 40 && cref.frames <= 48);
}

// NV12 packing: YUV420P and NV12 copied, another format through swscale
static void t_frame_nv12_formats(void) {
    host_init();
    load_bundled();
    enum { W = 8, H = 4, S = 16, UV = S * H };
    uint8_t y[W * H], u[W / 2 * H / 2], v[W / 2 * H / 2], uv[W * H / 2], out[S * H * 2];
    for (int i = 0; i < W * H; i++) y[i] = (uint8_t)(16 + i);
    for (int i = 0; i < W / 2 * H / 2; i++) u[i] = (uint8_t)(100 + i), v[i] = (uint8_t)(200 + i);
    for (int i = 0; i < W / 2 * H / 2; i++) uv[2 * i] = u[i], uv[2 * i + 1] = v[i];
    AVFrame f;
    memset(&f, 0, sizeof f);
    f.width = W, f.height = H, f.format = AV_PIX_FMT_YUV420P;
    f.data[0] = y, f.data[1] = u, f.data[2] = v;
    f.linesize[0] = W, f.linesize[1] = f.linesize[2] = W / 2;
    struct SwsContext *sws = NULL;
    memset(out, 0, sizeof out);
    CHECK(syshost_movie__frame_nv12(&f, out, S, W, H, UV, &sws) == 0);
    EXPECT_EQ(out[S + 3], y[W + 3]);
    EXPECT_EQ(out[UV + S + 2], u[W / 2 + 1]);
    EXPECT_EQ(out[UV + S + 3], v[W / 2 + 1]);
    uint8_t ref[sizeof out];
    memcpy(ref, out, sizeof out);
    f.format = AV_PIX_FMT_NV12;
    f.data[1] = uv, f.data[2] = NULL, f.linesize[1] = W;
    memset(out, 0, sizeof out);
    CHECK(syshost_movie__frame_nv12(&f, out, S, W, H, UV, &sws) == 0);
    EXPECT(!memcmp(out, ref, sizeof out));
    uint8_t u4[W * H], v4[W * H];   // YUV444P of the same picture (chroma repeated): swscale gives the same luma
    for (int i = 0; i < W * H; i++) u4[i] = u[(i / W / 2) * (W / 2) + (i % W) / 2], v4[i] = v[(i / W / 2) * (W / 2) + (i % W) / 2];
    f.format = AV_PIX_FMT_YUV444P;
    f.data[1] = u4, f.data[2] = v4, f.linesize[1] = f.linesize[2] = W;
    memset(out, 0, sizeof out);
    CHECK(syshost_movie__frame_nv12(&f, out, S, W, H, UV, &sws) == 0);
    for (int r = 0; r < H; r++) EXPECT(!memcmp(out + r * S, ref + r * S, W));
    if (sws) sws_freeContext(sws);
}

// ---- zero-copy (src/movie/movie_zc.h, CONTRACTS 4.14 r20). No GPU, no VA-API: the planes of crafted descriptors, and
// MOVIE_ZC_SELFTEST (a software frame in a memfd standing in for the dma-buf) for the callback contract and every fallback.
static AVFrame *first_frame(const char *file) {   // the clip's first decoded frame (software, YUV420P)
    AVFormatContext *fmt = NULL;
    CHECK(avformat_open_input(&fmt, file, NULL, NULL) == 0);
    CHECK(avformat_find_stream_info(fmt, NULL) >= 0);
    int vi = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = (int)i; break; }
    CHECK(vi >= 0);
    MovieVdec v;
    CHECK(syshost_movie__vdec_open(&v, fmt->streams[vi]->codecpar, 1, "off") == 0);
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc(), *got = NULL;
    while (!got) {
        if (av_read_frame(fmt, pkt) < 0) { syshost_movie__vdec_send(&v, NULL); if (syshost_movie__vdec_receive(&v, f) == 0) got = av_frame_clone(f); break; }
        if (pkt->stream_index == vi) syshost_movie__vdec_send(&v, pkt);
        av_packet_unref(pkt);
        if (syshost_movie__vdec_receive(&v, f) == 0) got = av_frame_clone(f);
    }
    CHECK(got != NULL);
    syshost_movie__vdec_close(&v);
    av_frame_free(&f);
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    return got;
}

#define ZC_FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
static void t_zc_planes_layouts(void) {
    char why[200];
    SyshostDmabufFrame f;
    MovieZcDesc d = {.nobjects = 1, .obj = {{7, 1 << 22, 0x0100000000000002ull}}, .nlayers = 1};
    d.layer[0].fourcc = ZC_FOURCC('N', 'V', '1', '2'), d.layer[0].nplanes = 2;
    d.layer[0].plane[0].pitch = d.layer[0].plane[1].pitch = 2048, d.layer[0].plane[1].offset = 2048 * 1088;
    EXPECT_EQ(syshost_movie__zc_planes(&d, 1920, 1080, &f, why, sizeof why), 0);   // composed (one NV12 layer)
    EXPECT_EQ(f.size, (uint32_t)sizeof f);
    EXPECT_EQ(f.nplanes, 2u);
    EXPECT_EQ(f.plane[0].fd, 7);
    EXPECT_EQ(f.plane[1].fd, 7);
    EXPECT_EQ(f.plane[1].offset, 2048u * 1088);
    EXPECT_EQ(f.plane[0].modifier, 0x0100000000000002ull);
    EXPECT_EQ(f.sync_fd, -1);
    MovieZcDesc s = {.nobjects = 2, .obj = {{7, 0, 0}, {8, 0, 0}}, .nlayers = 2};   // separate layers, two objects
    s.layer[0].fourcc = ZC_FOURCC('R', '8', ' ', ' '), s.layer[0].nplanes = 1, s.layer[0].plane[0].pitch = 1920;
    s.layer[1].fourcc = ZC_FOURCC('G', 'R', '8', '8'), s.layer[1].nplanes = 1, s.layer[1].plane[0].pitch = 1920, s.layer[1].plane[0].obj = 1;
    EXPECT_EQ(syshost_movie__zc_planes(&s, 1920, 1080, &f, why, sizeof why), 0);
    EXPECT_EQ(f.plane[1].fd, 8);
    MovieZcDesc p = d;   // 10-bit: not taken
    p.layer[0].fourcc = ZC_FOURCC('P', '0', '1', '0');
    EXPECT_EQ(syshost_movie__zc_planes(&p, 1920, 1080, &f, why, sizeof why), -1);
    EXPECT(strstr(why, "not NV12") != NULL);
    MovieZcDesc m = d;
    m.obj[0].modifier = 0x00ffffffffffffffull;
    EXPECT_EQ(syshost_movie__zc_planes(&m, 1920, 1080, &f, why, sizeof why), -1);
    EXPECT(strstr(why, "MOD_INVALID") != NULL);
    MovieZcDesc o = d;
    o.layer[0].plane[1].obj = 3;
    EXPECT_EQ(syshost_movie__zc_planes(&o, 1920, 1080, &f, why, sizeof why), -1);
    MovieZcDesc q = d;
    q.layer[0].plane[0].pitch = 1024;
    EXPECT_EQ(syshost_movie__zc_planes(&q, 1920, 1080, &f, why, sizeof why), -1);
    MovieZcDesc z = d;
    z.obj[0].size = 2048 * 1088;   // the UV plane past the object
    EXPECT_EQ(syshost_movie__zc_planes(&z, 1920, 1080, &f, why, sizeof why), -1);
    EXPECT_EQ(syshost_movie__zc_planes(&d, 1919, 1080, &f, why, sizeof why), -1);
}

// the fake renderer: checks the planes against the frame packed NV12, keeps the release calls
typedef struct { void (*fn)(void *); void *arg; } ZcPending;
static ZcPending g_zcp[16];
static int g_zcn, g_zc_calls, g_zc_rc, g_zc_bad, g_zc_fd[3];
static const AVFrame *g_zc_ref;
static int f_present(void *ctx, uint64_t tex, const SyshostDmabufFrame *f, void (*rel)(void *), void *arg) {
    (void)ctx;
    g_zc_calls++;
    g_zc_fd[0] = f->plane[0].fd, g_zc_fd[1] = f->plane[1].fd, g_zc_fd[2] = f->sync_fd;
    if (tex != 0x1234 || f->size != sizeof *f || f->nplanes != 2 || f->fourcc != ZC_FOURCC('N', 'V', '1', '2') || f->plane[0].modifier) g_zc_bad++;
    int w = (int)f->width, h = (int)f->height;
    size_t sz = (size_t)f->plane[0].object_size;
    uint8_t *m = sz ? mmap(NULL, sz, PROT_READ, MAP_SHARED, f->plane[0].fd, 0) : MAP_FAILED;
    if (m == MAP_FAILED) g_zc_bad++;
    else {
        int stride = (w + 255) & ~255, uv = stride * h;
        uint8_t *ref = calloc(1, (size_t)stride * h * 3 / 2);
        struct SwsContext *sws = NULL;
        CHECK(syshost_movie__frame_nv12(g_zc_ref, ref, stride, w, h, uv, &sws) == 0);
        for (int y = 0; y < h; y++)
            if (memcmp(m + f->plane[0].offset + (size_t)y * f->plane[0].pitch, ref + (size_t)y * stride, (size_t)w)) { g_zc_bad++; break; }
        for (int y = 0; y < h / 2; y++)
            if (memcmp(m + f->plane[1].offset + (size_t)y * f->plane[1].pitch, ref + uv + (size_t)y * stride, (size_t)w)) { g_zc_bad++; break; }
        if (sws) sws_freeContext(sws);
        free(ref);
        munmap(m, sz);
    }
    if (g_zc_rc == 0) g_zcp[g_zcn++] = (ZcPending){rel, arg};
    return g_zc_rc;
}
static SyshostMovieHost zc_host(void) {
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.log = f_log, h.present_dmabuf = f_present;
    g_zcn = g_zc_calls = g_zc_rc = g_zc_bad = 0;
    return h;
}
static void zc_release_all(void) { for (int i = 0; i < g_zcn; i++) g_zcp[i].fn(g_zcp[i].arg); g_zcn = 0; }
static bool fd_open(int fd) { return fd >= 0 && fcntl(fd, F_GETFD) != -1; }

// MOVIE_ZEROCOPY / the callback / the frame kinds decide
static void t_zc_enabled_rules(void) {
    host_init();
    load_bundled();
    SyshostMovieHost none = {.size = sizeof none}, h = zc_host();
    EXPECT(!syshost_movie__zc_enabled(&none));
    EXPECT(syshost_movie__zc_enabled(&h));
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zerocopy", "off");
    EXPECT(!syshost_movie__zc_enabled(&h));
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zerocopy", NULL);
    AVFrame *f = first_frame(clip("clip-vp9.webm"));
    EXPECT(!syshost_movie__zc_frame_ok(f));   // (a software frame: never, outside the selftest)
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", "1");
    EXPECT(syshost_movie__zc_frame_ok(f));
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", NULL);
    MovieZc z = {0};   // without a callback nothing is presented
    EXPECT_EQ(syshost_movie__zc_present(&z, &none, 0x1234, f, 128, 72, "selftest"), -1);
    av_frame_free(&f);
}

// taken: the planes hold the frame, the library's fds are closed after the call, release frees exactly once
static void t_zc_contract(void) {
    host_init();
    load_bundled();
    SyshostMovieHost h = zc_host();
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", "1");
    AVFrame *f = first_frame(clip("clip-vp9.webm"));
    g_zc_ref = f;
    MovieZc z = {0};
    EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), 0);
    EXPECT_EQ(g_zc_bad, 0);
    EXPECT_EQ(g_zc_fd[2], -1);   // (a memfd has no sync_file: none needed)
    EXPECT(!fd_open(g_zc_fd[0]));   // the library closed its fds after the call
    EXPECT_EQ(z.state, 1);
    EXPECT_EQ(z.frames, 1u);
    EXPECT_EQ(syshost_movie__zc_held(), 1);
    av_frame_free(&f);   // (the renderer's reference keeps the frame)
    zc_release_all();
    EXPECT_EQ(syshost_movie__zc_held(), 0);
    EXPECT(strstr(g_log, "[movie] video zero-copy: selftest selftest frames as dma-buf") != NULL);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", NULL);
}

// the renderer holds MOVIE_ZC_MAX_HELD frames: the next one goes the download way, zero-copy stays on
static void t_zc_held_cap(void) {
    host_init();
    load_bundled();
    SyshostMovieHost h = zc_host();
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", "1");
    AVFrame *f = first_frame(clip("clip-h264.mp4"));
    g_zc_ref = f;
    MovieZc z = {0};
    for (int i = 0; i < MOVIE_ZC_MAX_HELD; i++) EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), 0);
    EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), -1);
    EXPECT_EQ(g_zc_calls, MOVIE_ZC_MAX_HELD);
    EXPECT_EQ(z.state, 1);
    EXPECT_EQ(z.fallbacks, 1u);
    zc_release_all();
    EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), 0);
    zc_release_all();
    EXPECT_EQ(syshost_movie__zc_held(), 0);
    EXPECT_EQ(g_zc_bad, 0);
    av_frame_free(&f);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", NULL);
}

// the renderer declines: >0 this frame only (no release call; the library drops its reference), <0 never again
static void t_zc_renderer_declines(void) {
    host_init();
    load_bundled();
    SyshostMovieHost h = zc_host();
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", "1");
    AVFrame *f = first_frame(clip("clip-vp9.webm"));
    g_zc_ref = f;
    MovieZc z = {0};
    g_zc_rc = 1;
    EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), -1);
    EXPECT_EQ(z.state, 0);
    EXPECT_EQ(z.declined, 1u);
    EXPECT_EQ(syshost_movie__zc_held(), 0);
    g_zc_rc = -1;
    EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), -1);
    EXPECT_EQ(z.state, -1);
    EXPECT(strstr(z.why, "renderer declined") != NULL);
    g_zc_rc = 0;
    EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), -1);
    EXPECT_EQ(g_zc_calls, 2);   // (off: the renderer is not asked again)
    EXPECT_EQ(syshost_movie__zc_held(), 0);
    EXPECT(strstr(g_log, "video zero-copy off") != NULL);
    av_frame_free(&f);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", NULL);
}

// an export that fails: this frame and the rest go the download way, the renderer is never called
static void t_zc_export_fails(void) {
    host_init();
    load_bundled();
    SyshostMovieHost h = zc_host();
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", "export-fail");
    AVFrame *f = first_frame(clip("clip-vp9.webm"));
    MovieZc z = {0};
    EXPECT_EQ(syshost_movie__zc_present(&z, &h, 0x1234, f, (uint32_t)f->width, (uint32_t)f->height, "selftest"), -1);
    EXPECT_EQ(z.state, -1);
    EXPECT(strstr(z.why, "export") != NULL);
    EXPECT_EQ(g_zc_calls, 0);
    EXPECT_EQ(syshost_movie__zc_held(), 0);
    av_frame_free(&f);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:zc_selftest", NULL);
}

// keep_hw on a decoder whose frames are software: vdec_download leaves them as they are (the zc-off path unchanged)
static void t_zc_keep_hw_software_frames(void) {
    host_init();
    load_bundled();
    AVFrame *f = first_frame(clip("clip-h264.mp4"));
    MovieVdec v = {0};
    int fmt = f->format;
    EXPECT_EQ(syshost_movie__vdec_download(&v, f), 0);
    EXPECT_EQ(f->format, fmt);
    EXPECT(f->data[0] != NULL);
    av_frame_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_order_from_device_facts, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_load_bundled_dir, "CONTRACTS 4.14 FFmpeg at run time"),
    TH_CASE(t_load_skips_broken_system, "CONTRACTS 4.14 FFmpeg at run time"),
    TH_CASE(t_load_auto_system_rule, "CONTRACTS 4.14 FFmpeg at run time"),
    TH_CASE(t_hw_usable_reasons, "CONTRACTS 4.14 FFmpeg at run time"),
    TH_CASE(t_select_off_and_empty, "CONTRACTS 4.14 FFmpeg at run time"),
    TH_CASE(t_decode_off_vs_auto, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_unusable_methods_fall_back, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_fallback_before_first_frame, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_fallback_next_method, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_fallback_mid_stream, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_pkt_key, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_replay_every_position, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_replay_truncated_and_corrupt, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_frame_nv12_formats, "CONTRACTS 4.14 hardware decode"),
    TH_CASE(t_zc_planes_layouts, "CONTRACTS 4.14 r20 zero-copy"),
    TH_CASE(t_zc_enabled_rules, "CONTRACTS 4.14 r20 zero-copy"),
    TH_CASE(t_zc_contract, "CONTRACTS 4.14 r20 zero-copy"),
    TH_CASE(t_zc_held_cap, "CONTRACTS 4.14 r20 zero-copy"),
    TH_CASE(t_zc_renderer_declines, "CONTRACTS 4.14 r20 zero-copy"),
    TH_CASE(t_zc_export_fails, "CONTRACTS 4.14 r20 zero-copy"),
    TH_CASE(t_zc_keep_hw_software_frames, "CONTRACTS 4.14 r20 zero-copy"),
};
TH_MAIN(cases)
