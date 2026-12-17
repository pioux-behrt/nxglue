// tests/movie/t_movie_colour.c: a movie's colour matrix and range from the stream (src/movie/movie_colour.h, movie.c,
// CONTRACTS 4.14 version 3). Built once per backend like t_movie_hw (no FFmpeg linked; T_FFMPEG_DIR = that major's
// lib/ folder). Clips: tests/movie/data/colour-{bt601-tv,bt709-tv,bt709-pc,undeclared}.webm, made by us with FFmpeg
// (four vertical bars c03050 30c050 5030c0 e0e0e0, YUV by the textbook formulas, lossless VP9, tagged so; "undeclared" is BT.601 limited with
// no tag), no game data. T_MOVIE_COLOUR_CLIPS=<dir> adds the same four names at another size from <dir> (board runs:
// 1280x720 H.264, which hardware decoders take); T_MOVIE_HWDEC=<method list> decodes through that hardware order
// (default "off": software). Each clip: the colour word (frame, decoder, container), then each bar's centre through
// the word's rows (the GPU shader's math): each bar within 2 per channel; through swscale set as movie.c sets it
// (the CPU path): within 3 (swscale's own BT.709 tables).
// SPDX-License-Identifier: MIT
#include "th.h"
#include <stdbool.h>
#include <stdint.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "syshost_movie.h"
#include "../../src/movie/movie_hw.h"
#include "../../src/movie/movie_backend.h"
#include "../../src/movie/movie_colour.h"

static const char *ffdir(void) {
    const char *d = getenv("T_FFMPEG_DIR");
    if (!d || !*d) TH_SKIP("T_FFMPEG_DIR not set");
    return d;
}
static void f_log(void *ctx, const char *line) { (void)ctx; fprintf(stderr, "%s\n", line); }
static void load_bundled(void) {
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.log = f_log;
    CHECK(syshost_movie_init(&h) == 0);
    setenv("SYSHOST_MOVIE_FFMPEG", "bundled", 1);
    setenv("NXGLUE_FFMPEG_DIR", ffdir(), 1);
    syshost_movie__select_reset();
    CHECK(syshost_movie__select());
    CHECK(syshost_movie__select_major() == LIBAVCODEC_VERSION_MAJOR);
}
static const char *path(const char *dir, const char *name) {
    static char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    return p;
}

// the clips' four vertical bars (each a quarter of the width)
static const int BAR[4][3] = {{0xC0, 0x30, 0x50}, {0x30, 0xC0, 0x50}, {0x50, 0x30, 0xC0}, {0xE0, 0xE0, 0xE0}};

// the first frame of a clip: its colour word and its centre pixel's Y / Cb / Cr (from the packed NV12, as a host sees it)
typedef struct { bool ok; uint32_t word, word_hd; int y[4], u[4], v[4], w, h; char method[24]; uint8_t rgba_sws[4][4]; } Clip;
static Clip first_frame(const char *file, const char *order) {
    Clip r = {0};
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, file, NULL, NULL) != 0) return r;
    CHECK(avformat_find_stream_info(fmt, NULL) >= 0);
    int vi = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++)
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = (int)i; break; }
    CHECK(vi >= 0);
    AVCodecParameters *p = fmt->streams[vi]->codecpar;
    MovieVdec v;
    CHECK(syshost_movie__vdec_open(&v, p, 2, order) == 0);
    int w = p->width, h = p->height, stride = (w + 255) & ~255, uv_off = stride * ((h + 15) & ~15);
    uint8_t *nv12 = calloc(1, (size_t)stride * ((h + 15) & ~15) * 3 / 2);
    struct SwsContext *sws_nv12 = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *f = av_frame_alloc();
    bool eof = false;
    while (!eof && !r.ok) {
        if (av_read_frame(fmt, pkt) < 0) { syshost_movie__vdec_send(&v, NULL); eof = true; }
        else if (pkt->stream_index != vi) { av_packet_unref(pkt); continue; }
        else { syshost_movie__vdec_send(&v, pkt); av_packet_unref(pkt); }
        if (syshost_movie__vdec_receive(&v, f) == 0) {
            snprintf(r.method, sizeof r.method, "%s", v.method);
            // (movie.c emit_frame's sources, in its order)
            int spc[3] = {f->colorspace, v.ctx ? v.ctx->colorspace : 2, v.par ? v.par->color_space : 2};
            int rg[3] = {f->color_range, v.ctx ? v.ctx->color_range : 0, v.par ? v.par->color_range : 0};
            r.word = movie_colour_word(MOVIE_COLOUR_STREAM, spc, rg, h);
            r.word_hd = movie_colour_word(MOVIE_COLOUR_HD, spc, rg, 1080);
            CHECK(syshost_movie__frame_nv12(f, nv12, stride, w, h, uv_off, &sws_nv12) == 0);
            int cy = h / 2 & ~1;
            for (int b = 0; b < 4; b++) {
                int cx = (w / 4 * b + w / 8) & ~1;
                r.y[b] = nv12[cy * stride + cx], r.u[b] = nv12[uv_off + cy / 2 * stride + cx], r.v[b] = nv12[uv_off + cy / 2 * stride + cx + 1];
            }
            r.w = w, r.h = h;
            // movie.c's CPU path: NV12 -> RGBA through swscale set to the word
            struct SwsContext *s = sws_getContext(w, h, AV_PIX_FMT_NV12, w, h, AV_PIX_FMT_RGBA, MOVIE_COLOUR_SWS_FLAGS, NULL, NULL, NULL);
            CHECK(s);
            CHECK(movie_colour_sws(s, r.word) == 0);
            uint8_t *rgba = malloc((size_t)w * h * 4);
            const uint8_t *src[2] = {nv12, nv12 + uv_off};
            int ss[2] = {stride, stride}, ds[1] = {w * 4};
            uint8_t *dst[1] = {rgba};
            sws_scale(s, src, ss, 0, h, dst, ds);
            for (int b = 0; b < 4; b++) memcpy(r.rgba_sws[b], rgba + ((size_t)cy * w + ((w / 4 * b + w / 8) & ~1)) * 4, 4);
            free(rgba);
            sws_freeContext(s);
            r.ok = true;
        }
    }
    if (sws_nv12) sws_freeContext(sws_nv12);
    syshost_movie__vdec_close(&v);
    av_frame_free(&f);
    av_packet_free(&pkt);
    avformat_close_input(&fmt);
    free(nv12);
    return r;
}

