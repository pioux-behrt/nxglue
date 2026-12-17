// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/shader_seen.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// The player's own shader list (shader_prep.h): every variant this player's game builds that the shipped list doesn't
// have, kept in cache/shader_seen.txt and prepared after the shipped list on the next start.
//
// Hot path (render thread, once per new pipeline / compute program of the process): the record's text form goes into
// an in-memory queue unless this process queued it already. A writer thread (started at the first record) loads what
// is known (the shipped list and the file), drops records already there and appends the rest in batches about a second
// apart; an atexit handler writes what is still queued. No file I/O on the render thread.
//
// The file is in the shipped list's format (G / C lines, shader_rec_format) plus one header line
// "# shader_seen game <id>": the id of the game files' shaders (shader_seen_prep_done), so a game update drops the
// records whose shaders are gone. Records hold no translator id (they are in NVN terms), so a new translator keeps
// them. Only hashes and pipeline state, as in the shipped list: no game data, no paths. The same goes for the
// "[shader] record ..." log lines (shader_seen_note).
//
// The code store (shader_code.h, cache/shader_code.bin; on with the background preparation) is the other file this
// writer keeps: the code of each stage the game built, so the list's replay needs no reader for the game's archives.
// It is the player's own cache (their game's code, as the SPIR-V cache is its translation): never shipped.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "nvn.h"
#include "hud_sys.h"
#include "shader_code.h"
#include "shader_prep.h"
#include "limit_stats.h"

#define SEEN_FILE "cache/shader_seen.txt"
#define SEEN_MAX 20000  // records kept at most (default; NXGLUE_DEBUG_TUNE=shader_seen_max, a profile value)
// NXGLUE_DEBUG_TUNE=shader_seen_max=<n> (1000 .. 1000000): the records the list keeps; the code store's cap scales with it
// (64 MB per 20000). Read once, on the writer thread. Past it: counted (limit_stats.h) and logged once.
static size_t seen_max(void) {
    static size_t m;
    if (!m) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:shader_seen_max");
        long v = e ? atol(e) : SEEN_MAX;
        m = v < 1000 ? 1000 : v > 1000000 ? 1000000 : (size_t)v;
    }
    return m;
}

bool shader_seen_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:shader_seen");
        v = !(e && *e && !atoi(e));
    }
    return v;
}

// ------------------------------------------------------------------ a set of line hashes (open addressing, 0 = empty)
typedef struct { uint64_t *t; size_t cap, n; } HSet;

static uint64_t line_hash(const char *l, size_t n) {
    uint64_t h = shader_code_hash((const uint8_t *)l, n);
    return h ? h : 1;
}

static bool hs_add(HSet *s, uint64_t h) {  // false: already there
    if (s->n * 2 >= s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 4096;
        uint64_t *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < s->cap; i++)
            if (s->t[i]) {
                size_t j = s->t[i] & (cap - 1);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = s->t[i];
            }
        free(s->t);
        s->t = t, s->cap = cap;
    }
    size_t j = h & (s->cap - 1);
    while (s->t[j]) {
        if (s->t[j] == h) return false;
        j = (j + 1) & (s->cap - 1);
    }
    s->t[j] = h;
    s->n++;
    return true;
}

static bool hs_has(const HSet *s, uint64_t h) {
    if (!s->cap) return false;
    for (size_t j = h & (s->cap - 1); s->t[j]; j = (j + 1) & (s->cap - 1))
        if (s->t[j] == h) return true;
    return false;
}

// Each G / C line of text (trimmed of \r) -> fn
static void each_record(const char *text, void (*fn)(const char *line, size_t n, void *ctx), void *ctx) {
    for (const char *p = text; p && *p;) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        size_t m = n;
        while (m && (p[m - 1] == '\r' || p[m - 1] == ' ')) m--;
        if (m && (p[0] == 'G' || p[0] == 'C')) fn(p, m, ctx);
        p += n + (e != NULL);
    }
}

static void add_line(const char *l, size_t n, void *s) { hs_add(s, line_hash(l, n)); }

static HSet shipped;  // the shipped list's records (built once, read-only after)
static void shipped_load_once(void) { each_record(shader_prep_shipped_list(), add_line, &shipped); }
static void shipped_load(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, shipped_load_once);
}

