// src/movie/movie_hw.c: hardware-first decoding with a software fallback (movie_hw.h). Public FFmpeg API only.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "nxplat_time.h"     // (shared/plat)
#include "movie_hw.h"
#include "movie_zc.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

static const char *errstr(int e, char *buf, size_t n) {
    if (av_strerror(e, buf, n) < 0) snprintf(buf, n, "error %d", e);
    return buf;
}

// ------------------------------------------------------------------ device facts -> order
static bool compat_has(const char *c, size_t len, const char *prefix) {
    size_t pl = strlen(prefix);
    for (size_t i = 0; i < len;) {
        const char *e = c + i;
        size_t el = strnlen(e, len - i);
        if (el >= pl && !strncmp(e, prefix, pl)) return true;
        i += el + 1;
    }
    return false;
}

void syshost_movie__hw_order_for(const char *compat, size_t len, char *out, size_t n) {
    const char *o;
    if (!compat || !len || !compat[0]) o = "vulkan,vaapi,cuda";                              // a PC: no device tree
    else if (compat_has(compat, len, "rockchip,")) o = "rkmpp,v4l2request,v4l2m2m";    // MPP (vendor kernels), mainline
    else if (compat_has(compat, len, "qcom,")) o = "v4l2m2m,v4l2request";              // Venus is a stateful V4L2 codec
    else o = "v4l2request,v4l2m2m,vulkan";
    snprintf(out, n, "%s", o);
}

void syshost_movie__hw_order(char *out, size_t n) {
    char buf[1024];
    size_t len = 0;
    int fd = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, buf, sizeof buf - 1);
        close(fd);
        if (r > 0) len = (size_t)r;
    }
    buf[len] = 0;
    syshost_movie__hw_order_for(buf, len, out, n);
}

// the setting resolved to a method list ("" = software only)
static void resolve_order(const char *cfg, char *out, size_t n) {
    if (!cfg) cfg = syshost_movie__setting("NXGLUE_DEBUG_TEST:hwdec");
    if (!cfg || !*cfg || !strcasecmp(cfg, "auto") || !strcasecmp(cfg, "on") || !strcmp(cfg, "1")) {
        syshost_movie__hw_order(out, n);
        return;
    }
    if (!strcasecmp(cfg, "off") || !strcmp(cfg, "0") || !strcasecmp(cfg, "no") || !strcasecmp(cfg, "false") ||
        !strcasecmp(cfg, "software") || !strcasecmp(cfg, "sw")) {
        out[0] = 0;
        return;
    }
    snprintf(out, n, "%s", cfg);
}

