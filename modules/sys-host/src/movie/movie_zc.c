// src/movie/movie_zc.c: zero-copy video frames (movie_zc.h). Public FFmpeg API only; libva is reached by dlopen (its
// soname, already loaded by FFmpeg's VA-API hwcontext), through the two calls and the descriptor layout of its stable
// ABI (va/va.h, va/va_drmcommon.h: VA-API 1.1+), so the archive needs no libva headers.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <libavutil/hwcontext_drm.h>
#include "movie_zc.h"
#include "movie_hw.h"
#include "nxplat_dl.h"     // (shared/plat)
#include "nxplat_vm.h"
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define FMT_NV12 FOURCC('N', 'V', '1', '2')
#define FMT_R8 FOURCC('R', '8', ' ', ' ')
#define FMT_GR88 FOURCC('G', 'R', '8', '8')
#define MOD_INVALID 0x00ffffffffffffffull

// ---- the kernel's dma-buf / sync_file ioctls (linux/dma-buf.h, linux/sync_file.h; kernel 6.0+ for the export)
struct zc_export_sync_file { uint32_t flags; int32_t fd; };
#define ZC_DMA_BUF_SYNC_READ (1 << 0)
#define ZC_DMA_BUF_IOCTL_EXPORT_SYNC_FILE _IOWR('b', 2, struct zc_export_sync_file)
struct zc_sync_merge { char name[32]; int32_t fd2; int32_t fence; uint32_t flags; uint32_t pad; };
#define ZC_SYNC_IOC_MERGE _IOWR('>', 3, struct zc_sync_merge)

// ---- libva (va.h / va_drmcommon.h ABI)
typedef struct {
    uint32_t fourcc, width, height, num_objects;
    struct { int fd; uint32_t size; uint64_t drm_format_modifier; } objects[4];
    uint32_t num_layers;
    struct { uint32_t drm_format, num_planes, object_index[4], offset[4], pitch[4]; } layers[4];
} ZcVaDesc;
#define ZC_VA_MEM_TYPE_DRM_PRIME_2 0x40000000u
#define ZC_VA_EXPORT_READ_ONLY 0x0001u
#define ZC_VA_EXPORT_SEPARATE_LAYERS 0x0004u
static int (*va_export)(void *dpy, unsigned surface, uint32_t mem_type, uint32_t flags, void *desc);
static int (*va_sync)(void *dpy, unsigned surface);
static pthread_once_t va_once = PTHREAD_ONCE_INIT;
static void va_load(void) {
    void *h = nxplat_dl_open("libva.so.2", NXPLAT_DL_NOLOAD);
    if (!h) h = nxplat_dl_open("libva.so.2", NXPLAT_DL_LOCAL);
    if (!h) return;
    va_export = (int (*)(void *, unsigned, uint32_t, uint32_t, void *))nxplat_dl_sym(h, "vaExportSurfaceHandle");
    va_sync = (int (*)(void *, unsigned))nxplat_dl_sym(h, "vaSyncSurface");
}

static atomic_int g_held;
int syshost_movie__zc_held(void) { return atomic_load(&g_held); }

static int selftest(void) {   // 0 off, 1 on, 2 export-fail
    const char *s = syshost_movie__setting("NXGLUE_DEBUG_TEST:zc_selftest");
    if (!s || !*s || !strcmp(s, "0")) return 0;
    return !strcasecmp(s, "export-fail") ? 2 : 1;
}

bool syshost_movie__zc_enabled(const SyshostMovieHost *host) {
    if (!host || !host->present_dmabuf) return false;
    const char *s = syshost_movie__setting("NXGLUE_DEBUG_TEST:zerocopy");
    return !(s && (!strcasecmp(s, "off") || !strcmp(s, "0") || !strcasecmp(s, "no") || !strcasecmp(s, "false")));
}

bool syshost_movie__zc_frame_ok(const AVFrame *f) {
    if (!f) return false;
    if (f->format == AV_PIX_FMT_VAAPI) return f->hw_frames_ctx != NULL;
    if (f->format == AV_PIX_FMT_DRM_PRIME) return f->data[0] != NULL;
    return selftest() && !f->hw_frames_ctx && (f->format == AV_PIX_FMT_NV12 || f->format == AV_PIX_FMT_YUV420P);
}

static void fourcc_str(uint32_t f, char *b) {
    for (int i = 0; i < 4; i++) { char c = (char)(f >> (8 * i)); b[i] = c >= 32 && c < 127 ? c : '?'; }
    b[4] = 0;
}

