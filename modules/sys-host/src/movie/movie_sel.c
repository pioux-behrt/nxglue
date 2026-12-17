// src/movie/movie_sel.c: the movie HLE's public calls (include/syshost_movie.h) and its choice of FFmpeg
// (CONTRACTS 4.14 "FFmpeg at run time", r19). The movie code is compiled once per FFmpeg major (movie_bk.h: backends
// ff9 = libavcodec 63, ff8 = 62, ff7 = 61); this file has no FFmpeg headers. At the first movie call it picks ONE
// FFmpeg for the process, and with it the backend of that major; every call then goes to that backend. Two majors are
// never used in one process: candidates are opened one at a time and closed again before the next.
// Order (MOVIE_FFMPEG = auto, the default):
//   1. the FFmpeg already in the process (a port that links it): its major's backend, else no movies;
//   2. a system FFmpeg, newest major first (.so.63, .so.62, .so.61), that has a usable hardware decoder on this
//      machine for every codec of the game's movies (MOVIE_CODEC: ','-list of FFmpeg codec names, a profile value;
//      default "h264,vp9": both); usable = the method is in this machine's order (MOVIE_HWDEC), that FFmpeg's own
//      decoder for the codec has it (Fedora's H.264 is libopenh264: none), its device node is there and, for a
//      hwaccel, its device opens;
//   3. the bundled FFmpeg: NXGLUE_FFMPEG_DIR folders (':'-separated, tried in order, any major we have a backend for),
//      else the bundled major (9) through the normal search path (RUNPATH, LD_LIBRARY_PATH): first the hardware-decode
//      build in an "ffmpeg-hw" folder inside a search-path folder (VA-API/Vulkan/NVDEC x86_64, V4L2 m2m/Vulkan aarch64;
//      same decoders and sonames as the plain one; one that does not load, e.g. no libva.so.2, is skipped), then the plain one;
//   4. the first system FFmpeg that loaded, in software.
// MOVIE_FFMPEG = system: steps 2 and 4 only; bundled: step 3 only; off: none (movies are not played).
// System folders: the distro library folders (NXGLUE_FFMPEG_SYSTEM_DIRS overrides the list, for tests).
// One "[movie] ffmpeg: ..." line names the choice and the reason; candidates not taken get a line each.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include "syshost_movie.h"
#include "syshost_movie_loop.h"
#include "movie_backend.h"
#include "syshost_movie_transcode.h"
#include "movie_tcman.h"
#include "../front/nxglue_debug.h"
#define NXGLUE_PROFILE_IMPL   // (this file's own reader: everything in it is static)
#include "../front/nxglue_profile.h"
#include "nxplat_dl.h"     // (shared/plat)
#include <link.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <stddef.h>
#include <sys/stat.h>
#include <time.h>

// the backends linked in, newest major first (Makefile: -DMOVIE_SEL_MAJORS="X(63) X(62) X(61)")
#ifndef MOVIE_SEL_MAJORS
#define MOVIE_SEL_MAJORS X(63) X(62) X(61)
#endif
#define X(m) extern const SyshostMovieBackend syshost_movie_bk_##m;
MOVIE_SEL_MAJORS
#undef X
#define X(m) &syshost_movie_bk_##m,
static const SyshostMovieBackend *const k_bk[] = {MOVIE_SEL_MAJORS};
#undef X
enum { N_BK = (int)(sizeof k_bk / sizeof k_bk[0]) };

#if defined(__x86_64__)
#define MULTIARCH "x86_64-linux-gnu"
#elif defined(__aarch64__)
#define MULTIARCH "aarch64-linux-gnu"
#else
#define MULTIARCH "unknown"
#endif
static const char k_sys_dirs[] = "/usr/lib64:/usr/lib/" MULTIARCH ":/usr/lib:/lib64:/lib/" MULTIARCH ":/lib";

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static SyshostMovieHost H;
static bool g_have_host;
static bool g_inited[N_BK];
static const SyshostMovieBackend *g_sel;   // the chosen backend (NULL: not chosen yet); atomic loads outside g_lock
static bool g_loaded;                      // ... with an FFmpeg open
static const SyshostMovieBackend *g_pick;  // choose_locked's answer (published to g_sel when complete)
static int g_loops;                        // loops open (syshost_movie_loop_*)
static bool g_loop_chose;                  // ... and the first of them made the FFmpeg choice (the last close forgets it)

static void slog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void slog(const char *fmt, ...) {
    char line[640];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (H.log) H.log(H.ctx, line);
    else fprintf(stderr, "%s\n", line);
}