bool shader_seen_shipped(const char *line) {
    shipped_load();
    return hs_has(&shipped, line_hash(line, strlen(line)));
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *d = n >= 0 ? calloc(1, (size_t)n + 1) : NULL;
    if (d && n > 0 && fread(d, 1, (size_t)n, f) != (size_t)n) d[0] = 0;
    fclose(f);
    return d;
}

static uint8_t *read_bin(const char *path, size_t *n) {
    *n = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = l > 0 ? malloc((size_t)l) : NULL;
    if (d && fread(d, 1, (size_t)l, f) != (size_t)l) { free(d); d = NULL; }
    fclose(f);
    if (d) *n = (size_t)l;
    return d;
}

// ------------------------------------------------------------------ the queue and the writer
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;   // the queue, the process set
static pthread_cond_t q_cond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t f_lock = PTHREAD_MUTEX_INITIALIZER;   // the file, the known set
static HSet q_seen;     // queued by this process
static char **q_tab;
static size_t q_n, q_cap;
static bool writer_started;

static HSet known;      // the shipped list and the file
static bool known_loaded;
static size_t file_n;   // records in the file
static uint64_t game_id;  // (shader_seen_prep_done; 0: not known yet)

static void known_load(void) {  // (f_lock held)
    if (known_loaded) return;
    known_loaded = true;
    shipped_load();
    for (size_t i = 0; i < shipped.cap; i++)
        if (shipped.t[i]) hs_add(&known, shipped.t[i]);
    char *d = read_all(SEEN_FILE);
    size_t before = known.n;
    each_record(d, add_line, &known);
    file_n = known.n - before;
    free(d);
}

static void write_batch(void) {  // (f_lock held) everything queued -> the file
    pthread_mutex_lock(&q_lock);
    char **tab = q_tab;
    size_t n = q_n;
    q_tab = NULL, q_n = q_cap = 0;
    pthread_mutex_unlock(&q_lock);
    if (!n) return;
    known_load();
    FILE *f = NULL;
    for (size_t i = 0; i < n; i++) {
        uint64_t h = line_hash(tab[i], strlen(tab[i]));
        if (!hs_has(&known, h) && file_n >= seen_max()) {
            if (gfxhost__lim_count(GFXHOST_LIM_SEEN) == 1) LOG("[shader] seen list full (%zu records, NXGLUE_DEBUG_TUNE=shader_seen_max): later shaders not kept\n", seen_max());
        } else if (!hs_has(&known, h)) {
            if (!f) {
                struct stat sb;
                mkdir("cache", 0755);
                bool fresh = stat(SEEN_FILE, &sb) != 0 || sb.st_size == 0;
                f = fopen(SEEN_FILE, "ab");
                if (f && fresh && game_id) fprintf(f, "# shader_seen game %016llx\n", (unsigned long long)game_id);
            }
            if (f && fprintf(f, "%s\n", tab[i]) > 0) { hs_add(&known, h); file_n++; }
        }
        free(tab[i]);
    }
    free(tab);
    if (f) fclose(f);
}

// ------------------------------------------------------------------ the code store (shader_code.h)
// Its queue is the seen list's (q_lock) and its writer the same thread; the file is under f_lock.
#define CODE_FILE "cache/shader_code.bin"
#define CODE_MAX_BYTES (64ull << 20)  // the file stops growing here (one route of a game: ~350 stages, a few MB), per SEEN_MAX records
static uint64_t code_max_bytes(void) { return CODE_MAX_BYTES / SEEN_MAX * seen_max(); }
static HSet c_seen;        // queued by this process
static uint8_t **c_tab;    // records in the file's form, queued
static size_t c_n, c_cap;
static HSet c_known;       // in the file
static bool c_known_loaded, c_full_told;
static uint64_t c_file_size;
static uint8_t *c_buf;     // (the preparation's lookups) the file as loaded, and its index
static ScodeIdx c_idx;
static bool c_loaded;

bool shader_code_on(void) {
    static int v = -1;
    if (v < 0) v = shader_seen_on() && shader_prep_background();
    return v;
}

static void code_known_load(void) {  // (f_lock held) the file's records; a torn or wrong tail is cut off
    if (c_known_loaded) return;
    c_known_loaded = true;
    size_t n;
    uint8_t *d = read_bin(CODE_FILE, &n);
    ScodeIdx x = {0};
    size_t good = d ? scode_parse(d, n, shader_code_hash, &x) : 0;
    for (size_t i = 0; i < x.n; i++) hs_add(&c_known, x.e[i].hash);
    if (d && good < n) {
        LOG("[shader] code store: %zu bytes past the last good record cut off\n", n - good);
        shader_cache_write(CODE_FILE, d, good);
    }
    c_file_size = good;
    free(x.e);
    free(d);
}

