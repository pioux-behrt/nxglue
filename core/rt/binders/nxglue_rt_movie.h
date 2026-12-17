// nxglue_rt_movie.h: binds sys-host's movie HLE (modules/sys-host/include/syshost_movie.h) into a port's runtime: one
// HLE table row per SDK name the library implements, the vtable slot functions, and the guest calls. Header only, for
// ONE .c file of the port, after the port's own hle.h (the runtime names: Cpu, HostFn, HleImplEntry, HLE_SECTION,
// RT_ON_RESET, hle_register, hle_alloc, guest_call, guest_sym, kernel_block_begin, kernel_gate_reenter). Layer
// rt-binders. Link the library's libsyshost_movie.a, core/rt's bridge (NxrtMovieInput) and FFmpeg (avformat avcodec
// avutil swscale).
//
// The port's file is its movie configuration, nothing else (per-game behaviour is profile values, [hos] MOVIE_*):
//   #include "hle.h"
//   #define NXRT_MOVIE_ROMFS_DIR g_romfs_dir                 // the extracted romfs/ folder (default: g_romfs_dir)
//   #define NXRT_MOVIE_ROMFS() rt_romfs()                      // optional: sys-host's virtual RomFS (SyshostRomfs *)
//   #define NXRT_MOVIE_AUDIO() (g_settings.movie_audio)        // override: the player's movie audio choice
//   #define NXRT_MOVIE_BUTTONS() input_buttons_now()           // override (profile MOVIE_SKIP): buttons held now
//   #define NXRT_MOVIE_PRESS_PLUS() (g_inject_plus = 1)        // override: press Plus for the game
//   (without these three: the bridge's NxrtMovieInput, which the core/port default entry fills: player 1's buttons,
//   input-host's Plus press, sys-host's [audio] movie_audio row; nothing registered = no skip, audio on)
//   #define NXRT_MOVIE_UPLOAD(tex, rgba, w, h, stride) ...     // default: renderer_upload_rgba (the port's nvn glue)
//   #define NXRT_MOVIE_UPLOAD_NV12(tex, nv12, w, h, stride, uv_off) ...  // returns nonzero when taken; default
//                                                      // renderer_upload_nv12 (gfx-host, GPU conversion) unless the port
//                                                      // gave its own NXRT_MOVIE_UPLOAD; NXRT_MOVIE_NO_NV12: none
//   #define NXRT_MOVIE_UPLOAD_NV12_CS(tex, nv12, w, h, stride, uv_off, colour) ...  // (sys-host movie colour word) the
//                                                      // same with the stream's colour word; default
//                                                      // renderer_upload_nv12_cs (gfx-host)
//   #define NXRT_MOVIE_PROFILE "EOS_RESULT=1;SKIP=movie/x.webm" // optional: the port's defaults of profile values
//                                                      // (CONTRACTS sys-host 4.14); the environment and nxglue.profile win
//   #include "nxglue_rt_movie.h"
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "syshost_movie.h"
#include "nxglue_rt_bridge.h"   // NxrtMovieInput (the player input the entry registered)

#ifndef NXRT_MOVIE_ROMFS_DIR
extern const char *g_romfs_dir;
#define NXRT_MOVIE_ROMFS_DIR g_romfs_dir
#endif
#ifndef NXRT_MOVIE_UPLOAD
typedef struct NvnTexture NvnTexture;
void renderer_upload_rgba(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride);
#define NXRT_MOVIE_UPLOAD(tex, rgba, w, h, stride) renderer_upload_rgba((NvnTexture *)(uintptr_t)(tex), rgba, w, h, stride)
#if !defined(NXRT_MOVIE_UPLOAD_NV12) && !defined(NXRT_MOVIE_NO_NV12)
#include <stdbool.h>
bool renderer_upload_nv12(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off);
#define NXRT_MOVIE_UPLOAD_NV12(tex, nv12, w, h, stride, uv_off) \
    renderer_upload_nv12((NvnTexture *)(uintptr_t)(tex), nv12, w, h, stride, uv_off)
#if !defined(NXRT_MOVIE_UPLOAD_NV12_CS)
bool renderer_upload_nv12_cs(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                             uint32_t colour);
#define NXRT_MOVIE_UPLOAD_NV12_CS(tex, nv12, w, h, stride, uv_off, colour) \
    renderer_upload_nv12_cs((NvnTexture *)(uintptr_t)(tex), nv12, w, h, stride, uv_off, colour)
#endif
#endif
// zero-copy video (sys-host 4.14 r20): gfx-host's DMA-BUF import, when the linked gfx-host has it (weak: an older
// gfx-host links and every frame is downloaded). Only with the default upload (tex is an NvnTexture *).
#define NXRT_MOVIE_ZEROCOPY_ 1
__attribute__((weak)) int renderer_upload_dmabuf(NvnTexture *t, uint32_t w, uint32_t h, const int fd[2], const uint32_t offset[2],
                                                 const uint32_t pitch[2], const uint64_t modifier[2], uint64_t key, int sync_fd,
                                                 void (*release)(void *arg), void *arg);
__attribute__((weak)) int renderer_render_node(char *out, size_t n);
#endif