// ------------------------------------------------------------------ what the loaded FFmpeg has
static const AVCodec *wrapper(enum AVCodecID id, const char *m) {
    char name[64];
    snprintf(name, sizeof name, "%s_%s", avcodec_get_name(id), m);
    return avcodec_find_decoder_by_name(name);
}
static const AVCodecHWConfig *hwaccel_cfg(const AVCodec *c, enum AVHWDeviceType t) {
    if (!c || t == AV_HWDEVICE_TYPE_NONE) return NULL;
    for (int i = 0;; i++) {
        const AVCodecHWConfig *h = avcodec_get_hw_config(c, i);
        if (!h) return NULL;
        if ((h->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && h->device_type == t) return h;
    }
}
static bool has_method(enum AVCodecID id, const char *m) {
    if (wrapper(id, m)) return true;
    return hwaccel_cfg(avcodec_find_decoder(id), av_hwdevice_find_type_by_name(m)) != NULL;
}

// ------------------------------------------------------------------ open
static enum AVPixelFormat get_format(AVCodecContext *c, const enum AVPixelFormat *fmts) {
    MovieVdec *v = c->opaque;
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
        if (*p == v->hw_fmt) return *p;
    v->declined = true;   // (the hwaccel refused this stream; vdec_send / _receive reopen a threaded software decoder)
    return avcodec_default_get_format(c, fmts);
}

// the download choice for a new decoder (MOVIE_HWDEC_DOWNLOAD): map (default), direct or copy
static void dl_reset(MovieVdec *v) {
    const char *m = syshost_movie__setting("NXGLUE_DEBUG_TEST:hwdec_download");
    v->dl_map = !(m && !strcasecmp(m, "copy"));
    v->dl_map_flags = AV_HWFRAME_MAP_READ | (m && !strcasecmp(m, "direct") ? AV_HWFRAME_MAP_DIRECT : 0);
}

static void free_ctx(MovieVdec *v) {
    dl_reset(v);
    if (v->ctx) avcodec_free_context(&v->ctx);
    if (v->dev) av_buffer_unref(&v->dev);
    v->hw = v->hwaccel = v->got_frame = v->sw_fmt_warned = false;
    v->hw_fmt = AV_PIX_FMT_NONE;
    v->selftest_fail_at = -1;
    v->ctx_frames = 0;
    v->declined = false;
}

static bool dev_node(const char *m) {   // a node the method needs (a cheap check before FFmpeg probes)
    if (!strcmp(m, "rkmpp")) return access("/dev/mpp_service", F_OK) == 0 || access("/dev/vpu_service", F_OK) == 0;
    if (!strcmp(m, "v4l2m2m")) return access("/dev/video0", F_OK) == 0;
    if (!strcmp(m, "v4l2request")) return access("/dev/media0", F_OK) == 0;
    if (!strcmp(m, "vaapi") || !strcmp(m, "drm")) return access("/dev/dri", F_OK) == 0;
    return true;
}

// the device for a hwaccel method: MOVIE_HWDEC_DEVICE, else (vaapi, zero-copy on) the renderer's render node, else NULL
static const char *hw_device(const char *m) {
    const char *devname = syshost_movie__setting("NXGLUE_DEBUG_TEST:hwdec_device");
    if (devname && *devname) return devname;
    if (!strcmp(m, "vaapi")) return syshost_movie__zc_render_node();
    return NULL;
}

static void append(char *out, size_t n, const char *sep, const char *fmt, const char *a, const char *b) {
    size_t l = strlen(out);
    if (l + 1 >= n) return;
    snprintf(out + l, n - l, "%s", l ? sep : "");
    l = strlen(out);
    snprintf(out + l, n - l, fmt, a, b);
}

// one method for one codec: "" = usable, else why not. *dev_state caches the device probe per method (0 not tried,
// 1 opens, -1 fails with dev_why).
static void method_for(enum AVCodecID id, const char *m, int *dev_state, char *dev_why, size_t dn, char *why, size_t n) {
    char e[128];
    why[0] = 0;
    if (!has_method(id, m)) { snprintf(why, n, "not in this FFmpeg"); return; }
    if (!dev_node(m)) { snprintf(why, n, "no device node"); return; }
    if (wrapper(id, m)) return;   // (a wrapper decoder: the node is the check)
    enum AVHWDeviceType t = av_hwdevice_find_type_by_name(m);
    if (t == AV_HWDEVICE_TYPE_NONE) { snprintf(why, n, "unknown method"); return; }
    if (!*dev_state) {   // (a hwaccel: its device must open here)
        AVBufferRef *dev = NULL;
        int r = av_hwdevice_ctx_create(&dev, t, hw_device(m), NULL, 0);
        if (r < 0) *dev_state = -1, snprintf(dev_why, dn, "device: %s", errstr(r, e, sizeof e));
        else *dev_state = 1, av_buffer_unref(&dev);
    }
    if (*dev_state < 0) snprintf(why, n, "%s", dev_why);
}

void syshost_movie__hw_usable(const char *codecs, char *out, size_t n, char *skipped, size_t sn) {
    char order[160], cbuf[96];
    out[0] = skipped[0] = 0;
    resolve_order(NULL, order, sizeof order);
    if (!codecs || !*codecs) codecs = "h264,vp9";
    char ms[8][24];
    int nm = 0, dev_state[8] = {0};
    char dev_why[8][96];
    for (char *save = NULL, *m = strtok_r(order, ",", &save); m && nm < 8; m = strtok_r(NULL, ",", &save)) {
        while (*m == ' ') m++;
        if (*m && strcmp(m, "selftest")) snprintf(ms[nm++], sizeof ms[0], "%s", m);
    }
    if (!nm) return;   // (MOVIE_HWDEC=off: no hardware wanted)
    char got[160] = "";
    bool all = true;
    snprintf(cbuf, sizeof cbuf, "%s", codecs);
    for (char *s2 = NULL, *c = strtok_r(cbuf, ",", &s2); c; c = strtok_r(NULL, ",", &s2)) {
        while (*c == ' ') c++;
        if (!*c) continue;
        const AVCodecDescriptor *cd = avcodec_descriptor_get_by_name(c);   // (a codec name: "h264", "vp9")
        const AVCodec *sw = cd ? avcodec_find_decoder(cd->id) : NULL;       // (this FFmpeg's decoder for it)
        bool found = false;
        for (int i = 0; i < nm && sw; i++) {
            char why[128];
            method_for(sw->id, ms[i], &dev_state[i], dev_why[i], sizeof dev_why[i], why, sizeof why);
            if (!why[0]) {
                append(got, sizeof got, ", ", "%s %s", c, ms[i]);
                found = true;
                break;
            }
            char item[160];
            snprintf(item, sizeof item, "%.95s %.23s", c, ms[i]);
            append(skipped, sn, ", ", "%s (%s)", item, why);
        }
        if (!sw) append(skipped, sn, ", ", "%s (%s)", c, cd ? "no decoder in this FFmpeg" : "unknown codec");
        if (!found) all = false;
    }
    if (all && got[0]) snprintf(out, n, "%s", got);
}

static int open_sw(MovieVdec *v);
static int try_method(MovieVdec *v, const char *m, char *why, size_t n) {
    char e[128];
    enum AVCodecID id = v->par->codec_id;
    if (!strcmp(m, "selftest")) {
        const char *at = syshost_movie__setting("NXGLUE_DEBUG_TEST:hwdec_selftest");
        if (!at || !*at) { snprintf(why, n, "MOVIE_HWDEC_SELFTEST not set"); return -1; }
        if (open_sw(v) < 0) { snprintf(why, n, "no software decoder"); return -1; }
        v->hw = true;
        v->selftest_fail_at = atoi(at);
        snprintf(v->method, sizeof v->method, "selftest");
        return 0;
    }
    if (!dev_node(m)) { snprintf(why, n, "no device node"); return -1; }
    const AVCodec *c = wrapper(id, m);
    enum AVHWDeviceType t = AV_HWDEVICE_TYPE_NONE;
    const AVCodecHWConfig *hc = NULL;
    if (!c) {
        t = av_hwdevice_find_type_by_name(m);
        if (t == AV_HWDEVICE_TYPE_NONE) { snprintf(why, n, "unknown method"); return -1; }
        c = avcodec_find_decoder(id);
        if (!(hc = hwaccel_cfg(c, t))) { snprintf(why, n, "not in this FFmpeg for %s", avcodec_get_name(id)); return -1; }
        int r = av_hwdevice_ctx_create(&v->dev, t, hw_device(m), NULL, 0);
        if (r < 0) { snprintf(why, n, "device: %s", errstr(r, e, sizeof e)); return -1; }
    }
    AVCodecContext *ctx = avcodec_alloc_context3(c);
    if (!ctx) { free_ctx(v); snprintf(why, n, "no memory"); return -1; }
    avcodec_parameters_to_context(ctx, v->par);
    if (hc) {
        ctx->hw_device_ctx = av_buffer_ref(v->dev);
        ctx->opaque = v;
        ctx->get_format = get_format;
        ctx->thread_count = 1;
        v->hw_fmt = hc->pix_fmt;
        if (v->extra_hw > 0) ctx->extra_hw_frames = v->extra_hw;   // (zero-copy: frames kept in the output slots and the renderer)
    }
    v->ctx = ctx;
    int r = avcodec_open2(ctx, c, NULL);
    if (r < 0) { free_ctx(v); snprintf(why, n, "open: %s", errstr(r, e, sizeof e)); return -1; }
    v->hw = true;
    v->hwaccel = hc != NULL;
    snprintf(v->method, sizeof v->method, "%s", m);
    const char *fail_at = syshost_movie__setting("NXGLUE_DEBUG_TEST:hwdec_fail_at");   // (board checks of the fallback)
    if (fail_at && *fail_at) v->selftest_fail_at = atoi(fail_at);
    return 0;
}

static int open_sw(MovieVdec *v) {
    const AVCodec *c = avcodec_find_decoder(v->par->codec_id);
    if (!c) return -1;
    AVCodecContext *ctx = avcodec_alloc_context3(c);
    if (!ctx) return -1;
    avcodec_parameters_to_context(ctx, v->par);
    ctx->thread_count = v->threads;
    if (avcodec_open2(ctx, c, NULL) < 0) { avcodec_free_context(&ctx); return -1; }
    v->ctx = ctx;
    v->hw = v->hwaccel = false;
    snprintf(v->method, sizeof v->method, "software");
    return 0;
}

// the first method of order (a ','-list) that opens; v->rest = the ones after it; tried gets "m (why)" for each skipped
static int open_from(MovieVdec *v, const char *order, char *tried, size_t tn) {
    char buf[160];
    snprintf(buf, sizeof buf, "%s", order);
    v->rest[0] = 0;
    for (char *save = NULL, *m = strtok_r(buf, ",", &save); m; m = strtok_r(NULL, ",", &save)) {
        while (*m == ' ') m++;
        if (!*m) continue;
        char why[160];
        if (try_method(v, m, why, sizeof why) == 0) {
            snprintf(v->rest, sizeof v->rest, "%s", save ? save : "");
            return 0;
        }
        size_t l = strlen(tried);
        snprintf(tried + l, tn - l, "%s%s (%s)", l ? ", " : "", m, why);
    }
    return -1;
}

int syshost_movie__vdec_open(MovieVdec *v, const AVCodecParameters *p, int threads, const char *cfg_order) {
    return syshost_movie__vdec_open_ex(v, p, threads, cfg_order, 0);
}
int syshost_movie__vdec_open_ex(MovieVdec *v, const AVCodecParameters *p, int threads, const char *cfg_order, int extra_hw) {
    memset(v, 0, sizeof *v);
    v->extra_hw = extra_hw;
    dl_reset(v);
    v->hw_fmt = AV_PIX_FMT_NONE;
    v->selftest_fail_at = -1;
    v->last_pts = AV_NOPTS_VALUE;
    v->threads = threads;
    v->par = avcodec_parameters_alloc();
    v->tmp = av_frame_alloc();
    if (!v->par || !v->tmp || avcodec_parameters_copy(v->par, p) < 0) { syshost_movie__vdec_close(v); return -1; }
    char order[160] = "", tried[400] = "";
    bool video = p->codec_type == AVMEDIA_TYPE_VIDEO;
    if (video) resolve_order(cfg_order, order, sizeof order);
    if (video && order[0] && open_from(v, order, tried, sizeof tried) == 0) {
        syshost_movie__log("[movie] video decoder: %s %s%s (%dx%d)%s%s", v->method, avcodec_get_name(p->codec_id),
                           v->hwaccel ? " hwaccel" : " decoder", p->width, p->height, tried[0] ? "; skipped " : "", tried);
        return 0;
    }
    if (open_sw(v) < 0) { syshost_movie__vdec_close(v); return -1; }
    if (video)
        syshost_movie__log("[movie] video decoder: software %s, %d threads (%dx%d); hardware: %s", avcodec_get_name(p->codec_id),
                           threads, p->width, p->height, tried[0] ? tried : "off");
    return 0;
}

// ------------------------------------------------------------------ key frames in the packets
// Annex B: each NAL unit after a 00 00 01 start code; length-prefixed: nal_len-byte big-endian sizes. f(header) per
// unit; stops at the first unit f answers 1 for.
static int each_nal(const uint8_t *d, int size, int nal_len, int (*f)(const uint8_t *, int)) {
    if (nal_len > 0) {
        for (int i = 0; i + nal_len < size;) {
            uint32_t l = 0;
            for (int k = 0; k < nal_len; k++) l = l << 8 | d[i + k];
            i += nal_len;
            if (l == 0 || l > (uint32_t)(size - i)) return -1;   // (not this framing)
            if (f(d + i, (int)l)) return 1;
            i += (int)l;
        }
        return 0;
    }
    for (int i = 0; i + 3 < size; i++)
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            if (f(d + i + 3, size - i - 3)) return 1;
            i += 2;
        }
    return 0;
}
static int h264_idr(const uint8_t *n, int l) { return l > 0 && (n[0] & 0x1f) == 5; }
static int hevc_irap(const uint8_t *n, int l) { int t = l > 0 ? (n[0] >> 1) & 0x3f : 0; return t >= 16 && t <= 21; }

