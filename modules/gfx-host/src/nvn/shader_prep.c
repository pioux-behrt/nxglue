// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/shader_prep.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Shader variant records, the recorder and first-visit counts (see shader_prep.h).
#include <dirent.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "agl_archive.h"
#include "zstd_dec.h"
#include "nvn.h"
#include "hud_sys.h"
#include "shader_prep.h"
#include "shader_guard.h"
#include "host.h"
#include "toast.h"

uint64_t shader_code_hash(const uint8_t *code, size_t n) {  // FNV-1a, 64-bit
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) { h ^= code[i]; h *= 0x100000001B3ull; }
    return h;
}

_Atomic uint64_t gfxhost__stage_hash_n, gfxhost__stage_hash_bytes;  // (NXGLUE_DEBUG_LOG=prof) full stage hashes taken, bytes hashed
uint64_t shader_stage_hash(const struct NvnShaderStage *s) {
    if (!s->code_addr || !s->const_offset) return 0;
    size_t n = (size_t)s->const_offset + s->const_size;
    atomic_fetch_add_explicit(&gfxhost__stage_hash_n, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&gfxhost__stage_hash_bytes, n, memory_order_relaxed);
    return shader_code_hash((const uint8_t *)(uintptr_t)s->code_addr, n);
}

// ------------------------------------------------------------------ stale-program detector (shader_prep.h)
static uint32_t fp_len(const struct NvnShaderStage *s) { return s->const_offset ? s->const_offset + s->const_size : 0; }

static void fp_sample(const struct NvnShaderStage *s, uint32_t len, uint32_t w[4]) {
    const uint32_t *code = (const uint32_t *)(uintptr_t)s->code_addr;
    uint32_t n = len / 4;  // (len >= 4: checked by the caller)
    w[0] = code[n > 0x20 ? 0x20 : 0];  // the first instruction word (after the NVN header and the program header)
    w[1] = code[n / 3];
    w[2] = code[2 * (n / 3)];
    w[3] = code[n - 1];                // the last word of the constants
}

bool shader_fp_check(ShaderFp *fp, const struct NvnShaderStage *s, const char *stage) {
    if (fp->state == 2) return true;
    uint32_t len = fp_len(s), w[4];
    if (fp->state == 0) {
        if (!s->code_addr || len < 4) { fp->state = 2; return true; }
        fp->hash = shader_stage_hash(s);
        fp->len = len;
        fp_sample(s, len, fp->w);
        fp->state = 1;
        return true;
    }
    if (len == fp->len && s->code_addr) {
        fp_sample(s, len, w);
        if (!memcmp(w, fp->w, sizeof w)) return true;
    }
    if (!fp->told) {  // (once per fingerprint; it keeps checking: the old code may come back)
        fp->told = 1;
        static _Atomic int logged;
        if (atomic_fetch_add(&logged, 1) < 16)
            LOG("[shader] stale program: code %" PRIx64 " was %016" PRIx64 " now %016" PRIx64 " (stage %s, %#x -> %#x bytes)\n",
                s->code_addr, fp->hash, s->code_addr && len ? shader_stage_hash(s) : 0, stage, fp->len, len);
    }
    return false;
}

uint8_t shader_topo_class(uint32_t mode) { return mode == 0 ? 0 : mode == 1 || mode == 3 ? 1 : 2; }

// ------------------------------------------------------------------ text form
// G vs=<hash> fs=<hash> f=<flags> a=<attrib,...> s=<stride/divisor,...> c=<format[:view],...> d=<depth> n=<samples>
//   m=<channel mask> b=<blend enables> B=<blend state of each target, 16 hex digits,...> k=<a2c> t=<topology> p=<fill>
// C cs=<hash> l=<x,y,z>
void shader_rec_format(const ShaderRec *r, char *out, size_t n) {
    size_t o = 0;
#define PUT(...) do { if (o < n) o += (size_t)snprintf(out + o, n - o, __VA_ARGS__); } while (0)
    if (r->kind == 'C') {
        PUT("C cs=%016" PRIx64 " l=%u,%u,%u", r->vs, r->local[0], r->local[1], r->local[2]);
        return;
    }
    PUT("G vs=%016" PRIx64 " fs=%016" PRIx64 " f=%x a=", r->vs, r->fs, r->flags);
    for (int i = 0; i < r->nattrib; i++) PUT("%s%x", i ? "," : "", r->attrib[i]);
    PUT(" s=");
    for (int i = 0; i < r->nstream; i++) PUT("%s%x/%x", i ? "," : "", r->stream[i][0], r->stream[i][1]);
    PUT(" c=");
    for (int i = 0; i < r->ncolor; i++) {
        PUT("%s%x", i ? "," : "", r->color[i]);
        if (r->cview[i]) PUT(":%x", r->cview[i]);
    }
    PUT(" d=%x n=%u m=%x b=%x B=", r->depth, r->samples, r->channel_mask, r->blend_on);
    bool first = true;
    for (int i = 0; i < 8; i++) {
        if (!((r->blend_on >> i) & 1)) continue;
        PUT("%s", first ? "" : ",");
        first = false;
        for (int k = 0; k < 8; k++) PUT("%02x", r->blend[i][k]);
    }
    PUT(" k=%u t=%u p=%u", r->a2c, r->topo, r->poly_fill);
#undef PUT
}

static const char *field(const char *line, const char *name) {  // value after " name=" (or at the start)
    size_t l = strlen(name);
    for (const char *p = line; (p = strstr(p, name)); p++)
        if ((p == line || p[-1] == ' ') && p[l] == '=') return p + l + 1;
    return NULL;
}

static int hex_list(const char *p, uint32_t *out, int max) {  // "a,b,c" (hex) up to a space / the end
    int n = 0;
    while (p && *p && *p != ' ' && *p != '\n' && *p != '\r' && n < max) {
        char *e;
        out[n++] = (uint32_t)strtoul(p, &e, 16);
        if (e == p) return -1;
        p = *e == ',' ? e + 1 : e;
    }
    return n;
}

bool shader_rec_parse(const char *line, ShaderRec *r) {
    memset(r, 0, sizeof *r);
    while (*line == ' ' || *line == '\t') line++;
    if (line[0] != 'G' && line[0] != 'C') return false;
    r->kind = line[0];
    const char *v;
    if (r->kind == 'C') {
        if (!(v = field(line, "cs"))) return false;
        r->vs = strtoull(v, NULL, 16);
        if (!(v = field(line, "l"))) return false;
        for (int i = 0; i < 3; i++) {  // (decimal)
            char *e;
            r->local[i] = (uint32_t)strtoul(v, &e, 10);
            if (e == v) return false;
            v = *e == ',' ? e + 1 : e;
        }
        return r->vs != 0;
    }
    if (!(v = field(line, "vs"))) return false;
    r->vs = strtoull(v, NULL, 16);
    if (!(v = field(line, "fs"))) return false;
    r->fs = strtoull(v, NULL, 16);
    if ((v = field(line, "f"))) r->flags = (uint8_t)strtoul(v, NULL, 16);
    int n = (v = field(line, "a")) ? hex_list(v, r->attrib, 16) : 0;
    if (n < 0) return false;
    r->nattrib = (uint8_t)n;
    if ((v = field(line, "s"))) {
        while (*v && *v != ' ' && r->nstream < 16) {
            char *e;
            r->stream[r->nstream][0] = (uint32_t)strtoul(v, &e, 16);
            if (*e != '/') return false;
            r->stream[r->nstream][1] = (uint32_t)strtoul(e + 1, &e, 16);
            r->nstream++;
            v = *e == ',' ? e + 1 : e;
        }
    }
    if ((v = field(line, "c"))) {
        while (*v && *v != ' ' && r->ncolor < 8) {
            char *e;
            r->color[r->ncolor] = (uint32_t)strtoul(v, &e, 16);
            if (*e == ':') r->cview[r->ncolor] = (uint32_t)strtoul(e + 1, &e, 16);
            r->ncolor++;
            v = *e == ',' ? e + 1 : e;
        }
    }
    if ((v = field(line, "d"))) r->depth = (uint32_t)strtoul(v, NULL, 16);
    r->samples = (v = field(line, "n")) ? (uint32_t)strtoul(v, NULL, 16) : 1;
    if (!r->samples) r->samples = 1;
    if ((v = field(line, "m"))) r->channel_mask = (uint32_t)strtoul(v, NULL, 16);
    if ((v = field(line, "b"))) r->blend_on = (uint8_t)strtoul(v, NULL, 16);
    if ((v = field(line, "B"))) {
        for (int i = 0; i < 8; i++) {
            if (!((r->blend_on >> i) & 1)) continue;
            for (int k = 0; k < 8; k++) {
                unsigned b;
                if (sscanf(v, "%2x", &b) != 1) return false;
                r->blend[i][k] = (uint8_t)b;
                v += 2;
            }
            if (*v == ',') v++;
        }
    }
    if ((v = field(line, "k"))) r->a2c = (uint8_t)strtoul(v, NULL, 16);
    r->topo = (v = field(line, "t")) ? (uint8_t)strtoul(v, NULL, 16) : 2;
    r->poly_fill = (v = field(line, "p")) ? (uint8_t)strtoul(v, NULL, 16) : 1;
    return r->vs && r->fs;
}

// ------------------------------------------------------------------ recorder (NXGLUE_DEBUG_TEST=record_keys)
static pthread_mutex_t rec_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t *rec_seen;  // line hashes (open addressing, 0 = empty)
static size_t rec_cap, rec_n;

static bool seen_add(uint64_t h) {  // false: already there
    if (!h) h = 1;
    if (rec_n * 2 >= rec_cap) {
        size_t cap = rec_cap ? rec_cap * 2 : 4096;
        uint64_t *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < rec_cap; i++)
            if (rec_seen[i]) {
                size_t j = rec_seen[i] & (cap - 1);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = rec_seen[i];
            }
        free(rec_seen);
        rec_seen = t, rec_cap = cap;
    }
    size_t j = h & (rec_cap - 1);
    while (rec_seen[j]) {
        if (rec_seen[j] == h) return false;
        j = (j + 1) & (rec_cap - 1);
    }
    rec_seen[j] = h;
    rec_n++;
    return true;
}

static const char *rec_path(void) {
    static const char *p;
    static int done;
    if (!done) { p = gfxhost__getenv("NXGLUE_DEBUG_TEST:record_keys"); if (p && !*p) p = NULL; done = 1; }
    return p;
}