static void code_write_batch(void) {  // (f_lock held) the queued code -> the file
    pthread_mutex_lock(&q_lock);
    uint8_t **tab = c_tab;
    size_t n = c_n;
    c_tab = NULL, c_n = c_cap = 0;
    pthread_mutex_unlock(&q_lock);
    if (!n) return;
    code_known_load();
    FILE *f = NULL;
    for (size_t i = 0; i < n; i++) {
        uint64_t h;
        uint32_t len;
        memcpy(&h, tab[i], 8), memcpy(&len, tab[i] + 16, 4);
        size_t sz = scode_rec_size(len);
        if (!hs_has(&c_known, h)) {
            if (c_file_size + sz > code_max_bytes()) {
                gfxhost__lim_count(GFXHOST_LIM_CODE);
                if (!c_full_told) c_full_told = true, LOG("[shader] code store full (%llu MB)\n", (unsigned long long)(code_max_bytes() >> 20));
            } else {
                if (!f) {
                    mkdir("cache", 0755);
                    f = fopen(CODE_FILE, "ab");
                    if (f && !c_file_size && fwrite(SCODE_MAGIC, 1, SCODE_MAGIC_LEN, f) == SCODE_MAGIC_LEN) c_file_size = SCODE_MAGIC_LEN;
                }
                if (f && c_file_size && fwrite(tab[i], 1, sz, f) == sz) { hs_add(&c_known, h); c_file_size += sz; }
            }
        }
        free(tab[i]);
    }
    free(tab);
    if (f) fclose(f);
}

static pthread_t writer_thread;  // (owned core only: joinable)
static bool writer_joinable, writer_leave;
static pthread_cond_t leave_cond = PTHREAD_COND_INITIALIZER;
static void *writer(void *arg) {
    gfxhost__thread_name("nvnh-seenwr");
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&q_lock);
        while (!q_n && !c_n && !writer_leave) pthread_cond_wait(&q_cond, &q_lock);
        if (writer_leave) { pthread_mutex_unlock(&q_lock); return NULL; }  // (the batch: at_exit, an exit handler)
        // gather a batch for a second (new pipelines come in bursts); only a shutdown cuts it short
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        while (!writer_leave && pthread_cond_timedwait(&leave_cond, &q_lock, &ts) == 0) {}
        bool leave = writer_leave;
        pthread_mutex_unlock(&q_lock);
        if (leave) return NULL;
        pthread_mutex_lock(&f_lock);
        write_batch();
        code_write_batch();
        pthread_mutex_unlock(&f_lock);
    }
    return NULL;
}

void gfxhost__seen_join(void);
void gfxhost__seen_join(void) {  // (gfxhost__core_shutdown; an owned core only)
    pthread_mutex_lock(&q_lock);
    bool j = writer_joinable;
    writer_leave = true, writer_joinable = false;
    pthread_cond_broadcast(&q_cond);
    pthread_cond_broadcast(&leave_cond);
    pthread_mutex_unlock(&q_lock);
    if (j) pthread_join(writer_thread, NULL);
}

static void at_exit(void) {
    if (pthread_mutex_trylock(&f_lock)) return;  // (the writer is at it, or quit came from inside it)
    write_batch();
    code_write_batch();
    pthread_mutex_unlock(&f_lock);
}

static void writer_start_locked(void) {  // (q_lock held) the writer thread, at the first record or code
    if (writer_started) return;
    writer_started = true;
    pthread_t t;
    if (pthread_create(&t, NULL, writer, NULL) == 0) {
        if (gfxhost__core_owned) writer_thread = t, writer_joinable = true;  // (gfxhost__core_shutdown joins it)
        else pthread_detach(t);
    }
    gfxhost__on_exit(at_exit);
}

