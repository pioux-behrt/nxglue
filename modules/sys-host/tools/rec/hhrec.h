// tools/rec/hhrec.h: characterisation recordings of a port's services (writer for the port, reader for hhreplay and the
// tests). Header-only: in exactly one file, #define HHREC_IMPLEMENTATION before including it. Plain C11 + pthreads.
// SPDX-License-Identifier: MIT
//
// Why: before a service moves into sys-host (M2 audren / audout, M3 time ...), record what today's port code answers,
// then replay the recording against sys-host as a golden test (tools/rec/hhreplay, make test-golden).
// Recordings hold game-derived bytes (the game's requests, its audio): they stay in tests/golden-local/ (git-ignored)
// and are never committed. Committed fixtures are synthetic (tests/golden/synth.c writes them at test time).
//
// Recording side: the library's recorder tap (tools/rec/hhrec_tap.c, make SYSHOST_REC_TAP=1) for services sys-host serves; for
// a service still in port code, a scratch build hooks the IPC request handler (README.md "Recording" says how).
//   NXGLUE_DEBUG_TRACE=rec=<file>             turns recording on (unset = every call below is a cheap no-op)
//   NXGLUE_DEBUG_TRACE=rec_services=a,b,...   root service names to record (prefix match; "audren:u,audout:u,time:"); unset = all
//   NXGLUE_DEBUG_TRACE=rec_max=<n>            IPC records kept per (root, object name, cmd), contiguous from the first; default 1000
//   NXGLUE_DEBUG_TRACE=rec_buf_kb=<n>         bytes stored per buffer (the hash always covers all of it); default 1024
//   NXGLUE_DEBUG_TRACE=rec_pcm_raw=<n>        audio frames stored raw per renderer (all frames are hashed); default 2000
//   NXGLUE_DEBUG_TRACE=rec_max_mb=<n>         file size cap; default 512 (records past it are counted, not written)
//
// File format (little-endian): "HHREC001" then records { u32 kind; u32 len; u8 payload[len] }.
//   kind 1 META  text, "key=value\n" lines
//   kind 2 IPC   u64 seq, u64 t_ns, u32 obj, u32 type, u32 cmd, u32 result, u32 req_size, u32 resp_size,
//                str name, str root, u8 req[req_size], u8 resp[resp_size],
//                u8 ncopy_in, u8 nmove_in, u8 ncopy_out, u8 nmove_out          (counts: handle values are not stable)
//                u8 nbuf, nbuf x { u8 kind 'x'|'a'|'b'|'c', u8 phase (0 before the handler, 1 after), u16 index,
//                                  u64 addr, u64 size, u64 hash, u32 stored, u8 bytes[stored] }
//                u8 nobj, nobj x { u32 id, str name }                          (objects the reply returned)
//   kind 3 PCM   u32 renderer (1, 2, ... in first-frame order), u64 frame, u32 nframes, u32 channels, u32 format (1 = f32, 2 = s16), u64 hash,
//                u32 stored, u8 bytes[stored]
//   kind 4 SHM   str tag, u64 t_ns, u64 size, u64 hash, u32 stored, u8 bytes[stored]
//   kind 5 MEM   u64 addr, u64 size, u64 hash, u32 stored, u8 bytes[stored]
//                guest memory an audio service read (or got a pointer to) while handling a request, as it was at the
//                moment of the call; written before the IPC record of that request. A replay maps it at the same
//                guest address (so wave data in a memory pool is there again). A repeat with the same (addr, size,
//                hash) is not written twice.
//   str = u16 len + bytes (no NUL). hash = FNV-1a 64 of the full content. obj ids: 1, 2, ... in first-seen order.
#ifndef HHREC_H
#define HHREC_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "../../src/front/nxglue_debug.h"

#define HHREC_MAGIC "HHREC001"
#define HHREC_META 1u
#define HHREC_IPC 2u
#define HHREC_PCM 3u
#define HHREC_SHM 4u
#define HHREC_MEM 5u
#define HHREC_MAX_BUFS 32
#define HHREC_MAX_OBJS 8

