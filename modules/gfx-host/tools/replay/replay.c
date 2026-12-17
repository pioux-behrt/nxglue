// tools/replay/replay.c: gfxhost_replay, replays an gfx-host frame capture (docs/CAPTURE.md) through the library onto an
// offscreen window (SDL's offscreen video driver; lavapipe or any Vulkan device) and compares the presented images
// of the captured frames with the live run's digests or a golden file. No game is needed: the capture holds the NVN
// calls and the guest memory they read.
//
//   gfxhost_replay <file.nvcap> [options]
//     --golden FILE         compare with FILE's digests (default: the live digests in the capture)
//     --write-golden FILE   also write the replayed digests to FILE (frames with no reference digest then pass)
//     --tolerant            real-GPU mode: block means / dHash within the limits below count as a match
//     --max-block N --max-mean X --max-hamming N   (defaults 8, 1.5, 4)
//     --png DIR             save the replayed frames as PNG (DIR/frame_<n>.png)
//     --result FILE         write key<TAB>value lines (capture, game, result, mode, commit; tools/capture/capidx.py)
//     --setting K=V         a library setting for the replay (repeatable; on top of the determinism defaults)
//     --quiet               the library's log off (stderr to /dev/null; the results are on stdout)
// Exit status: 0 every compared frame matches, 1 a frame differs (or is missing), 2 the capture cannot be replayed
// by this build (format version, layout fingerprint, an entry point it doesn't have, a region it can't place).
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <SDL3/SDL.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
#include "capture/capfmt.h"
#include "capture/capture.h"

#ifndef GFXHOST_GIT_COMMIT
#define GFXHOST_GIT_COMMIT "unknown"
#endif

extern volatile int null_port_quit;
int null_port_run(void);

#define RFAIL(...) do { printf("gfxhost_replay: unreplayable: " __VA_ARGS__); putchar('\n'); result_write("unreplayable"); exit_status = 2; exit(2); } while (0)

typedef struct { uint32_t tag; uint32_t len; uint8_t *p; } Rec;
static Rec *recs; static size_t nrecs, crecs, cur;
static CapBlobs *blobs;
static char **names; static uint32_t nnames;
static GfxhostProc *procs;
static char game[128] = "unknown", capname[256] = "", cap_commit[64] = "";
static uint64_t first, last;
static CapPres *live; static uint8_t *live_have;
static CapDigest *got; static uint8_t *got_have;
static GfxhostInstance *inst;
static const char *result_path, *cap_path;
static int quiet, tolerant;
static CapTolerance tol = {8, 1.5, 4};
static char *settings[64][2]; static int nsettings;  // (the replay's own, then the capture's, then the defaults)
static int32_t options[8];
static uint64_t ret_mismatch, calls_done, guard_kept, anon_pages, anon_clash;

static void result_write(const char *res) {
    if (!result_path) return;
    FILE *f = fopen(result_path, "w");
    if (!f) return;
    fprintf(f, "capture\t%s\ngame\t%s\nresult\t%s\nmode\t%s\ncommit\t%s\ncapture_commit\t%s\n", capname, game, res,
            tolerant ? "tolerant" : "exact", GFXHOST_GIT_COMMIT, cap_commit);
    fclose(f);
}

// ---- settings: the determinism defaults a replay needs (single-threaded, synchronous shaders, no render scale)
static const char *const defaults[][2] = {
    {"NXGLUE_DEBUG_FEATURE:scale", "0"}, {"NXGLUE_DEBUG_FEATURE:render_thread", "0"}, {"NXGLUE_DEBUG_FEATURE:sync_shaders", "1"},
    {"NXGLUE_DEBUG_TEST:sync_submit", "1"}, {"NXGLUE_DEBUG_TEST:replay_hidden", "1"}, {"NXGLUE_DEBUG_TEST:replay_window", "1280x720"},
};
static void set_setting(const char *k, const char *v, bool override) {
    for (int i = 0; i < nsettings; i++)
        if (!strcmp(settings[i][0], k)) { if (override) { free(settings[i][1]); settings[i][1] = strdup(v); } return; }
    if (nsettings < 64) settings[nsettings][0] = strdup(k), settings[nsettings][1] = strdup(v), nsettings++;
}
static const char *h_setting(void *hc, const char *k) {
    (void)hc;
    if (!strncmp(k, "GFXHOST_CAPTURE", 13)) return NULL;  // (never capture the replay itself)
    for (int i = 0; i < nsettings; i++)
        if (!strcmp(settings[i][0], k)) return settings[i][1];
    return nxglue_getenv(k);
}
static void h_log(void *hc, int level, const char *m) { (void)hc; if (!quiet || level == 0) fputs(m, stderr); }
static int32_t h_option(void *hc, uint32_t id) { (void)hc; return id < 8 ? options[id] : 0; }