// the same lookup as movie.c: env SYSHOST_MOVIE_<X>, env <prefix>_MOVIE_<X>, profile [hos] MOVIE_<X>, the host's
// The FFmpeg folders are launcher settings (a package names its bundled FFmpeg): NXGLUE_<X> alone in the environment
// (one env prefix, S2L F1), then the profile and the host as for the others.
static const char *setting(const char *x) {
    if (nxglue_debug_is_key(x)) return nxglue_debug_key(x);   // (developer lists)
    char name[96];
    int launcher = !strcmp(x, "FFMPEG_DIR") || !strcmp(x, "FFMPEG_SYSTEM_DIRS");
    snprintf(name, sizeof name, launcher ? "NXGLUE_%s" : "SYSHOST_MOVIE_%s", x);
    const char *v = getenv(name);
    if (v && *v) return v;
    const char *pfx = nxglue_profile_get("port", "prefix");
    if (!launcher && pfx && *pfx) {
        snprintf(name, sizeof name, "%s_MOVIE_%s", pfx, x);
        if ((v = getenv(name)) && *v) return v;
    }
    snprintf(name, sizeof name, "MOVIE_%s", x);
    if ((v = nxglue_profile_get("hos", name)) && *v) return v;
    if (H.setting) {
        snprintf(name, sizeof name, launcher ? "NXGLUE_%s" : "SYSHOST_MOVIE_%s", x);
        if ((v = H.setting(H.ctx, name)) && *v) return v;
    }
    return NULL;
}

static void bk_init(int i) {   // (a backend's own settings and log need the host table before it probes)
    if (g_inited[i] || !g_have_host) return;
    k_bk[i]->init(&H);
    g_inited[i] = true;
}

static int bk_by_major(unsigned major) {
    for (int i = 0; i < N_BK; i++)
        if (k_bk[i]->major == major) return i;
    return -1;
}

static const char *ver(unsigned v, char *buf, size_t n) {
    snprintf(buf, n, "%u.%u.%u", v >> 16, (v >> 8) & 255, v & 255);
    return buf;
}

static bool has_lib(const char *dir, unsigned major) {
    char p[600], f[64];
    nxplat_dl_role_name("avcodec", (int)major, f, sizeof f);
    snprintf(p, sizeof p, "%s/%s", dir, f);
    return access(p, R_OK) == 0;
}

static void take(int i) { g_pick = k_bk[i]; g_loaded = true; }

// the process's library search path (the executable's RUNPATH, LD_LIBRARY_PATH, the cache-free defaults), ':'-joined
static void search_path(char *out, size_t n) {
    nxplat_dl_search_path(out, n);   // (glibc dlinfo; empty where the OS has no such list)
}

// a candidate that was opened and is not taken: closed, and said if its libraries stay mapped (glibc may keep them)
static void drop(int i, const char *dir) {
    k_bk[i]->ff_close();
    char p[600], f[64];
    nxplat_dl_role_name("avcodec", (int)k_bk[i]->major, f, sizeof f);
    snprintf(p, sizeof p, "%s/%s", dir, f);
    void *h = nxplat_dl_open(p, NXPLAT_DL_NOLOAD);
    if (h) {
        nxplat_dl_close(h);
        slog("[movie] ffmpeg: note: %s stays mapped after dlclose (not used)", p);
    }
}