int syshost_movie__pkt_key(enum AVCodecID id, const uint8_t *d, int size, int nal_len) {
    if (!d || size <= 0) return 0;
    switch (id) {
    case AV_CODEC_ID_H264:
    case AV_CODEC_ID_HEVC: {
        int (*f)(const uint8_t *, int) = id == AV_CODEC_ID_H264 ? h264_idr : hevc_irap;
        // length-prefixed first when the stream says so (a 4-byte length of 256-511 reads as a start code), then start codes
        int r = nal_len > 0 ? each_nal(d, size, nal_len, f) : -1;
        return r < 0 ? each_nal(d, size, 0, f) : r;   // (Annex B, or lengths that do not add up)
    }
    case AV_CODEC_ID_VP8:
        return (d[0] & 1) == 0;   // frame tag bit 0: 0 = key frame
    case AV_CODEC_ID_VP9: {       // uncompressed header: frame_marker(2) profile(2) [reserved(1)] show_existing(1) frame_type(1)
        int b = d[0];
        if ((b >> 6) != 2) return 0;
        int profile = ((b >> 5) & 1) | ((b >> 4) & 1) << 1;
        int bit = profile == 3 ? 2 : 3;
        if ((b >> bit) & 1) return 0;   // show_existing_frame
        return ((b >> (bit - 1)) & 1) == 0;
    }
    default:
        return -1;
    }
}