// ---- guest memory: the regions at their guest addresses; pages outside them placed on demand (64 KiB chunks)
typedef struct { uint64_t lo, hi; } Span;
static Span regions[32]; static int nregions;
static uint64_t heap_committed;  // (the heap's size in use when the capture started: the core imports that much for shaders)
static uint64_t h_heap_size(void *hc) { (void)hc; return heap_committed; }
// (the core ends the process from its exit handler, after the GPU is idle: with the replayer's status, not 0)
static volatile int exit_status;
static void h_terminate(void *hc) { (void)hc; fflush(stdout); fflush(stderr); _Exit(exit_status); }
static Span *anon; static size_t nanon, canon;
static bool mapped(uint64_t a) {
    for (int i = 0; i < nregions; i++) if (a >= regions[i].lo && a < regions[i].hi) return true;
    for (size_t i = 0; i < nanon; i++) if (a >= anon[i].lo && a < anon[i].hi) return true;
    return false;
}
static bool ensure(uint64_t a) {
    if (mapped(a)) return true;
    uint64_t lo = a & ~0xffffull;
    void *p = mmap((void *)(uintptr_t)lo, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void *)(uintptr_t)lo) {
        if (p != MAP_FAILED) munmap(p, 0x10000);
        anon_clash++;
        return false;
    }
    if (nanon == canon) anon = realloc(anon, (canon = canon ? canon * 2 : 64) * sizeof *anon);
    anon[nanon++] = (Span){lo, lo + 0x10000};
    anon_pages += 16;
    return true;
}
// object headers (x0 of every *Initialize): the library keeps its own pointer at +0; a recorded page holding one
// carries the capture process's pointer, so those 8 bytes keep what this process has there
static uint64_t *guard; static size_t nguard, cguard;
static void guard_add(uint64_t a) {
    size_t lo = 0, hi = nguard;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (guard[mid] < a) lo = mid + 1; else hi = mid; }
    if (lo < nguard && guard[lo] == a) return;
    if (nguard == cguard) guard = realloc(guard, (cguard = cguard ? cguard * 2 : 256) * sizeof *guard);
    memmove(guard + lo + 1, guard + lo, (nguard - lo) * sizeof *guard);
    guard[lo] = a;
    nguard++;
}
static void apply_memw(const CapMemw *m) {
    uint64_t n;
    const uint8_t *src = gfxhost__capb_get(blobs, &m->hash, &n);
    if (!src || n != m->len) RFAIL("a memory write names a blob the capture doesn't hold (truncated file?)");
    for (uint64_t p = m->addr & ~0xfffull; p < m->addr + m->len; p += 0x1000)
        if (!ensure(p)) return;  // (counted: a page this process holds itself)
    // the guarded slots inside, as this process has them
    size_t lo = 0, hi = nguard;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (guard[mid] + 8 <= m->addr) lo = mid + 1; else hi = mid; }
    uint64_t keep[64], at[64];
    int nk = 0;
    for (size_t i = lo; i < nguard && guard[i] < m->addr + m->len && nk < 64; i++)
        if (guard[i] >= m->addr && guard[i] + 8 <= m->addr + m->len) { at[nk] = guard[i]; memcpy(&keep[nk], (void *)(uintptr_t)guard[i], 8); nk++; }
    memcpy((void *)(uintptr_t)m->addr, src, m->len);
    for (int k = 0; k < nk; k++)
        if (memcmp((void *)(uintptr_t)at[k], &keep[k], 8)) { memcpy((void *)(uintptr_t)at[k], &keep[k], 8); guard_kept++; }
}