// ---- writer (port side)
typedef struct HhrecIpc HhrecIpc;
int hhrec_on(void);                                               // NXGLUE_DEBUG_TRACE=rec set and the file open
void hhrec_meta(const char *key, const char *value);
// Begin one request. svc: the port's object pointer (identity), name: its name, parent: the object that created it
// (NULL for a root service opened through sm:; its root is then its own name). NULL = not recorded (off or filtered).
HhrecIpc *hhrec_ipc_begin(const void *svc, const char *name, uint32_t type, uint32_t cmd, const void *data,
                          uint32_t data_size, int ncopy, int nmove);
// A buffer: phase 0 = before the handler (in-buffers and in-out), 1 = after (out-buffers). host = its host pointer.
void hhrec_ipc_buf(HhrecIpc *r, char kind, int index, uint64_t addr, const void *host, uint64_t size, int phase);
// The reply; objs[i] / obj_names[i]: new objects (their parent is svc). Writes the record and frees r.
void hhrec_ipc_end(HhrecIpc *r, uint32_t result, const void *resp, uint32_t resp_size, int ncopy, int nmove,
                   const void *const *objs, const char *const *obj_names, int nobjs);
// Register a child object created outside a reply (rare); returns its id.
uint32_t hhrec_object(const void *obj, const char *name, const void *parent);
void hhrec_pcm(const void *renderer, uint64_t frame, const void *samples, uint32_t nframes, uint32_t channels, uint32_t format);
void hhrec_shm(const char *tag, const void *p, uint64_t size);
// kind 5; NXGLUE_DEBUG_TRACE=rec_mem_kb cuts one block (default 4096 KB)
void hhrec_mem(uint64_t addr, const void *host, uint64_t size);
void hhrec_close(void);
uint64_t hhrec_fnv(uint64_t h, const void *p, size_t n);
#define HHREC_FNV_SEED 0xcbf29ce484222325ull

// ---- reader
typedef struct HhrecBuf { char kind; uint8_t phase; uint16_t index; uint64_t addr, size, hash; uint32_t stored; const uint8_t *bytes; } HhrecBuf;
typedef struct HhrecRecord {
    uint32_t kind, len;
    const uint8_t *payload;
    // IPC
    uint64_t seq, t_ns;
    uint32_t obj, type, cmd, result, req_size, resp_size;
    char name[128], root[128];
    const uint8_t *req, *resp;
    int ncopy_in, nmove_in, ncopy_out, nmove_out;
    int nbuf;
    HhrecBuf buf[HHREC_MAX_BUFS];
    int nobj;
    uint32_t obj_id[HHREC_MAX_OBJS];
    char obj_name[HHREC_MAX_OBJS][128];
    // PCM
    uint64_t frame, hash;
    uint64_t addr;                       // MEM (size, hash, stored, bytes as for SHM)
    uint32_t nframes, channels, format, stored;
    const uint8_t *bytes;
    // SHM
    char tag[128];
    uint64_t size;
} HhrecRecord;
typedef struct HhrecReader { FILE *f; uint8_t *payload; uint32_t cap; long records; int truncated_tail; char error[160]; } HhrecReader;
int hhrec_read_open(HhrecReader *rd, const char *path);           // 0 = ok
// 1 = a record, 0 = end, -1 = malformed (rd->error). A last record cut short (the port was killed while writing it)
// ends the file: 0, with rd->truncated_tail set.
int hhrec_read_next(HhrecReader *rd, HhrecRecord *out);
void hhrec_read_close(HhrecReader *rd);

// ---- low-level writer on an explicit file (the synthetic fixtures use these; the port uses the env-driven calls)
int hhrec_write_header(FILE *f);
int hhrec_write_record(FILE *f, uint32_t kind, const void *payload, uint32_t len);

#endif // HHREC_H

#ifdef HHREC_IMPLEMENTATION
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

uint64_t hhrec_fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