// the length-prefix size of H.264 / HEVC packets from the stream's extradata (avcC / hvcC); 0 = Annex B
static int nal_len_of(const AVCodecParameters *p) {
    const uint8_t *x = p->extradata;
    if (!x || p->extradata_size < 7 || x[0] != 1) return 0;
    if (p->codec_id == AV_CODEC_ID_H264) return (x[4] & 3) + 1;
    if (p->codec_id == AV_CODEC_ID_HEVC && p->extradata_size >= 23) return (x[21] & 3) + 1;
    return 0;
}

// ------------------------------------------------------------------ fallback, send, receive
static void hist_clear(MovieVdec *v) {
    for (int i = 0; i < v->nhist; i++) av_packet_free(&v->hist[i].pkt);
    v->nhist = 0;
    v->hist_bytes = 0;
    v->hist_full = false;
}
static void hist_free(MovieVdec *v) {
    hist_clear(v);
    free(v->hist);
    v->hist = NULL;
    v->hist_cap = 0;
}
static void rq_clear(MovieVdec *v) {
    for (int i = 0; i < v->nrq; i++) av_frame_free(&v->rq[i]);
    v->nrq = 0;
}

// drop the packets before the newest key frame whose picture has been handed out: decoding from it gives every frame
// not yet handed out (closed groups: the older group's frames all have earlier times)
static void hist_trim(MovieVdec *v) {
    if (v->last_pts == AV_NOPTS_VALUE) return;
    int k = 0;
    for (int i = v->nhist - 1; i > 0; i--)
        if (v->hist[i].key && v->hist[i].pkt->pts != AV_NOPTS_VALUE && v->hist[i].pkt->pts <= v->last_pts) { k = i; break; }
    if (k <= 0) return;
    for (int i = 0; i < k; i++) v->hist_bytes -= (size_t)v->hist[i].pkt->size, av_packet_free(&v->hist[i].pkt);
    memmove(v->hist, v->hist + k, sizeof *v->hist * (size_t)(v->nhist - k));
    v->nhist -= k;
}