static bool choose_locked(void) {
    char why[256], v[32];
    const char *mode = setting("FFMPEG");
    if (!mode || !*mode) mode = "auto";
    const char *codecs = setting("NXGLUE_DEBUG_TEST:codec");
    if (!codecs || !*codecs) codecs = "h264,vp9";
    g_pick = k_bk[0];
    g_loaded = false;
    if (!strcasecmp(mode, "off") || !strcmp(mode, "0") || !strcasecmp(mode, "no") || !strcasecmp(mode, "none")) {
        slog("[movie] ffmpeg: none (MOVIE_FFMPEG=%s): movies are not played", mode);
        return false;
    }
    // 1. the process's own
    void *fn = nxplat_dl_sym(NULL, "avcodec_version");
    if (fn) {
        unsigned pv = ((unsigned (*)(void))fn)();
        int i = bk_by_major(pv >> 16);
        if (i < 0) {
            slog("[movie] ffmpeg: the process links FFmpeg libavcodec %s; no backend for major %u: movies are not played",
                 ver(pv, v, sizeof v), pv >> 16);
            return false;
        }
        bk_init(i);
        g_pick = k_bk[i];
        if (!k_bk[i]->ff_open("process", "process", why, sizeof why)) {
            slog("[movie] ffmpeg: the process's FFmpeg is not usable: %s", why);
            return false;
        }
        take(i);
        slog("[movie] ffmpeg: process (libavcodec %s, FFmpeg %u backend): the port links FFmpeg", ver(pv, v, sizeof v),
             k_bk[i]->ffmpeg);
        return true;
    }
    bool sys_only = !strcasecmp(mode, "system"), bun_only = !strcasecmp(mode, "bundled");
    if (!sys_only && !bun_only && strcasecmp(mode, "auto"))
        slog("[movie] ffmpeg: MOVIE_FFMPEG=%s is not auto, system, bundled or off: auto", mode);
    const char *sys_dirs = setting("FFMPEG_SYSTEM_DIRS");
    if (!sys_dirs || !*sys_dirs) sys_dirs = k_sys_dirs;
    int soft_i = -1;
    char soft_dir[512] = "";
    // 2. a system one with usable hardware decode, newest major first
    for (int i = 0; i < N_BK && !bun_only; i++) {
        char buf[1024];
        snprintf(buf, sizeof buf, "%s", sys_dirs);
        for (char *save = NULL, *d = strtok_r(buf, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
            if (!has_lib(d, k_bk[i]->major)) continue;   // (no FFmpeg of this major here: quiet)
            bk_init(i);
            if (!k_bk[i]->ff_open("system", d, why, sizeof why)) {
                slog("[movie] ffmpeg: system %s (libavcodec.so.%u) not used: %s", d, k_bk[i]->major, why);
                continue;
            }
            char hw[160], skipped[400];
            k_bk[i]->hw_usable(codecs, hw, sizeof hw, skipped, sizeof skipped);
            ver(k_bk[i]->ff_version(), v, sizeof v);
            if (hw[0]) {
                take(i);
                slog("[movie] ffmpeg: system %s (libavcodec %s, FFmpeg %u backend): hardware decode here: %s%s%s", d, v,
                     k_bk[i]->ffmpeg, hw, skipped[0] ? "; skipped " : "", skipped);
                return true;
            }
            slog("[movie] ffmpeg: system %s (libavcodec %s) has no usable hardware decoder here for every one of %s (%s)", d, v, codecs,
                 skipped[0] ? skipped : "no method in this machine's order");
            if (soft_i < 0) soft_i = i, snprintf(soft_dir, sizeof soft_dir, "%s", d);
            drop(i, d);
            break;   // (one folder per major: the others are the same library)
        }
    }
    // 3. the bundled one
    if (!sys_only) {
        const char *bdirs = setting("FFMPEG_DIR");
        const char *reason = bun_only ? "MOVIE_FFMPEG=bundled" : "no system FFmpeg with usable hardware decode here";
        if (bdirs && *bdirs) {
            char buf[1024];
            snprintf(buf, sizeof buf, "%s", bdirs);
            for (char *save = NULL, *d = strtok_r(buf, ":", &save); d; d = strtok_r(NULL, ":", &save))
                for (int i = 0; i < N_BK; i++) {
                    if (!has_lib(d, k_bk[i]->major)) continue;
                    bk_init(i);
                    if (!k_bk[i]->ff_open("bundled", d, why, sizeof why)) {
                        slog("[movie] ffmpeg: bundled %s (libavcodec.so.%u) not used: %s", d, k_bk[i]->major, why);
                        continue;
                    }
                    take(i);
                    slog("[movie] ffmpeg: bundled %s (libavcodec %s, FFmpeg %u backend): %s", d,
                         ver(k_bk[i]->ff_version(), v, sizeof v), k_bk[i]->ffmpeg, reason);
                    return true;
                }
        }
        // the hardware-decode build next to the plain one: "<search-path folder>/ffmpeg-hw" (the bundled major only)
        if (!(bdirs && *bdirs)) {
            char sp[2048];
            search_path(sp, sizeof sp);
            for (char *save = NULL, *d = strtok_r(sp, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
                char hw[600];
                snprintf(hw, sizeof hw, "%.580s/ffmpeg-hw", d);
                if (!has_lib(hw, k_bk[0]->major)) continue;
                bk_init(0);
                if (!k_bk[0]->ff_open("bundled", hw, why, sizeof why)) {
                    slog("[movie] ffmpeg: bundled %s (libavcodec.so.%u) not used: %s", hw, k_bk[0]->major, why);
                    continue;
                }
                take(0);
                slog("[movie] ffmpeg: bundled %s (libavcodec %s, FFmpeg %u backend, hardware-decode build): %s", hw,
                     ver(k_bk[0]->ff_version(), v, sizeof v), k_bk[0]->ffmpeg, reason);
                return true;
            }
        }
        bk_init(0);
        if (k_bk[0]->ff_open("bundled", NULL, why, sizeof why)) {
            take(0);
            slog("[movie] ffmpeg: %s (libavcodec %s, FFmpeg %u backend): %s", k_bk[0]->ff_origin(),
                 ver(k_bk[0]->ff_version(), v, sizeof v), k_bk[0]->ffmpeg, reason);
            return true;
        }
        slog("[movie] ffmpeg: no bundled FFmpeg (libavcodec.so.%u): %s", k_bk[0]->major, why);
    }
    // 4. a system one in software
    if (soft_i >= 0) {
        if (k_bk[soft_i]->ff_open("system", soft_dir, why, sizeof why)) {
            take(soft_i);
            slog("[movie] ffmpeg: system %s (libavcodec %s, FFmpeg %u backend): software decode (%s)", soft_dir,
                 ver(k_bk[soft_i]->ff_version(), v, sizeof v), k_bk[soft_i]->ffmpeg,
                 sys_only ? "MOVIE_FFMPEG=system" : "no bundled FFmpeg");
            return true;
        }
        slog("[movie] ffmpeg: system %s not usable on the second open: %s", soft_dir, why);
    }
    slog("[movie] ffmpeg: none loaded (MOVIE_FFMPEG=%s): movies are not played", mode);
    g_pick = k_bk[0];
    return false;
}

// the backend every call goes to: chosen once, at the first movie call
static const SyshostMovieBackend *chosen(void) {
    const SyshostMovieBackend *b = __atomic_load_n(&g_sel, __ATOMIC_ACQUIRE);
    if (b) return b;
    pthread_mutex_lock(&g_lock);
    if (!g_sel) {
        choose_locked();
        const SyshostMovieBackend *s = g_pick;
        int i = bk_by_major(s->major);
        bk_init(i);
        __atomic_store_n(&g_sel, s, __ATOMIC_RELEASE);
    }
    b = g_sel;
    pthread_mutex_unlock(&g_lock);
    return b;
}
// before the choice (stats, summary, reset): the first backend, which was initialised with the host
static const SyshostMovieBackend *current(void) {
    const SyshostMovieBackend *b = __atomic_load_n(&g_sel, __ATOMIC_ACQUIRE);
    return b ? b : k_bk[0];
}

// ------------------------------------------------------------------ the public calls
int syshost_movie_init(const SyshostMovieHost *host) {
    if (!host || host->size < offsetof(SyshostMovieHost, block_begin)) return -1;
    pthread_mutex_lock(&g_lock);
    SyshostMovieHost h = {0};
    memcpy(&h, host, host->size < sizeof h ? host->size : sizeof h);
    H = h;
    g_have_host = true;
    int r = 0;
    for (int i = 0; i < N_BK; i++)   // (the first backend now, as before; the others when they are candidates)
        if (i == 0 || g_inited[i]) r |= k_bk[i]->init(host), g_inited[i] = true;
    pthread_mutex_unlock(&g_lock);
    return r;
}

const char *syshost_movie_entry_name(uint32_t entry) { return k_bk[0]->entry_name(entry); }
void syshost_movie_entry(uint32_t id, const SyshostMovieCall *k) { chosen()->entry(id, k); }
void syshost_movie_reset(void) { current()->reset(); }
void syshost_movie_stats(SyshostMovieStats *out) { current()->stats(out); }
void syshost_movie_summary(void) { current()->summary(); }

// ------------------------------------------------------------------ the host-side loop player (syshost_movie_loop.h)
// A loop open before any movie call (the setup screen, before the game boots) makes the FFmpeg choice itself, with an
// empty host table when the port has not called syshost_movie_init yet (settings then come from the environment and
// the profile); the last loop's close forgets that choice, so the game's first movie chooses again with its own host.
struct SyshostMovieLoop {
    const SyshostMovieBackend *bk;
    void *impl;
};
static void loop_release(void) {   // (one loop fewer: the last forgets the choice its open made)
    pthread_mutex_lock(&g_lock);
    bool forget = g_loops > 0 && --g_loops == 0 && g_loop_chose;
    if (forget) g_loop_chose = false;
    pthread_mutex_unlock(&g_lock);
    if (forget) syshost_movie__select_reset();
}
int syshost_movie_loop_open(const char *path, uint32_t max_w, uint32_t max_h, SyshostMovieLoop **out) {
    if (out) *out = NULL;
    if (!path || !*path || !out || max_w > SYSHOST_MOVIE_LOOP_MAX_SIDE || max_h > SYSHOST_MOVIE_LOOP_MAX_SIDE) return SYSHOST_MOVIE_LOOP_E_INVALID;
    if (access(path, R_OK) != 0) return SYSHOST_MOVIE_LOOP_E_FILE;   // (before any FFmpeg is chosen or loaded)
    pthread_mutex_lock(&g_lock);
    if (!g_have_host) {   // (no movie host yet: an empty one, logs to stderr)
        memset(&H, 0, sizeof H);
        H.size = sizeof H;
        g_have_host = true;
        for (int i = 0; i < N_BK; i++)
            if (i == 0 || g_inited[i]) k_bk[i]->init(&H), g_inited[i] = true;
    }
    bool chose = !__atomic_load_n(&g_sel, __ATOMIC_ACQUIRE) && !g_loops;
    pthread_mutex_unlock(&g_lock);
    const SyshostMovieBackend *b = chosen();
    pthread_mutex_lock(&g_lock);
    bool loaded = g_loaded;
    if (chose) g_loop_chose = true;
    g_loops++;
    pthread_mutex_unlock(&g_lock);
    int rc = SYSHOST_MOVIE_LOOP_E_FFMPEG;
    SyshostMovieLoop *l = NULL;
    if (loaded && b->loop_open) {
        l = calloc(1, sizeof *l);
        rc = l ? b->loop_open(path, max_w, max_h, &l->impl) : SYSHOST_MOVIE_LOOP_E_MEMORY;
    }
    if (rc != SYSHOST_MOVIE_LOOP_OK) {
        free(l);
        loop_release();
        return rc;
    }
    l->bk = b;
    *out = l;
    return SYSHOST_MOVIE_LOOP_OK;
}
int syshost_movie_loop_frame(SyshostMovieLoop *l, const uint8_t **rgba, uint32_t *w, uint32_t *h, uint32_t *stride, uint64_t *seq) {
    if (!l) return SYSHOST_MOVIE_LOOP_E_INVALID;
    return l->bk->loop_frame(l->impl, rgba, w, h, stride, seq);
}
int syshost_movie_loop_stats(SyshostMovieLoop *l, SyshostMovieLoopStats *out) {
    if (!l || !out || out->size < offsetof(SyshostMovieLoopStats, frames)) return SYSHOST_MOVIE_LOOP_E_INVALID;
    return l->bk->loop_stats(l->impl, out);
}
void syshost_movie_loop_close(SyshostMovieLoop *l) {
    if (!l) return;
    l->bk->loop_close(l->impl);
    free(l);
    loop_release();
}

// ------------------------------------------------------------------ test hooks (movie_backend.h)
void syshost_movie__select_reset(void) {
    pthread_mutex_lock(&g_lock);
    if (g_sel) g_sel->ff_close();
    __atomic_store_n(&g_sel, NULL, __ATOMIC_RELEASE);
    g_loaded = false;
    pthread_mutex_unlock(&g_lock);
}
bool syshost_movie__select(void) {
    chosen();
    pthread_mutex_lock(&g_lock);
    bool ok = g_loaded;
    pthread_mutex_unlock(&g_lock);
    return ok;
}
unsigned syshost_movie__select_major(void) {
    const SyshostMovieBackend *b = __atomic_load_n(&g_sel, __ATOMIC_ACQUIRE);
    return b ? b->major : 0;
}

// (SYSHOST_MOVIE_VERSION 4) the run's profile file for every reader of this library: the dispatcher's and each linked
// backend's (all of them: the backend is chosen later). The first failing reader's answer wins, the rest are still set.
int syshost_movie_profile_use(const char *path) {
    nxglue_profile_set_tag("[movie]");
    int rc = nxglue_profile_use(path);
    for (int i = 0; i < N_BK; i++) {
        int r = k_bk[i]->profile_use(path);
        if (!rc) rc = r;
    }
    return rc;
}
// ------------------------------------------------------------------ the per-box movie transcode (syshost_movie_transcode.h)
// Which movies: the runtime's FFmpeg choice (the same as a movie call makes) is probed for hardware decode of H.264
// and VP9; a movie is transcoded when its codec has no hardware path and the other one has (setting
// MOVIE_TRANSCODE: auto, off, vp9 / h264 = every movie of the other codec to this one, for tests). Which FFmpeg
// transcodes: the first with a decoder for the source, an encoder for the target and the muxers: the runtime's
// choice, then a system one, then the bundled one (a backend already in use for another FFmpeg is skipped).
typedef struct { char rel[512], src[16]; uint64_t dur; } TcFile;
typedef struct {
    const SyshostMovieTranscode *c;
    const SyshostMovieBackend *b;
    TcFile *v;
    int n, cap;
    char exts[128];
} TcScan;
typedef struct { const SyshostMovieTranscode *c; uint64_t base, total; const char *step; } TcProg;

static void tlog(const SyshostMovieTranscode *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void tlog(const SyshostMovieTranscode *c, const char *fmt, ...) {
    char line[900];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (c->log) c->log(c->user, line);
    else slog("%s", line);
}
static bool tc_ext_ok(const char *name, const char *exts) {
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1]) return false;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", exts);
    for (char *s = NULL, *t = strtok_r(buf, ",", &s); t; t = strtok_r(NULL, ",", &s))
        if (!strcasecmp(dot + 1, t)) return true;
    return false;
}
static void tc_scan(TcScan *s, const char *rel_dir, int depth) {
    char path[1100];
    snprintf(path, sizeof path, "%s%s%s", s->c->romfs_dir, rel_dir[0] ? "/" : "", rel_dir);
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char rel[512], p[1100];
        if (snprintf(rel, sizeof rel, "%s%s%s", rel_dir, rel_dir[0] ? "/" : "", de->d_name) >= (int)sizeof rel) continue;
        snprintf(p, sizeof p, "%s/%s", s->c->romfs_dir, rel);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 16) tc_scan(s, rel, depth + 1);
            continue;
        }
        if (!S_ISREG(st.st_mode) || !tc_ext_ok(de->d_name, s->exts)) continue;
        char codec[16];
        uint64_t dur = 0;
        if (s->b->tc_probe(p, codec, sizeof codec, &dur) != 0) continue;
        if (s->n == s->cap) {
            int cap = s->cap ? s->cap * 2 : 64;
            TcFile *v = realloc(s->v, (size_t)cap * sizeof *v);
            if (!v) break;
            s->v = v, s->cap = cap;
        }
        TcFile *f = &s->v[s->n++];
        snprintf(f->rel, sizeof f->rel, "%s", rel);
        snprintf(f->src, sizeof f->src, "%s", codec);
        f->dur = dur;
    }
    closedir(d);
}
// the target codec for a movie of codec src, NULL = keep it
static const char *tc_target(const char *mode, const char *src, bool hw_h264, bool hw_vp9) {
    bool h = !strcmp(src, "h264"), v = !strcmp(src, "vp9");
    if (!strcasecmp(mode, "vp9")) return h ? "vp9" : NULL;
    if (!strcasecmp(mode, "h264")) return v ? "h264" : NULL;
    if (h && !hw_h264 && hw_vp9) return "vp9";
    if (v && !hw_vp9 && hw_h264) return "h264";
    return NULL;
}
// an FFmpeg that can transcode src -> target: the runtime's (b), else a system one, else the bundled one, opened
// here (*opened: close it after). NULL = none (why lists them).
static const SyshostMovieBackend *tc_tool(const SyshostMovieBackend *b, bool b_loaded, const char *src, const char *target,
                                          char *enc, size_t en, bool *opened, char *why, size_t wn) {
    char w[200];
    size_t at = 0;
    why[0] = 0;
    *opened = false;
#define TC_WHY(...) do { if (at < wn) at += (size_t)snprintf(why + at, wn - at, __VA_ARGS__); } while (0)
    if (b_loaded) {
        if (b->tc_can(src, target, enc, en, w, sizeof w) == 0) return b;
        TC_WHY("%s: %s", b->ff_origin(), w);
    }
    const char *sys_dirs = setting("FFMPEG_SYSTEM_DIRS");
    if (!sys_dirs || !*sys_dirs) sys_dirs = k_sys_dirs;
    const char *bdirs = setting("FFMPEG_DIR");
    for (int pass = 0; pass < 2; pass++) {
        char buf[1024];
        snprintf(buf, sizeof buf, "%s", pass ? (bdirs ? bdirs : "") : sys_dirs);
        for (int i = 0; i < N_BK; i++) {
            if (k_bk[i] == b && b_loaded) continue;   // (in use: one FFmpeg per backend at a time)
            char tmp[1024];
            snprintf(tmp, sizeof tmp, "%s", buf);
            for (char *s = NULL, *d = strtok_r(tmp, ":", &s); d; d = strtok_r(NULL, ":", &s)) {
                if (!has_lib(d, k_bk[i]->major)) continue;
                bk_init(i);
                if (!k_bk[i]->ff_open(pass ? "bundled" : "system", d, w, sizeof w)) { TC_WHY("; %s: %s", d, w); continue; }
                if (k_bk[i]->tc_can(src, target, enc, en, w, sizeof w) == 0) { *opened = true; return k_bk[i]; }
                TC_WHY("; %s %s: %s", pass ? "bundled" : "system", d, w);
                k_bk[i]->ff_close();
                break;   // (one folder per major)
            }
        }
    }
    if (!(k_bk[0] == b && b_loaded) && !(bdirs && *bdirs)) {   // the bundled major through the search path
        bk_init(0);
        if (k_bk[0]->ff_open("bundled", NULL, w, sizeof w)) {
            if (k_bk[0]->tc_can(src, target, enc, en, w, sizeof w) == 0) { *opened = true; return k_bk[0]; }
            TC_WHY("; bundled: %s", w);
            k_bk[0]->ff_close();
        }
    }
#undef TC_WHY
    return NULL;
}