// a growable byte buffer
typedef struct HhrecBytes { uint8_t *p; size_t n, cap; } HhrecBytes;
static void hhrec__put(HhrecBytes *b, const void *src, size_t n) {
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->n + n) c *= 2;
        uint8_t *q = (uint8_t *)realloc(b->p, c);
        if (!q) return;
        b->p = q, b->cap = c;
    }
    if (n) memcpy(b->p + b->n, src, n);
    b->n += n;
}
static void hhrec__u8(HhrecBytes *b, uint32_t v) { uint8_t x = (uint8_t)v; hhrec__put(b, &x, 1); }
static void hhrec__u16(HhrecBytes *b, uint32_t v) { uint8_t x[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; hhrec__put(b, x, 2); }
static void hhrec__u32(HhrecBytes *b, uint32_t v) {
    uint8_t x[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    hhrec__put(b, x, 4);
}
static void hhrec__u64(HhrecBytes *b, uint64_t v) { hhrec__u32(b, (uint32_t)v); hhrec__u32(b, (uint32_t)(v >> 32)); }
static void hhrec__str(HhrecBytes *b, const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n > 127) n = 127;
    hhrec__u16(b, (uint32_t)n);
    hhrec__put(b, s, n);
}

int hhrec_write_header(FILE *f) { return fwrite(HHREC_MAGIC, 1, 8, f) == 8 ? 0 : -1; }
int hhrec_write_record(FILE *f, uint32_t kind, const void *payload, uint32_t len) {
    HhrecBytes h = { 0 };
    hhrec__u32(&h, kind);
    hhrec__u32(&h, len);
    int ok = h.n == 8 && fwrite(h.p, 1, 8, f) == 8 && (len == 0 || fwrite(payload, 1, len, f) == len);
    free(h.p);
    return ok ? 0 : -1;
}

// ---- the port-side recorder (process-global)
typedef struct HhrecObj { const void *ptr; uint32_t id; char name[64], root[64]; } HhrecObj;
typedef struct HhrecKey { char root[64], name[64]; uint32_t cmd, count; } HhrecKey;
static struct {
    pthread_mutex_t lock;
    int state;                       // 0 unknown, 1 on, -1 off
    FILE *f;
    char services[512];
    uint32_t max_per_key, buf_max, pcm_raw;
    uint64_t max_bytes, written, dropped;
    uint64_t seq, t0;
    HhrecObj *objs;
    uint32_t nobjs, capobjs;
    HhrecKey *keys;
    uint32_t nkeys, capkeys;
    struct { const void *ptr; uint64_t raw_frames; } pcm[16];
} hhrec__g = { PTHREAD_MUTEX_INITIALIZER, 0, NULL, "", 0, 0, 0, 0, 0, 0, 0, 0, NULL, 0, 0, NULL, 0, 0, { { NULL, 0 } } };

static uint64_t hhrec__now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static uint32_t hhrec__env(const char *n, uint32_t def) {
    const char *v = nxglue_getenv(n);
    return v && *v ? (uint32_t)strtoul(v, NULL, 10) : def;
}
static void hhrec__init_locked(void) {
    if (hhrec__g.state) return;
    hhrec__g.state = -1;
    const char *path = nxglue_getenv("NXGLUE_DEBUG_TRACE:rec");
    if (!path || !*path) return;
    hhrec__g.f = fopen(path, "wb");
    if (!hhrec__g.f || hhrec_write_header(hhrec__g.f) != 0) { fprintf(stderr, "[hhrec] cannot write %s\n", path); return; }
    const char *s = nxglue_getenv("NXGLUE_DEBUG_TRACE:rec_services");
    snprintf(hhrec__g.services, sizeof hhrec__g.services, "%s", s ? s : "");
    hhrec__g.max_per_key = hhrec__env("NXGLUE_DEBUG_TRACE:rec_max", 1000);
    hhrec__g.buf_max = hhrec__env("NXGLUE_DEBUG_TRACE:rec_buf_kb", 1024) * 1024u;
    hhrec__g.pcm_raw = hhrec__env("NXGLUE_DEBUG_TRACE:rec_pcm_raw", 2000);
    hhrec__g.max_bytes = (uint64_t)hhrec__env("NXGLUE_DEBUG_TRACE:rec_max_mb", 512) << 20;
    hhrec__g.t0 = hhrec__now();
    hhrec__g.written = 8;
    hhrec__g.state = 1;
    atexit(hhrec_close);
    fprintf(stderr, "[hhrec] recording to %s (services \"%s\", %u per key)\n", path, hhrec__g.services, hhrec__g.max_per_key);
}
int hhrec_on(void) {
    pthread_mutex_lock(&hhrec__g.lock);
    hhrec__init_locked();
    int on = hhrec__g.state == 1;
    pthread_mutex_unlock(&hhrec__g.lock);
    return on;
}
static void hhrec__emit_locked(uint32_t kind, const HhrecBytes *b) {
    if (hhrec__g.state != 1) return;
    if (hhrec__g.written + 8 + b->n > hhrec__g.max_bytes) { hhrec__g.dropped++; return; }
    if (hhrec_write_record(hhrec__g.f, kind, b->p, (uint32_t)b->n) == 0) hhrec__g.written += 8 + b->n;
    fflush(hhrec__g.f);   // (a port killed by its run harness keeps every record but the one being written)
}
void hhrec_meta(const char *key, const char *value) {
    if (!hhrec_on()) return;
    HhrecBytes b = { 0 };
    hhrec__put(&b, key, strlen(key));
    hhrec__put(&b, "=", 1);
    hhrec__put(&b, value, strlen(value));
    hhrec__put(&b, "\n", 1);
    pthread_mutex_lock(&hhrec__g.lock);
    hhrec__emit_locked(HHREC_META, &b);
    pthread_mutex_unlock(&hhrec__g.lock);
    free(b.p);
}
static HhrecObj *hhrec__obj_locked(const void *ptr, const char *name, const void *parent) {
    for (uint32_t i = hhrec__g.nobjs; i-- > 0;)   // (newest first: a freed pointer reused later is a new object)
        if (hhrec__g.objs[i].ptr == ptr && strcmp(hhrec__g.objs[i].name, name ? name : "") == 0) return &hhrec__g.objs[i];
    if (hhrec__g.nobjs == hhrec__g.capobjs) {
        uint32_t c = hhrec__g.capobjs ? hhrec__g.capobjs * 2 : 64;
        HhrecObj *q = (HhrecObj *)realloc(hhrec__g.objs, c * sizeof *q);
        if (!q) return NULL;
        hhrec__g.objs = q, hhrec__g.capobjs = c;
    }
    HhrecObj *o = &hhrec__g.objs[hhrec__g.nobjs++];
    memset(o, 0, sizeof *o);
    o->ptr = ptr, o->id = hhrec__g.nobjs;
    snprintf(o->name, sizeof o->name, "%s", name ? name : "");
    const char *root = o->name;
    if (parent) {
        for (uint32_t i = hhrec__g.nobjs - 1; i-- > 0;)
            if (hhrec__g.objs[i].ptr == parent) { root = hhrec__g.objs[i].root; break; }
    }
    snprintf(o->root, sizeof o->root, "%s", root);
    return o;
}
uint32_t hhrec_object(const void *obj, const char *name, const void *parent) {
    if (!hhrec_on()) return 0;
    pthread_mutex_lock(&hhrec__g.lock);
    HhrecObj *o = hhrec__obj_locked(obj, name, parent);
    uint32_t id = o ? o->id : 0;
    pthread_mutex_unlock(&hhrec__g.lock);
    return id;
}
static int hhrec__wanted(const char *root) {
    const char *s = hhrec__g.services;
    if (!*s) return 1;
    while (*s) {
        const char *e = strchr(s, ',');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n && strncmp(root, s, n) == 0) return 1;
        if (!e) break;
        s = e + 1;
    }
    return 0;
}