void shader_code_note(uint64_t h, const uint8_t *code, uint32_t const_offset, uint32_t const_size) {
    if (!h || !code || !const_offset || !shader_code_on()) return;
    uint32_t len = const_offset + const_size;
    if (len < const_offset || len > SCODE_MAX_LEN) return;
    pthread_mutex_lock(&q_lock);
    if (hs_add(&c_seen, h)) {
        uint8_t *r = malloc(scode_rec_size(len));
        if (r) {
            scode_rec_write(r, h, const_offset, const_size, code);
            if (c_n == c_cap) c_tab = realloc(c_tab, sizeof *c_tab * (c_cap = c_cap ? c_cap * 2 : 64));
            c_tab[c_n++] = r;
            writer_start_locked();
            pthread_cond_signal(&q_cond);
        }
    }
    pthread_mutex_unlock(&q_lock);
}

static void code_index_load(void) {  // (f_lock held)
    if (c_loaded) return;
    c_loaded = true;
    size_t n;
    c_buf = read_bin(CODE_FILE, &n);
    if (c_buf) scode_parse(c_buf, n, shader_code_hash, &c_idx);
}

bool shader_code_has(uint64_t h) {
    if (!h || !shader_code_on()) return false;
    pthread_mutex_lock(&f_lock);
    code_index_load();
    bool r = scode_find(&c_idx, h) != NULL;
    pthread_mutex_unlock(&f_lock);
    return r;
}

uint8_t *shader_code_get(uint64_t h, ShaderBlob *b) {
    if (!h || !shader_code_on()) return NULL;
    pthread_mutex_lock(&f_lock);
    code_index_load();
    const ScodeEnt *e = scode_find(&c_idx, h);
    uint8_t *d = e ? calloc(1, (size_t)e->len + 0x100) : NULL;  // (zero padding past the constants, as blob_read)
    if (d) {
        memcpy(d, c_buf + e->off, e->len);
        *b = (ShaderBlob){d, e->len, NULL, e->const_offset, e->const_size};
    }
    pthread_mutex_unlock(&f_lock);
    return d;
}

void shader_code_release(void) {
    pthread_mutex_lock(&f_lock);
    free(c_buf), free(c_idx.e);
    c_buf = NULL, c_idx = (ScodeIdx){0}, c_loaded = false;
    pthread_mutex_unlock(&f_lock);
}

void shader_seen_note(const ShaderRec *r) {
    if (!shader_seen_on() || !r->vs || (r->kind == 'G' && !r->fs)) return;
    char line[2048];
    shader_rec_format(r, line, sizeof line);
    pthread_mutex_lock(&q_lock);
    if (hs_add(&q_seen, line_hash(line, strlen(line)))) {
        // Each record the shipped list lacks goes in the log too (once a run, already in the player's file or not),
        // so a log attached to an issue can be merged into the list like a shader_seen.txt (tools/shader_list_merge.py).
        if (!shader_seen_shipped(line)) LOG("[shader] record %s\n", line);
        if (q_n == q_cap) q_tab = realloc(q_tab, sizeof *q_tab * (q_cap = q_cap ? q_cap * 2 : 256));
        q_tab[q_n++] = strdup(line);
        writer_start_locked();
        pthread_cond_signal(&q_cond);
    }
    pthread_mutex_unlock(&q_lock);
}

// ------------------------------------------------------------------ preparation (shader_prep.c)
char *shader_seen_read(uint64_t *file_game) {
    *file_game = 0;
    if (!shader_seen_on()) return NULL;
    pthread_mutex_lock(&f_lock);
    char *d = read_all(SEEN_FILE);
    pthread_mutex_unlock(&f_lock);
    unsigned long long g;
    if (d && sscanf(d, "# shader_seen game %llx", &g) == 1) *file_game = g;
    return d;
}

void shader_seen_prep_done(uint64_t game, const char *keep) {
    if (!shader_seen_on()) return;
    pthread_mutex_lock(&f_lock);
    game_id = game;
    if (keep) {  // another game: the records whose shaders it still has, under its id
        size_t n = strlen(keep);
        char *d = malloc(n + 64);
        int o = snprintf(d, 64, "# shader_seen game %016llx\n", (unsigned long long)game);
        memcpy(d + o, keep, n);
        shader_cache_write(SEEN_FILE, d, (size_t)o + n);
        free(d);
        if (known_loaded) {  // (written records now gone stay known: this run doesn't add them again)
            HSet k = {0};
            each_record(keep, add_line, &k);
            file_n = k.n;
            free(k.t);
        }
    }
    pthread_mutex_unlock(&f_lock);
}