bool shader_rec_recording(void) { return rec_path() != NULL || shader_seen_on(); }

void shader_rec_note(const ShaderRec *r) {
    shader_seen_note(r);  // (the player's own list: queued, written off this thread)
    const char *path = rec_path();
    if (!path) return;
    char line[2048];
    shader_rec_format(r, line, sizeof line);
    pthread_mutex_lock(&rec_lock);
    static bool loaded;
    if (!loaded) {  // (an earlier run's records: appended to, never repeated)
        loaded = true;
        FILE *f = fopen(path, "r");
        char l[2048];
        while (f && fgets(l, sizeof l, f)) {
            l[strcspn(l, "\r\n")] = 0;
            if (l[0] == 'G' || l[0] == 'C') seen_add(shader_code_hash((const uint8_t *)l, strlen(l)));
        }
        if (f) fclose(f);
    }
    if (seen_add(shader_code_hash((const uint8_t *)line, strlen(line)))) {
        FILE *f = fopen(path, "a");
        if (f) { fprintf(f, "%s\n", line); fclose(f); }
    }
    pthread_mutex_unlock(&rec_lock);
}

// ------------------------------------------------------------------ first visits
// (once per program / pipeline / compute shader for the process: a reboot into another seed builds them again, from
// the system's shader caches)
void shader_first_visit(const char *what, uint64_t a, uint64_t b, uint64_t id) {
    static _Atomic int n;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t *seen;
    static size_t cap, cnt;
    uint64_t h = id ^ (uint64_t)(uint8_t)what[1] << 56;
    if (!h) h = 1;
    pthread_mutex_lock(&lock);
    if (cnt * 2 >= cap) {
        size_t nc = cap ? cap * 2 : 1024;
        uint64_t *t = calloc(nc, sizeof *t);
        for (size_t i = 0; i < cap; i++)
            if (seen[i]) {
                size_t j = seen[i] & (nc - 1);
                while (t[j]) j = (j + 1) & (nc - 1);
                t[j] = seen[i];
            }
        free(seen);
        seen = t, cap = nc;
    }
    size_t j = h & (cap - 1);
    while (seen[j] && seen[j] != h) j = (j + 1) & (cap - 1);
    bool fresh = !seen[j];
    if (fresh) seen[j] = h, cnt++;
    pthread_mutex_unlock(&lock);
    if (!fresh) return;
    int k = ++n;
    extern uint64_t renderer_present_count(void);
    unsigned long long f = (unsigned long long)renderer_present_count();  // (frame=: which phase met it, load or play)
    if (b) LOG("[shader] first visit %d: %s %016" PRIx64 " %016" PRIx64 " frame=%llu\n", k, what, a, b, f);
    else LOG("[shader] first visit %d: %s %016" PRIx64 " frame=%llu\n", k, what, a, f);
}

// ------------------------------------------------------------------ index of the game files' shaders
// Every shader in the player's game files, by code hash: the BNSH containers (nn::gfx shader files) in the shader
// archives (*.bfsha), the effects (*.ptcl) and the UI archives (*.arc). Only locations are kept (file, offset).
// Compressed game files (one zstd frame, alone or behind its 4-byte decoded size, or a gzip file, by content: *.zst, *.zs,
// *.cmp, *.gz; shaders as BNSH containers or as GLSLC program blobs, as the Wii U-style U8 archives of a port keep them) are
// decoded one at a time while they are indexed; of their shaders only the code of the ones the run wants (the list
// records' stages, want_*) is kept, copied; the others are listed without code (IDX_NOCODE), so the game's id
// (idx_game_id) does not depend on the list. Model archives (*.bfres: some games keep their material shaders in each
// model) are searched last, only while a wanted shader is still missing, and no further once none is.
typedef struct { uint64_t hash; uint32_t file, off, size, const_offset, const_size; } IdxEnt;
#define IDX_NOCODE UINT32_MAX      // IdxEnt.file: the shader is in the game files, its code was not kept
#define IDX_COPY (UINT32_MAX - 1)  // idx_bnsh's file: a decoded buffer, keep copies of the wanted shaders' code
static IdxEnt *idx_tab;
static size_t idx_cap, idx_n;
typedef struct { char *path; uint8_t *mem; } IdxSrc;  // a game file, or memory (the main module's data, a decoded
static IdxSrc *idx_files;                             // archive, or one wanted shader's code from a compressed file)
static int idx_nfiles;
static uint64_t idx_gid;           // idx_game_id: of the shaders found before the model archives' search
static const char *idx_copy_path;  // the compressed file being indexed (for the install step's details line)
static int idx_zfiles, idx_zkept, idx_models;  // (the index's log line)
static int want_missing;  // (the model archives' search: wanted shaders not found yet)
static const volatile int *idx_cancel;

static uint32_t idx_src_add(const char *path, uint8_t *mem) {
    idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
    idx_files[idx_nfiles] = (IdxSrc){path ? strdup(path) : NULL, mem};
    return (uint32_t)idx_nfiles++;
}

// The shaders the run wants: the stages of the variant lists' records (want_from); all of them for the asset prewarm
static uint64_t *want_tab;
static size_t want_cap, want_n;
static bool want_all;
static size_t want_slot(uint64_t h, size_t cap) { return (size_t)((h * 0x9E3779B97F4A7C15ull) >> 17) & (cap - 1); }
static void want_add(uint64_t h) {
    if (!h) return;
    if (want_n * 2 >= want_cap) {
        size_t cap = want_cap ? want_cap * 2 : 1024;
        uint64_t *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < want_cap; i++)
            if (want_tab[i]) {
                size_t j = want_slot(want_tab[i], cap);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = want_tab[i];
            }
        free(want_tab);
        want_tab = t, want_cap = cap;
    }
    size_t j = want_slot(h, want_cap);
    while (want_tab[j]) {
        if (want_tab[j] == h) return;
        j = (j + 1) & (want_cap - 1);
    }
    want_tab[j] = h;
    want_n++;
}
static bool want_has(uint64_t h) {
    if (want_all) return true;
    if (!want_cap || !h) return false;
    for (size_t j = want_slot(h, want_cap); want_tab[j]; j = (j + 1) & (want_cap - 1))
        if (want_tab[j] == h) return true;
    return false;
}
static void want_from(const char *text) {  // (a list's text, left as it is)
    for (const char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        size_t l = next ? (size_t)(next - line) : strlen(line);
        next = next ? next + 1 : line + l;
        char one[2048];
        ShaderRec r;
        if (l >= sizeof one) continue;
        memcpy(one, line, l), one[l] = 0;
        if (!shader_rec_parse(one, &r)) continue;
        want_add(r.vs);
        if (r.kind == 'G') want_add(r.fs);
    }
}

static void idx_add(uint64_t h, uint32_t file, uint32_t off, uint32_t size, uint32_t coff, uint32_t csize) {
    if (!h) return;
    if (idx_n * 2 >= idx_cap) {
        size_t cap = idx_cap ? idx_cap * 2 : 16384;
        IdxEnt *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < idx_cap; i++)
            if (idx_tab[i].hash) {
                size_t j = idx_tab[i].hash & (cap - 1);
                while (t[j].hash) j = (j + 1) & (cap - 1);
                t[j] = idx_tab[i];
            }
        free(idx_tab);
        idx_tab = t, idx_cap = cap;
    }
    size_t j = h & (idx_cap - 1);
    while (idx_tab[j].hash) {
        if (idx_tab[j].hash == h) return;
        j = (j + 1) & (idx_cap - 1);
    }
    idx_tab[j] = (IdxEnt){h, file, off, size, coff, csize};
    idx_n++;
    if (want_missing > 0 && file != IDX_NOCODE && !want_all && want_has(h) && !shader_code_has(h)) want_missing--;
}

static const IdxEnt *idx_find(uint64_t h) {
    if (!idx_cap || !h) return NULL;
    for (size_t j = h & (idx_cap - 1); idx_tab[j].hash; j = (j + 1) & (idx_cap - 1))
        if (idx_tab[j].hash == h) return &idx_tab[j];
    return NULL;
}
static const IdxEnt *idx_code(uint64_t h) {  // (a shader whose code the index can read)
    const IdxEnt *e = idx_find(h);
    return e && e->file != IDX_NOCODE ? e : NULL;
}
// A shader of a decoded buffer: a copy of its code when the run wants it, else listed without code
static void idx_add_copy(uint64_t h, const uint8_t *code, uint32_t len, uint32_t coff, uint32_t cs) {
    if (!h || idx_find(h)) return;
    if (!want_has(h)) { idx_add(h, IDX_NOCODE, 0, len, coff, cs); return; }
    uint8_t *m = malloc(len);
    if (!m) return;
    memcpy(m, code, len);
    idx_add(h, idx_src_add(idx_copy_path, m), 0, len, coff, cs);
    idx_zkept++;
}
// wanted shaders the index has no code of (nor the player's code store)
static int want_left(void) {
    int n = 0;
    for (size_t i = 0; i < want_cap; i++)
        if (want_tab[i] && !idx_code(want_tab[i]) && !shader_code_has(want_tab[i])) n++;
    return n;
}

static uint32_t rd32(const uint8_t *d, size_t o) { uint32_t v; memcpy(&v, d + o, 4); return v; }
static uint64_t rd64(const uint8_t *d, size_t o) { uint64_t v; memcpy(&v, d + o, 8); return v; }

// Code offsets seen in the current file
static uint64_t *off_tab;
static size_t off_cap, off_n;
static void off_reset(void) { if (off_tab) memset(off_tab, 0, off_cap * sizeof *off_tab); off_n = 0; }
static bool off_add(uint64_t o) {  // false: seen
    o++;  // (0 = empty)
    if (off_n * 2 >= off_cap) {
        size_t cap = off_cap ? off_cap * 2 : 4096;
        uint64_t *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < off_cap; i++)
            if (off_tab[i]) {
                size_t j = (off_tab[i] * 0x9E3779B97F4A7C15ull >> 20) & (cap - 1);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = off_tab[i];
            }
        free(off_tab);
        off_tab = t, off_cap = cap;
    }
    size_t j = (o * 0x9E3779B97F4A7C15ull >> 20) & (off_cap - 1);
    while (off_tab[j]) {
        if (off_tab[j] == o) return false;
        j = (j + 1) & (off_cap - 1);
    }
    off_tab[j] = o;
    off_n++;
    return true;
}