// kind 5: a dedupe table (direct mapped on the address); a block already written with the same hash is skipped
static struct { uint64_t addr, size, hash; } hhrec__memtab[8192];
void hhrec_mem(uint64_t addr, const void *host, uint64_t size) {
    if (!host || !size || !hhrec_on()) return;
    uint64_t cut = (uint64_t)hhrec__env("NXGLUE_DEBUG_TRACE:rec_mem_kb", 4096) * 1024u;
    uint64_t n = size > cut ? cut : size;
    uint64_t h = hhrec_fnv(HHREC_FNV_SEED, host, (size_t)n);
    pthread_mutex_lock(&hhrec__g.lock);
    uint32_t slot = (uint32_t)(((addr >> 4) * 0x9E3779B1u) >> 7) & 8191u;
    if (hhrec__memtab[slot].addr == addr && hhrec__memtab[slot].size == n && hhrec__memtab[slot].hash == h) {
        pthread_mutex_unlock(&hhrec__g.lock);
        return;
    }
    hhrec__memtab[slot].addr = addr, hhrec__memtab[slot].size = n, hhrec__memtab[slot].hash = h;
    HhrecBytes b = { 0 };
    hhrec__u64(&b, addr), hhrec__u64(&b, n), hhrec__u64(&b, h), hhrec__u32(&b, (uint32_t)n);
    hhrec__put(&b, host, (size_t)n);
    hhrec__emit_locked(HHREC_MEM, &b);
    pthread_mutex_unlock(&hhrec__g.lock);
    free(b.p);
}