// ---- the record stream
static uint64_t *rets; static uint8_t *ret_known; static uint64_t nret;
static void note_ret(uint64_t seq, uint64_t x0) {
    if (seq >= nret) {
        uint64_t n = nret ? nret : 4096;
        while (n <= seq) n *= 2;
        rets = realloc(rets, n * sizeof *rets);
        ret_known = realloc(ret_known, n);
        memset(ret_known + nret, 0, n - nret);
        nret = n;
    }
    rets[seq] = x0, ret_known[seq] = 1;
}
static uint64_t run(int depth);
static void do_call(const CapCall *cc, const uint8_t *stack) {
    if (cc->proc >= nnames || !procs[cc->proc]) RFAIL("call to entry point %u, which this build doesn't have", cc->proc);
    uint64_t x[31] = {0};
    uint8_t v[CAP_NV * 16], stk[CAP_STACK_MAX + 64] = {0};
    memcpy(x, cc->x, sizeof cc->x);
    memcpy(v, cc->v, sizeof v);
    memcpy(stk, stack, cc->stack_len < CAP_STACK_MAX ? cc->stack_len : CAP_STACK_MAX);
    GfxhostArgs a = {.size = sizeof a, .x = x, .v = v, .stack = cc->stack_len ? stk : NULL, .inst = inst};
    const char *nm = names[cc->proc];
    size_t l = strlen(nm);
    bool init = l > 10 && !strcmp(nm + l - 10, "Initialize") && !strstr(nm, "Builder");
    procs[cc->proc](&a);
    if (init && x[0]) guard_add(cc->x[0]);
    if (!strcmp(nm, "nvnSyncInitializeFromFencedGLSync") && x[0]) guard_add(cc->x[0]);
    note_ret(cc->seq, x[0]);
    calls_done++;
}
// run records until the end (depth 0) or until the GRET that ends a guest call (depth > 0); returns its x0
static uint64_t run(int depth) {
    while (cur < nrecs) {
        Rec *r = &recs[cur++];
        switch (r->tag) {
        case CAP_MEMW: apply_memw((const CapMemw *)r->p); break;
        case CAP_CALL: do_call((const CapCall *)r->p, r->p + sizeof(CapCall)); break;
        case CAP_RETV: {
            const CapRetv *rv = (const CapRetv *)r->p;
            if (rv->seq < nret && ret_known[rv->seq] && rets[rv->seq] != rv->x0 && ret_mismatch++ < 5)
                fprintf(stderr, "gfxhost_replay: call %llu returned %#llx, the live run %#llx\n", (unsigned long long)rv->seq,
                        (unsigned long long)rets[rv->seq], (unsigned long long)rv->x0);
            break;
        }
        case CAP_GCAL: run(depth + 1); break;  // (the guest code's own NVN calls; returns at its GRET)
        case CAP_GRET: if (depth) return ((const CapGret *)r->p)->x0; break;
        default: break;
        }
    }
    return 0;
}
// the library calling guest code: the calls it made in the live run follow in the stream
static uint64_t h_call_guest(void *hc, void *gc, uint64_t addr, const uint64_t *args, uint32_t n) {
    (void)hc, (void)gc, (void)addr, (void)args, (void)n;
    if (cur < nrecs && recs[cur].tag == CAP_GCAL) cur++;
    return run(1);
}

static void on_image(void *u, uint64_t index, uint32_t fmt, const uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)u, (void)fmt;
    if (index < first || index > last) return;
    gfxhost__cap_digest(rgba, w, h, &got[index - first]);
    got_have[index - first] = 1;
    const char *dir = u;
    if (dir) {
        char path[1024];
        snprintf(path, sizeof path, "%s/frame_%05llu.png", dir, (unsigned long long)index);
        SDL_Surface *s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_ABGR8888, (void *)rgba, (int)w * 4);
        if (!s || !SDL_SavePNG(s, path)) fprintf(stderr, "gfxhost_replay: %s: %s\n", path, SDL_GetError());
        SDL_DestroySurface(s);
    }
}

