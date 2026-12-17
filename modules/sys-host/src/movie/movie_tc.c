// src/movie/movie_tc.c: one backend's half of the per-box movie transcode (CONTRACTS 4.14.2, proposal
// proposals/sys-host/20261122-movie-h264-transcode.md): probe a movie's video codec, say whether this FFmpeg can
// transcode it (a decoder for the source, an encoder for the target, a muxer), and transcode one file: the video
// stream re-encoded with the same size, frame count and timestamps, every audio stream copied unchanged, other
// streams dropped. The dispatcher (movie_sel.c) decides which movies and which FFmpeg. Compiled once per FFmpeg
// major (movie_bk.h). We ship no encoder: the encoder is the loaded FFmpeg's (a system one, or a SoC's hardware one).
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "nxplat_thread.h"   // (shared/plat)
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "movie_ff.h"
#include "movie_backend.h"

// (not av_err2str: its inline av_strerror call would bypass the loaded table)
static const char *tc_err(int r, char *b) { av_strerror(r, b, 128); return b; }
#define ERR(r) tc_err((r), (char[128]){0})

// the encoders tried per target codec, in order (setting MOVIE_TRANSCODE_ENCODERS replaces the list). Software frames
// in: encoders that need hardware frames (vp9_vaapi, h264_vaapi) are not used. Never a software H.264 encoder.
static const char *enc_list(const char *target) {
    const char *v = syshost_movie__setting("TRANSCODE_ENCODERS");
    if (v && *v) return v;
    if (!strcmp(target, "vp9")) return "libvpx-vp9";
    if (!strcmp(target, "h264")) return "h264_rkmpp,h264_v4l2m2m";
    return "";
}
static bool soft_h264(const char *name) { return !strcmp(name, "libx264") || !strcmp(name, "libopenh264") || !strcmp(name, "libx264rgb"); }

int syshost_movie__tc_probe(const char *path, char *codec, size_t n, uint64_t *dur_us) {
    if (codec && n) codec[0] = 0;
    if (dur_us) *dur_us = 0;
    if (!syshost_movie__ff_load()) return -1;
    AVFormatContext *in = NULL;
    if (avformat_open_input(&in, path, NULL, NULL) < 0) return -1;
    int rc = -1;
    if (avformat_find_stream_info(in, NULL) >= 0)
        for (unsigned i = 0; i < in->nb_streams; i++)
            if (in->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                snprintf(codec, n, "%s", avcodec_get_name(in->streams[i]->codecpar->codec_id));
                if (dur_us && in->duration > 0) *dur_us = (uint64_t)in->duration;
                rc = 0;
                break;
            }
    avformat_close_input(&in);
    return rc;
}

static const char *mux_for(const char *src_path) {
    const char *dot = strrchr(src_path, '.');
    return dot && (!strcasecmp(dot, ".mp4") || !strcasecmp(dot, ".mov") || !strcasecmp(dot, ".m4v")) ? "mp4" : "matroska";
}

int syshost_movie__tc_can(const char *src_codec, const char *target, char *enc, size_t en, char *why, size_t wn) {
    if (enc && en) enc[0] = 0;
    if (!syshost_movie__ff_load()) { snprintf(why, wn, "no FFmpeg"); return -1; }
    const AVCodecDescriptor *d = avcodec_descriptor_get_by_name(src_codec);
    if (!d || !avcodec_find_decoder(d->id)) { snprintf(why, wn, "no %s decoder", src_codec); return -1; }
    if (!av_guess_format("mp4", NULL, NULL) || !av_guess_format("matroska", NULL, NULL)) {
        snprintf(why, wn, "no mp4 / matroska muxer");
        return -1;
    }
    char list[256];
    snprintf(list, sizeof list, "%s", enc_list(target));
    for (char *s = NULL, *t = strtok_r(list, ",", &s); t; t = strtok_r(NULL, ",", &s)) {
        if (!strcmp(target, "h264") && soft_h264(t)) continue;
        const AVCodec *c = avcodec_find_encoder_by_name(t);
        if (c && c->type == AVMEDIA_TYPE_VIDEO && !strcmp(avcodec_get_name(c->id), target)) {
            snprintf(enc, en, "%s", t);
            return 0;
        }
    }
    snprintf(why, wn, "no %s encoder (%s)", target, enc_list(target));
    return -1;
}