// One BNSH container at d[b..]: its shader programs' stage codes. Every offset is checked against the container.
static void idx_bnsh(const uint8_t *d, size_t n, size_t b, uint32_t file) {
    if (b + 0x20 > n || memcmp(d + b + 0xC, "\xff\xfe", 2)) return;
    size_t fsz = rd32(d, b + 0x1C), first;
    if (fsz < 0x40 || b + fsz > n) return;
    first = (size_t)d[b + 0x16] | (size_t)d[b + 0x17] << 8;
    if (first + 0x28 > fsz || memcmp(d + b + first, "grsc", 4)) return;
    size_t c = first + 0x10;                      // container data: variation count +0xC, variations +0x10
    uint32_t nvar = rd32(d, b + c + 0xC);
    uint64_t pvar = rd64(d, b + c + 0x10);
    if (pvar >= fsz || nvar > (fsz - pvar) / 0x40) return;
    for (uint32_t v = 0; v < nvar; v++) {
        uint64_t pbin = rd64(d, b + pvar + (uint64_t)v * 0x40 + 0x10);  // variation: binary program
        if (!pbin || pbin + 0x38 > fsz) continue;
        for (int s = 0; s < 6; s++) {                                     // program: stage codes +8 (VS..CS)
            uint64_t pc = rd64(d, b + pbin + 8 + 8 * (uint64_t)s);
            if (!pc || pc + 0x20 > fsz) continue;
            uint64_t pctl = rd64(d, b + pc + 8), pcode = rd64(d, b + pc + 0x10);
            uint32_t csz = rd32(d, b + pc + 0x18);
            if (pctl + 0x750 > fsz || pcode >= fsz || csz > fsz - pcode) continue;
            uint32_t coff = rd32(d, b + pctl + 0x700), cs = rd32(d, b + pctl + 0x6FC);
            if (!coff || coff > csz || cs > csz - coff) continue;
            uint32_t len = coff + cs;
            if (!off_add(b + pcode)) continue;  // (variations share code: hash each once)
            uint64_t h = shader_code_hash(d + b + pcode, len);
            if (file == IDX_COPY) idx_add_copy(h, d + b + pcode, len, coff, cs);
            else idx_add(h, file, (uint32_t)(b + pcode), len, coff, cs);
        }
    }
}