static void nxrt_movie__run(uint32_t entry, Cpu *c);
#define NXRT_MOVIE_T_(id) static void nxrt_movie_t_##id(Cpu *c) { nxrt_movie__run(SYSHOST_MOVIE_##id, c); }
SYSHOST_MOVIE_ENTRIES(NXRT_MOVIE_T_)
#undef NXRT_MOVIE_T_
static const HostFn nxrt_movie__fns[SYSHOST_MOVIE_N_ENTRIES] = {
#define NXRT_MOVIE_F_(id) nxrt_movie_t_##id,
    SYSHOST_MOVIE_ENTRIES(NXRT_MOVIE_F_)
#undef NXRT_MOVIE_F_
};
// the HLE table rows (the runtime binds those the dump exports)
#define NXRT_MOVIE_ROW_(tag, id, name) \
    __attribute__((used, NX_SECTION_RETAIN_ section(HLE_SECTION))) static const HleImplEntry nxrt_movie_row_##tag = {name, nxrt_movie_t_##id};
SYSHOST_MOVIE_NAMES(NXRT_MOVIE_ROW_)
#undef NXRT_MOVIE_ROW_

static uint64_t nxrt_movie__sym(void *ctx, const char *name) { (void)ctx; return guest_sym(name); }
static uint64_t nxrt_movie__call(void *ctx, void *cpu, uint64_t fn, const uint64_t *a, int n) {
    (void)ctx;
    Cpu *c = (Cpu *)cpu;
    uint64_t saved[8];
    memcpy(saved, c->x, sizeof saved);
    for (int i = 0; i < n && i < 8; i++) c->x[i] = a[i];
    guest_call(c, fn);
    uint64_t r = c->x[0];
    memcpy(c->x, saved, sizeof saved);
    return r;
}
static uint64_t nxrt_movie__make_fn(void *ctx, const char *name, uint32_t entry) {
    (void)ctx;
    return hle_register(name, entry < SYSHOST_MOVIE_N_ENTRIES ? nxrt_movie__fns[entry] : (HostFn)0);
}
static void *nxrt_movie__alloc(void *ctx, uint64_t size) { (void)ctx; return hle_alloc(size); }
static void nxrt_movie__upload(void *ctx, uint64_t tex, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    (void)ctx;
    NXRT_MOVIE_UPLOAD(tex, rgba, w, h, stride);
}
#if defined(NXRT_MOVIE_UPLOAD_NV12) && !defined(NXRT_MOVIE_NO_NV12)
static int nxrt_movie__upload_nv12(void *ctx, uint64_t tex, const void *nv12, uint32_t w, uint32_t h, uint32_t stride,
                                   uint32_t uv_off) {
    (void)ctx;
    return (NXRT_MOVIE_UPLOAD_NV12(tex, nv12, w, h, stride, uv_off)) ? 1 : 0;
}
#endif
#ifdef NXRT_MOVIE_ZEROCOPY_
static int nxrt_movie__dmabuf(void *ctx, uint64_t tex, const SyshostDmabufFrame *f, void (*release)(void *), void *arg) {
    (void)ctx;
    if (f->nplanes != 2) return -1;
    const int fd[2] = {f->plane[0].fd, f->plane[1].fd};
    const uint32_t off[2] = {f->plane[0].offset, f->plane[1].offset}, pitch[2] = {f->plane[0].pitch, f->plane[1].pitch};
    const uint64_t mod[2] = {f->plane[0].modifier, f->plane[1].modifier};
    return renderer_upload_dmabuf((NvnTexture *)(uintptr_t)tex, f->width, f->height, fd, off, pitch, mod, f->key, f->sync_fd,
                                  release, arg);
}
static const char *nxrt_movie__node(void *ctx) {
    (void)ctx;
    static char node[64];
    return renderer_render_node && renderer_render_node(node, sizeof node) == 0 ? node : NULL;
}
#endif
#if defined(NXRT_MOVIE_UPLOAD_NV12_CS) && !defined(NXRT_MOVIE_NO_NV12)
#ifndef NXRT_MOVIE_HAVE_NV12_CS
#define NXRT_MOVIE_HAVE_NV12_CS() 1
#endif
static int nxrt_movie__upload_nv12_cs(void *ctx, uint64_t tex, const void *nv12, uint32_t w, uint32_t h, uint32_t stride,
                                      uint32_t uv_off, uint32_t colour) {
    (void)ctx;
    return (NXRT_MOVIE_UPLOAD_NV12_CS(tex, nv12, w, h, stride, uv_off, colour)) ? 1 : 0;
}
#endif
static void nxrt_movie__block_begin(void *ctx) { (void)ctx; kernel_block_begin(); }
static void nxrt_movie__block_end(void *ctx) { (void)ctx; kernel_gate_reenter(); }
static void nxrt_movie__log(void *ctx, const char *line) { (void)ctx; LOG("%s\n", line); }
// the player input: the port's override, else the bridge's registration (read at each call: the entry may register
// after the first movie call)
#ifdef NXRT_MOVIE_AUDIO
static int nxrt_movie__audio(void *ctx) { (void)ctx; return (NXRT_MOVIE_AUDIO()) ? 1 : 0; }
#else
static int nxrt_movie__audio(void *ctx) {
    (void)ctx;
    const NxrtMovieInput *in = nxrt_bridge_movie_input();
    return in && in->movie_audio ? (in->movie_audio(in->ctx) ? 1 : 0) : 1;
}
#endif
#ifdef NXRT_MOVIE_BUTTONS
static uint64_t nxrt_movie__buttons(void *ctx) { (void)ctx; return (uint64_t)(NXRT_MOVIE_BUTTONS()); }
#else
static uint64_t nxrt_movie__buttons(void *ctx) {
    (void)ctx;
    const NxrtMovieInput *in = nxrt_bridge_movie_input();
    return in && in->buttons ? in->buttons(in->ctx) : 0;
}
#endif
#ifdef NXRT_MOVIE_PRESS_PLUS
static void nxrt_movie__plus(void *ctx) { (void)ctx; NXRT_MOVIE_PRESS_PLUS(); }
#else
static void nxrt_movie__plus(void *ctx) {
    (void)ctx;
    const NxrtMovieInput *in = nxrt_bridge_movie_input();
    if (in && in->press_plus) in->press_plus(in->ctx);
}
#endif
#if defined(NXRT_MOVIE_ROMFS)
#include "syshost_romfs.h"
static int nxrt_movie__find(void *ctx, const char *rel, uint64_t *start, uint64_t *size) {
    (void)ctx;
    SyshostRomfs *r = NXRT_MOVIE_ROMFS();
    SyshostRomfsFile f;
    int64_t i = r ? syshost_romfs_find(r, rel) : -1;
    if (i < 0 || syshost_romfs_file(r, (uint32_t)i, &f) != 0) return -1;
    *start = f.start, *size = f.size;
    return 0;
}
static int64_t nxrt_movie__read(void *ctx, void *dst, uint64_t n, uint64_t off) {
    (void)ctx;
    SyshostRomfs *r = NXRT_MOVIE_ROMFS();
    return r ? syshost_romfs_read(r, dst, n, off) : -1;
}
#endif