int syshost_movie__zc_planes(const MovieZcDesc *d, uint32_t w, uint32_t h, SyshostDmabufFrame *out, char *why, size_t n) {
    memset(out, 0, sizeof *out);
    out->size = sizeof *out, out->width = w, out->height = h, out->fourcc = FMT_NV12, out->nplanes = 2, out->sync_fd = -1;
    out->plane[0].fd = out->plane[1].fd = -1;
    if (!w || !h || (w & 1) || (h & 1)) { snprintf(why, n, "picture %ux%u (NV12 needs an even size)", w, h); return -1; }
    uint32_t pl[2][3];   // object, offset, pitch
    char f0[5], f1[5];
    if (d->nlayers == 1 && d->layer[0].fourcc == FMT_NV12 && d->layer[0].nplanes == 2) {
        for (int i = 0; i < 2; i++) pl[i][0] = d->layer[0].plane[i].obj, pl[i][1] = d->layer[0].plane[i].offset, pl[i][2] = d->layer[0].plane[i].pitch;
    } else if (d->nlayers == 2 && d->layer[0].fourcc == FMT_R8 && d->layer[0].nplanes == 1 && d->layer[1].fourcc == FMT_GR88 &&
               d->layer[1].nplanes == 1) {
        for (int i = 0; i < 2; i++) pl[i][0] = d->layer[i].plane[0].obj, pl[i][1] = d->layer[i].plane[0].offset, pl[i][2] = d->layer[i].plane[0].pitch;
    } else {
        fourcc_str(d->nlayers ? d->layer[0].fourcc : 0, f0);
        fourcc_str(d->nlayers > 1 ? d->layer[1].fourcc : 0, f1);
        snprintf(why, n, "layout %u layer(s) %s%s%s, %u plane(s): not NV12", d->nlayers, f0, d->nlayers > 1 ? " + " : "",
                 d->nlayers > 1 ? f1 : "", d->nlayers ? d->layer[0].nplanes : 0);
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        uint32_t o = pl[i][0], rows = i ? h / 2 : h;
        if (o >= d->nobjects || o >= 4 || d->obj[o].fd < 0) { snprintf(why, n, "plane %d: object %u of %u", i, o, d->nobjects); return -1; }
        if (d->obj[o].modifier == MOD_INVALID) { snprintf(why, n, "plane %d: no format modifier (DRM_FORMAT_MOD_INVALID)", i); return -1; }
        if (pl[i][2] < w) { snprintf(why, n, "plane %d: pitch %u < width %u", i, pl[i][2], w); return -1; }
        if (d->obj[o].size && (uint64_t)pl[i][1] + (uint64_t)pl[i][2] * rows > d->obj[o].size) {
            snprintf(why, n, "plane %d: offset %u + %u rows of %u past the object's %llu bytes", i, pl[i][1], rows, pl[i][2],
                     (unsigned long long)d->obj[o].size);
            return -1;
        }
        out->plane[i] = (SyshostDmabufPlane){.fd = d->obj[o].fd, .offset = pl[i][1], .pitch = pl[i][2],
                                             .modifier = d->obj[o].modifier, .object_size = d->obj[o].size};
    }
    return 0;
}

// ---- export: a frame -> descriptor (+ what must be closed after the call)
typedef struct {
    MovieZcDesc d;
    int close_fd[4], nclose;
    void *va_dpy;          // VA-API: for vaSyncSurface when there is no sync_file
    unsigned va_surface;
    uint64_t key;
    const char *kind;      // "VA-API", "DRM-PRIME", "selftest"
} ZcExport;

static int export_va(const AVFrame *f, ZcExport *e, char *why, size_t n) {
    pthread_once(&va_once, va_load);
    if (!va_export) { snprintf(why, n, "libva.so.2 has no vaExportSurfaceHandle (VA-API 1.1+)"); return -1; }
    const AVHWFramesContext *fc = (const AVHWFramesContext *)f->hw_frames_ctx->data;
    void *dpy = fc && fc->device_ctx && fc->device_ctx->hwctx ? *(void *const *)fc->device_ctx->hwctx : NULL;
    if (!dpy) { snprintf(why, n, "no VA display"); return -1; }
    unsigned sid = (unsigned)(uintptr_t)f->data[3];
    ZcVaDesc v;
    memset(&v, 0, sizeof v);
    int st = va_export(dpy, sid, ZC_VA_MEM_TYPE_DRM_PRIME_2, ZC_VA_EXPORT_READ_ONLY | ZC_VA_EXPORT_SEPARATE_LAYERS, &v);
    if (st != 0) { snprintf(why, n, "vaExportSurfaceHandle: VA status %d", st); return -1; }
    e->d.nobjects = v.num_objects < 4 ? v.num_objects : 4;
    for (uint32_t i = 0; i < e->d.nobjects; i++) {
        e->d.obj[i].fd = v.objects[i].fd, e->d.obj[i].size = v.objects[i].size, e->d.obj[i].modifier = v.objects[i].drm_format_modifier;
        if (v.objects[i].fd >= 0) e->close_fd[e->nclose++] = v.objects[i].fd;
    }
    e->d.nlayers = v.num_layers < 4 ? v.num_layers : 4;
    for (uint32_t l = 0; l < e->d.nlayers; l++) {
        e->d.layer[l].fourcc = v.layers[l].drm_format, e->d.layer[l].nplanes = v.layers[l].num_planes < 4 ? v.layers[l].num_planes : 4;
        for (uint32_t p = 0; p < e->d.layer[l].nplanes; p++)
            e->d.layer[l].plane[p].obj = v.layers[l].object_index[p], e->d.layer[l].plane[p].offset = v.layers[l].offset[p],
            e->d.layer[l].plane[p].pitch = v.layers[l].pitch[p];
    }
    e->va_dpy = dpy, e->va_surface = sid;
    e->key = (uint64_t)(uintptr_t)fc << 16 ^ sid;   // (the pool and the surface: a new pool = new keys)
    e->kind = "VA-API";
    return 0;
}