// keep a copy of pkt (the game reuses its input buffer); true if kept
static bool hist_add(MovieVdec *v, const AVPacket *pkt) {
    int key = syshost_movie__pkt_key(v->par->codec_id, pkt->data, pkt->size, nal_len_of(v->par));
    if (v->hist_full) {
        if (key != 1) return false;
        hist_clear(v);   // (a key frame: a complete history again)
    }
    hist_trim(v);
    if (v->nhist >= MOVIE_VDEC_HIST_MAX || v->hist_bytes + (size_t)pkt->size > MOVIE_VDEC_HIST_BYTES) {
        hist_clear(v);
        v->hist_full = true;
        return false;
    }
    if (v->nhist == v->hist_cap) {
        int cap = v->hist_cap ? v->hist_cap * 2 : 64;
        MovieHistPkt *h = realloc(v->hist, sizeof *h * (size_t)cap);
        if (!h) { hist_clear(v); v->hist_full = true; return false; }
        v->hist = h, v->hist_cap = cap;
    }
    AVPacket *c = av_packet_clone(pkt);
    if (!c) { hist_clear(v); v->hist_full = true; return false; }
    v->hist[v->nhist++] = (MovieHistPkt){c, key == 1};
    v->hist_bytes += (size_t)pkt->size;
    return true;
}

static bool can_replay(const MovieVdec *v) { return !v->hist_full && v->nhist > 0; }

// the history into the new decoder. A decoder that holds frames refuses packets (EAGAIN) until they are taken: those
// frames are queued for vdec_receive (frames already handed out are dropped here), so every packet goes in.
static int g_rq_over;   // (frames a replay could not queue: logged)
static void replay_send(MovieVdec *v, const AVPacket *pkt) {
    // (a frame-threaded decoder can answer EAGAIN to both while its threads take the packet: send again, never drop
    // the packet, or every frame up to the next key frame breaks)
    for (int tries = 0; avcodec_send_packet(v->ctx, pkt) == AVERROR(EAGAIN) && tries < 2000; tries++) {
        AVFrame *f = av_frame_alloc();
        if (!f) return;
        int r = avcodec_receive_frame(v->ctx, f);
        if (r < 0 || (v->drop_until_pts && f->pts != AV_NOPTS_VALUE && f->pts <= v->last_pts)) {
            av_frame_free(&f);   // (a decode error: the decoder goes on with the next packet, as in vdec_receive)
            if (r == AVERROR_EOF) break;
            if (r == AVERROR(EAGAIN)) {
                nxplat_sleep_ns(500000);
            }
            continue;
        }
        if (v->nrq < MOVIE_VDEC_REPLAY_Q) v->rq[v->nrq++] = f;
        else av_frame_free(&f), g_rq_over++;
    }
}
static void replay(MovieVdec *v) {
    g_rq_over = 0;
    for (int i = 0; i < v->nhist; i++) replay_send(v, v->hist[i].pkt);
    if (v->eos) replay_send(v, NULL);   // (the old decoder had the end of stream: drain the new one too)
    syshost_movie__log("[movie] video decoder %s: replayed %d packets (%zu bytes), %d frames queued%s", v->method, v->nhist,
                       v->hist_bytes, v->nrq, g_rq_over ? ", some frames lost (queue full)" : "");
}