// ---- gzip (RFC 1952 / 1951): the one-shot decode of a whole file into a buffer of its known size (the trailer's ISIZE).
typedef struct { uint16_t cnt[16], sym[288]; } IdxHuff;
typedef struct { const uint8_t *p; size_t n, pos; uint32_t bit; int nb; bool bad; } IdxBits;
static uint32_t ib_get(IdxBits *b, int k) {  // k bits, LSB first
    uint32_t v = 0;
    for (int i = 0; i < k; i++) {
        if (!b->nb) {
            if (b->pos >= b->n) { b->bad = true; return 0; }
            b->bit = b->p[b->pos++], b->nb = 8;
        }
        v |= (b->bit & 1) << i, b->bit >>= 1, b->nb--;
    }
    return v;
}
static bool ih_build(IdxHuff *h, const uint8_t *len, int n) {  // false: over-subscribed
    uint16_t offs[16];
    memset(h->cnt, 0, sizeof h->cnt);
    for (int i = 0; i < n; i++) h->cnt[len[i]]++;
    int left = 1;
    for (int l = 1; l < 16; l++) { left = left * 2 - h->cnt[l]; if (left < 0) return false; }
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = (uint16_t)(offs[l] + h->cnt[l]);
    for (int i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    return true;
}
static int ih_decode(IdxBits *b, const IdxHuff *h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= (int)ib_get(b, 1);
        if (b->bad) return -1;
        int c = h->cnt[l];
        if (code - c < first) return h->sym[index + (code - first)];
        index += c, first += c, first <<= 1, code <<= 1;
    }
    return -1;
}
static bool idx_inflate_raw(const uint8_t *in, size_t n, uint8_t *out, size_t on) {  // true: exactly on bytes out
    static const uint16_t lb[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t le[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t db[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t de[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    IdxBits b = {in, n, 0, 0, 0, false};
    size_t o = 0;
    int last;
    do {
        last = (int)ib_get(&b, 1);
        int type = (int)ib_get(&b, 2);
        if (b.bad) return false;
        if (type == 0) {  // stored
            b.nb = 0;
            if (b.pos + 4 > n) return false;
            uint32_t len = in[b.pos] | (uint32_t)in[b.pos + 1] << 8;
            b.pos += 4;
            if (b.pos + len > n || o + len > on) return false;
            memcpy(out + o, in + b.pos, len);
            b.pos += len, o += len;
            continue;
        }
        if (type == 3) return false;
        IdxHuff lit, dst;
        if (type == 1) {
            uint8_t l[288];
            for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            ih_build(&lit, l, 288);
            memset(l, 5, 30);
            ih_build(&dst, l, 30);
        } else {
            static const uint8_t ord[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            int nl = (int)ib_get(&b, 5) + 257, nd = (int)ib_get(&b, 5) + 1, nc = (int)ib_get(&b, 4) + 4;
            uint8_t l[320] = {0};
            if (b.bad || nl > 286 || nd > 30) return false;
            for (int i = 0; i < nc; i++) l[ord[i]] = (uint8_t)ib_get(&b, 3);
            IdxHuff ch;
            if (!ih_build(&ch, l, 19)) return false;
            uint8_t ll[320] = {0};
            for (int i = 0; i < nl + nd;) {
                int s = ih_decode(&b, &ch);
                if (s < 0) return false;
                if (s < 16) { ll[i++] = (uint8_t)s; continue; }
                int rep, v = 0;
                if (s == 16) { if (!i) return false; v = ll[i - 1], rep = 3 + (int)ib_get(&b, 2); }
                else if (s == 17) rep = 3 + (int)ib_get(&b, 3);
                else rep = 11 + (int)ib_get(&b, 7);
                if (b.bad || i + rep > nl + nd) return false;
                while (rep--) ll[i++] = (uint8_t)v;
            }
            if (!ih_build(&lit, ll, nl) || !ih_build(&dst, ll + nl, nd)) return false;
        }
        for (;;) {
            int s = ih_decode(&b, &lit);
            if (s < 0) return false;
            if (s < 256) { if (o >= on) return false; out[o++] = (uint8_t)s; continue; }
            if (s == 256) break;
            s -= 257;
            if (s >= 29) return false;
            size_t len = lb[s] + ib_get(&b, le[s]);
            int ds = ih_decode(&b, &dst);
            if (ds < 0 || ds >= 30) return false;
            size_t dist = db[ds] + ib_get(&b, de[ds]);
            if (b.bad || dist > o || o + len > on) return false;
            for (size_t i = 0; i < len; i++, o++) out[o] = out[o - dist];
        }
    } while (!last);
    return o == on;
}
// A gzip file: header (flags: extra, name, comment, header crc), the deflate stream, ISIZE last. Returns the decoded
// buffer (malloc) and its size, or NULL. At most 1 GiB, as the other decoders.
static uint8_t *idx_gunzip(const uint8_t *d, size_t n, size_t *outn) {
    if (n < 18 || d[0] != 0x1F || d[1] != 0x8B || d[2] != 8) return NULL;
    size_t p = 10;
    uint8_t fl = d[3];
    if (fl & 4) { if (p + 2 > n) return NULL; p += 2 + (d[p] | (size_t)d[p + 1] << 8); }
    for (int k = 3; k <= 4; k++)
        if (fl & (1u << k)) { while (p < n && d[p]) p++; p++; }
    if (fl & 2) p += 2;
    if (p + 8 > n) return NULL;
    uint32_t isz = rd32(d, n - 4);
    if (!isz || isz >= (1u << 30)) return NULL;
    uint8_t *z = malloc(isz);
    if (z && !idx_inflate_raw(d + p, n - p - 8, z, isz)) free(z), z = NULL;
    *outn = isz;
    return z;
}

// One GLSLC program blob (the NVN shader compiler's output, magic 0x19866891) at d[b..]: stage descriptors from +0x90,
// 0x90 bytes each (+4 the stage's control section, +0x34 its size = the code's offset behind it). The control has the
// BNSH stage control's layout (constants offset +0x700, size +0x6FC); the code follows the control.
static void idx_glslc(const uint8_t *d, size_t n, size_t b, uint32_t file) {
    for (int s = 0; s < 6; s++) {
        size_t p = b + 0x90 + (size_t)s * 0x90;
        if (p + 0x40 > n) return;
        uint32_t base = rd32(d, p + 4), csz = rd32(d, p + 0x34);
        if (!base || !csz || b + base + 0x708 > n || memcmp(d + b + base, "\x34\x12\x76\x98", 4)) return;
        uint32_t coff = rd32(d, b + base + 0x700), cs = rd32(d, b + base + 0x6FC);
        uint64_t len = (uint64_t)coff + cs, code = (uint64_t)b + base + csz;
        if (!coff || len > n || code + len > n) continue;
        if (!off_add(code)) continue;
        uint64_t h = shader_code_hash(d + code, (size_t)len);
        if (file == IDX_COPY) idx_add_copy(h, d + code, (uint32_t)len, coff, cs);
        else idx_add(h, file, (uint32_t)code, (uint32_t)len, coff, cs);
    }
}
// A decoded file (zstd or gzip): the BNSH containers and GLSLC blobs in it; copies of the wanted shaders' code are kept
static void idx_copy_scan(const char *path, const uint8_t *z, size_t zn) {
    idx_zfiles++;
    idx_copy_path = path;
    off_reset();
    for (size_t i = 0; i + 8 <= zn; i += 8) {  // (containers and blobs are aligned)
        if (!memcmp(z + i, "BNSH\0\0\0\0", 8)) idx_bnsh(z, zn, i, IDX_COPY);
        else if (!memcmp(z + i, "\x91\x68\x86\x19\0\0\0\0", 8)) idx_glslc(z, zn, i, IDX_COPY);
    }
    idx_copy_path = NULL;
}
static void idx_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 0 && n < 0x7FFFFFFF ? malloc((size_t)n) : NULL;
    bool got = d && fread(d, 1, (size_t)n, f) == (size_t)n;
    // a zstd frame (alone, or behind a 4-byte little-endian decoded size that matches the frame's own): decoded here
    uint64_t zn = got ? gfxhost__zstd_size(d, (size_t)n) : 0;
    size_t zo = 0;
    if (got && !zn && n > 8) {
        uint64_t s = gfxhost__zstd_size(d + 4, (size_t)n - 4);
        if (s && s == rd32(d, 0)) zn = s, zo = 4;
    }
    uint8_t *gz = NULL;  // a gzip file (the same way)
    size_t gn = 0;
    if (got && !zn && (gz = idx_gunzip(d, (size_t)n, &gn))) idx_copy_scan(path, gz, gn), got = false;
    free(gz);
    if (zn) {
        uint8_t *z = zn < (1ull << 30) ? malloc((size_t)zn) : NULL;  // (as the Yaz0 archives: at most 1 GiB)
        if (z && gfxhost__zstd_decode(d + zo, (size_t)n - zo, z, (size_t)zn)) {
            idx_copy_scan(path, z, (size_t)zn);
        }
        free(z);
        got = false;  // (done: nothing of it is read again)
    }
    if (got) {
        uint32_t file = (uint32_t)idx_nfiles;
        bool any = false;
        off_reset();
        for (size_t i = 0; i + 8 <= (size_t)n; i += 8)  // (containers are aligned)
            if (!memcmp(d + i, "BNSH\0\0\0\0", 8)) { any = true; idx_bnsh(d, (size_t)n, i, file); }
            else if (!memcmp(d + i, "\x91\x68\x86\x19\0\0\0\0", 8)) { any = true; idx_glslc(d, (size_t)n, i, file); }
        if (any) {
            idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
            idx_files[idx_nfiles++] = (IdxSrc){strdup(path), NULL};
        }
    }
    free(d);
    fclose(f);
}

// The main module (exefs/main, an NSO) holds a few shaders of its own in its data (LZ4-compressed in the file): its
// read-only and read-write data segments are kept decompressed for the run when they have any
static void idx_nso(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *raw = n > 0x100 && n < 0x7FFFFFFF ? malloc((size_t)n) : NULL;
    if (raw && fread(raw, 1, (size_t)n, f) == (size_t)n && !memcmp(raw, "NSO0", 4)) {
        uint32_t flags = rd32(raw, 0xC);
        for (int sg = 1; sg < 3; sg++) {  // header: segment {file offset, memory offset, size} at 0x10 + 16 * i,
            uint32_t foff = rd32(raw, 0x10 + 16 * sg), size = rd32(raw, 0x18 + 16 * sg), csize = rd32(raw, 0x60 + 4 * sg);
            uint8_t *seg = size && size < (256u << 20) ? malloc(size) : NULL;  // file sizes at 0x60 + 4 * i
            bool ok = seg && (uint64_t)foff + csize <= (uint64_t)n;
            if (ok && (flags & (1u << sg))) ok = gfxhost__lz4_decompress(raw + foff, csize, seg, size) == size;
            else if (ok) ok = csize >= size, memcpy(seg, raw + foff, ok ? size : 0);
            bool any = false;
            uint32_t file = (uint32_t)idx_nfiles;
            off_reset();
            for (size_t i = 0; ok && i + 8 <= size; i += 8)
                if (!memcmp(seg + i, "BNSH\0\0\0\0", 8)) { any = true; idx_bnsh(seg, size, i, file); }
            if (any) {
                idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
                idx_files[idx_nfiles++] = (IdxSrc){NULL, seg};
            } else free(seg);
        }
    }
    free(raw);
    fclose(f);
}

// A Yaz0-compressed archive (*.szs: a SARC holding *.bfsha shader archives, as the sead / al games ship their
// ShaderData) is indexed from its decompressed bytes, kept in memory while the index lives (shader_prep_idx_free)
static void idx_szs(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *z = n > 16 && n < (256l << 20) ? malloc((size_t)n) : NULL;
    size_t dn = 0;
    uint8_t *d = NULL;
    if (z && fread(z, 1, (size_t)n, f) == (size_t)n && (dn = agl_yaz0_size(z, (size_t)n)) && dn < (1ul << 30) &&
        (d = malloc(dn)) && !agl_yaz0_decode(z, (size_t)n, d, dn))  // (the library's Yaz0, agl_archive.h)
        free(d), d = NULL;
    free(z);
    fclose(f);
    if (!d) return;
    bool any = false;
    uint32_t file = (uint32_t)idx_nfiles;
    off_reset();
    for (size_t i = 0; i + 8 <= dn; i += 8)  // (containers are aligned)
        if (!memcmp(d + i, "BNSH\0\0\0\0", 8)) { any = true; idx_bnsh(d, dn, i, file); }
    if (any) {
        idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
        idx_files[idx_nfiles++] = (IdxSrc){strdup(path), d};  // (read from memory; the name for the details line)
    } else free(d);
}

// (the background preparation, once done) the index and the decompressed archives it points into
static void idx_free(void) {
    for (int i = 0; i < idx_nfiles; i++) free(idx_files[i].path), free(idx_files[i].mem);
    free(idx_files), free(idx_tab), free(off_tab);
    idx_files = NULL, idx_nfiles = 0, idx_tab = NULL, idx_cap = idx_n = 0, off_tab = NULL, off_cap = off_n = 0;
    free(want_tab);
    want_tab = NULL, want_cap = want_n = 0, want_all = false, idx_gid = 0, idx_zfiles = idx_zkept = idx_models = want_missing = 0;
}

static bool name_ends(const char *s, size_t l, const char *x) { size_t k = strlen(x); return l > k && !memcmp(s + l - k, x, k); }
// models 0: the shader, effect and UI archives (and the Yaz0 shader archives); 1: the model archives, while a
// wanted shader is missing. A name may end in a compression suffix (.zst, .zs, .cmp, .cmpbin: zstd, idx_file)
static void idx_dir(const char *dir, int depth, int models) {
    DIR *dd = depth < 8 ? opendir(dir) : NULL;
    if (!dd) return;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.') continue;
        if (idx_cancel && *idx_cancel) break;
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        const char *nm = e->d_name;
        size_t l = strlen(nm), z = name_ends(nm, l, ".zst") || name_ends(nm, l, ".cmp") ? 4 : name_ends(nm, l, ".cmpbin") ? 7 : name_ends(nm, l, ".zs") || name_ends(nm, l, ".gz") ? 3 : 0;
        l -= z;  // (the name without the compression suffix)
        if (models) {
            if (want_missing <= 0) break;
            if (name_ends(nm, l, ".bfres")) idx_file(p), idx_models++;
            else {
                struct stat sb;
                if (stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) idx_dir(p, depth + 1, models);
            }
            continue;
        }
        if (name_ends(nm, l, "bfsha") || name_ends(nm, l, ".ptcl") || name_ends(nm, l, ".arc") || name_ends(nm, l, ".sarc") || name_ends(nm, l, ".blarc") || name_ends(nm, l, ".bfarc")) idx_file(p);
        else if (!z && name_ends(nm, l, ".szs") && (strstr(dir, "Shader") || strstr(dir, "EffectData")))
            idx_szs(p);  // (only shader and effect folders: the stage and object archives are GBs)
        else if (name_ends(nm, l, ".bfres")) continue;
        else {
            struct stat sb;
            if (stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) idx_dir(p, depth + 1, models);
        }
    }
    closedir(dd);
}

static uint64_t idx_gid_now(void) {
    uint64_t g = idx_n;
    for (size_t i = 0; i < idx_cap; i++)
        if (idx_tab[i].hash) g += (idx_tab[i].hash ^ (idx_tab[i].hash >> 31)) * 0x9E3779B97F4A7C15ull;
    return g ? g : 1;
}
// The index of the game files at romfs (and its exefs/main beside it) for the records of these lists (NULL: none;
// all: every shader's code, the asset prewarm). The model archives are searched only for wanted shaders still missing.
static void idx_build(const char *romfs, const char *const *lists, int nlists, bool all, const volatile int *cancel) {
    want_all = all;
    for (int i = 0; i < nlists; i++) want_from(lists[i]);
    idx_cancel = cancel;
    idx_dir(romfs, 0, 0);
    char main_nso[1100];  // (<game files>/exefs/main, next to romfs/)
    snprintf(main_nso, sizeof main_nso, "%s/../exefs/main", romfs);
    idx_nso(main_nso);
    idx_gid = idx_gid_now();  // (the game's id: before the model archives, whose search depends on the lists)
    if (!all && (want_missing = want_left()) > 0) idx_dir(romfs, 0, 1);
    want_missing = want_all ? 0 : want_left();
    idx_cancel = NULL;
}

// The shader's code (+ its constants), read from the game files; NULL: not there
static uint8_t *blob_read(const IdxEnt *e, ShaderBlob *b, FILE **files) {
    uint8_t *d = calloc(1, (size_t)e->size + 0x100);  // (zero padding past the constants)
    if (idx_files[e->file].mem) memcpy(d, idx_files[e->file].mem + e->off, e->size);
    else {
        FILE **f = &files[e->file];
        if (!*f && !(*f = fopen(idx_files[e->file].path, "rb"))) { free(d); return NULL; }
        if (fseek(*f, (long)e->off, SEEK_SET) || fread(d, 1, e->size, *f) != e->size) { free(d); return NULL; }
    }
    *b = (ShaderBlob){d, e->size, NULL, e->const_offset, e->const_size};
    return d;
}

// ------------------------------------------------------------------ cache tags
#ifndef SHADER_TRANSLATOR_ID
#define SHADER_TRANSLATOR_ID "dev"
#endif

void shader_cache_tag(char *out, size_t n, const char *gpu) {
    snprintf(out, n, "%s translator %s cache %d | %s", gfxhost__build_id(), SHADER_TRANSLATOR_ID, SHADER_CACHE_VERSION, gpu);
}

bool shader_cache_tag_ok(const char *tag_path, const char *tag) {
    FILE *f = fopen(tag_path, "rb");
    if (!f) return false;
    char have[1024];
    size_t got = fread(have, 1, sizeof have - 1, f);
    fclose(f);
    have[got] = 0;
    return !strcmp(have, tag);
}

bool shader_cache_write(const char *path, const void *data, size_t n) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    mkdir("cache", 0755);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (ok) {
#ifdef _WIN32
        remove(path);  // (rename doesn't replace on Windows; a crash here loses the cache, never corrupts it)
#endif
        ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    return ok;
}

void shader_cache_tag_write(const char *tag_path, const char *tag) { shader_cache_write(tag_path, tag, strlen(tag)); }

// ------------------------------------------------------------------ the run
static const char seed_list[] =  // (the list compiled in: SHADER_SEED at the library's build, else empty)
#include "shader_variants.inc"
    ;

// ---- the port's shipped variant list (shader_prep.h, docs/VARIANT-LISTS.md)
static bool vl_hex16(const char *p) {  // 16 lower-case hex digits, then a blank or the end
    for (int i = 0; i < 16; i++)
        if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f'))) return false;
    return p[16] == ' ' || p[16] == 0;
}

bool shader_variant_line_ok(const char *line, size_t n) {
    if (n == 0) return true;
    if (line[0] == '#') {  // only the header's own lines: "# <key> <value>", the value [0-9a-z.+-] (no free text)
        static const char *const keys[] = {"gfxhost-variants ", "title ", "game ", "exe ", "lib ", "records ", "tour "};
        if (n < 3 || line[1] != ' ') return false;
        for (size_t k = 0; k < sizeof keys / sizeof *keys; k++) {
            size_t kl = strlen(keys[k]);
            if (n <= 2 + kl || strncmp(line + 2, keys[k], kl)) continue;
            for (size_t i = 2 + kl; i < n; i++) {
                char c = line[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '.' || c == '+' || c == '-')) return false;
            }
            return true;
        }
        return false;
    }
    if (n >= 1024 || (line[0] != 'G' && line[0] != 'C')) return false;
    char one[1024], back[2048];
    memcpy(one, line, n), one[n] = 0;
    ShaderRec r;
    if (!shader_rec_parse(one, &r) || !r.vs || (r.kind == 'G' && !r.fs)) return false;
    shader_rec_format(&r, back, sizeof back);  // its own text form, byte for byte: its fields (all numbers) and nothing else
    if (strcmp(one, back)) return false;
    return vl_hex16(one + 5) && (r.kind == 'C' || vl_hex16(one + 25));  // ("G vs=<16> fs=<16>", "C cs=<16>")
}

int shader_variant_list_check(const char *text, int *bad_line) {
    int recs = 0, ln = 0;
    bool head = false;
    if (bad_line) *bad_line = 0;
    for (const char *p = text; p && *p;) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        size_t m = n && p[n - 1] == '\r' ? n - 1 : n;
        ln++;
        bool ok;
        if (!head && m) ok = head = m == strlen(SHADER_VARIANT_MAGIC) && !strncmp(p, SHADER_VARIANT_MAGIC, m);
        else ok = shader_variant_line_ok(p, m);
        if (!ok) { if (bad_line) *bad_line = ln; return -1; }
        if (m && p[0] != '#') recs++;
        p = e ? e + 1 : p + n;
    }
    return head ? recs : -1;
}

static bool vl_exe_dir(char *out, size_t n) {
#if defined(__linux__)
    ssize_t k = readlink("/proc/self/exe", out, n - 1);
    if (k <= 0) return false;
    out[k] = 0;
    char *s = strrchr(out, '/');
    if (!s) return false;
    *s = 0;
    return true;
#else
    (void)out, (void)n;
    return false;
#endif
}

// The folder of the port's profile when one was read (an app of many ports: the selected unit's folder,
// usr/share/nxglue/ports/<code>/, where the package puts the unit's files), else the executable's folder
#if defined(__ELF__)
const char *gfxhost__util_profile_file(void) __attribute__((weak));  // (util/settings.c, libgfxhost_port.a)
#define VL_PROFILE_FILE() (gfxhost__util_profile_file ? gfxhost__util_profile_file() : NULL)
#else
#define VL_PROFILE_FILE() NULL
#endif
static bool vl_list_dir(char *out, size_t n) {
    const char *prof = VL_PROFILE_FILE();
    const char *s = prof ? strrchr(prof, '/') : NULL;
    if (s && (size_t)(s - prof) < n) {
        memcpy(out, prof, (size_t)(s - prof));
        out[s - prof] = 0;
        return true;
    }
    return vl_exe_dir(out, n);
}

static const char *shipped_text = "";
static char shipped_from[1100];  // the file it came from ("": none, or the compiled-in list)
static void shipped_list_load(void) {
    char dir[1024], path[1100];
    shipped_text = seed_list;
    const char *env = gfxhost__getenv("NXGLUE_DEBUG_TRACE:shader_list");
    if (env) return;  // (tests: that list alone, read by the run)
    if (!vl_list_dir(dir, sizeof dir)) return;
    snprintf(path, sizeof path, "%s/%s", dir, SHADER_VARIANT_FILE);
    FILE *f = fopen(path, "rb");
    if (!f) return;  // (no list: as before)
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *t = n > 0 && n <= SHADER_VARIANT_MAX_BYTES ? calloc(1, (size_t)n + 1) : NULL;
    if (t && fread(t, 1, (size_t)n, f) != (size_t)n) { free(t); t = NULL; }
    fclose(f);
    int bad = 0, recs = t ? shader_variant_list_check(t, &bad) : -1;
    if (recs < 0) {
        LOG("[shader] shipped list %s: %s (line %d): not used\n", path,
            !t ? "empty, unreadable or over the size cap" : "not a variant list of this format", bad);
        free(t);
        return;
    }
    shipped_text = t;
    snprintf(shipped_from, sizeof shipped_from, "%s", path);
    LOG("[shader] shipped list %s: %d records\n", path, recs);
}

const char *shader_prep_shipped_list(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, shipped_list_load);
    return shipped_text;
}