// the word's rows on one Y / Cb / Cr, as nv12.frag computes them (UNORM in, clamp, x 255)
static void rows_rgb(uint32_t word, int y, int u, int v, int out[3]) {
    float m[12];
    movie_colour_rows(word, m);
    float in[4] = {y / 255.0f, u / 255.0f, v / 255.0f, 1.0f};
    for (int c = 0; c < 3; c++) {
        float s = m[c * 4] * in[0] + m[c * 4 + 1] * in[1] + m[c * 4 + 2] * in[2] + m[c * 4 + 3] * in[3];
        s = s < 0 ? 0 : s > 1 ? 1 : s;
        out[c] = (int)(s * 255.0f + 0.5f);
    }
}
static int maxdiff(const int a[3], int r, int g, int b) {
    int d = abs(a[0] - r), e = abs(a[1] - g), f = abs(a[2] - b);
    return d > e ? (d > f ? d : f) : (e > f ? e : f);
}

typedef struct { const char *name; uint32_t word, word_hd; } Want;
static const Want g_want[] = {
    {"colour-bt601-tv.webm", MOVIE_COLOUR_BT601, MOVIE_COLOUR_BT601},
    {"colour-bt709-tv.webm", MOVIE_COLOUR_BT709, MOVIE_COLOUR_BT709},
    {"colour-bt709-pc.webm", MOVIE_COLOUR_BT709 | MOVIE_COLOUR_FULL, MOVIE_COLOUR_BT709 | MOVIE_COLOUR_FULL},
    {"colour-undeclared.webm", 0, MOVIE_COLOUR_BT709},
};