// the hardware failed: software from here (before its first frame, the next method of the order first). The history
// is replayed, so no frame is lost; after the first frame the frames up to the last one handed out are dropped. With
// no complete history (over its caps), the stream picks up at its next key frame.
static void fallback(MovieVdec *v, const char *where, int err) {
    char e[128], tried[400] = "";
    bool rep = can_replay(v);
    bool first = !v->got_frame;
    bool had_frames = v->got_frame || v->hw_frames;
    char failed[24], rest[160];
    snprintf(failed, sizeof failed, "%s", v->method);
    snprintf(rest, sizeof rest, "%s", v->rest);
    v->fallbacks++;
    free_ctx(v);
    rq_clear(v);
    if (first && rep && rest[0] && open_from(v, rest, tried, sizeof tried) == 0) {   // (before its first frame: the next method)
        syshost_movie__log("[movie] video decoder %s failed (%s: %s): trying %s%s%s, replaying the stream so far", failed, where,
                           errstr(err, e, sizeof e), v->method, tried[0] ? "; skipped " : "", tried);
        replay(v);
        if (!v->hw) hist_clear(v);
        return;
    }
    syshost_movie__log("[movie] video decoder %s failed (%s: %s): software from here%s%s%s", failed, where, errstr(err, e, sizeof e),
                       !rep ? " (from the next key frame)" : first ? " (replaying the stream so far)" : " (replaying from the last key frame)",
                       tried[0] ? "; skipped " : "", tried);
    if (open_sw(v) < 0) { hist_clear(v); return; }
    v->drop_until_pts = had_frames && v->last_pts != AV_NOPTS_VALUE;
    if (rep) {
        if (had_frames) v->replays++;
        replay(v);
    }
    hist_clear(v);
}

int syshost_movie__vdec_send(MovieVdec *v, const AVPacket *pkt) {
    if (!v->ctx) return AVERROR(EINVAL);
    if (!pkt) v->eos = true;
    bool kept = v->hw && pkt && hist_add(v, pkt);
    int r = avcodec_send_packet(v->ctx, pkt);
    if (v->declined && v->hw) {   // (FFmpeg would decode in software on ONE thread: reopen software, replay)
        bool replayed = can_replay(v);
        fallback(v, "declined", AVERROR(ENOSYS));
        if (!v->ctx) return r;
        return (replayed && kept) ? 0 : avcodec_send_packet(v->ctx, pkt);
    }
    // a wrapper decoder whose queue is full: wait briefly for it to take the packet (the caller drains its frames)
    for (int tries = 0; r == AVERROR(EAGAIN) && v->hw && tries < 100; tries++) {
        nxplat_sleep_ns(1000000);
        r = avcodec_send_packet(v->ctx, pkt);
    }
    if (r < 0 && r != AVERROR(EAGAIN) && r != AVERROR_EOF && v->hw) {
        bool replayed = can_replay(v);
        fallback(v, "send", r);
        if (!v->ctx) return r;
        r = (replayed && kept) ? 0 : avcodec_send_packet(v->ctx, pkt);
    }
    return r;
}

// ------------------------------------------------------------------ download (hardware frame -> software frame)
// out gets pooled buffers for a frame of format fmt, w x h (the pool is remade when the frame size changes); 0 or <0
static int dl_pool_frame(MovieVdec *v, AVFrame *out, int fmt, int w, int h) {
    if (!v->dl_pool || fmt != v->dl_fmt || w != v->dl_w || h != v->dl_h) {
        int ls[4];
        uint8_t *p[4];
        if (av_image_fill_linesizes(ls, (enum AVPixelFormat)fmt, (w + 63) & ~63) < 0) return AVERROR(EINVAL);
        for (int i = 0; i < 4; i++) ls[i] = (ls[i] + 63) & ~63;   // (64-byte rows: the copy is aligned)
        int sz = av_image_fill_pointers(p, (enum AVPixelFormat)fmt, (h + 1) & ~1, NULL, ls);
        if (sz < 0) return sz;
        if (v->dl_pool) av_buffer_pool_uninit(&v->dl_pool);   // (frames still out keep their buffers until unref)
        v->dl_pool = av_buffer_pool_init((size_t)sz + 64, av_buffer_alloc);
        if (!v->dl_pool) return AVERROR(ENOMEM);
        v->dl_fmt = fmt, v->dl_w = w, v->dl_h = h, v->dl_size = (size_t)sz;
        memcpy(v->dl_ls, ls, sizeof ls);
    }
    out->buf[0] = av_buffer_pool_get(v->dl_pool);
    if (!out->buf[0]) return AVERROR(ENOMEM);
    uint8_t *base = (uint8_t *)(((uintptr_t)out->buf[0]->data + 63) & ~(uintptr_t)63);
    out->format = fmt, out->width = w, out->height = h;
    memcpy(out->linesize, v->dl_ls, sizeof v->dl_ls);
    int r = av_image_fill_pointers(out->data, (enum AVPixelFormat)fmt, (h + 1) & ~1, base, out->linesize);
    if (r < 0) { av_frame_unref(out); return r; }
    out->extended_data = out->data;
    return 0;
}