typedef struct {
    AVFormatContext *in, *out;
    AVCodecContext *dec, *enc;
    AVFrame *f, *cf;
    AVPacket *p, *op;
    struct SwsContext *sws;
    int vi, *map;
    int64_t *pts_in;   // decoded frames' timestamps (input stream time base)
    uint64_t n_in, n_out, cap;
    char tmp[1100];
} Tc;

static void tc_free(Tc *t) {
    if (t->out) {
        if (t->out->pb) avio_closep(&t->out->pb);
        avformat_free_context(t->out);
    }
    if (t->in) avformat_close_input(&t->in);
    avcodec_free_context(&t->dec);
    avcodec_free_context(&t->enc);
    av_frame_free(&t->f);
    av_frame_free(&t->cf);
    av_packet_free(&t->p);
    av_packet_free(&t->op);
    if (t->sws) sws_freeContext(t->sws);
    free(t->map);
    free(t->pts_in);
}

static int write_enc(Tc *t, AVStream *ost) {
    int r;
    while ((r = avcodec_receive_packet(t->enc, t->op)) == 0) {
        av_packet_rescale_ts(t->op, t->enc->time_base, ost->time_base);
        t->op->stream_index = ost->index;
        t->n_out++;
        if ((r = av_interleaved_write_frame(t->out, t->op)) < 0) return r;
    }
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}
static int encode(Tc *t, AVFrame *fr, AVStream *ost) {
    int r = avcodec_send_frame(t->enc, fr);
    return r < 0 ? r : write_enc(t, ost);
}
static int decoded(Tc *t, AVStream *ost) {
    int r;
    while ((r = avcodec_receive_frame(t->dec, t->f)) == 0) {
        if (t->n_in == t->cap) {
            uint64_t c = t->cap ? t->cap * 2 : 1024;
            int64_t *p = realloc(t->pts_in, c * sizeof *p);
            if (!p) return AVERROR(ENOMEM);
            t->pts_in = p, t->cap = c;
        }
        int64_t pts = t->f->best_effort_timestamp;
        t->pts_in[t->n_in++] = pts;
        AVFrame *src = t->f;
        if (t->f->format != t->enc->pix_fmt || t->f->width != t->enc->width || t->f->height != t->enc->height) {
            t->sws = sws_getCachedContext(t->sws, t->f->width, t->f->height, t->f->format, t->enc->width, t->enc->height,
                                          t->enc->pix_fmt, SWS_BICUBIC, NULL, NULL, NULL);
            if (!t->sws) return AVERROR(EINVAL);
            av_frame_unref(t->cf);
            t->cf->format = t->enc->pix_fmt, t->cf->width = t->enc->width, t->cf->height = t->enc->height;
            if ((r = av_frame_get_buffer(t->cf, 0)) < 0) return r;
            sws_scale(t->sws, (const uint8_t *const *)t->f->data, t->f->linesize, 0, t->f->height, t->cf->data, t->cf->linesize);
            av_frame_copy_props(t->cf, t->f);
            src = t->cf;
        }
        src->pts = pts;
        src->pict_type = AV_PICTURE_TYPE_NONE;
        r = encode(t, src, ost);
        av_frame_unref(t->f);
        if (src == t->cf) av_frame_unref(t->cf);
        if (r < 0) return r;
    }
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}
// the written file's video timestamps (in microseconds, sorted) against the source's: same count, each within 1 us
static int verify(Tc *t, const char *path, AVRational tb_in, char *why, size_t wn) {
    AVFormatContext *o = NULL;
    if (avformat_open_input(&o, path, NULL, NULL) < 0 || avformat_find_stream_info(o, NULL) < 0) {
        if (o) avformat_close_input(&o);
        snprintf(why, wn, "cannot reopen the output");
        return -1;
    }
    int vi = -1;
    for (unsigned i = 0; i < o->nb_streams; i++)
        if (o->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vi = (int)i; break; }
    int64_t *got = malloc((t->n_in + 1) * sizeof *got);
    uint64_t n = 0;
    bool over = false;
    AVPacket *p = av_packet_alloc();
    while (vi >= 0 && got && p && av_read_frame(o, p) >= 0) {
        if (p->stream_index == vi) {
            if (n < t->n_in) got[n] = av_rescale_q(p->pts, o->streams[vi]->time_base, AV_TIME_BASE_Q);
            if (n++ >= t->n_in) over = true;
        }
        av_packet_unref(p);
    }
    av_packet_free(&p);
    avformat_close_input(&o);
    int rc = 0;
    if (!got || vi < 0 || over || n != t->n_in) {
        snprintf(why, wn, "frame count %llu in, %llu written", (unsigned long long)t->n_in, (unsigned long long)n);
        rc = -1;
    } else {
        for (uint64_t i = 0; i < n; i++) t->pts_in[i] = av_rescale_q(t->pts_in[i], tb_in, AV_TIME_BASE_Q);
        qsort(t->pts_in, n, sizeof *got, cmp_i64);
        qsort(got, n, sizeof *got, cmp_i64);
        for (uint64_t i = 0; i < n && !rc; i++)
            if (llabs(got[i] - t->pts_in[i]) > 1) {
                snprintf(why, wn, "frame %llu at %lld us, source %lld us", (unsigned long long)i, (long long)got[i],
                         (long long)t->pts_in[i]);
                rc = -1;
            }
    }
    free(got);
    return rc;
}