static void check_dir(const char *dir, const char *ext_from, const char *ext_to) {
    const char *order = getenv("T_MOVIE_HWDEC");
    if (!order || !*order) order = "off";
    for (unsigned i = 0; i < sizeof g_want / sizeof *g_want; i++) {
        char name[128];
        snprintf(name, sizeof name, "%s", g_want[i].name);
        if (ext_to) { char *e = strstr(name, ext_from); if (e) snprintf(e, sizeof name - (size_t)(e - name), "%s", ext_to); }
        Clip c = first_frame(path(dir, name), order);
        CHECKF(c.ok, "%s: no frame", name);
        int worst = 0, worst_sws = 0, worst_old = 0;
        for (int b = 0; b < 4; b++) {
            int rgb[3], old[3], sw[3] = {c.rgba_sws[b][0], c.rgba_sws[b][1], c.rgba_sws[b][2]};
            rows_rgb(c.word, c.y[b], c.u[b], c.v[b], rgb);
            rows_rgb(0, c.y[b], c.u[b], c.v[b], old);
            int d = maxdiff(rgb, BAR[b][0], BAR[b][1], BAR[b][2]), ds = maxdiff(sw, BAR[b][0], BAR[b][1], BAR[b][2]);
            int dold = maxdiff(old, BAR[b][0], BAR[b][1], BAR[b][2]);
            worst = d > worst ? d : worst, worst_sws = ds > worst_sws ? ds : worst_sws, worst_old = dold > worst_old ? dold : worst_old;
            fprintf(stderr, "colour: %s %dx%d via %s bar %d: Y %d Cb %d Cr %d word 0x%03x (%s) -> rows %02x%02x%02x (%+d) swscale %02x%02x%02x (%+d); "
                    "as BT.601 limited (before) %02x%02x%02x (%+d)\n", name, c.w, c.h, c.method, b, c.y[b], c.u[b], c.v[b], c.word,
                    movie_colour_name(c.word), rgb[0], rgb[1], rgb[2], d, sw[0], sw[1], sw[2], ds, old[0], old[1], old[2], dold);
        }
        EXPECT_EQ(c.word, g_want[i].word);
        EXPECT_EQ(c.word_hd, g_want[i].word_hd);
        EXPECT(worst <= 2);
        EXPECT(worst_sws <= 3);   // (swscale's BT.709 limited tables: up to 3 low; MOVIE_COLOUR_SWS_FLAGS)
        if (g_want[i].word != 0 && g_want[i].word != MOVIE_COLOUR_BT601) EXPECT(worst_old > 2);   // (what the old conversion got wrong)
    }
}

static void t_clips_decode_to_their_colour(void) {
    load_bundled();
    const char *d = getenv("T_MOVIE_DATA");
    check_dir(d && *d ? d : "tests/movie/data", NULL, NULL);
}
static void t_clips_other_size(void) {   // (board runs: the 1280x720 H.264 set, through the hardware order)
    const char *d = getenv("T_MOVIE_COLOUR_CLIPS");
    if (!d || !*d) TH_SKIP("T_MOVIE_COLOUR_CLIPS not set");
    load_bundled();
    check_dir(d, ".webm", ".mp4");
}

// the word from its three sources (no FFmpeg)
static void t_word_sources(void) {
    int s[3], r[3];
    // unspecified everywhere: 0 (BT.601 limited); stream-hd: BT.709 from 720 lines; bt601: always 0
    s[0] = s[1] = s[2] = 2, r[0] = r[1] = r[2] = 0;
    EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_STREAM, s, r, 1080), 0);
    EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_HD, s, r, 1080), MOVIE_COLOUR_BT709);
    EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_HD, s, r, 719), 0);
    // the frame wins; the container fills what the frame and decoder leave out
    s[0] = 1, s[2] = 9, r[2] = 2;
    EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_STREAM, s, r, 72), MOVIE_COLOUR_BT709 | MOVIE_COLOUR_FULL);
    s[0] = 2;
    EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_STREAM, s, r, 72), MOVIE_COLOUR_BT2020 | MOVIE_COLOUR_FULL);
    EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_OFF, s, r, 72), 0);
    // BT.470BG = SMPTE 170M = one word; RGB (0), reserved (3), YCgCo (8), ICtCp (14): not a YUV matrix we convert -> 0
    s[0] = 5, s[2] = 2;
    EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_STREAM, s, r, 72) & 0xff, MOVIE_COLOUR_BT601);
    int odd[4] = {0, 3, 8, 14};
    for (int i = 0; i < 4; i++) { s[0] = odd[i]; EXPECT_EQ(movie_colour_word(MOVIE_COLOUR_STREAM, s, r, 72) & 0xff, 0); }
    // word 0's rows are the conversion of version 2 (nv12.frag before: 1.402, -0.344136, -0.714136, 1.772)
    float m[12];
    movie_colour_rows(0, m);
    EXPECT(fabsf(m[2] - 1.402f * 255.0f / 224.0f) < 1e-5f && fabsf(m[5] + 0.344136f * 255.0f / 224.0f) < 1e-4f);
    EXPECT(fabsf(m[6] + 0.714136f * 255.0f / 224.0f) < 1e-4f && fabsf(m[9] - 1.772f * 255.0f / 224.0f) < 1e-5f);
}

static const th_case cases[] = {
    TH_CASE(t_word_sources, "CONTRACTS 4.14 version 3 colour word"),
    TH_CASE(t_clips_decode_to_their_colour, "CONTRACTS 4.14 version 3 MOVIE_COLOUR"),
    TH_CASE(t_clips_other_size, "CONTRACTS 4.14 version 3 MOVIE_COLOUR (hardware order)"),
};
TH_MAIN(cases)