// hw (a hardware frame) -> out as a software frame: a map if the method can, else a copy into pooled buffers.
// av_hwframe_transfer_data alone allocates a fresh frame buffer every frame (FFmpeg's default), which costs page faults
// under the process's fixed mmap threshold (hh_plat_os_init); the map reads the surface without that buffer.
static int dl_frame(MovieVdec *v, AVFrame *out, const AVFrame *hw) {
    char e[128];
    if (v->dl_map) {
        out->format = AV_PIX_FMT_NONE;   // (the frames' software format)
        int r = av_hwframe_map(out, hw, v->dl_map_flags);
        if (r >= 0) {
            v->out_mapped = true;
            v->dl_maps++;
            return 0;
        }
        av_frame_unref(out);
        if (v->dl_map_flags & AV_HWFRAME_MAP_DIRECT) {   // (no direct view: the plain map)
            v->dl_map_flags &= ~AV_HWFRAME_MAP_DIRECT;
            return dl_frame(v, out, hw);
        }
        v->dl_map = 0;
        syshost_movie__log("[movie] video decoder %s: frames cannot be mapped (%s): copying them", v->method, errstr(r, e, sizeof e));
    }
    const AVHWFramesContext *fc = (const AVHWFramesContext *)hw->hw_frames_ctx->data;
    int r = dl_pool_frame(v, out, fc->sw_format, hw->width, hw->height);
    if (r < 0) return r;
    r = av_hwframe_transfer_data(out, hw, 0);
    if (r < 0) { av_frame_unref(out); return r; }
    v->dl_copies++;
    return 0;
}

AVFrame *syshost_movie__vdec_keep(MovieVdec *v, const AVFrame *f) {
    if (!v->out_mapped) return av_frame_clone(f);
    AVFrame *c = av_frame_alloc();
    if (!c) return NULL;
    if (dl_pool_frame(v, c, f->format, f->width, f->height) < 0 || av_frame_copy(c, f) < 0 || av_frame_copy_props(c, f) < 0) {
        av_frame_free(&c);
        return NULL;
    }
    return c;
}

int syshost_movie__vdec_receive(MovieVdec *v, AVFrame *out) {
    char e[128];
    for (;;) {
        if (!v->ctx) return AVERROR(EINVAL);
        int r = v->nrq ? 0 : avcodec_receive_frame(v->ctx, v->tmp);
        if (v->nrq) {   // (frames a replay decoded come first, in order)
            av_frame_move_ref(v->tmp, v->rq[0]);
            av_frame_free(&v->rq[0]);
            memmove(v->rq, v->rq + 1, sizeof v->rq[0] * (size_t)--v->nrq);
        }
        if (r == 0 && v->hw && v->selftest_fail_at >= 0 && v->ctx_frames >= v->selftest_fail_at)
            av_frame_unref(v->tmp), r = AVERROR(EIO);   // (the selftest method's injected failure)
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return r;
        if (v->declined && v->hw) { av_frame_unref(v->tmp); fallback(v, "declined", AVERROR(ENOSYS)); continue; }
        if (r < 0) {
            if (v->hw) { fallback(v, "decode", r); continue; }
            return r;
        }
        av_frame_unref(out);
        v->out_mapped = false;
        bool keep = v->keep_hw && (v->tmp->format == AV_PIX_FMT_VAAPI || v->tmp->format == AV_PIX_FMT_DRM_PRIME);
        if (keep) {   // (zero-copy: the caller presents it or downloads it, vdec_download)
            av_frame_move_ref(out, v->tmp);
            v->hw_frames++;
        } else if (v->tmp->hw_frames_ctx) {
            r = dl_frame(v, out, v->tmp);   // (to the hardware's software format, NV12 for 8-bit)
            if (r >= 0) r = av_frame_copy_props(out, v->tmp);
            av_frame_unref(v->tmp);
            if (r < 0) { fallback(v, "download", r); continue; }
            v->hw_frames++;
        } else {
            if (v->hwaccel && !v->sw_fmt_warned) {
                syshost_movie__log("[movie] video decoder %s: FFmpeg decodes this stream in software (format %s)", v->method,
                                   av_get_pix_fmt_name((enum AVPixelFormat)v->tmp->format) ? av_get_pix_fmt_name((enum AVPixelFormat)v->tmp->format) : "?");
                v->sw_fmt_warned = true;
            }
            bool on_hw = v->hw && !v->hwaccel;   // (a wrapper decoder's frames are the hardware's)
            av_frame_move_ref(out, v->tmp);
            if (on_hw) v->hw_frames++;
            else v->sw_frames++;
        }
        v->ctx_frames++;
        if (!v->got_frame) {
            v->got_frame = true;
            if (v->hw)
                syshost_movie__log("[movie] video decoder %s: first frame (%s)", v->method,
                                   av_get_pix_fmt_name((enum AVPixelFormat)out->format) ? av_get_pix_fmt_name((enum AVPixelFormat)out->format) : "?");
        }
        if (v->drop_until_pts && out->pts != AV_NOPTS_VALUE) {
            if (out->pts <= v->last_pts) { av_frame_unref(out); continue; }
            v->drop_until_pts = false;
        }
        v->last_pts = out->pts;
        (void)e;
        return 0;
    }
}