static void *player(void *u) {
    (void)u;
    run(0);
    GfxhostProc fin = gfxhost_proc(inst, "nvnQueueFinish");
    (void)fin;  // (the presents ran synchronously: NXGLUE_DEBUG_FEATURE=render_thread=0)
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *kv(const char *text, const char *key, char *out, size_t n) {  // first "key\tvalue" line
    size_t kl = strlen(key);
    for (const char *p = text; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
        if (!strncmp(p, key, kl) && p[kl] == '\t') {
            const char *e = strchr(p + kl + 1, '\n');
            size_t l = e ? (size_t)(e - (p + kl + 1)) : strlen(p + kl + 1);
            if (l >= n) l = n - 1;
            memcpy(out, p + kl + 1, l);
            out[l] = 0;
            return out;
        }
    return NULL;
}

static void load(const char *path, char *layt, size_t nl) {
    char err[512];
    CapReader *r = gfxhost__capr_open(path, err, sizeof err);
    if (!r) RFAIL("%s", err);
    blobs = gfxhost__capb_new();
    CapChunk c;
    int k;
    while ((k = gfxhost__capr_next(r, &c)) == 1) {
        switch (c.tag) {
        case CAP_HEAD: {
            char v[256];
            if (kv((char *)c.data, "game", v, sizeof v)) snprintf(game, sizeof game, "%s", v);
            if (kv((char *)c.data, "name", v, sizeof v)) snprintf(capname, sizeof capname, "%s", v);
            if (kv((char *)c.data, "commit", v, sizeof v)) snprintf(cap_commit, sizeof cap_commit, "%s", v);
            unsigned long long a, b;
            if (kv((char *)c.data, "frames", v, sizeof v) && sscanf(v, "%llu..%llu", &a, &b) == 2) first = a, last = b;
            for (const char *p = (char *)c.data; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
                char line[256];
                const char *e = strchr(p, '\n');
                size_t l = e ? (size_t)(e - p) : strlen(p);
                if (l >= sizeof line) continue;
                memcpy(line, p, l), line[l] = 0;
                if (!strncmp(line, "setting\t", 8) && strchr(line + 8, '=')) {
                    char *eq = strchr(line + 8, '=');
                    *eq = 0;
                    if (strcmp(line + 8, "NXGLUE_DEBUG_FEATURE:render_thread") && strcmp(line + 8, "NXGLUE_DEBUG_TEST:sync_submit"))
                        set_setting(line + 8, eq + 1, false);  // (the live run's window size, scale; not its threading)
                }
                unsigned o; int ov;
                if (sscanf(line, "option\t%u=%d", &o, &ov) == 2 && o < 8) options[o] = ov;
            }
            break;
        }
        case CAP_LAYT: snprintf(layt, nl, "%s", (char *)c.data); break;
        case CAP_NAME: {
            uint32_t n;
            memcpy(&n, c.data, 4);
            names = calloc(n, sizeof *names);
            const char *p = (const char *)c.data + 4, *e = (const char *)c.data + c.len;
            for (uint32_t i = 0; i < n && p < e; i++) { names[i] = strdup(p); p += strlen(p) + 1; }
            nnames = n;
            break;
        }
        case CAP_REGN: {
            const CapRegion *g = (const CapRegion *)c.data;
            void *p = mmap((void *)(uintptr_t)g->guest_base, g->reserved_len, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
            if (p != (void *)(uintptr_t)g->guest_base)
                RFAIL("cannot place guest region %u at %#llx (+%#llx): %s", g->id, (unsigned long long)g->guest_base,
                      (unsigned long long)g->reserved_len, strerror(errno));
            if (nregions < 32) regions[nregions++] = (Span){g->guest_base, g->guest_base + g->reserved_len};
            if (g->kind == GFXHOST_MEM_HEAP) heap_committed = g->committed_len;
            break;
        }
        case CAP_BLOB: gfxhost__capb_put(blobs, (const CapHash *)c.data, c.data + 16, c.len - 16); break;
        case CAP_PRES: {
            const CapPres *p = (const CapPres *)c.data;
            if (live && p->frame >= first && p->frame <= last) live[p->frame - first] = *p, live_have[p->frame - first] = 1;
            break;
        }
        case CAP_MEMW: case CAP_CALL: case CAP_RETV: case CAP_GCAL: case CAP_GRET: case CAP_FRAM: {
            if (nrecs == crecs) recs = realloc(recs, (crecs = crecs ? crecs * 2 : 4096) * sizeof *recs);
            uint8_t *p = malloc(c.len);
            memcpy(p, c.data, c.len);
            recs[nrecs++] = (Rec){c.tag, (uint32_t)c.len, p};
            break;
        }
        default: break;
        }
        if (c.tag == CAP_HEAD && !live) {
            live = calloc(last - first + 1, sizeof *live), live_have = calloc(last - first + 1, 1);
            got = calloc(last - first + 1, sizeof *got), got_have = calloc(last - first + 1, 1);
        }
    }
    if (k < 0) RFAIL("%s: truncated or corrupt", path);
    gfxhost__capr_close(r);
    if (!names) RFAIL("%s: no entry point table", path);
}

int main(int argc, char **argv) {
    const char *golden = NULL, *write_golden = NULL, *png = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--golden") && i + 1 < argc) golden = argv[++i];
        else if (!strcmp(a, "--write-golden") && i + 1 < argc) write_golden = argv[++i];
        else if (!strcmp(a, "--tolerant")) tolerant = 1;
        else if (!strcmp(a, "--max-block") && i + 1 < argc) tol.max_block = atoi(argv[++i]);
        else if (!strcmp(a, "--max-mean") && i + 1 < argc) tol.max_mean = atof(argv[++i]);
        else if (!strcmp(a, "--max-hamming") && i + 1 < argc) tol.max_hamming = atoi(argv[++i]);
        else if (!strcmp(a, "--png") && i + 1 < argc) png = argv[++i];
        else if (!strcmp(a, "--result") && i + 1 < argc) result_path = argv[++i];
        else if (!strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "--setting") && i + 1 < argc) {
            char *kvp = strdup(argv[++i]), *eq = strchr(kvp, '=');
            if (!eq) { fprintf(stderr, "--setting K=V\n"); return 2; }
            *eq = 0;
            set_setting(kvp, eq + 1, true);
        } else if (a[0] != '-' && !cap_path) cap_path = a;
        else { fprintf(stderr, "usage: gfxhost_replay <file.nvcap> [--golden F] [--write-golden F] [--tolerant] [--png DIR] [--result F] [--setting K=V] [--quiet]\n"); return 2; }
    }
    if (!cap_path) { fprintf(stderr, "gfxhost_replay: no capture given\n"); return 2; }
    char layt[1024] = "";
    load(cap_path, layt, sizeof layt);
    for (size_t i = 0; i < sizeof defaults / sizeof *defaults; i++) set_setting(defaults[i][0], defaults[i][1], false);
    setenv("SDL_VIDEODRIVER", getenv("SDL_VIDEODRIVER") ? getenv("SDL_VIDEODRIVER") : "offscreen", 1);
    // the layout fingerprint: the call view must be the same (CapCall's register counts, the page size)
    char want[128], have[128];
    snprintf(want, sizeof want, "nx=%d nv=%d vbytes=16 stack=%d", CAP_NX, CAP_NV, CAP_STACK_MAX);
    if (!kv(layt, "args", have, sizeof have) || strcmp(have, want)) RFAIL("layout fingerprint: args \"%s\", this build \"%s\"", kv(layt, "args", have, sizeof have) ? have : "?", want);
    if (!kv(layt, "page", have, sizeof have) || atoi(have) != 4096) RFAIL("layout fingerprint: page %s", have);

    if (quiet) {  // (the core logs to stderr directly, not only through the host's log)
        fflush(stderr);
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) dup2(fd, 2), close(fd);
    }
    GfxhostHost h = {.size = sizeof h, .setting = h_setting, .log = h_log, .option = h_option, .call_guest = h_call_guest,
                   .heap_size = h_heap_size, .terminate = h_terminate};
    GfxhostGuestRegion rg[32];
    for (int i = 0; i < nregions; i++)
        rg[i] = (GfxhostGuestRegion){.size = sizeof *rg, .id = (uint32_t)i + 1, .kind = i ? GFXHOST_MEM_OTHER : GFXHOST_MEM_HEAP,
                                   .guest_base = regions[i].lo, .reserved_len = regions[i].hi - regions[i].lo,
                                   .committed_len = regions[i].hi - regions[i].lo, .host_base = (void *)(uintptr_t)regions[i].lo};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = (uint32_t)nregions, .regions = rg});
    if (!inst) RFAIL("gfxhost_create failed");
    procs = calloc(nnames, sizeof *procs);
    for (uint32_t i = 0; i < nnames; i++) procs[i] = gfxhost_proc(inst, names[i]);  // (missing: refused at its first call)
    for (size_t i = 0; i < nrecs; i++)
        if (recs[i].tag == CAP_CALL) {
            uint32_t p = ((const CapCall *)recs[i].p)->proc;
            if (p >= nnames || !procs[p]) RFAIL("the capture calls %s, which this build doesn't have", p < nnames ? names[p] : "?");
        }
    gfxhost__cap_image_sink(on_image, (void *)png, first, last);
    if (!quiet) fprintf(stderr, "gfxhost_replay: %s (%s): %zu records, frames %llu..%llu\n", cap_path, game, nrecs,
                        (unsigned long long)first, (unsigned long long)last);
    pthread_t t;
    pthread_create(&t, NULL, player, NULL);
    null_port_run();
    pthread_join(t, NULL);

    // compare
    CapDigest *ref = NULL;
    uint8_t *ref_have = NULL;
    const char *against = "live";
    if (golden) {
        against = "golden";
        ref = calloc(last - first + 1, sizeof *ref), ref_have = calloc(last - first + 1, 1);
        FILE *g = fopen(golden, "r");
        if (!g) RFAIL("cannot read golden %s", golden);
        char line[4096];
        while (fgets(line, sizeof line, g)) {
            uint64_t fr;
            CapDigest d;
            if (line[0] == '#' || !gfxhost__cap_digest_parse(line, &fr, &d)) continue;
            if (fr >= first && fr <= last) ref[fr - first] = d, ref_have[fr - first] = 1;
        }
        fclose(g);
    } else {
        ref = calloc(last - first + 1, sizeof *ref), ref_have = live_have;
        for (uint64_t f = first; f <= last; f++) ref[f - first] = live[f - first].d;
    }
    FILE *wg = write_golden ? fopen(write_golden, "w") : NULL;
    if (wg) fprintf(wg, "# gfx-host replay digests (docs/CAPTURE.md \"Digest\"): %s, commit %s\n", capname, GFXHOST_GIT_COMMIT);
    int bad = 0;
    for (uint64_t f = first; f <= last; f++) {
        if (!got_have[f - first]) { printf("frame %llu: no image replayed\n", (unsigned long long)f); bad++; continue; }
        char ex[33];
        gfxhost__cap_hash_hex(&got[f - first].exact, ex);
        if (wg) gfxhost__cap_digest_line(wg, f, &got[f - first]);
        if (!ref_have[f - first]) {  // (nothing to compare with: an error unless the point is writing a golden)
            printf("frame %llu %ux%u exact=%s: %s\n", (unsigned long long)f, got[f - first].w, got[f - first].h, ex,
                   write_golden ? "written" : "no reference digest to compare with");
            bad += !write_golden;
            continue;
        }
        CapCompare cmp = gfxhost__cap_digest_compare(&got[f - first], &ref[f - first]);
        bool ok = gfxhost__cap_digest_within(&cmp, tolerant ? &tol : NULL);
        printf("frame %llu %ux%u exact=%s %s vs %s (max block %d, mean %.2f, dhash %d bits)\n", (unsigned long long)f,
               got[f - first].w, got[f - first].h, ex, cmp.exact ? "MATCH" : ok ? "match (tolerant)" : "DIFF", against,
               cmp.max_block, cmp.mean, cmp.hamming);
        bad += !ok;
    }
    if (wg) fclose(wg);
    printf("gfxhost_replay: %s: %llu calls, %llu return values differed, %llu object headers kept, %llu anonymous pages%s; %s\n",
           capname, (unsigned long long)calls_done, (unsigned long long)ret_mismatch, (unsigned long long)guard_kept,
           (unsigned long long)anon_pages, anon_clash ? " (some pages clashed with this process)" : "",
           bad ? "FAIL" : "PASS");
    result_write(bad ? "fail" : "pass");
    exit_status = bad ? 1 : 0;
    return exit_status;
}