static int tc_cancelled(void *u) { const SyshostMovieTranscode *c = ((TcProg *)u)->c; return c->cancelled && c->cancelled(c->user); }
static void tc_progress(void *u, uint64_t done, uint64_t total) {
    TcProg *p = u;
    (void)total;
    if (p->c->progress) p->c->progress(p->c->user, p->base + done, p->total, p->step);
}

typedef struct { MovieTcEntry *v; int n, cap; } TcMan;
static void man_load(const char *dir, TcMan *m) {
    char p[1100], line[1400];
    snprintf(p, sizeof p, "%s/" MOVIE_TC_MANIFEST, dir);
    FILE *f = fopen(p, "re");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        MovieTcEntry e;
        if (!movie_tc_parse(line, &e)) continue;
        if (m->n == m->cap) {
            int cap = m->cap ? m->cap * 2 : 64;
            MovieTcEntry *v = realloc(m->v, (size_t)cap * sizeof *v);
            if (!v) break;
            m->v = v, m->cap = cap;
        }
        m->v[m->n++] = e;
    }
    fclose(f);
}
static bool man_save(const char *dir, const TcMan *m) {
    char p[1100], q[1100];
    snprintf(p, sizeof p, "%s/" MOVIE_TC_MANIFEST ".tmp", dir);
    snprintf(q, sizeof q, "%s/" MOVIE_TC_MANIFEST, dir);
    FILE *f = fopen(p, "we");
    if (!f) return false;
    for (int i = 0; i < m->n; i++) movie_tc_print(f, &m->v[i]);
    bool ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    return ok && rename(p, q) == 0;
}
static int man_find(const TcMan *m, const char *rel) {
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->v[i].rel, rel)) return i;
    return -1;
}
static bool mkdirs(const char *path) {   // every folder of path (a file path: its last part is not made)
    char b[1100];
    snprintf(b, sizeof b, "%s", path);
    for (char *s = b + 1; (s = strchr(s, '/')); s++) {
        *s = 0;
        if (mkdir(b, 0755) != 0 && errno != EEXIST) return false;
        *s = '/';
    }
    return true;
}