static int export_drm(const AVFrame *f, ZcExport *e) {
    const AVDRMFrameDescriptor *dd = (const AVDRMFrameDescriptor *)f->data[0];
    e->d.nobjects = dd->nb_objects < 4 ? (uint32_t)dd->nb_objects : 4;
    for (uint32_t i = 0; i < e->d.nobjects; i++)
        e->d.obj[i].fd = dd->objects[i].fd, e->d.obj[i].size = dd->objects[i].size, e->d.obj[i].modifier = dd->objects[i].format_modifier;
    e->d.nlayers = dd->nb_layers < 4 ? (uint32_t)dd->nb_layers : 4;
    for (uint32_t l = 0; l < e->d.nlayers; l++) {
        e->d.layer[l].fourcc = dd->layers[l].format;
        e->d.layer[l].nplanes = dd->layers[l].nb_planes < 4 ? (uint32_t)dd->layers[l].nb_planes : 4;
        for (uint32_t p = 0; p < e->d.layer[l].nplanes; p++)
            e->d.layer[l].plane[p].obj = (uint32_t)dd->layers[l].planes[p].object_index,
            e->d.layer[l].plane[p].offset = (uint32_t)dd->layers[l].planes[p].offset, e->d.layer[l].plane[p].pitch = (uint32_t)dd->layers[l].planes[p].pitch;
    }
    e->key = (uint64_t)(uintptr_t)dd;   // (the frame's descriptor: pooled with its buffer)
    e->kind = "DRM-PRIME";
    return 0;   // (the fds are the frame's: nothing to close)
}

// (tests) a software frame in a memfd standing in for the dma-buf: NV12, linear, pitch = the width rounded to 64
static int export_selftest(const AVFrame *f, uint32_t w, uint32_t h, ZcExport *e, char *why, size_t n) {
    if (selftest() == 2) { snprintf(why, n, "selftest export failure (MOVIE_ZC_SELFTEST=export-fail)"); return -1; }
    uint32_t pitch = (w + 63) & ~63u, uv = pitch * h;
    size_t size = (size_t)uv + (size_t)pitch * (h / 2);
    int fd = nxplat_shm_create("movie-zc-selftest", size);
    if (fd < 0) { snprintf(why, n, "memfd: %s", strerror(errno)); return -1; }
    uint8_t *m = nxplat_shm_map(fd, NULL, size, 0, NXPLAT_PROT_RW, 0);
    if (!m) { close(fd); snprintf(why, n, "mmap: %s", strerror(errno)); return -1; }
    struct SwsContext *sws = NULL;
    int r = syshost_movie__frame_nv12(f, m, (int)pitch, (int)w, (int)h, (int)uv, &sws);
    if (sws) sws_freeContext(sws);
    nxplat_shm_unmap(m, size);
    if (r < 0) { close(fd); snprintf(why, n, "selftest: cannot pack the frame"); return -1; }
    e->d.nobjects = 1, e->d.obj[0].fd = fd, e->d.obj[0].size = size, e->d.obj[0].modifier = 0;
    e->d.nlayers = 1, e->d.layer[0].fourcc = FMT_NV12, e->d.layer[0].nplanes = 2;
    e->d.layer[0].plane[0].offset = 0, e->d.layer[0].plane[0].pitch = pitch;
    e->d.layer[0].plane[1].offset = uv, e->d.layer[0].plane[1].pitch = pitch;
    e->close_fd[e->nclose++] = fd;
    e->key = (uint64_t)(uintptr_t)f->buf[0];
    e->kind = "selftest";
    return 0;
}