struct HhrecIpc {
    HhrecBytes head, bufs;
    int nbuf;
    const void *svc;
    char root[64], name[64];
    uint64_t seq, t;
    uint32_t obj, type, cmd, req_size;
    int ncopy, nmove;
    HhrecBytes req;
};
HhrecIpc *hhrec_ipc_begin(const void *svc, const char *name, uint32_t type, uint32_t cmd, const void *data,
                          uint32_t data_size, int ncopy, int nmove) {
    if (!hhrec_on()) return NULL;
    pthread_mutex_lock(&hhrec__g.lock);
    HhrecObj *o = hhrec__obj_locked(svc, name, NULL);
    HhrecIpc *r = NULL;
    if (o && hhrec__wanted(o->root)) {
        HhrecKey *k = NULL;
        for (uint32_t i = 0; i < hhrec__g.nkeys; i++)
            if (hhrec__g.keys[i].cmd == cmd && !strcmp(hhrec__g.keys[i].root, o->root) && !strcmp(hhrec__g.keys[i].name, o->name))
                k = &hhrec__g.keys[i];
        if (!k) {
            if (hhrec__g.nkeys == hhrec__g.capkeys) {
                uint32_t c = hhrec__g.capkeys ? hhrec__g.capkeys * 2 : 64;
                HhrecKey *q = (HhrecKey *)realloc(hhrec__g.keys, c * sizeof *q);
                if (q) hhrec__g.keys = q, hhrec__g.capkeys = c;
            }
            if (hhrec__g.nkeys < hhrec__g.capkeys) {
                k = &hhrec__g.keys[hhrec__g.nkeys++];
                memset(k, 0, sizeof *k);
                snprintf(k->root, sizeof k->root, "%s", o->root);
                snprintf(k->name, sizeof k->name, "%s", o->name);
                k->cmd = cmd;
            }
        }
        if (k && k->count < hhrec__g.max_per_key) {
            k->count++;
            r = (HhrecIpc *)calloc(1, sizeof *r);
            if (r) {
                r->svc = svc, r->obj = o->id, r->type = type, r->cmd = cmd, r->ncopy = ncopy, r->nmove = nmove;
                snprintf(r->root, sizeof r->root, "%s", o->root);
                snprintf(r->name, sizeof r->name, "%s", o->name);
                r->seq = ++hhrec__g.seq, r->t = hhrec__now() - hhrec__g.t0;
                r->req_size = data_size;
                hhrec__put(&r->req, data, data_size);
            }
        }
    }
    pthread_mutex_unlock(&hhrec__g.lock);
    return r;
}
void hhrec_ipc_buf(HhrecIpc *r, char kind, int index, uint64_t addr, const void *host, uint64_t size, int phase) {
    if (!r || r->nbuf >= HHREC_MAX_BUFS) return;
    uint32_t stored = size > hhrec__g.buf_max ? hhrec__g.buf_max : (uint32_t)size;
    if (!host) stored = 0;
    hhrec__u8(&r->bufs, (uint8_t)kind);
    hhrec__u8(&r->bufs, (uint32_t)phase);
    hhrec__u16(&r->bufs, (uint32_t)index);
    hhrec__u64(&r->bufs, addr);
    hhrec__u64(&r->bufs, size);
    hhrec__u64(&r->bufs, host ? hhrec_fnv(HHREC_FNV_SEED, host, (size_t)size) : 0);
    hhrec__u32(&r->bufs, stored);
    if (stored) hhrec__put(&r->bufs, host, stored);
    r->nbuf++;
}
void hhrec_ipc_end(HhrecIpc *r, uint32_t result, const void *resp, uint32_t resp_size, int ncopy, int nmove,
                   const void *const *objs, const char *const *obj_names, int nobjs) {
    if (!r) return;
    HhrecBytes b = { 0 };
    hhrec__u64(&b, r->seq);
    hhrec__u64(&b, r->t);
    hhrec__u32(&b, r->obj);
    hhrec__u32(&b, r->type);
    hhrec__u32(&b, r->cmd);
    hhrec__u32(&b, result);
    hhrec__u32(&b, r->req_size);
    hhrec__u32(&b, resp_size);
    hhrec__str(&b, r->name);
    hhrec__str(&b, r->root);
    hhrec__put(&b, r->req.p, r->req.n);
    hhrec__put(&b, resp, resp_size);
    hhrec__u8(&b, (uint32_t)r->ncopy);
    hhrec__u8(&b, (uint32_t)r->nmove);
    hhrec__u8(&b, (uint32_t)ncopy);
    hhrec__u8(&b, (uint32_t)nmove);
    hhrec__u8(&b, (uint32_t)r->nbuf);
    hhrec__put(&b, r->bufs.p, r->bufs.n);
    if (nobjs > HHREC_MAX_OBJS) nobjs = HHREC_MAX_OBJS;
    hhrec__u8(&b, (uint32_t)nobjs);
    pthread_mutex_lock(&hhrec__g.lock);
    for (int i = 0; i < nobjs; i++) {
        HhrecObj *o = hhrec__obj_locked(objs[i], obj_names[i], r->svc);
        hhrec__u32(&b, o ? o->id : 0);
        hhrec__str(&b, obj_names[i]);
    }
    hhrec__emit_locked(HHREC_IPC, &b);
    pthread_mutex_unlock(&hhrec__g.lock);
    free(b.p), free(r->bufs.p), free(r->req.p), free(r);
}
void hhrec_pcm(const void *renderer, uint64_t frame, const void *samples, uint32_t nframes, uint32_t channels, uint32_t format) {
    if (!hhrec_on()) return;
    uint32_t bytes = nframes * channels * (format == 2 ? 2u : 4u);
    pthread_mutex_lock(&hhrec__g.lock);
    int slot = -1;
    for (int i = 0; i < 16; i++)
        if (hhrec__g.pcm[i].ptr == renderer || !hhrec__g.pcm[i].ptr) { slot = i; break; }
    uint32_t stored = 0;
    if (slot >= 0) {
        hhrec__g.pcm[slot].ptr = renderer;
        if (hhrec__g.pcm[slot].raw_frames < hhrec__g.pcm_raw) stored = bytes, hhrec__g.pcm[slot].raw_frames++;
    }
    HhrecBytes b = { 0 };
    hhrec__u32(&b, (uint32_t)(slot + 1));
    hhrec__u64(&b, frame);
    hhrec__u32(&b, nframes);
    hhrec__u32(&b, channels);
    hhrec__u32(&b, format);
    hhrec__u64(&b, hhrec_fnv(HHREC_FNV_SEED, samples, bytes));
    hhrec__u32(&b, stored);
    if (stored) hhrec__put(&b, samples, stored);
    hhrec__emit_locked(HHREC_PCM, &b);
    pthread_mutex_unlock(&hhrec__g.lock);
    free(b.p);
}
void hhrec_shm(const char *tag, const void *p, uint64_t size) {
    if (!hhrec_on()) return;
    HhrecBytes b = { 0 };
    hhrec__str(&b, tag);
    hhrec__u64(&b, hhrec__now() - hhrec__g.t0);
    hhrec__u64(&b, size);
    hhrec__u64(&b, hhrec_fnv(HHREC_FNV_SEED, p, (size_t)size));
    uint32_t stored = size > hhrec__g.buf_max ? hhrec__g.buf_max : (uint32_t)size;
    hhrec__u32(&b, stored);
    hhrec__put(&b, p, stored);
    pthread_mutex_lock(&hhrec__g.lock);
    hhrec__emit_locked(HHREC_SHM, &b);
    pthread_mutex_unlock(&hhrec__g.lock);
    free(b.p);
}
void hhrec_close(void) {
    pthread_mutex_lock(&hhrec__g.lock);
    if (hhrec__g.state == 1) {
        char line[96];
        snprintf(line, sizeof line, "dropped_over_cap=%llu\n", (unsigned long long)hhrec__g.dropped);
        HhrecBytes b = { 0 };
        hhrec__put(&b, line, strlen(line));
        hhrec__emit_locked(HHREC_META, &b);
        free(b.p);
        fclose(hhrec__g.f);
        hhrec__g.f = NULL;
        hhrec__g.state = -1;
    }
    pthread_mutex_unlock(&hhrec__g.lock);
}