static int tc_main(const SyshostMovieTranscode *c, bool dry, char *why, size_t wn) {
    char dummy[8];
    if (!why || !wn) why = dummy, wn = sizeof dummy;
    why[0] = 0;
    if (!c || c->size < offsetof(SyshostMovieTranscode, log) + sizeof(void *) || !c->romfs_dir || !c->out_dir ||
        !*c->romfs_dir || !*c->out_dir) {
        snprintf(why, wn, "bad arguments");
        return SYSHOST_MOVIE_TC_E_INVALID;
    }
    const char *mode = setting("TRANSCODE");
    if (!mode || !*mode) mode = "auto";
    if (!strcasecmp(mode, "off") || !strcmp(mode, "0")) {
        snprintf(why, wn, "MOVIE_TRANSCODE=off");
        tlog(c, "[movie] transcode: off (MOVIE_TRANSCODE=%s)", mode);
        return 0;
    }
    // the runtime's FFmpeg choice (made here when no movie call or loop made it yet; forgotten again after)
    pthread_mutex_lock(&g_lock);
    if (!g_have_host) {
        memset(&H, 0, sizeof H);
        H.size = sizeof H;
        g_have_host = true;
        for (int i = 0; i < N_BK; i++)
            if (i == 0 || g_inited[i]) k_bk[i]->init(&H), g_inited[i] = true;
    }
    bool chose = !__atomic_load_n(&g_sel, __ATOMIC_ACQUIRE) && !g_loops;
    pthread_mutex_unlock(&g_lock);
    const SyshostMovieBackend *b = chosen();
    pthread_mutex_lock(&g_lock);
    bool loaded = g_loaded;
    pthread_mutex_unlock(&g_lock);
    int rc = 0;
    TcScan S = {.c = c, .b = b};
    TcMan M = {0};
    if (!loaded) {
        snprintf(why, wn, "no FFmpeg");
        tlog(c, "[movie] transcode: no FFmpeg loaded: nothing to do (movies are not played either)");
        rc = SYSHOST_MOVIE_TC_E_FFMPEG;
        goto out;
    }
    char hw_h[160], hw_v[160], sk[400];
    b->hw_usable("h264", hw_h, sizeof hw_h, sk, sizeof sk);
    b->hw_usable("vp9", hw_v, sizeof hw_v, sk, sizeof sk);
    tlog(c, "[movie] transcode: %s: hardware decode h264 %s, vp9 %s (MOVIE_TRANSCODE=%s)", b->ff_origin(),
         hw_h[0] ? hw_h : "none", hw_v[0] ? hw_v : "none", mode);
    if (!hw_h[0])
        tlog(c, "[movie] transcode: note: no H.264 hardware decode here; on Fedora, RPM Fusion's mesa-va-drivers-freeworld "
                "(AMD) or intel-media-driver (Intel) restore it with no transcode");
    if (strcasecmp(mode, "vp9") && strcasecmp(mode, "h264") && !!hw_h[0] == !!hw_v[0]) {
        snprintf(why, wn, "both codecs %s hardware decode here", hw_h[0] ? "have" : "lack");
        tlog(c, "[movie] transcode: nothing to do: %s", why);
        goto out;
    }
    const char *ex = setting("TRANSCODE_EXT");
    snprintf(S.exts, sizeof S.exts, "%s", ex && *ex ? ex : "mp4,webm,mkv,mov,m4v");
    tc_scan(&S, "", 0);
    man_load(c->out_dir, &M);
    // the movies still to do: a target here, and no cached copy for this original yet
    int todo = 0, cached = 0;
    uint64_t total = 0;
    for (int i = 0; i < S.n; i++) {
        TcFile *f = &S.v[i];
        const char *tg = tc_target(mode, f->src, hw_h[0] != 0, hw_v[0] != 0);
        if (!tg) { f->src[0] = 0; continue; }
        char p[1100], q[1100];
        snprintf(p, sizeof p, "%s/%s", c->romfs_dir, f->rel);
        uint64_t size = 0, key = 0;
        int k = man_find(&M, f->rel);
        struct stat st;
        if (k >= 0 && movie_tc_file_key(p, &size, &key) && M.v[k].size == size && M.v[k].key == key &&
            !strcmp(M.v[k].dst, tg) && (snprintf(q, sizeof q, "%s/%s", c->out_dir, M.v[k].file), stat(q, &st) == 0)) {
            f->src[0] = 0, cached++;
            continue;
        }
        todo++, total += f->dur;
    }
    tlog(c, "[movie] transcode: %d movies in the romfs, %d to transcode, %d cached", S.n, todo, cached);
    rc = todo;
    if (!todo) goto out;
    // which FFmpeg transcodes, per (source, target) pair
    int done = 0;
    TcProg P = {.c = c, .total = total};
    for (int i = 0; i < S.n && rc >= 0; i++) {
        if (!S.v[i].src[0]) continue;
        const char *src_c = S.v[i].src, *tg = tc_target(mode, src_c, hw_h[0] != 0, hw_v[0] != 0);
        char enc[64], w[600];
        bool opened;
        const SyshostMovieBackend *tb = tc_tool(b, loaded, src_c, tg, enc, sizeof enc, &opened, w, sizeof w);
        if (!tb) {
            snprintf(why, wn, "no FFmpeg here transcodes %s to %s (%s)", src_c, tg, w);
            tlog(c, "[movie] transcode: %s", why);
            rc = SYSHOST_MOVIE_TC_E_NOTOOL;
            break;
        }
        tlog(c, "[movie] transcode: %s -> %s with %s (%s)", src_c, tg, enc, tb->ff_origin());
        char src_save[16];
        snprintf(src_save, sizeof src_save, "%s", src_c);
        for (int j = i; j < S.n && rc >= 0; j++) {   // every movie of this pair
            TcFile *f = &S.v[j];
            if (!f->src[0] || strcmp(f->src, src_save)) continue;
            f->src[0] = 0;
            if (dry) continue;
            char p[1100], q[1100];
            snprintf(p, sizeof p, "%s/%s", c->romfs_dir, f->rel);
            snprintf(q, sizeof q, "%s/%s", c->out_dir, f->rel);
            MovieTcEntry e = {0};
            if (!movie_tc_file_key(p, &e.size, &e.key) || !mkdirs(q)) {
                snprintf(why, wn, "%s: cannot read it or make %s", f->rel, q);
                rc = SYSHOST_MOVIE_TC_E_FAILED;
                break;
            }
            P.step = f->rel;
            MovieTcIo io = {&P, tc_cancelled, tc_progress};
            uint64_t t0 = (uint64_t)time(NULL), frames = 0;
            if (tb->tc_file(p, q, enc, &io, &frames, w, sizeof w) != 0) {
                bool cancel = tc_cancelled(&P);
                snprintf(why, wn, "%s: %s", f->rel, w);
                tlog(c, "[movie] transcode: %s failed: %s", f->rel, w);
                rc = cancel ? SYSHOST_MOVIE_TC_E_CANCELLED : SYSHOST_MOVIE_TC_E_FAILED;
                break;
            }
            struct stat a = {0}, z = {0};
            stat(p, &a), stat(q, &z);
            tlog(c, "[movie] transcode: %s %s -> %s, %llu frames, %lld -> %lld bytes, %llu s", f->rel, src_save, tg,
                 (unsigned long long)frames, (long long)a.st_size, (long long)z.st_size,
                 (unsigned long long)((uint64_t)time(NULL) - t0));
            snprintf(e.rel, sizeof e.rel, "%s", f->rel);
            snprintf(e.file, sizeof e.file, "%s", f->rel);
            snprintf(e.src, sizeof e.src, "%s", src_save);
            snprintf(e.dst, sizeof e.dst, "%s", tg);
            e.frames = frames;
            int k = man_find(&M, f->rel);
            if (k < 0 && M.n == M.cap) {
                int cap = M.cap ? M.cap * 2 : 64;
                MovieTcEntry *v = realloc(M.v, (size_t)cap * sizeof *v);
                if (v) M.v = v, M.cap = cap;
            }
            if (k < 0 && M.n < M.cap) k = M.n++;
            if (k < 0 || !man_save(c->out_dir, (M.v[k] = e, &M))) {
                snprintf(why, wn, "cannot write %s/" MOVIE_TC_MANIFEST, c->out_dir);
                rc = SYSHOST_MOVIE_TC_E_FAILED;
                break;
            }
            P.base += f->dur;
            done++;
        }
        if (opened) tb->ff_close();
        if (rc >= 0 && !dry) rc = done;
    }
    if (rc >= 0 && dry) rc = todo;
    if (rc >= 0 && !dry) tlog(c, "[movie] transcode: done, %d movies", done);
out:
    free(S.v);
    free(M.v);
    if (chose) {   // (the game's first movie chooses again with its own host)
        pthread_mutex_lock(&g_lock);
        bool forget = !g_loops;
        pthread_mutex_unlock(&g_lock);
        if (forget) syshost_movie__select_reset();
    }
    return rc;
}
int syshost_movie_transcode_plan(const SyshostMovieTranscode *t, char *why, size_t n) { return tc_main(t, true, why, n); }
int syshost_movie_transcode_run(const SyshostMovieTranscode *t, char *why, size_t n) { return tc_main(t, false, why, n); }
// the setup binder's cache folder: every backend gets it (the backend is chosen later, at the first movie)
void syshost_movie_transcode_use(const char *dir) {
    for (int i = 0; i < N_BK; i++) k_bk[i]->tc_use(dir);
}