// decode completion: a sync_file of the planes' buffers (merged when two), else wait here. *mode names what ran.
static int sync_fd_for(const ZcExport *e, const SyshostDmabufFrame *df, const char **mode) {
    int fds[2] = {df->plane[0].fd, df->plane[1].fd}, nf = fds[1] == fds[0] ? 1 : 2, out = -1;
    bool fail = false;
    for (int i = 0; i < nf && !fail; i++) {
        struct zc_export_sync_file s = {.flags = ZC_DMA_BUF_SYNC_READ, .fd = -1};
        if (ioctl(fds[i], ZC_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &s) != 0 || s.fd < 0) { fail = true; break; }
        if (out < 0) { out = s.fd; continue; }
        struct zc_sync_merge m = {.name = "movie-zc", .fd2 = s.fd, .fence = -1};
        int r = ioctl(out, ZC_SYNC_IOC_MERGE, &m);
        close(s.fd);
        if (r != 0 || m.fence < 0) { fail = true; break; }
        close(out);
        out = m.fence;
    }
    if (!fail && out >= 0) { *mode = "sync_file"; return out; }
    if (out >= 0) close(out);
    if (e->va_dpy && va_sync) { va_sync(e->va_dpy, e->va_surface); *mode = "vaSyncSurface"; return -1; }
    if (strcmp(e->kind, "selftest")) {   // (DRM-PRIME: wait for the buffer's write fences, bounded)
        struct pollfd p = {.fd = fds[0], .events = POLLIN};
        poll(&p, 1, 200);
        *mode = "dma-buf poll";
        return -1;
    }
    *mode = "none (selftest)";
    return -1;
}

typedef struct { AVFrame *f; } ZcRel;
static void zc_release(void *arg) {   // (the renderer, any thread: the GPU no longer reads the frame)
    ZcRel *r = arg;
    av_frame_free(&r->f);
    free(r);
    atomic_fetch_sub(&g_held, 1);
}

static atomic_int g_logged_off, g_logged_on;
static void zc_off(MovieZc *z, const char *fmt, const char *a, const char *b) {
    z->state = -1;
    snprintf(z->why, sizeof z->why, fmt, a, b);
    if (!atomic_exchange(&g_logged_off, 1)) syshost_movie__log("[movie] video zero-copy off: %s; frames are downloaded", z->why);
}

int syshost_movie__zc_present(MovieZc *z, const SyshostMovieHost *host, uint64_t tex, const AVFrame *f, uint32_t w, uint32_t h,
                              const char *method) {
    char why[200] = "";
    if (z->state < 0 || !host || !host->present_dmabuf || !syshost_movie__zc_frame_ok(f)) return -1;
    if (atomic_load(&g_held) >= MOVIE_ZC_MAX_HELD) { z->fallbacks++; return -1; }   // (the renderer is behind)
    ZcExport e;
    memset(&e, 0, sizeof e);
    for (int i = 0; i < 4; i++) e.d.obj[i].fd = -1;
    int r = f->format == AV_PIX_FMT_VAAPI ? export_va(f, &e, why, sizeof why)
          : f->format == AV_PIX_FMT_DRM_PRIME ? export_drm(f, &e)
          : export_selftest(f, w, h, &e, why, sizeof why);
    SyshostDmabufFrame df;
    if (r == 0) r = syshost_movie__zc_planes(&e.d, w, h, &df, why, sizeof why);
    if (r != 0) {
        for (int i = 0; i < e.nclose; i++) close(e.close_fd[i]);
        z->fallbacks++;
        zc_off(z, "%s export: %s", e.kind ? e.kind : method, why);
        return -1;
    }
    df.key = e.key;
    const char *mode = "?";
    df.sync_fd = sync_fd_for(&e, &df, &mode);
    ZcRel *rel = calloc(1, sizeof *rel);
    if (rel) rel->f = av_frame_clone(f);
    int rc = -2;
    if (rel && rel->f) {
        atomic_fetch_add(&g_held, 1);
        rc = host->present_dmabuf(host->ctx, tex, &df, zc_release, rel);
        if (rc != 0) zc_release(rel);   // (not taken: the renderer never calls release)
    } else {
        if (rel) free(rel);
    }
    if (df.sync_fd >= 0) close(df.sync_fd);
    for (int i = 0; i < e.nclose; i++) close(e.close_fd[i]);
    if (rc == 0) {
        z->frames++;
        if (z->state == 0) {
            z->state = 1;
            if (!atomic_exchange(&g_logged_on, 1))
                syshost_movie__log("[movie] video zero-copy: %s %s frames as dma-buf (modifier %#llx, %s planes, sync %s) into the renderer",
                                   method, e.kind, (unsigned long long)df.plane[0].modifier,
                                   df.plane[0].fd == df.plane[1].fd ? "one buffer," : "two buffers,", mode);
        }
        return 0;
    }
    z->fallbacks++;
    if (rc == -2) return -1;   // (no memory: this frame only)
    if (rc < 0) { char c[16]; snprintf(c, sizeof c, "%d", rc); zc_off(z, "the renderer declined (%s%s)", c, ""); }
    else z->declined++;
    return -1;
}