#ifdef NXRT_MOVIE_PROFILE
static const char *nxrt_movie__setting(void *ctx, const char *name) {   // name: SYSHOST_MOVIE_<X>
    (void)ctx;
    static char val[160];
    const char *x = name + sizeof "SYSHOST_MOVIE_" - 1, *p = NXRT_MOVIE_PROFILE;
    size_t n = strlen(x);
    while (p && *p) {
        const char *end = strchr(p, ';');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > n && !strncmp(p, x, n) && p[n] == '=') {
            snprintf(val, sizeof val, "%.*s", (int)(len - n - 1), p + n + 1);
            return val;
        }
        p = end ? end + 1 : NULL;
    }
    return NULL;
}
#endif

static void nxrt_movie__init(void) {
    SyshostMovieHost h = {.size = sizeof(SyshostMovieHost)};
    h.guest_sym = nxrt_movie__sym;
    h.guest_call = nxrt_movie__call;
    h.make_fn = nxrt_movie__make_fn;
    h.alloc = nxrt_movie__alloc;
    h.upload_rgba = nxrt_movie__upload;
#if defined(NXRT_MOVIE_UPLOAD_NV12) && !defined(NXRT_MOVIE_NO_NV12)
    h.upload_nv12 = nxrt_movie__upload_nv12;
#endif
#if defined(NXRT_MOVIE_UPLOAD_NV12_CS) && !defined(NXRT_MOVIE_NO_NV12)
    if (NXRT_MOVIE_HAVE_NV12_CS()) h.upload_nv12_cs = nxrt_movie__upload_nv12_cs;
#endif
    h.block_begin = nxrt_movie__block_begin;
    h.block_end = nxrt_movie__block_end;
    h.romfs_dir = NXRT_MOVIE_ROMFS_DIR;
#ifdef NXRT_MOVIE_ROMFS
    h.romfs_find = nxrt_movie__find;
    h.romfs_read = nxrt_movie__read;
#endif
    h.movie_audio = nxrt_movie__audio;
    h.buttons = nxrt_movie__buttons;
    h.press_plus = nxrt_movie__plus;
    h.log = nxrt_movie__log;
#ifdef NXRT_MOVIE_ZEROCOPY_
    if (renderer_upload_dmabuf) h.present_dmabuf = nxrt_movie__dmabuf, h.render_node = nxrt_movie__node;
#endif
#ifdef NXRT_MOVIE_PROFILE
    h.setting = nxrt_movie__setting;
#endif
    syshost_movie_init(&h);
}
static pthread_once_t nxrt_movie__once = PTHREAD_ONCE_INIT;
static void nxrt_movie__run(uint32_t entry, Cpu *c) {
    pthread_once(&nxrt_movie__once, nxrt_movie__init);   // (the romfs folder is known by the first movie call)
    SyshostMovieCall k = {c->x, c};
    syshost_movie_entry(entry, &k);
}
RT_ON_RESET(nxrt_movie_on_reset) { syshost_movie_reset(); }