bool shader_prep_shipped_file(void) { shader_prep_shipped_list(); return shipped_from[0] != 0; }

// NXGLUE_DEBUG_TEST=shader_prep as set, else 2 for every port (owner 12-11: the player's box prepares the pipelines,
// as it builds the game code): the background preparation starts at each launch and does its work only when the
// prepared state (below) is not complete for this GPU and driver; the code store records the stages it needs.
static int prep_level(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:shader_prep");
    if (e && *e) return atoi(e);
    return 2;
}

// ---- the prepared state (cache/pipelines_prepared.txt): which GPU and driver the pipeline cache was prepared for, from
// which shipped list, how far. The install step (gfxhost_prepare_run) and the background run at launch write it; a
// missing, other-driver or unfinished state means the next launch prepares again in the background (a skipped install
// step, a new driver or GPU: the pipeline cache's own tag (pcache_tag.h) started that cache empty). A port rebuild
// with the same driver keeps both.
#define PREP_STATE_FILE "cache/pipelines_prepared.txt"
#define PREP_STATE_MAGIC "# gfxhost pipelines prepared 1"
typedef struct {
    char tag[400];      // the pipeline cache's tag (the driver's identity)
    uint64_t list;      // the shipped list's id (0: none)
    int done, total;    // records of the work prepared so far, in work order (resume point)
    int complete;
    uint64_t order;     // the work order's id: 0 the lists' own, else the heavy records moved first (shader_guard.h)
} PrepState;
static uint64_t shipped_list_id(void) {
    const char *t = shader_prep_shipped_list();
    return t && *t ? shader_code_hash((const uint8_t *)t, strlen(t)) : 0;
}
static bool prep_state_read(PrepState *s) {
    memset(s, 0, sizeof *s);
    FILE *f = fopen(PREP_STATE_FILE, "rb");
    if (!f) return false;
    char line[512];
    bool ok = fgets(line, sizeof line, f) && !strncmp(line, PREP_STATE_MAGIC, strlen(PREP_STATE_MAGIC));
    while (ok && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "tag ", 4)) snprintf(s->tag, sizeof s->tag, "%s", line + 4);
        else if (!strncmp(line, "list ", 5)) s->list = strtoull(line + 5, NULL, 16);
        else if (!strncmp(line, "done ", 5)) s->done = atoi(line + 5);
        else if (!strncmp(line, "total ", 6)) s->total = atoi(line + 6);
        else if (!strncmp(line, "complete ", 9)) s->complete = atoi(line + 9);
        else if (!strncmp(line, "order ", 6)) s->order = strtoull(line + 6, NULL, 16);
    }
    fclose(f);
    return ok && s->tag[0];
}
static void prep_state_write(const PrepState *s) {
    char text[740];
    int n = s->order ? snprintf(text, sizeof text, "%s\ntag %s\nlist %016" PRIx64 "\ndone %d\ntotal %d\ncomplete %d\norder %016" PRIx64 "\n",
                                PREP_STATE_MAGIC, s->tag, s->list, s->done, s->total, s->complete, s->order)
                     : snprintf(text, sizeof text, "%s\ntag %s\nlist %016" PRIx64 "\ndone %d\ntotal %d\ncomplete %d\n", PREP_STATE_MAGIC, s->tag,
                                s->list, s->done, s->total, s->complete);
    if (n > 0 && (size_t)n < sizeof text) shader_cache_write(PREP_STATE_FILE, text, (size_t)n);
}
// the state as it should be for this device and list (complete 0); false: no GPU device yet
static bool prep_state_now(PrepState *s) {
    memset(s, 0, sizeof *s);
    if (!renderer_driver_key(s->tag, sizeof s->tag)) return false;
    s->list = shipped_list_id();
    return true;
}
// A list to prepare: the shipped one, or the player's own (cache/shader_seen.txt, not empty)
static bool prep_have_list(void) {
    const char *t = shader_prep_shipped_list();
    if (t && *t) return true;
    struct stat sb;
    return stat("cache/shader_seen.txt", &sb) == 0 && sb.st_size > 0;
}
// 1: the pipelines need preparing for this GPU and driver (and *resume = records already done of an unfinished run of
// the same driver and list); 0: done already, or nothing to prepare; -1: no GPU device yet
static int prep_state_needed(int *resume) {
    PrepState now, was;
    if (resume) *resume = 0;
    if (!prep_state_now(&now)) return -1;
    if (!prep_have_list()) return 0;
    if (!prep_state_read(&was) || strcmp(was.tag, now.tag) || was.list != now.list) return 1;
    if (was.complete) return 0;
    if (resume) *resume = was.done;
    return 1;
}

// The game files' shaders as one id (order-independent): another game version has another
static uint64_t idx_game_id(void) { return idx_gid ? idx_gid : idx_gid_now(); }  // (idx_build sets it)

// (the library's own build id, src/api/version.c: weak, the core tests have no api objects)
const char *gfxhost_version_string(void) __attribute__((weak));
// The guards' lists for this driver and library build (shader_guard.h): once the GPU device exists
static void guard_open_now(void) {
    char drv[400];
    if (renderer_prepare_begin() && renderer_driver_key(drv, sizeof drv))
        shader_guard_open(drv, gfxhost_version_string ? gfxhost_version_string() : gfxhost__build_id());
}