// ---- reader
typedef struct HhrecCur { const uint8_t *p, *end; int bad; } HhrecCur;
static const uint8_t *hhrec__take(HhrecCur *c, size_t n) {
    if (c->bad || (size_t)(c->end - c->p) < n) { c->bad = 1; return NULL; }
    const uint8_t *q = c->p;
    c->p += n;
    return q;
}
static uint32_t hhrec__r8(HhrecCur *c) { const uint8_t *q = hhrec__take(c, 1); return q ? q[0] : 0; }
static uint32_t hhrec__r16(HhrecCur *c) { const uint8_t *q = hhrec__take(c, 2); return q ? (uint32_t)q[0] | (uint32_t)q[1] << 8 : 0; }
static uint32_t hhrec__r32(HhrecCur *c) {
    const uint8_t *q = hhrec__take(c, 4);
    return q ? (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24 : 0;
}
static uint64_t hhrec__r64(HhrecCur *c) { uint64_t lo = hhrec__r32(c); return lo | (uint64_t)hhrec__r32(c) << 32; }
static void hhrec__rstr(HhrecCur *c, char *out, size_t cap) {
    uint32_t n = hhrec__r16(c);
    const uint8_t *q = hhrec__take(c, n);
    if (!q) { out[0] = 0; return; }
    if (n >= cap) n = (uint32_t)cap - 1;
    memcpy(out, q, n);
    out[n] = 0;
}
int hhrec_read_open(HhrecReader *rd, const char *path) {
    memset(rd, 0, sizeof *rd);
    rd->f = fopen(path, "rb");
    char magic[8];
    if (!rd->f) { snprintf(rd->error, sizeof rd->error, "cannot open %s", path); return -1; }
    if (fread(magic, 1, 8, rd->f) != 8 || memcmp(magic, HHREC_MAGIC, 8) != 0) {
        snprintf(rd->error, sizeof rd->error, "%s: not an HHREC001 file", path);
        fclose(rd->f), rd->f = NULL;
        return -1;
    }
    return 0;
}
int hhrec_read_next(HhrecReader *rd, HhrecRecord *o) {
    uint8_t h[8];
    size_t got = fread(h, 1, 8, rd->f);
    if (got == 0) return 0;
    if (got != 8) { rd->truncated_tail = 1; return 0; }
    memset(o, 0, sizeof *o);
    o->kind = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
    o->len = (uint32_t)h[4] | (uint32_t)h[5] << 8 | (uint32_t)h[6] << 16 | (uint32_t)h[7] << 24;
    if (o->len > (1u << 30)) { snprintf(rd->error, sizeof rd->error, "record %ld: length %u", rd->records, o->len); return -1; }
    if (o->len > rd->cap) {
        uint8_t *q = (uint8_t *)realloc(rd->payload, o->len);
        if (!q) { snprintf(rd->error, sizeof rd->error, "out of memory"); return -1; }
        rd->payload = q, rd->cap = o->len;
    }
    if (o->len && fread(rd->payload, 1, o->len, rd->f) != o->len) { rd->truncated_tail = 1; return 0; }
    o->payload = rd->payload;
    HhrecCur c = { rd->payload, rd->payload + o->len, 0 };
    if (o->kind == HHREC_IPC) {
        o->seq = hhrec__r64(&c), o->t_ns = hhrec__r64(&c);
        o->obj = hhrec__r32(&c), o->type = hhrec__r32(&c), o->cmd = hhrec__r32(&c), o->result = hhrec__r32(&c);
        o->req_size = hhrec__r32(&c), o->resp_size = hhrec__r32(&c);
        hhrec__rstr(&c, o->name, sizeof o->name);
        hhrec__rstr(&c, o->root, sizeof o->root);
        o->req = hhrec__take(&c, o->req_size);
        o->resp = hhrec__take(&c, o->resp_size);
        o->ncopy_in = (int)hhrec__r8(&c), o->nmove_in = (int)hhrec__r8(&c);
        o->ncopy_out = (int)hhrec__r8(&c), o->nmove_out = (int)hhrec__r8(&c);
        o->nbuf = (int)hhrec__r8(&c);
        if (o->nbuf > HHREC_MAX_BUFS) c.bad = 1;
        for (int i = 0; i < o->nbuf && !c.bad; i++) {
            HhrecBuf *b = &o->buf[i];
            b->kind = (char)hhrec__r8(&c), b->phase = (uint8_t)hhrec__r8(&c), b->index = (uint16_t)hhrec__r16(&c);
            b->addr = hhrec__r64(&c), b->size = hhrec__r64(&c), b->hash = hhrec__r64(&c), b->stored = hhrec__r32(&c);
            b->bytes = hhrec__take(&c, b->stored);
        }
        o->nobj = (int)hhrec__r8(&c);
        if (o->nobj > HHREC_MAX_OBJS) c.bad = 1;
        for (int i = 0; i < o->nobj && !c.bad; i++) {
            o->obj_id[i] = hhrec__r32(&c);
            hhrec__rstr(&c, o->obj_name[i], sizeof o->obj_name[i]);
        }
    } else if (o->kind == HHREC_PCM) {
        o->obj = hhrec__r32(&c), o->frame = hhrec__r64(&c), o->nframes = hhrec__r32(&c), o->channels = hhrec__r32(&c);
        o->format = hhrec__r32(&c), o->hash = hhrec__r64(&c), o->stored = hhrec__r32(&c);
        o->bytes = hhrec__take(&c, o->stored);
    } else if (o->kind == HHREC_SHM) {
        hhrec__rstr(&c, o->tag, sizeof o->tag);
        o->t_ns = hhrec__r64(&c), o->size = hhrec__r64(&c), o->hash = hhrec__r64(&c), o->stored = hhrec__r32(&c);
        o->bytes = hhrec__take(&c, o->stored);
    } else if (o->kind == HHREC_MEM) {
        o->addr = hhrec__r64(&c), o->size = hhrec__r64(&c), o->hash = hhrec__r64(&c), o->stored = hhrec__r32(&c);
        o->bytes = hhrec__take(&c, o->stored);
    } else if (o->kind != HHREC_META) {
        snprintf(rd->error, sizeof rd->error, "record %ld: unknown kind %u", rd->records, o->kind);
        return -1;
    }
    if (c.bad) { snprintf(rd->error, sizeof rd->error, "record %ld (kind %u): payload too short", rd->records, o->kind); return -1; }
    rd->records++;
    return 1;
}
void hhrec_read_close(HhrecReader *rd) {
    if (rd->f) fclose(rd->f);
    free(rd->payload);
    memset(rd, 0, sizeof *rd);
}
#endif // HHREC_IMPLEMENTATION