#define TC_FAIL(...) do { snprintf(why, wn, __VA_ARGS__); goto fail; } while (0)
int syshost_movie__tc_file(const char *src, const char *dst, const char *enc_name, const MovieTcIo *io, uint64_t *frames,
                           char *why, size_t wn) {
    Tc T = {0}, *t = &T;
    int r;
    char e[128];
    if (frames) *frames = 0;
    if (!syshost_movie__ff_load()) { snprintf(why, wn, "no FFmpeg"); return -1; }
    snprintf(t->tmp, sizeof t->tmp, "%s.part", dst);
    t->f = av_frame_alloc(), t->cf = av_frame_alloc(), t->p = av_packet_alloc(), t->op = av_packet_alloc();
    if (!t->f || !t->cf || !t->p || !t->op) TC_FAIL("no memory");
    if (avformat_open_input(&t->in, src, NULL, NULL) < 0 || avformat_find_stream_info(t->in, NULL) < 0) TC_FAIL("cannot open the source");
    t->vi = -1;
    for (unsigned i = 0; i < t->in->nb_streams; i++)
        if (t->in->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { t->vi = (int)i; break; }
    if (t->vi < 0) TC_FAIL("no video stream");
    AVStream *ist = t->in->streams[t->vi];
    const AVCodec *dc = avcodec_find_decoder(ist->codecpar->codec_id);
    const AVCodec *ec = avcodec_find_encoder_by_name(enc_name);
    if (!dc || !ec) TC_FAIL("no %s", dc ? enc_name : "decoder");
    t->dec = avcodec_alloc_context3(dc);
    if (!t->dec || avcodec_parameters_to_context(t->dec, ist->codecpar) < 0) TC_FAIL("decoder parameters");
    t->dec->pkt_timebase = ist->time_base;
    t->dec->thread_count = 0;
    if ((r = avcodec_open2(t->dec, dc, NULL)) < 0) TC_FAIL("cannot open the %s decoder: %s", dc->name, ERR(r));
    if (avformat_alloc_output_context2(&t->out, NULL, mux_for(src), t->tmp) < 0 || !t->out) TC_FAIL("no %s muxer", mux_for(src));
    t->map = calloc(t->in->nb_streams, sizeof *t->map);
    if (!t->map) TC_FAIL("no memory");
    AVStream *ost = NULL;
    for (unsigned i = 0; i < t->in->nb_streams; i++) {
        AVStream *s = t->in->streams[i];
        t->map[i] = -1;
        if ((int)i == t->vi) {
            t->enc = avcodec_alloc_context3(ec);
            if (!t->enc) TC_FAIL("no memory");
            t->enc->width = ist->codecpar->width, t->enc->height = ist->codecpar->height;
            t->enc->pix_fmt = AV_PIX_FMT_YUV420P;
            t->enc->sample_aspect_ratio = ist->codecpar->sample_aspect_ratio;
            t->enc->time_base = ist->time_base;
            t->enc->framerate = ist->avg_frame_rate.num ? ist->avg_frame_rate : ist->r_frame_rate;
            t->enc->color_range = ist->codecpar->color_range, t->enc->colorspace = ist->codecpar->color_space;
            t->enc->color_primaries = ist->codecpar->color_primaries, t->enc->color_trc = ist->codecpar->color_trc;
            t->enc->thread_count = nxplat_cpu_count();
            if (!strcmp(ec->name, "libvpx-vp9")) {   // (measured 11-22: crf 33 good / cpu-used 4 kept the look)
                const char *crf = syshost_movie__setting("TRANSCODE_CRF");
                t->enc->bit_rate = 0;
                av_opt_set(t->enc->priv_data, "crf", crf && *crf ? crf : "33", 0);
                av_opt_set(t->enc->priv_data, "deadline", "good", 0);
                av_opt_set(t->enc->priv_data, "cpu-used", "4", 0);
                av_opt_set(t->enc->priv_data, "row-mt", "1", 0);
            } else {   // a hardware encoder: twice the source's rate, at least 8 Mb/s
                int64_t br = ist->codecpar->bit_rate > 0 ? ist->codecpar->bit_rate : t->in->bit_rate;
                t->enc->bit_rate = br * 2 > 8000000 ? br * 2 : 8000000;
            }
            if (t->out->oformat->flags & AVFMT_GLOBALHEADER) t->enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            if ((r = avcodec_open2(t->enc, ec, NULL)) < 0) TC_FAIL("cannot open the %s encoder: %s", enc_name, ERR(r));
            ost = avformat_new_stream(t->out, NULL);
            if (!ost || avcodec_parameters_from_context(ost->codecpar, t->enc) < 0) TC_FAIL("output stream");
            ost->time_base = t->enc->time_base;
            ost->avg_frame_rate = ist->avg_frame_rate;
            t->map[i] = ost->index;
        } else if (s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            AVStream *a = avformat_new_stream(t->out, NULL);
            if (!a || avcodec_parameters_copy(a->codecpar, s->codecpar) < 0) TC_FAIL("output stream");
            a->codecpar->codec_tag = 0;
            a->time_base = s->time_base;
            t->map[i] = a->index;
        }
    }
    if ((r = avio_open(&t->out->pb, t->tmp, AVIO_FLAG_WRITE)) < 0) TC_FAIL("cannot write %s: %s", t->tmp, ERR(r));
    if ((r = avformat_write_header(t->out, NULL)) < 0) TC_FAIL("cannot write the header: %s", ERR(r));
    uint64_t total = t->in->duration > 0 ? (uint64_t)t->in->duration : 0, last = 0;
    while ((r = av_read_frame(t->in, t->p)) >= 0) {
        int si = t->p->stream_index;
        if (io && io->cancelled && io->cancelled(io->u)) { av_packet_unref(t->p); TC_FAIL("cancelled"); }
        if (si == t->vi) {
            int64_t ts = t->p->pts != AV_NOPTS_VALUE ? t->p->pts : t->p->dts;
            if (io && io->progress && ts != AV_NOPTS_VALUE) {
                int64_t us = av_rescale_q(ts, ist->time_base, AV_TIME_BASE_Q) - (t->in->start_time > 0 ? t->in->start_time : 0);
                if (us > 0 && (uint64_t)us > last) last = (uint64_t)us, io->progress(io->u, last, total);
            }
            r = avcodec_send_packet(t->dec, t->p);
            av_packet_unref(t->p);
            if (r < 0 && r != AVERROR(EAGAIN)) TC_FAIL("decode: %s", ERR(r));
            if ((r = decoded(t, ost)) < 0) TC_FAIL("transcode: %s", ERR(r));
        } else if (si >= 0 && (unsigned)si < t->in->nb_streams && t->map[si] >= 0) {
            AVStream *a = t->out->streams[t->map[si]];
            av_packet_rescale_ts(t->p, t->in->streams[si]->time_base, a->time_base);
            t->p->stream_index = a->index;
            t->p->pos = -1;
            if ((r = av_interleaved_write_frame(t->out, t->p)) < 0) TC_FAIL("write audio: %s", ERR(r));
        } else {
            av_packet_unref(t->p);
        }
    }
    if (r != AVERROR_EOF) TC_FAIL("read: %s", ERR(r));
    avcodec_send_packet(t->dec, NULL);
    if ((r = decoded(t, ost)) < 0) TC_FAIL("transcode: %s", ERR(r));
    if ((r = encode(t, NULL, ost)) < 0) TC_FAIL("encoder flush: %s", ERR(r));
    if ((r = av_write_trailer(t->out)) < 0) TC_FAIL("cannot write the trailer: %s", ERR(r));
    avio_closep(&t->out->pb);
    if (t->n_out != t->n_in) TC_FAIL("frame count %llu decoded, %llu encoded", (unsigned long long)t->n_in, (unsigned long long)t->n_out);
    if (verify(t, t->tmp, ist->time_base, e, sizeof e) < 0) TC_FAIL("check: %s", e);
    if (rename(t->tmp, dst) != 0) TC_FAIL("cannot rename to %s", dst);
    if (frames) *frames = t->n_in;
    tc_free(t);
    return 0;
fail:
    tc_free(t);
    unlink(T.tmp);
    return -1;
}