static double ms_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

// NXGLUE_DEBUG_TEST=shader_prep=2: the preparation runs on a background thread (nice 19) from device creation on, while the
// game boots and plays, throttled to PREP_BG_INFLIGHT queued builds. Without a shipped list it prepares the player's
// own list (shader_seen.txt): every program and pipeline this player's game built before, so a new build (pipeline
// cache tag changed) or a cold driver cache doesn't draw a stage in piece by piece again.
#define PREP_BG_INFLIGHT 2
static bool prep_bg;
static volatile int prep_bg_cancel;
static pthread_t prep_bg_thread;
static bool prep_bg_started;

// A record's shader: in the game files' index, else in the player's code store (shader_code_*, shader_seen.c)
static bool have_code(uint64_t h) { return idx_code(h) || shader_code_has(h); }
static uint8_t *code_read(uint64_t h, ShaderBlob *b, FILE **files, int *from_store) {
    const IdxEnt *e = idx_code(h);
    uint8_t *d = e ? blob_read(e, b, files) : NULL;
    if (!d && (d = shader_code_get(h, b))) ++*from_store;
    return d;
}

bool shader_prep_background(void) {
    int v = prep_level(), mode = shader_prewarm_mode();
    if (mode == 2 && v != 1) v = 2;  // (assets: in the background with or without NXGLUE_DEBUG_TEST=shader_prep=2)
    return v == 2 && mode != 0;
}

// ---- the asset list (NXGLUE_DEBUG_TUNE=pipeline_prewarm=assets, shader_prep.h)
int shader_prewarm_mode(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pipeline_prewarm");
    if (!e || !*e || !strcmp(e, "seen") || !strcmp(e, "1")) return 1;
    if (!strcmp(e, "off") || !strcmp(e, "0")) return 0;
    if (!strcmp(e, "assets") || !strcmp(e, "2")) return 2;
    static int told;
    if (!told++) LOG("[shader] NXGLUE_DEBUG_TUNE=pipeline_prewarm=%s: not off / seen / assets, seen used\n", e);
    return 1;
}

bool shader_asset_line(const char *line, char *out, size_t n, const char *attr, uint8_t flags, bool *pipeline,
                       uint64_t *vs) {
    while (*line == ' ' || *line == '\t') line++;
    char kind = line[0];
    if ((kind != 'P' && kind != 'U') || line[1] != ' ') return false;
    // <vs> <fs> <model> <prog>, then the state (record syntax) or nothing
    const char *tok[4];
    size_t len[4];
    const char *p = line + 2;
    for (int i = 0; i < 4; i++) {
        while (*p == ' ') p++;
        tok[i] = p;
        while (*p && *p != ' ' && *p != '\n' && *p != '\r') p++;
        len[i] = (size_t)(p - tok[i]);
        if (!len[i]) return false;
    }
    if (len[0] > 16 || len[1] > 16) return false;
    while (*p == ' ') p++;
    size_t sl = strcspn(p, "\r\n");
    while (sl && p[sl - 1] == ' ') sl--;
    *pipeline = kind == 'P' && sl > 0;
    int w = snprintf(out, n, "G vs=%.*s fs=%.*s f=%x%s%s%s%.*s", (int)len[0], tok[0], (int)len[1], tok[1], flags,
                     attr ? attr : "", sl ? " " : "", "", (int)sl, p);
    if (w < 0 || (size_t)w >= n) return false;
    ShaderRec r;
    if (!shader_rec_parse(out, &r)) return false;
    *vs = r.vs;
    return true;
}

// The seen list's vertex attributes by vertex shader (the asset list has none: the same shader is drawn with the same
// vertex format, and the program key holds each attribute's kind, e.g. integer bone indices)
typedef struct { uint64_t vs; const char *line; } SeenVs;
static int seenvs_cmp(const void *a, const void *b) {
    uint64_t x = ((const SeenVs *)a)->vs, y = ((const SeenVs *)b)->vs;
    return x < y ? -1 : x > y;
}
static const char *seen_attr(const SeenVs *t, int n, uint64_t vs, char *buf, size_t bn) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (t[m].vs == vs) {
            const char *a = field(t[m].line, "a"), *s = field(t[m].line, "s");
            int al = a ? (int)strcspn(a, " ") : 0, sl = s ? (int)strcspn(s, " ") : 0;
            snprintf(buf, bn, "%s%.*s%s%.*s", a ? " a=" : "", al, a ? a : "", s ? " s=" : "", sl, s ? s : "");
            return buf;
        }
        if (t[m].vs < vs) lo = m + 1;
        else hi = m - 1;
    }
    return NULL;
}

// The asset list's file (NULL: none or empty). Its place: NXGLUE_DEBUG_TEST=prewarm_list (a developer list id for
// A/Bs; S2L F1c made it a library constant, no profile key). Unset: PREWARM_LIST_DEFAULT, in the player's cache next to
// the seen list, where an install-time step writes it (nothing to deliver).
#define PREWARM_LIST_DEFAULT "cache/prewarm_list.txt"
static char *asset_list_read(void) {
    const char *path = gfxhost__getenv("NXGLUE_DEBUG_TEST:prewarm_list");
    bool dflt = !path || !*path;
    if (dflt) path = PREWARM_LIST_DEFAULT;
    FILE *f = fopen(path, "rb");
    if (!f) {
        LOG("[shader] prewarm assets: %s: %s: the seen list alone\n", path, dflt ? "none (NXGLUE_DEBUG_TEST=prewarm_list unset: the default place)" : "not readable");
        return NULL;
    }
    LOG("[shader] prewarm assets: list %s (%s)\n", path, dflt ? "the default place" : "NXGLUE_DEBUG_TEST:prewarm_list");
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *t = n > 0 && n < (64l << 20) ? calloc(1, (size_t)n + 1) : NULL;
    if (t && fread(t, 1, (size_t)n, f) != (size_t)n) { free(t); t = NULL; }
    fclose(f);
    return t;
}

// The install step's options (gfxhost_prepare_run) for the run under the run lock; zero: the launch / test runs
typedef struct {
    bool install;  // every builder, no throttle, the state kept for a resume
    int builders;  // 0: cpu_count - 1
    void (*status)(void *user, const ShaderPrepStatus *st);
    void *user;
} PrepOpts;
static PrepOpts prep_opts;
// the file a stage's code comes from (its base name), for the install step's details line
static const char *rec_archive(uint64_t h) {
    const IdxEnt *e = idx_code(h);
    if (!e) return "the code store";
    if (!idx_files[e->file].path) return "the game code";  // (the main module)
    const char *b = strrchr(idx_files[e->file].path, '/');
    return b ? b + 1 : idx_files[e->file].path;
}
// (the launch run: the pipelines are prepared again for a new GPU or driver, or after a skipped install step) one
// on-screen line, the same words as the install step's
static void prep_notice(const char *key, const char *text, const char *arg) {
    HostNotice n = {sizeof n, HOSTNOTICE_INFO, 0, 6000, 1, 0, key, text, NULL, arg};
    gfxhost__toast_post_at(&n, gfxhost__now_ns());
}
static bool prep_run_locked(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel);
static pthread_mutex_t prep_one = PTHREAD_MUTEX_INITIALIZER;  // (one run at a time: the index, the translator)
bool shader_prep_run(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel) {
    pthread_mutex_lock(&prep_one);
    bool ok = prep_run_locked(romfs, progress, cancel);
    pthread_mutex_unlock(&prep_one);
    return ok;
}