int syshost_movie__vdec_download(MovieVdec *v, AVFrame *f) {
    if (!f->hw_frames_ctx) return 0;
    AVFrame *s = av_frame_alloc();
    v->out_mapped = false;
    int r = s ? dl_frame(v, s, f) : AVERROR(ENOMEM);   // (a map or a pooled copy, as in vdec_receive)
    if (r >= 0) r = av_frame_copy_props(s, f);
    av_frame_unref(f);
    if (r >= 0) av_frame_move_ref(f, s);
    if (s) av_frame_free(&s);
    if (r < 0 && v->hw && v->ctx) fallback(v, "download", r);   // (as a failed download in vdec_receive)
    return r < 0 ? r : 0;
}

void syshost_movie__vdec_flush(MovieVdec *v) {
    if (v->ctx) avcodec_flush_buffers(v->ctx);
    hist_clear(v);   // (a seek: the history no longer leads here)
    rq_clear(v);
    v->eos = false;
    v->drop_until_pts = false;
    v->last_pts = AV_NOPTS_VALUE;
}

void syshost_movie__vdec_close(MovieVdec *v) {
    if (v->dl_maps || v->dl_copies)
        syshost_movie__log("[movie] video decoder %s: %llu frames mapped, %llu copied", v->method,
                           (unsigned long long)v->dl_maps, (unsigned long long)v->dl_copies);
    free_ctx(v);
    hist_free(v);
    rq_clear(v);
    if (v->par) avcodec_parameters_free(&v->par);
    if (v->tmp) av_frame_free(&v->tmp);
    if (v->dl_pool) av_buffer_pool_uninit(&v->dl_pool);
}

// ------------------------------------------------------------------ frames -> NV12
int syshost_movie__frame_nv12(const AVFrame *f, uint8_t *o, int stride, int w, int h, int uv_off, struct SwsContext **sws) {
    if (!f || !o || w <= 0 || h <= 0) return -1;
    switch (f->format) {
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVJ420P:
        for (int y = 0; y < h; y++) memcpy(o + y * stride, f->data[0] + y * f->linesize[0], (size_t)w);
        for (int y = 0; y < h / 2; y++) {   // interleave U and V into NV12
            uint8_t *uv = o + uv_off + y * stride;
            const uint8_t *u = f->data[1] + y * f->linesize[1], *v = f->data[2] + y * f->linesize[2];
            for (int x = 0; x < w / 2; x++) { uv[2 * x] = u[x]; uv[2 * x + 1] = v[x]; }
        }
        return 0;
    case AV_PIX_FMT_NV12:
        for (int y = 0; y < h; y++) memcpy(o + y * stride, f->data[0] + y * f->linesize[0], (size_t)w);
        for (int y = 0; y < h / 2; y++) memcpy(o + uv_off + y * stride, f->data[1] + y * f->linesize[1], (size_t)(w & ~1));
        return 0;
    default: {   // (P010 from a 10-bit stream, YUV444 ...: swscale)
        *sws = sws_getCachedContext(*sws, f->width, f->height, (enum AVPixelFormat)f->format, w, h, AV_PIX_FMT_NV12,
                                    SWS_BILINEAR, NULL, NULL, NULL);
        if (!*sws) return -1;
        uint8_t *dst[4] = {o, o + uv_off, NULL, NULL};
        int ds[4] = {stride, stride, 0, 0};
        return sws_scale(*sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, ds) > 0 ? 0 : -1;
    }
    }
}