static bool prep_run_locked(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel) {
    double t0 = ms_now();
    char *list = NULL;
    // The prepared state (the launch run and the install step; not the test lists or the asset prewarm): nothing to do
    // when this GPU and driver have it all; an unfinished run of the same driver and list goes on where it stopped
    bool keep_state = (prep_bg || prep_opts.install) && !gfxhost__getenv("NXGLUE_DEBUG_TRACE:shader_list") && shader_prewarm_mode() != 2;
    int resume = 0, need = keep_state ? prep_state_needed(&resume) : 1;
    PrepState pst;
    memset(&pst, 0, sizeof pst);
    if (keep_state && !prep_state_now(&pst)) { LOG("[shader] preparation: no GPU device yet\n"); return false; }
    guard_open_now();  // (the last run's unfinished builds into the skip list, before anything builds)
    if (need == 0) {
        LOG("[shader] preparation: the pipelines are prepared for this GPU and driver (%s)%s\n", PREP_STATE_FILE,
            prep_have_list() ? "" : "; no list");
        if (prep_opts.status) prep_opts.status(prep_opts.user, &(ShaderPrepStatus){0});
        return true;
    }
    bool notify = prep_bg && keep_state;  // (the launch run prepares again: one on-screen line while it works)
    if (gfxhost__getenv("NXGLUE_DEBUG_TRACE:shader_list")) {
        FILE *f = fopen(gfxhost__getenv("NXGLUE_DEBUG_TRACE:shader_list"), "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            list = calloc(1, (size_t)(n > 0 ? n : 0) + 1);
            if (n > 0 && fread(list, 1, (size_t)n, f) != (size_t)n) list[0] = 0;
            fclose(f);
        }
    } else list = strdup(shader_prep_shipped_list());
    uint64_t seen_game;
    char *seen = list && !gfxhost__getenv("NXGLUE_DEBUG_TRACE:shader_list") ? shader_seen_read(&seen_game) : NULL;  // (the
                                                         // player's own list: after the shipped one, or alone)
    char *assets = prep_bg && shader_prewarm_mode() == 2 ? asset_list_read() : NULL;  // (after both)
    if (!list || (!*list && (!seen || !*seen) && !assets)) {
        free(list), free(seen), free(assets);
        LOG("[shader] preparation: no variant list\n");
        return false;
    }
    if (!renderer_prepare_begin()) { free(list), free(seen), free(assets); LOG("[shader] preparation: no GPU device yet\n"); return false; }
    if (progress) progress(0, 0);  // (the total once the game files are indexed)
    if (!idx_n) {  // (an index kept from an earlier run of this process, the test lists only, keeps that run's wants)
        const char *lists[2] = {list, seen};
        idx_build(romfs, lists, 2, assets != NULL, cancel);
        LOG("[shader] index: %zu shaders, %d compressed files (%d shaders' code kept of theirs), %d model archives "
            "searched, %d wanted not found\n", idx_n, idx_zfiles, idx_zkept, idx_models, want_missing);
    }
    double t_idx = ms_now() - t0;
    if (idx_n) {  // (the player's list of other game files - none yet, or an update: only what this game has)
        uint64_t game = idx_game_id();
        char *keep = NULL;
        if (seen && seen_game && seen_game != game) {  // (a list without an id yet: kept whole)
            size_t n = 0;
            keep = calloc(1, strlen(seen) + 1);
            for (char *line = seen, *next; *line; line = next) {
                next = strchr(line, '\n');
                size_t l = next ? (size_t)(next - line) : strlen(line);
                next = next ? next + 1 : line + l;
                char one[2048];
                ShaderRec r;
                if (l >= sizeof one) continue;
                memcpy(one, line, l), one[l] = 0;
                if (!shader_rec_parse(one, &r) || !idx_find(r.vs) || (r.kind == 'G' && !idx_find(r.fs))) continue;
                memcpy(keep + n, line, l), n += l, keep[n++] = '\n';
            }
            free(seen);
            seen = strdup(keep);
        }
        shader_seen_prep_done(game, keep);
        free(keep);
    }
    // The records this run prepares, counted first so the count the start screen shows is real: lines that parse,
    // the player's own ones not in the shipped list, and only those whose shaders are in the game files
    int nwork = 0, cap = 0, missing = 0, nshipped = 0;  // (work[0 .. nshipped): the shipped list's)
    int nseen_end = 0;                                    // (work[nseen_end ..): the asset list's, wkind 1 / 2)
    char **work = NULL;
    uint8_t *wkind = NULL;  // 0 a record, 1 an asset record (pipeline), 2 an asset program alone
    SeenVs *svs = NULL;
    int nsvs = 0, flag_n[8] = {0};
#define WORK_ADD(l, k) do { if (nwork == cap) { cap = cap ? cap * 2 : 1024; work = realloc(work, (size_t)cap * sizeof *work); \
                            wkind = realloc(wkind, (size_t)cap); } work[nwork] = (l); wkind[nwork++] = (k); } while (0)
    for (int own = 0; own < 2; own++)  // the shipped list, then the player's own
    for (char *line = own ? seen : list, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        else next = line + strlen(line);
        ShaderRec r;
        if (!shader_rec_parse(line, &r)) continue;
        if (assets && r.kind == 'G') {  // (the asset list borrows these records' attributes and flags)
            if (!(nsvs & 255)) svs = realloc(svs, sizeof *svs * (size_t)(nsvs + 256));
            svs[nsvs++] = (SeenVs){r.vs, line};
            flag_n[r.flags & 7]++;
        }
        if (own && !gfxhost__getenv("NXGLUE_DEBUG_TRACE:shader_list") && shader_seen_shipped(line)) continue;  // (prepared already)
        if (!have_code(r.vs) || (r.kind == 'G' && !have_code(r.fs))) { missing++; continue; }
        WORK_ADD(line, 0);
        if (!own) nshipped = nwork;
    }
    nseen_end = nwork;
    int a_missing = 0, a_lines = 0, a_borrowed = 0;
    if (assets) {
        // the records' flags: the seen list's most common, or what a draw now would record
        uint8_t flags = renderer_record_flags();
        int best = 0;
        for (int i = 0; i < 8; i++) if (flag_n[i] > best) best = flag_n[i], flags = (uint8_t)i;
        if (nsvs) qsort(svs, (size_t)nsvs, sizeof *svs, seenvs_cmp);
        // records with a state first (pipelines), then the programs alone (U lines, P lines without a state)
        for (int pass = 1; pass <= 2; pass++)
        for (const char *line = assets, *next; *line; line = next) {
            next = strchr(line, '\n');
            next = next ? next + 1 : line + strlen(line);
            if (line[0] != 'P' && line[0] != 'U') continue;
            char one[2048], ab[600], rec[2400];
            size_t l = (size_t)(next - line);
            if (l >= sizeof one) continue;
            memcpy(one, line, l), one[l] = 0;
            bool pipe;
            uint64_t vs;
            if (!shader_asset_line(one, rec, sizeof rec, NULL, flags, &pipe, &vs)) continue;
            if ((pass == 1) != pipe) continue;
            a_lines++;
            const char *attr = nsvs ? seen_attr(svs, nsvs, vs, ab, sizeof ab) : NULL;
            if (attr) { a_borrowed++; shader_asset_line(one, rec, sizeof rec, attr, flags, &pipe, &vs); }
            ShaderRec r;
            shader_rec_parse(rec, &r);
            if (!have_code(r.vs) || !have_code(r.fs)) { a_missing++; continue; }
            WORK_ADD(strdup(rec), (uint8_t)(pipe ? 1 : 2));
        }
        LOG("[shader] prewarm assets: %d lines (%d with the seen list's attributes), %d not in the game files, flags %x\n",
            a_lines, a_borrowed, a_missing, flags);
        missing += a_missing;
    }
#undef WORK_ADD
    // done - pending moves both ways a little (builds finish on other threads): the count shown only goes up, and
    // never past the total
    int total = nwork, shown = 0;
#define PREP_REPORT(d) do { int d_ = (d); if (d_ > total) d_ = total; if (d_ > shown) shown = d_; \
                            if (progress) progress(shown, total); } while (0)
    PREP_REPORT(0);
    FILE **files = calloc((size_t)idx_nfiles + 1, sizeof *files);
    int done = 0, prepared = 0, failed = 0, prepared_seen = 0, prepared_assets = 0, prepared_progs = 0, from_store = 0;
    const char *ie = gfxhost__getenv("NXGLUE_DEBUG_TUNE:prewarm_inflight");
    int inflight = ie && atoi(ie) > 0 ? atoi(ie) : PREP_BG_INFLIGHT;
    int builders = 0;
    if (prep_opts.install) {  // (no game runs: every builder but one core, queued two deep each)
        builders = renderer_prepare_builders(true, prep_opts.builders);
        inflight = builders * 2;
    }
    if (resume > nwork) resume = 0;  // (another list or a shorter one: from the start)
    // The guards (shader_guard.h): records whose build took a second or more on this driver go first, each built
    // alone; records a run died building are left to first use. The work order then is not the lists' own: its id
    // goes in the prepared state, and a run stopped in another order starts again (the pipeline cache keeps its builds)
    int *ord = malloc(sizeof *ord * (size_t)(nwork ? nwork : 1));
    uint8_t *heavy = calloc((size_t)(nwork ? nwork : 1), 1);
    int nheavy = 0, guarded = 0;
    uint64_t order = 0;
    if (shader_guard_heavy_count() || shader_guard_suspect_count())  // (heavy records and the suspects of a run that died)
        for (int i = 0; i < nwork; i++) {
            ShaderRec r;
            if (!shader_rec_parse(work[i], &r)) continue;
            uint64_t k = shader_guard_key(r.kind, r.vs, r.fs);
            if (!shader_guard_heavy_ms(k) && !shader_guard_suspect(k)) continue;
            heavy[i] = 1, ord[nheavy++] = i;
            order = (order ^ (uint64_t)(i + 1)) * 0x100000001b3ull;
        }
    for (int i = 0, n = nheavy; i < nwork; i++) if (!heavy[i]) ord[n++] = i;
    if (nheavy) {
        if (!order) order = 1;
        LOG("[shader] guard: %d heavy or suspect records first, each built alone\n", nheavy);
    }
    if (keep_state && resume) {
        PrepState was;
        if (!prep_state_read(&was) || was.order != order) {
            LOG("[shader] preparation: the run that stopped had another work order (heavy records): from the start\n");
            resume = 0;
        }
    }
    pst.order = order;
    if (keep_state) pst.total = nwork;
    if (resume) LOG("[shader] preparation: %d of %d records done before, going on from there\n", resume, nwork);
    ShaderPrepStatus stv = {0, nwork, 0, 0, builders, renderer_cache_bytes(), ""};
    double t_status = 0, t_notice = -1e9;
    char note_arg[48];
    if (notify && nwork) {
        snprintf(note_arg, sizeof note_arg, "%d of %d", resume, nwork);
        prep_notice("gfx.prepare", "Preparing graphics for this GPU: {0}", note_arg);
        t_notice = ms_now();
    }
    uint64_t w0 = renderer_prepare_worker_ns();
    double t_work0 = ms_now(), t_prep = 0;
    int i_end = 0;
    bool last_heavy = false;
    for (int k = 0; k < nwork && !(cancel && *cancel); k++) {
        int i = ord[k];
        i_end = k;
        if (k < resume) { done++; continue; }  // (in the pipeline cache already: kept by the run that stopped)
        ShaderRec r;
        shader_rec_parse(work[i], &r);
        uint64_t gkey = shader_guard_key(r.kind, r.vs, r.fs);
        if (shader_guard_skipped(gkey)) { guarded++, done++; continue; }  // (a run died building it: left to first use)
        // (in the background, NXGLUE_DEBUG_TEST=shader_prep=2) at most PREP_BG_INFLIGHT builds queued: the workers are the
        // game's too (first in, first out), so a draw's own build never waits behind more than that. The install step:
        // two per builder, so cancel stays quick and memory flat. Both: fewer while memory runs short, none under the
        // floor (shader_memgate); a heavy record waits until the builds before it are done, and the next one for it
        bool alone = heavy[i] || last_heavy;
        while ((prep_bg || prep_opts.install) && !(cancel && *cancel)) {
            int lim = shader_memgate(inflight + 1);
            if (alone && lim > 1) lim = 1;
            if (lim && renderer_prepare_pending() < lim) break;
            struct timespec ts = {0, 2000000};
            nanosleep(&ts, NULL);
        }
        if (cancel && *cancel) break;
        last_heavy = heavy[i];
        ShaderBlob bv = {0}, bf = {0};
        uint8_t *dv = code_read(r.vs, &bv, files, &from_store), *df = r.kind == 'G' ? code_read(r.fs, &bf, files, &from_store) : NULL;
        double tp = ms_now();
        if (!dv || (r.kind == 'G' && !df)) missing++;
        else {
            shader_guard_cur = gkey;  // (the backend's jobs for this record take it to the workers)
            int gs = shader_guard_begin(gkey);
            bool ok = renderer_prepare_ex(&r, &bv, &bf, wkind[i] != 2);
            shader_guard_end(gs);
            shader_guard_cur = 0;
            shader_guard_build_ms(gkey, (uint32_t)(ms_now() - tp));  // (the translation here; the builds on the workers)
            if (ok) *(wkind[i] == 2 ? &prepared_progs : wkind[i] ? &prepared_assets : i >= nshipped ? &prepared_seen : &prepared) += 1;
            else failed++;
        }
        t_prep += ms_now() - tp;
        free(dv);
        free(df);
        if ((++done & 7) == 0) PREP_REPORT(done - renderer_prepare_pending());
        double tn = ms_now();
        if (prep_opts.status && tn - t_status >= 250) {  // (the installer's details: 4 a second)
            t_status = tn;
            stv.done = done - renderer_prepare_pending();
            if (stv.done < 0) stv.done = 0;
            stv.missing = missing, stv.failed = failed, stv.cache_bytes = renderer_cache_bytes();
            stv.archive = rec_archive(r.vs);
            prep_opts.status(prep_opts.user, &stv);
        }
        if (notify && tn - t_notice >= 5000) {
            t_notice = tn;
            snprintf(note_arg, sizeof note_arg, "%d of %d", done - renderer_prepare_pending(), nwork);
            prep_notice("gfx.prepare", "Preparing graphics for this GPU: {0}", note_arg);
        }
        if (keep_state && (done & 255) == 0) {  // (resumable: the cache and how far, every 256 records)
            renderer_prepare_save();
            pst.done = done - renderer_prepare_pending() - inflight;
            if (pst.done < resume) pst.done = resume;
            prep_state_write(&pst);
        }
        if (assets && nwork >= 8 && done % (nwork / 4 > 0 ? nwork / 4 : 1) == 0)
            LOG("[shader] prewarm: %d of %d records (%.0f s)\n", done, nwork, (ms_now() - t_work0) / 1e3);
    }
    while (!(cancel && *cancel) && renderer_prepare_pending()) {  // (the last builds)
        PREP_REPORT(done - renderer_prepare_pending());
        struct timespec ts = {0, 5000000};
        nanosleep(&ts, NULL);
    }
    if (!(cancel && *cancel)) renderer_prepare_end();
    else renderer_prepare_save();
    if (prep_opts.install) renderer_prepare_builders(false, 0);
    if (keep_state) {  // (complete: the next launch does nothing until the driver or the list changes)
        pst.complete = !(cancel && *cancel);
        pst.done = pst.complete ? nwork : i_end - renderer_prepare_pending() - inflight;
        if (pst.done < resume) pst.done = resume;
        prep_state_write(&pst);
    }
    if (prep_opts.status) {
        stv.done = pst.complete ? nwork : done, stv.missing = missing, stv.failed = failed;
        stv.cache_bytes = renderer_cache_bytes(), stv.archive = "";
        prep_opts.status(prep_opts.user, &stv);
    }
    if (notify && nwork && !(cancel && *cancel)) {
        snprintf(note_arg, sizeof note_arg, "%d", nwork);
        prep_notice("gfx.prepare", "Graphics prepared for this GPU ({0})", note_arg);
    }
    PREP_REPORT(total);
#undef PREP_REPORT
    if (assets || gfxhost__env_on("NXGLUE_DEBUG_LOG:prewarm_timing", 0))  // (wall and worker time apart: the builds overlap)
        LOG("[shader] prewarm timing: %d records (%d seen, %d asset pipelines, %d asset programs), wall %.1f s, "
            "prep thread %.1f s (translate + queue), worker %.1f s (compile + pipeline builds), inflight %d%s\n",
            nwork, prepared + prepared_seen, prepared_assets, prepared_progs, (ms_now() - t_work0) / 1e3, t_prep / 1e3,
            (double)(renderer_prepare_worker_ns() - w0) / 1e9, inflight, cancel && *cancel ? ", stopped" : "");
    for (int i = nseen_end; i < nwork; i++) free(work[i]);
    free(work);
    free(wkind);
    free(ord);
    free(heavy);
    if (!(cancel && *cancel)) shader_guard_suspects_done();  // (every suspect of this list was built, alone, and the run went on)
    shader_guard_save();  // (the heavy records this run found)
    if (guarded || nheavy)
        LOG("[shader] guard: %d records left to first use (skip list %d), %d built first and alone (heavy list %d, suspects %d)\n",
            guarded, shader_guard_skip_count(), nheavy, shader_guard_heavy_count(), shader_guard_suspect_count());
    free(svs);
    free(assets);
    for (int i = 0; i < idx_nfiles; i++) if (files[i]) fclose(files[i]);
    free(files);
    free(list);
    free(seen);
    LOG("[shader] prepared %d + %d seen before, not found %d%s%s (%d failed; index %zu shaders in %.0f ms, %d stages from the code store, total %.0f ms%s)\n",
        prepared, prepared_seen, missing, cancel && *cancel ? ", " : "", cancel && *cancel ? "skipped" : "", failed, idx_n, t_idx,
        from_store, ms_now() - t0, prep_opts.install ? ", install step" : prep_bg ? ", background" : "");
    if (prep_opts.install)
        LOG("[shader] install step: %d records, %d done before, %d builders, pipeline cache %.1f MB\n", nwork, resume, builders,
            (double)renderer_cache_bytes() / 1048576.0);
    if (prep_bg || prep_opts.install) idx_free(), shader_code_release();  // (one run per process in the background, or the install step: the decompressed archives go)
    return true;
}

static void *prep_bg_main(void *arg) {
    gfxhost__thread_name("nvnh-prep");
    gfxhost__thread_hint(GFXHOST_THREAD_DEFAULT_CORE, 0);
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 19);  // (Linux: this thread only)
    shader_prep_run((const char *)arg, NULL, &prep_bg_cancel);
    return NULL;
}

void shader_prep_boot(const char *romfs) {
    int v = prep_level(), mode = shader_prewarm_mode();
    if (mode == 2 && v != 1) v = 2;  // (assets: in the background with or without NXGLUE_DEBUG_TEST=shader_prep=2)
    if (v == 2 && mode == 0) { LOG("[shader] background preparation off (NXGLUE_DEBUG_TUNE=pipeline_prewarm=off)\n"); return; }
    if (v == 2) {
        if (prep_bg_started || !romfs) return;
        static char dir[1024];
        snprintf(dir, sizeof dir, "%s", romfs);
        prep_bg = true;
        if (pthread_create(&prep_bg_thread, NULL, prep_bg_main, dir) == 0) prep_bg_started = true;
        else LOG("[shader] background preparation: no thread\n");
        return;
    }
    if (!v) return;
    shader_prep_run(romfs, NULL, NULL);
}

// (gfxhost__exec_join, before the workers end) stops the background preparation and waits for it
void shader_prep_bg_stop(void) {
    if (!prep_bg_started) return;
    prep_bg_cancel = 1;
    pthread_join(prep_bg_thread, NULL);
    prep_bg_started = false;
}

// ---- the install step (gfxhost_prepare_run with GFXHOST_PREPARE_F_INSTALL, screen.c; CONTRACTS §1.36)
int shader_prep_needed(void) {
    int resume = 0;
    return prep_state_needed(&resume);
}

typedef struct {
    char romfs[1024];
    int builders;
    volatile int cancel;
    const volatile int *ext_cancel;
    atomic_int finished;
    bool ok;
    pthread_mutex_t mu;
    ShaderPrepStatus st;   // (the latest, under mu)
    char archive[256];
    int have;
} PrepCall;
static void prep_call_status(void *user, const ShaderPrepStatus *st) {
    PrepCall *c = user;
    pthread_mutex_lock(&c->mu);
    c->st = *st;
    snprintf(c->archive, sizeof c->archive, "%s", st->archive ? st->archive : "");
    c->have = 1;
    pthread_mutex_unlock(&c->mu);
}
static void *prep_call_main(void *arg) {
    PrepCall *c = arg;
    gfxhost__thread_name("nvnh-prep-inst");
    pthread_mutex_lock(&prep_one);
    prep_opts = (PrepOpts){true, c->builders, prep_call_status, c};
    c->ok = prep_run_locked(c->romfs, NULL, &c->cancel);
    prep_opts = (PrepOpts){0};
    pthread_mutex_unlock(&prep_one);
    atomic_store(&c->finished, 1);
    return NULL;
}
static void prep_call_deliver(PrepCall *c, void (*status)(void *, const ShaderPrepStatus *), void *ctx) {
    pthread_mutex_lock(&c->mu);
    int have = c->have;
    ShaderPrepStatus s = c->st;
    char archive[256];
    snprintf(archive, sizeof archive, "%s", c->archive);
    c->have = 0;
    pthread_mutex_unlock(&c->mu);
    if (!have || !status) return;
    s.archive = archive;
    status(ctx, &s);
}

// The run on a helper thread; the caller's thread polls the cancel (cancelled(ctx), *cancel) every 50 ms and hands the
// latest status on. 0 done (or nothing to do), 1 stopped, -1 no GPU device.
int shader_prep_install(const char *romfs, int builders, void (*status)(void *ctx, const ShaderPrepStatus *st),
                        int (*cancelled)(void *ctx), void *ctx, const volatile int *cancel) {
    if (!renderer_prepare_begin()) return -1;
    static PrepCall c;   // (one install step at a time: screen.c's lock)
    memset(&c, 0, sizeof c);
    pthread_mutex_init(&c.mu, NULL);
    snprintf(c.romfs, sizeof c.romfs, "%s", romfs);
    c.builders = builders;
    double t0 = ms_now();
    LOG("[shader] install step: start (%s)\n", c.romfs);
    pthread_t t;
    if (pthread_create(&t, NULL, prep_call_main, &c) != 0) prep_call_main(&c);
    else {
        while (!atomic_load(&c.finished)) {
            if (!c.cancel && ((cancel && *cancel) || (cancelled && cancelled(ctx)))) {
                c.cancel = 1;
                LOG("[shader] install step: stopped by the player after %.1f s\n", (ms_now() - t0) / 1e3);
            }
            prep_call_deliver(&c, status, ctx);
            struct timespec ts = {0, 50000000};
            nanosleep(&ts, NULL);
        }
        pthread_join(t, NULL);
    }
    prep_call_deliver(&c, status, ctx);
    pthread_mutex_destroy(&c.mu);
    LOG("[shader] install step: %s after %.1f s\n", c.cancel ? "stopped" : c.ok ? "done" : "not started", (ms_now() - t0) / 1e3);
    if (c.cancel) return 1;
    return c.ok || renderer_prepare_begin() ? 0 : -1;
}
