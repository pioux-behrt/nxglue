// sys-host: the virtual RomFS image (include/syshost_romfs.h). File reads only.
// SPDX-License-Identifier: MIT
//
// Image layout (the one the ports' romfs_build() writes, and the game's own): a 0x50-byte header (ten u64: header
// size, dir hash offset/size, dir entries offset/size, file hash offset/size, file entries offset/size, data offset
// 0x200), zeros to 0x200, the file data (each file 16-byte aligned, zeros between), then from the next 4-byte boundary
// the dir hash buckets, dir entries, file hash buckets and file entries. Directories and files are sorted by name
// (strcmp, bytes); the table order is: root, then per directory its files and subdirectories, then each subdirectory's
// own lists, depth first (romfs_build's flatten()). Names starting with '.' are skipped; links are followed; folders
// more than 32 levels down are left out (as romfs_build does). Entries are found by name hash, so the order only has
// to match the image the ports have been writing for byte identity.
//
// Mod layers (version 3, CONTRACTS 4.12): each layer folder is walked into the same tree before the sort and the
// flatten, top layer first, so the first layer to reach a path wins it and the base folder is what is left. A file
// that replaces a base file keeps the base spelling and its place; the tables are then built as for any folder, so
// with no layer nothing here runs and the image is the version 2 one.
//
// Base sources (version 4): a source's walk builds the same tree the folder scan does (its files carry the source id
// in place of a host path), then the same layers, sort, flatten and tables run. A read of a source file goes to the
// source's read; the folder path pays one pointer test for it (Entry.host).
//
// Layouts (version 5): the same tree, flatten and order; layout CTR (3DS level 3) stores names as UTF-16LE (hashed
// per unit), puts a 0x28-byte u32 header and the tables first and the data after them (16-byte aligned). The served
// image is then: `head` (header + tables, or the NX header page), the data, and (NX only) the tables blob.
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#define _FILE_OFFSET_BITS 64  // (32-bit hosts: images and files over 2 GB)
#include "syshost_romfs.h"
#include "syshost_gamedata.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <stddef.h>
#include <time.h>
#ifdef _WIN32
#  include <io.h>
#  include <windows.h>
#else
#  include <sys/resource.h>
#  include <unistd.h>
#endif

#define EMPTY 0xFFFFFFFFu
#define DATA_START SYSHOST_ROMFS_DATA_START
#define MAX_DEPTH 32

// ---------------------------------------------------------------- host file reads
#ifndef O_CLOEXEC
#  define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#  define O_BINARY 0
#endif
static int host_open(const char *p) { return open(p, O_RDONLY | O_CLOEXEC | O_BINARY); }
static int64_t host_pread(int fd, void *dst, uint64_t n, uint64_t off) {
    uint8_t *d = dst;
    uint64_t done = 0;
    while (done < n) {
#ifdef _WIN32
        OVERLAPPED ov = {0};
        ov.Offset = (DWORD)(off + done), ov.OffsetHigh = (DWORD)((off + done) >> 32);
        DWORD want = n - done > 0x40000000u ? 0x40000000u : (DWORD)(n - done), got = 0;
        if (!ReadFile((HANDLE)_get_osfhandle(fd), d + done, want, &got, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            errno = EIO;
            return -1;
        }
        if (!got) break;
#else
        ssize_t got = pread(fd, d + done, (size_t)(n - done), (off_t)(off + done));
        if (got < 0) { if (errno == EINTR) continue; return -1; }
        if (!got) break;
#endif
        done += (uint64_t)got;
    }
    return (int64_t)done;
}
static uint64_t now_us(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

// ---------------------------------------------------------------- the folder tree
typedef struct Dir Dir;
typedef struct File {
    char *name, *host, *path;  // name, host file, RomFS path
    uint64_t size, data_off;   // data_off: from DATA_START
    uint32_t off;              // entry offset in the file table
    Dir *parent;
    // layers (version 3)
    int32_t layer;             // the layer serving it, -1 the base folder
    int32_t conflict;          // its row in the conflict report, -1 none
    bool base;                 // the base folder has this path
    char *base_host;           // a base file a layer replaced: its own host file (aliases still serve it)
    uint64_t base_size;
    // base sources (version 4): host NULL = the source's file sid
    uint64_t sid, base_sid;
    bool replaced;             // a layer replaced this base file (base_* hold the base's own)
} File;
struct Dir {
    char *name;
    Dir *parent;
    Dir **dirs;
    File **files;
    int ndirs, nfiles;
    uint32_t off;  // entry offset in the directory table
};

static char *dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}
static char *join(const char *a, const char *b) {
    size_t na = strlen(a), nb = strlen(b);
    char *p = malloc(na + nb + 2);
    if (!p) return NULL;
    memcpy(p, a, na), p[na] = '/', memcpy(p + na + 1, b, nb + 1);
    return p;
}
static int by_name_dir(const void *a, const void *b) { return strcmp((*(Dir *const *)a)->name, (*(Dir *const *)b)->name); }
static int by_name_file(const void *a, const void *b) { return strcmp((*(File *const *)a)->name, (*(File *const *)b)->name); }

static void free_tree(Dir *d) {
    if (!d) return;
    for (int i = 0; i < d->ndirs; i++) free_tree(d->dirs[i]);
    for (int i = 0; i < d->nfiles; i++)
        free(d->files[i]->name), free(d->files[i]->host), free(d->files[i]->path), free(d->files[i]->base_host), free(d->files[i]);
    free(d->dirs), free(d->files), free(d->name), free(d);
}

// rel: this directory's RomFS path ("" for the root)
static Dir *scan(const char *host, const char *name, const char *rel, Dir *parent, int depth, bool *oom) {
    if (depth > MAX_DEPTH) return NULL;
    DIR *dh = opendir(host);
    if (!dh) return NULL;
    Dir *dir = calloc(1, sizeof *dir);
    if (!dir || !(dir->name = dup_str(name))) { free(dir); closedir(dh); *oom = true; return NULL; }
    dir->parent = parent;
    int cd = 0, cf = 0;
    struct dirent *e;
    while ((e = readdir(dh)) && !*oom) {
        if (e->d_name[0] == '.') continue;  // ".", "..", and hidden files (.DS_Store) aren't the game's
        char *p = join(host, e->d_name);
        if (!p) { *oom = true; break; }
        struct stat st;
        if (stat(p, &st) != 0) { free(p); continue; }
        if (S_ISDIR(st.st_mode)) {
            char *crel = rel[0] ? join(rel, e->d_name) : dup_str(e->d_name);
            Dir *c = crel ? scan(p, e->d_name, crel, dir, depth + 1, oom) : NULL;
            if (!crel) *oom = true;
            free(p), free(crel);
            if (!c) continue;
            if (dir->ndirs == cd) {
                Dir **n = realloc(dir->dirs, sizeof *n * (size_t)(cd = cd ? cd * 2 : 8));
                if (!n) { free_tree(c); *oom = true; break; }
                dir->dirs = n;
            }
            dir->dirs[dir->ndirs++] = c;
        } else if (S_ISREG(st.st_mode)) {
            File *f = calloc(1, sizeof *f);
            if (f) f->name = dup_str(e->d_name), f->path = rel[0] ? join(rel, e->d_name) : dup_str(e->d_name);
            if (!f || !f->name || !f->path) {
                if (f) free(f->name), free(f->path), free(f);
                free(p);
                *oom = true;
                break;
            }
            f->host = p, f->size = (uint64_t)st.st_size, f->parent = dir;
            f->layer = -1, f->conflict = -1, f->base = true;
            if (dir->nfiles == cf) {
                File **n = realloc(dir->files, sizeof *n * (size_t)(cf = cf ? cf * 2 : 16));
                if (!n) { free(f->name), free(f->host), free(f->path), free(f); *oom = true; break; }
                dir->files = n;
            }
            dir->files[dir->nfiles++] = f;
        } else {
            free(p);
        }
    }
    closedir(dh);
    if (dir->ndirs) qsort(dir->dirs, (size_t)dir->ndirs, sizeof *dir->dirs, by_name_dir);
    if (dir->nfiles) qsort(dir->files, (size_t)dir->nfiles, sizeof *dir->files, by_name_file);
    return dir;
}

typedef struct { Dir **dirs; File **files; int nd, nf, cd, cf; bool oom; } Lists;
static void push_dir(Lists *l, Dir *d) {
    if (l->nd == l->cd) {
        Dir **n = realloc(l->dirs, sizeof *n * (size_t)(l->cd = l->cd ? l->cd * 2 : 64));
        if (!n) { l->oom = true; return; }
        l->dirs = n;
    }
    l->dirs[l->nd++] = d;
}
static void flatten(Dir *d, Lists *l) {
    for (int i = 0; i < d->nfiles && !l->oom; i++) {
        if (l->nf == l->cf) {
            File **n = realloc(l->files, sizeof *n * (size_t)(l->cf = l->cf ? l->cf * 2 : 256));
            if (!n) { l->oom = true; return; }
            l->files = n;
        }
        l->files[l->nf++] = d->files[i];
    }
    for (int i = 0; i < d->ndirs && !l->oom; i++) push_dir(l, d->dirs[i]);
    for (int i = 0; i < d->ndirs && !l->oom; i++) flatten(d->dirs[i], l);
}

// the RomFS name hash and bucket count (as the game's RomFS code computes them)
static uint32_t name_hash(uint32_t parent, const char *name, size_t len) {
    uint32_t h = parent ^ 123456789u;
    for (size_t i = 0; i < len; i++) h = ((h >> 5) | (h << 27)) ^ (unsigned char)name[i];
    return h;
}
static uint32_t bucket_count(uint32_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    uint32_t c = n;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 || c % 11 == 0 || c % 13 == 0 || c % 17 == 0) c++;
    return c;
}
static uint32_t align4(uint32_t x) { return (x + 3) & ~3u; }
static uint64_t align16(uint64_t x) { return (x + 15) & ~15ull; }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

// a name as the layout stores it: UTF-8 bytes (NX) or UTF-16LE (CTR; a byte that is not part of valid UTF-8 becomes
// U+FFFD). Returns the stored byte length; writes it to out when out is not NULL.
static uint32_t utf8_next(const unsigned char *s, size_t n, size_t *i) {
    unsigned c = s[*i];
    uint32_t cp;
    size_t k;
    if (c < 0x80) { (*i)++; return c; }
    if (c >= 0xC2 && c <= 0xDF) cp = c & 0x1F, k = 1;
    else if (c >= 0xE0 && c <= 0xEF) cp = c & 0x0F, k = 2;
    else if (c >= 0xF0 && c <= 0xF4) cp = c & 0x07, k = 3;
    else { (*i)++; return 0xFFFD; }
    if (*i + k >= n) { (*i)++; return 0xFFFD; }   // (cut short)
    for (size_t j = 1; j <= k; j++)
        if ((s[*i + j] & 0xC0) != 0x80) { (*i)++; return 0xFFFD; }
    for (size_t j = 1; j <= k; j++) cp = (cp << 6) | (s[*i + j] & 0x3F);
    if ((k == 2 && cp < 0x800) || (k == 3 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF)) {
        (*i)++;
        return 0xFFFD;
    }
    *i += k + 1;
    return cp;
}
static uint32_t name_store(uint32_t layout, const char *name, uint8_t *out) {
    size_t n = strlen(name);
    if (layout != SYSHOST_ROMFS_LAYOUT_CTR) {
        if (out) memcpy(out, name, n);
        return (uint32_t)n;
    }
    uint32_t len = 0;
    for (size_t i = 0; i < n;) {
        uint32_t cp = utf8_next((const unsigned char *)name, n, &i);
        uint16_t u[2];
        int k = 1;
        if (cp >= 0x10000) cp -= 0x10000, u[0] = (uint16_t)(0xD800 | (cp >> 10)), u[1] = (uint16_t)(0xDC00 | (cp & 0x3FF)), k = 2;
        else u[0] = (uint16_t)cp;
        for (int j = 0; j < k; j++, len += 2)
            if (out) out[len] = (uint8_t)u[j], out[len + 1] = (uint8_t)(u[j] >> 8);
    }
    return len;
}
// the name hash over a stored name: per byte (NX) or per UTF-16 unit (CTR)
static uint32_t stored_hash(uint32_t layout, uint32_t parent, const uint8_t *name, uint32_t len) {
    if (layout != SYSHOST_ROMFS_LAYOUT_CTR) return name_hash(parent, (const char *)name, len);
    uint32_t h = parent ^ 123456789u;
    for (uint32_t i = 0; i + 1 < len; i += 2) h = ((h >> 5) | (h << 27)) ^ (uint32_t)(name[i] | name[i + 1] << 8);
    return h;
}

// ---------------------------------------------------------------- the handle
typedef struct Entry { char *path, *host; uint64_t start, size, sid; int32_t layer; bool replaced; } Entry;  // start: in the image; host NULL: source file sid
typedef struct Slot { int fd, pins; uint32_t file; uint64_t used; } Slot;

struct SyshostRomfs {
    char *source;                  // the folder (for describe)
    uint64_t size;
    uint8_t *head;                 // bytes [0, head_size): NX the 0x200 header page; CTR header + tables + padding
    uint64_t head_size;
    uint32_t layout;               // SYSHOST_ROMFS_LAYOUT_*
    uint8_t *tables;               // NX: dir hash .. file entries, one blob at tables_off (CTR: none, tables_off = size)
    uint64_t tables_off, tables_size;
    Entry *files;                  // by start
    uint32_t nfiles, ndirs;
    uint32_t *by_path;             // file indices sorted by path
    uint64_t data_bytes, layout_us, nofile_soft, nofile_hard;
    pthread_mutex_t lock;          // slots, tick, counters
    Slot *slots;
    uint32_t nslots, open_fds, peak_fds;
    uint64_t tick, reads, read_bytes, opens;
    // layers (version 3)
    char **layer_names;            // n_layers copies
    uint32_t n_layers;
    SyshostRomfsConflict *conflicts;
    uint32_t n_conflicts, cap_conflicts;
    uint32_t mod_files, mod_replaced, mod_added, mod_shadowed, mod_skipped, mod_ambiguous, mod_dirs;
    // base source (version 4)
    SyshostRomfsSource src;
    bool has_src;
    uint64_t src_reads, src_read_bytes, src_read_us;   // (atomics)
};

static void set_why(char *why, size_t n, const char *fmt, const char *a) { if (why && n) snprintf(why, n, fmt, a); }

static void limits(SyshostRomfs *r) {
#ifndef _WIN32
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {
        r->nofile_soft = rl.rlim_cur == RLIM_INFINITY ? UINT64_MAX : (uint64_t)rl.rlim_cur;
        r->nofile_hard = rl.rlim_max == RLIM_INFINITY ? UINT64_MAX : (uint64_t)rl.rlim_max;
    }
#else
    r->nofile_soft = 512, r->nofile_hard = 8192;  // (the CRT's default and maximum descriptor tables)
#endif
}
static uint32_t pick_fds(const SyshostRomfs *r, uint32_t want) {
    if (!want) {
        uint64_t s = r->nofile_soft ? r->nofile_soft / 8 : 128;
        want = s < 16 ? 16 : s > 256 ? 256 : (uint32_t)s;
    }
    return want < SYSHOST_ROMFS_FDS_MIN ? SYSHOST_ROMFS_FDS_MIN : want > SYSHOST_ROMFS_FDS_MAX ? SYSHOST_ROMFS_FDS_MAX : want;
}

static const Entry *g_sort_files;  // (qsort has no context argument in C11; open is not reentrant across this sort)
static pthread_mutex_t g_sort_lock = PTHREAD_MUTEX_INITIALIZER;
static int by_path_idx(const void *a, const void *b) {
    return strcmp(g_sort_files[*(const uint32_t *)a].path, g_sort_files[*(const uint32_t *)b].path);
}
static bool index_paths(SyshostRomfs *r) {
    r->by_path = malloc(sizeof *r->by_path * (r->nfiles ? r->nfiles : 1));
    if (!r->by_path) return false;
    for (uint32_t i = 0; i < r->nfiles; i++) r->by_path[i] = i;
    pthread_mutex_lock(&g_sort_lock);
    g_sort_files = r->files;
    qsort(r->by_path, r->nfiles, sizeof *r->by_path, by_path_idx);
    pthread_mutex_unlock(&g_sort_lock);
    return true;
}


// ---------------------------------------------------------------- mod layers (version 3)
// ASCII case fold compare (bytes >= 0x80 compare as they are)
static int fold_cmp(const char *a, const char *b) {
    for (;; a++, b++) {
        unsigned ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb || !ca) return (int)ca - (int)cb;
    }
}
static bool name_ok(const char *n) {  // one path component from a layer (readdir or an alias path)
    size_t len = strlen(n);
    if (!len || len > 255 || strchr(n, '\\') || !strcmp(n, ".") || !strcmp(n, "..")) return false;
    return true;
}
static bool ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !memcmp(s + a - b, suf, b);
}

typedef struct {
    SyshostRomfs *r;
    uint32_t total;   // layer files so far (all layers)
    bool oom;
} Merge;

static bool push_dir_child(Dir *d, Dir *c) {
    Dir **n = realloc(d->dirs, sizeof *n * (size_t)(d->ndirs + 1));
    if (!n) return false;
    d->dirs = n, d->dirs[d->ndirs++] = c;
    return true;
}
static bool push_file_child(Dir *d, File *f) {
    File **n = realloc(d->files, sizeof *n * (size_t)(d->nfiles + 1));
    if (!n) return false;
    d->files = n, d->files[d->nfiles++] = f;
    return true;
}
// the child folder `name` of d: exact, else the single case-insensitive match; create: a new one when neither
static Dir *child_dir(Merge *m, Dir *d, const char *name, bool create) {
    Dir *fold = NULL;
    int nfold = 0;
    for (int i = 0; i < d->ndirs; i++) {
        if (!strcmp(d->dirs[i]->name, name)) return d->dirs[i];
        if (!fold_cmp(d->dirs[i]->name, name)) fold = d->dirs[i], nfold++;
    }
    if (nfold == 1) return fold;
    if (nfold > 1) m->r->mod_ambiguous++;
    if (!create) return NULL;
    Dir *c = calloc(1, sizeof *c);
    if (!c || !(c->name = dup_str(name)) || !push_dir_child(d, c)) {
        if (c) free(c->name);
        free(c);
        m->oom = true;
        return NULL;
    }
    c->parent = d;
    m->r->mod_dirs++;
    return c;
}
// the file `name` of d: exact, else the single case-insensitive match among base files
static File *child_file(Merge *m, Dir *d, const char *name) {
    File *fold = NULL;
    int nfold = 0;
    for (int i = 0; i < d->nfiles; i++) {
        if (!strcmp(d->files[i]->name, name)) return d->files[i];
        if (d->files[i]->base && !fold_cmp(d->files[i]->name, name)) fold = d->files[i], nfold++;
    }
    if (nfold == 1) return fold;
    if (nfold > 1) m->r->mod_ambiguous++;
    return NULL;
}
static void conflict_add(Merge *m, File *f, uint32_t loser) {
    SyshostRomfs *r = m->r;
    if (f->conflict < 0) {
        if (r->n_conflicts == r->cap_conflicts) {
            uint32_t c = r->cap_conflicts ? r->cap_conflicts * 2 : 16;
            SyshostRomfsConflict *n = realloc(r->conflicts, sizeof *n * c);
            if (!n) { m->oom = true; return; }
            r->conflicts = n, r->cap_conflicts = c;
        }
        SyshostRomfsConflict *row = &r->conflicts[r->n_conflicts];
        *row = (SyshostRomfsConflict){0};
        row->winner = (uint32_t)f->layer;
        f->conflict = (int32_t)r->n_conflicts++;
        // (the path is copied when the tables are built: f->path moves to the handle then)
    }
    SyshostRomfsConflict *row = &r->conflicts[f->conflict];
    uint32_t *n = realloc((void *)row->losers, sizeof *n * (row->n_losers + 1));
    if (!n) { m->oom = true; return; }
    n[row->n_losers++] = loser;
    row->losers = n;
}
// a layer's file (or alias) at d/name served from host (size bytes); host is taken over (freed on failure)
static void layer_put(Merge *m, Dir *d, const char *name, const char *rel, char *host, uint64_t sid, uint64_t size,
                      uint32_t layer) {
    SyshostRomfs *r = m->r;
    r->mod_files++;
    File *f = child_file(m, d, name);
    if (f && f->layer >= 0) {  // a higher layer (or this one, by a case fold) has it
        r->mod_shadowed++;
        conflict_add(m, f, layer);
        free(host);
        return;
    }
    if (f) {  // a base file: served from the layer now, under the base spelling
        free(f->base_host);
        f->base_host = f->host, f->base_size = f->size, f->base_sid = f->sid, f->replaced = true;
        f->host = host, f->sid = sid, f->size = size, f->layer = (int32_t)layer;
        r->mod_replaced++;
        return;
    }
    f = calloc(1, sizeof *f);
    if (f) f->name = dup_str(name), f->path = dup_str(rel);
    if (!f || !f->name || !f->path || !push_file_child(d, f)) {
        if (f) free(f->name), free(f->path), free(f);
        free(host);
        m->oom = true;
        return;
    }
    f->host = host, f->sid = sid, f->size = size, f->parent = d, f->layer = (int32_t)layer, f->conflict = -1;
    r->mod_added++;
}

// walk a layer folder into d (rel: d's RomFS path, "" the root; real: the layer folder's real path)
static void layer_walk(Merge *m, Dir *d, const char *host, const char *rel, const char *real, int depth, uint32_t layer) {
    if (depth > MAX_DEPTH) return;
    DIR *dh = opendir(host);
    if (!dh) return;
    struct dirent *e;
    while ((e = readdir(dh)) && !m->oom) {
        if (e->d_name[0] == '.') continue;
        SyshostRomfs *r = m->r;
        size_t rl = strlen(rel), nl = strlen(e->d_name);
        if (!name_ok(e->d_name) || rl + 1 + nl >= SYSHOST_ROMFS_LAYER_PATH_MAX) { r->mod_skipped++; continue; }
        char *p = join(host, e->d_name);
        if (!p) { m->oom = true; break; }
        struct stat st;
#ifndef _WIN32
        if (lstat(p, &st) != 0) { free(p); continue; }
        if (S_ISLNK(st.st_mode)) {  // followed only when it stays inside the layer folder
            char *t = realpath(p, NULL);
            size_t n = strlen(real);
            bool in = t && !strncmp(t, real, n) && (t[n] == '/' || !t[n]);
            free(t);
            if (!in || stat(p, &st) != 0) { r->mod_skipped++; free(p); continue; }
        }
#else
        if (stat(p, &st) != 0) { free(p); continue; }
#endif
        char *crel = rl ? join(rel, e->d_name) : dup_str(e->d_name);
        if (!crel) { free(p); m->oom = true; break; }
        if (S_ISDIR(st.st_mode)) {
            Dir *c = child_dir(m, d, e->d_name, true);
            if (c) {
                // (a folder matched by case keeps the base spelling in the RomFS path)
                char *brel = rl ? join(rel, c->name) : dup_str(c->name);
                if (brel) layer_walk(m, c, p, brel, real, depth + 1, layer);
                else m->oom = true;
                free(brel);
            }
            free(p);
        } else if (S_ISREG(st.st_mode)) {
            if (ends_with(e->d_name, ".nxmod-delete") || m->total >= SYSHOST_ROMFS_LAYER_FILES_MAX) {
                r->mod_skipped++;
                free(p);
            } else {
                m->total++;
                layer_put(m, d, e->d_name, crel, p, 0, (uint64_t)st.st_size, layer);
            }
        } else {
            r->mod_skipped++;
            free(p);
        }
        free(crel);
    }
    closedir(dh);
}

// a RomFS path's folder: the components before the last, made when create (case rule as for files); *leaf the last
// one; NULL: unsafe or (no create) missing. rel_out: the path as served (base spellings), malloc'd.
static Dir *path_dir(Merge *m, Dir *root, const char *path, bool create, char *leaf, size_t leaf_n, char **rel_out) {
    while (*path == '/') path++;
    if (!*path || strlen(path) >= SYSHOST_ROMFS_LAYER_PATH_MAX) return NULL;
    char buf[SYSHOST_ROMFS_LAYER_PATH_MAX], rel[SYSHOST_ROMFS_LAYER_PATH_MAX + 8];
    snprintf(buf, sizeof buf, "%s", path);
    rel[0] = 0;
    Dir *d = root;
    char *s = buf;
    for (;;) {
        char *slash = strchr(s, '/');
        if (slash) *slash = 0;
        if (!name_ok(s) || s[0] == '.') return NULL;
        if (!slash) {
            size_t ln = strlen(s);   // (name_ok: at most 255)
            if (ln >= leaf_n) return NULL;
            memcpy(leaf, s, ln + 1);
            break;
        }
        d = child_dir(m, d, s, create);
        if (!d) return NULL;
        size_t n = strlen(rel);
        snprintf(rel + n, sizeof rel - n, "%s%s", n ? "/" : "", d->name);
        s = slash + 1;
    }
    if (rel_out) {
        size_t n = strlen(rel);
        char *o = malloc(n + strlen(leaf) + 2);
        if (!o) { m->oom = true; return NULL; }
        snprintf(o, n + strlen(leaf) + 2, "%s%s%s", rel, n ? "/" : "", leaf);
        *rel_out = o;
    }
    return d;
}
static void layer_alias(Merge *m, Dir *root, const SyshostRomfsAlias *a, uint32_t layer) {
    SyshostRomfs *r = m->r;
    char leaf[256];
    if (!a->path || !a->from) { r->mod_skipped++; return; }
    Dir *fd = path_dir(m, root, a->from, false, leaf, sizeof leaf, NULL);
    File *from = fd ? child_file(m, fd, leaf) : NULL;
    if (!from || !from->base) { r->mod_skipped++; return; }
    const char *bh = from->replaced ? from->base_host : from->host;   // (NULL: a source file)
    uint64_t bs = from->replaced ? from->base_size : from->size, bsid = from->replaced ? from->base_sid : from->sid;
    char *rel = NULL;
    Dir *pd = path_dir(m, root, a->path, true, leaf, sizeof leaf, &rel);
    if (!pd || ends_with(leaf, ".nxmod-delete")) { free(rel); r->mod_skipped++; return; }
    char *host = bh ? dup_str(bh) : NULL;
    if (bh && !host) { free(rel); m->oom = true; return; }
    layer_put(m, pd, leaf, rel, host, bsid, bs, layer);
    free(rel);
}
static void sort_tree(Dir *d) {
    if (d->ndirs) qsort(d->dirs, (size_t)d->ndirs, sizeof *d->dirs, by_name_dir);
    if (d->nfiles) qsort(d->files, (size_t)d->nfiles, sizeof *d->files, by_name_file);
    for (int i = 0; i < d->ndirs; i++) sort_tree(d->dirs[i]);
}
static bool merge_layers(SyshostRomfs *r, Dir *root, const SyshostRomfsLayer *layers, uint32_t n) {
    Merge m = {r, 0, false};
    for (uint32_t i = 0; i < n && !m.oom; i++) {
        const SyshostRomfsLayer *L = &layers[i];
        if (L->folder && L->folder[0]) {
#ifndef _WIN32
            char *real = realpath(L->folder, NULL);
#else
            char *real = dup_str(L->folder);
#endif
            if (real) layer_walk(&m, root, L->folder, "", real, 0, i);
            free(real);
        }
        for (uint32_t k = 0; k < L->n_aliases && L->aliases && !m.oom; k++) layer_alias(&m, root, &L->aliases[k], i);
    }
    if (!m.oom) sort_tree(root);
    return !m.oom;
}

// ---- a source's files as the tree (version 4)
typedef struct { Dir *root; bool oom, bad; } SrcWalk;
static Dir *src_child_dir(SrcWalk *w, Dir *d, const char *name, size_t len) {
    for (int i = d->ndirs - 1; i >= 0; i--)   // (a source lists a folder's entries together: the last one first)
        if (strlen(d->dirs[i]->name) == len && !memcmp(d->dirs[i]->name, name, len)) return d->dirs[i];
    Dir *c = calloc(1, sizeof *c);
    if (c) c->name = malloc(len + 1);
    if (!c || !c->name || !push_dir_child(d, c)) {
        if (c) free(c->name);
        free(c);
        w->oom = true;
        return NULL;
    }
    memcpy(c->name, name, len), c->name[len] = 0;
    c->parent = d;
    return c;
}
static int src_walk_fn(void *u, const char *path, uint64_t size, uint64_t id) {
    SrcWalk *w = u;
    if (!path) { w->bad = true; return -1; }
    while (*path == '/') path++;
    size_t plen = strlen(path);
    bool is_dir = plen && path[plen - 1] == '/';
    if (!plen || plen >= 0x10000) { w->bad = true; return -1; }
    Dir *d = w->root;
    const char *s = path;
    for (;;) {
        const char *slash = strchr(s, '/');
        size_t len = slash ? (size_t)(slash - s) : strlen(s);
        if (!len && slash) { w->bad = true; return -1; }   // "a//b"
        if ((len == 1 && s[0] == '.') || (len == 2 && s[0] == '.' && s[1] == '.')) { w->bad = true; return -1; }
        if (!slash) {   // the file
            File *f = calloc(1, sizeof *f);
            if (f) f->name = dup_str(s), f->path = dup_str(path);
            if (!f || !f->name || !f->path || !push_file_child(d, f)) {
                if (f) free(f->name), free(f->path), free(f);
                w->oom = true;
                return -1;
            }
            f->sid = id, f->size = size, f->parent = d;
            f->layer = -1, f->conflict = -1, f->base = true;
            return 0;
        }
        d = src_child_dir(w, d, s, len);
        if (!d) return -1;
        s = slash + 1;
        if (!*s) return is_dir ? 0 : -1;
    }
}
static Dir *src_tree(SyshostRomfs *r, bool *oom, bool *bad) {
    SrcWalk w = {calloc(1, sizeof(Dir)), false, false};
    if (!w.root || !(w.root->name = dup_str(""))) { free(w.root); *oom = true; return NULL; }
    int rc = r->src.walk ? r->src.walk(r->src.ctx, src_walk_fn, &w) : -1;
    if (rc != 0 || w.oom || w.bad) {
        *oom = w.oom, *bad = !w.oom;
        free_tree(w.root);
        return NULL;
    }
    sort_tree(w.root);
    return w.root;
}

// ---- a folder (or a source) laid out as an image
static bool layout_folder(SyshostRomfs *r, const char *dir, const SyshostRomfsLayer *layers, uint32_t n_layers,
                          char *why, size_t why_n) {
    bool oom = false, ok = false, bad = false;
    Lists l = {0};
    uint8_t *tab = NULL;
    Dir *root = r->has_src ? src_tree(r, &oom, &bad) : scan(dir, "", "", NULL, 0, &oom);
    if (!root) {
        set_why(why, why_n, oom ? "out of memory reading %s" : bad ? "%s: bad file list" : "can't read %s", dir);
        return false;
    }
    if (n_layers && !oom && !merge_layers(r, root, layers, n_layers)) oom = true;
    push_dir(&l, root);
    if (!l.oom) flatten(root, &l);
    if (oom || l.oom) { set_why(why, why_n, "out of memory reading %s", dir); goto done; }
    if (!l.nf) { set_why(why, why_n, "no files in %s", dir); goto done; }

    const uint32_t lay = r->layout;
    const bool ctr = lay == SYSHOST_ROMFS_LAYOUT_CTR;
    uint64_t dsize = 0, fsize = 0;
    for (int i = 0; i < l.nd; i++) l.dirs[i]->off = (uint32_t)dsize, dsize += 0x18 + align4(name_store(lay, l.dirs[i]->name, NULL));
    for (int i = 0; i < l.nf; i++) l.files[i]->off = (uint32_t)fsize, fsize += 0x20 + align4(name_store(lay, l.files[i]->name, NULL));
    if (dsize > 0xFFFFFFF0u || fsize > 0xFFFFFFF0u) { set_why(why, why_n, "%s: too many names for a RomFS", dir); goto done; }
    uint64_t data = 0;
    for (int i = 0; i < l.nf; i++) {
        data = align16(data);
        l.files[i]->data_off = data;
        data += l.files[i]->size;
        r->data_bytes += l.files[i]->size;
    }
    uint32_t nbd = bucket_count((uint32_t)l.nd), nbf = bucket_count((uint32_t)l.nf);
    // NX: header page, data, then the tables from the next 4-byte boundary. CTR: header, tables, data (16-aligned).
    uint64_t data_start = DATA_START;
    uint64_t dhash_off = ctr ? 0x28 : (DATA_START + data + 3) & ~3ull;
    uint64_t dmeta_off = dhash_off + 4ull * nbd, fhash_off = dmeta_off + dsize, fmeta_off = fhash_off + 4ull * nbf;
    uint64_t tsize = fmeta_off + fsize - dhash_off;
    if (ctr) {
        data_start = align16(fmeta_off + fsize);
        if (data_start > 0xFFFFFFF0u) { set_why(why, why_n, "%s: too many names for a RomFS", dir); goto done; }
        tsize = data_start - dhash_off;   // (the padding to the data is part of the head)
    }
    tab = calloc(1, (size_t)tsize);
    if (!tab) { set_why(why, why_n, "out of memory laying out %s", dir); goto done; }
    uint8_t *dbk = tab, *dtab = tab + (dmeta_off - dhash_off), *fbk = tab + (fhash_off - dhash_off), *ftab = tab + (fmeta_off - dhash_off);
    for (uint32_t i = 0; i < nbd; i++) put32(dbk + 4 * i, EMPTY);
    for (uint32_t i = 0; i < nbf; i++) put32(fbk + 4 * i, EMPTY);
    for (int i = 0; i < l.nd; i++) {
        Dir *d = l.dirs[i];
        uint8_t *e = dtab + d->off;
        uint32_t parent = d->parent ? d->parent->off : 0, nl = name_store(lay, d->name, e + 0x18), sib = EMPTY;
        if (d->parent)
            for (int k = 0; k + 1 < d->parent->ndirs; k++)
                if (d->parent->dirs[k] == d) sib = d->parent->dirs[k + 1]->off;
        uint32_t h = stored_hash(lay, parent, e + 0x18, nl) % nbd;
        put32(e, parent), put32(e + 4, sib);
        put32(e + 8, d->ndirs ? d->dirs[0]->off : EMPTY);
        put32(e + 12, d->nfiles ? d->files[0]->off : EMPTY);
        put32(e + 16, get32(dbk + 4 * h)), put32(e + 20, nl);
        put32(dbk + 4 * h, d->off);
    }
    for (int i = 0; i < l.nf; i++) {
        File *f = l.files[i];
        uint8_t *e = ftab + f->off;
        uint32_t nl = name_store(lay, f->name, e + 0x20), sib = EMPTY;
        // (siblings are adjacent in the parent's sorted list, and the list is in table order)
        for (int k = 0; k + 1 < f->parent->nfiles; k++)
            if (f->parent->files[k] == f) { sib = f->parent->files[k + 1]->off; break; }
        uint32_t h = stored_hash(lay, f->parent->off, e + 0x20, nl) % nbf;
        put32(e, f->parent->off), put32(e + 4, sib);
        put64(e + 8, f->data_off), put64(e + 16, f->size);
        put32(e + 24, get32(fbk + 4 * h)), put32(e + 28, nl);
        put32(fbk + 4 * h, f->off);
    }
    if (ctr) {
        // the head is header + tables (+ padding to the data); no tables after the data
        r->head_size = data_start;
        r->head = calloc(1, (size_t)data_start);
        if (!r->head) { set_why(why, why_n, "out of memory laying out %s", dir); goto done; }
        uint32_t hv[10] = {0x28, (uint32_t)dhash_off, 4u * nbd, (uint32_t)dmeta_off, (uint32_t)dsize, (uint32_t)fhash_off,
                           4u * nbf, (uint32_t)fmeta_off, (uint32_t)fsize, (uint32_t)data_start};
        memcpy(r->head, hv, sizeof hv);
        memcpy(r->head + dhash_off, tab, (size_t)tsize);
        r->size = data_start + data;
        r->tables_off = r->size, r->tables_size = 0;
    } else {
        uint64_t hv[10] = {0x50, dhash_off, 4ull * nbd, dmeta_off, dsize, fhash_off, 4ull * nbf, fmeta_off, fsize, DATA_START};
        r->head_size = DATA_START;
        r->head = calloc(1, DATA_START);
        if (!r->head) { set_why(why, why_n, "out of memory laying out %s", dir); goto done; }
        memcpy(r->head, hv, sizeof hv);
        r->tables = tab, tab = NULL;
        r->tables_off = dhash_off, r->tables_size = tsize, r->size = dhash_off + tsize;
    }
    r->files = calloc((size_t)l.nf, sizeof *r->files);
    if (!r->files) { set_why(why, why_n, "out of memory laying out %s", dir); goto done; }
    for (int i = 0; i < l.nf; i++) {  // the strings move to the handle
        File *f = l.files[i];
        r->files[i] = (Entry){f->path, f->host, data_start + f->data_off, f->size, f->sid, f->layer, f->replaced};
        if (f->conflict >= 0) r->conflicts[f->conflict].path = f->path;
        f->path = f->host = NULL;
    }
    r->nfiles = (uint32_t)l.nf, r->ndirs = (uint32_t)l.nd;
    ok = index_paths(r);
    if (!ok) set_why(why, why_n, "out of memory laying out %s", dir);
done:
    free(tab), free(l.dirs), free(l.files);
    free_tree(root);
    return ok;
}

// A romfs.bin from an older version (owner 12-05: no image is built any more): only when the folder is missing and
// <folder>.bin is a file, it is read in place, read only, through the image source (syshost_gamedata.h), with one
// line on stderr asking for the folder back. NULL: no such file (the caller goes on with the folder). Removed in v0.4.
static SyshostRomfs *open_old_image(const SyshostRomfsOpen *o, char *why, size_t why_size) {
    char bin[4096];
    struct stat st;
    size_t n = strlen(o->folder);
    while (n > 1 && o->folder[n - 1] == '/') n--;
    if (stat(o->folder, &st) == 0 || n + 5 > sizeof bin) return NULL;
    snprintf(bin, sizeof bin, "%.*s.bin", (int)n, o->folder);
    if (stat(bin, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    SyshostImageReader *rd = syshost_gamedata_open_file(bin, why, why_size);
    SyshostRomfsSource *src = rd ? syshost_gamedata_image_source(rd, 0, why, why_size) : NULL;
    if (!src) return NULL;
    SyshostRomfsOpen ro;
    memset(&ro, 0, sizeof ro);
    memcpy(&ro, o, o->size < sizeof ro ? o->size : sizeof ro);
    ro.size = sizeof ro, ro.folder = NULL, ro.source = src;
    SyshostRomfs *r = syshost_romfs_open(&ro, why, why_size);   // (takes src over)
    if (r)
        fprintf(stderr, "[romfs] %s is missing: reading %s from an older version (read only). Put the romfs folder back "
                        "(extract it again from your dump), then delete romfs.bin: support for it ends in v0.4.\n",
                o->folder, bin);
    return r;
}

SyshostRomfs *syshost_romfs_open(const SyshostRomfsOpen *o, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!o || o->size < offsetof(SyshostRomfsOpen, layers)) {  // (a version 2 caller's size: no layers)
        set_why(why, why_size, "%s", "bad arguments");
        return NULL;
    }
    const SyshostRomfsLayer *layers = NULL;
    uint32_t n_layers = 0;
    if (o->size >= offsetof(SyshostRomfsOpen, layout)) layers = o->layers, n_layers = o->layers ? o->n_layers : 0;
    const SyshostRomfsSource *src = NULL;
    if (o->size >= offsetof(SyshostRomfsOpen, source) + sizeof o->source) src = o->source;
    SyshostRomfsSource sc = {0};
    if (src) memcpy(&sc, src, src->size && src->size < sizeof sc ? src->size : sizeof sc), sc.size = sizeof sc;
    uint32_t layout = SYSHOST_ROMFS_LAYOUT_NX;
    if (o->size >= offsetof(SyshostRomfsOpen, layout) + sizeof o->layout) layout = o->layout;   // (was reserved, 0)
    if (n_layers > SYSHOST_ROMFS_LAYERS_MAX || layout > SYSHOST_ROMFS_LAYOUT_CTR) {
        if (src && sc.close) sc.close(sc.ctx);
        set_why(why, why_size, "%s", layout > SYSHOST_ROMFS_LAYOUT_CTR ? "unknown layout" : "too many layers");
        return NULL;
    }
    if (!src && o->folder && o->folder[0]) {
        SyshostRomfs *old = open_old_image(o, why, why_size);
        if (old) return old;
        if (why && why_size) why[0] = 0;
    }
    SyshostRomfs *r = calloc(1, sizeof *r);
    if (!r) {
        if (src && sc.close) sc.close(sc.ctx);
        set_why(why, why_size, "%s", "out of memory");
        return NULL;
    }
    pthread_mutex_init(&r->lock, NULL);
    r->layout = layout;
    limits(r);
    uint64_t t0 = now_us();
    bool ok;
    if (src) r->src = sc, r->has_src = true;
    if (src && (!sc.walk || !sc.read || src->size < offsetof(SyshostRomfsSource, generation))) {
        set_why(why, why_size, "%s", "bad source");
        ok = false;
    } else if (src) {
        char d[512] = "source";
        if (sc.describe) sc.describe(sc.ctx, d, sizeof d);
        r->source = dup_str(d);
        ok = r->source != NULL;
        if (!ok) set_why(why, why_size, "%s", "out of memory");
        if (ok && n_layers) {
            r->layer_names = calloc(n_layers, sizeof *r->layer_names);
            ok = r->layer_names != NULL;
            for (uint32_t i = 0; ok && i < n_layers; i++)
                ok = (r->layer_names[i] = dup_str(layers[i].name ? layers[i].name : "")) != NULL;
            r->n_layers = n_layers;
            if (!ok) set_why(why, why_size, "%s", "out of memory");
        }
        if (ok) ok = layout_folder(r, r->source, layers, n_layers, why, why_size);
    } else if (!o->folder || !o->folder[0]) {
        set_why(why, why_size, "%s", "no romfs folder given");
        ok = false;
    } else {
        r->source = dup_str(o->folder);
        ok = true;
        if (n_layers) {
            r->layer_names = calloc(n_layers, sizeof *r->layer_names);
            ok = r->layer_names != NULL;
            for (uint32_t i = 0; ok && i < n_layers; i++)
                ok = (r->layer_names[i] = dup_str(layers[i].name ? layers[i].name : "")) != NULL;
            r->n_layers = n_layers;
            if (!ok) set_why(why, why_size, "%s", "out of memory");
        }
        if (ok) ok = layout_folder(r, o->folder, layers, n_layers, why, why_size);
    }
    r->layout_us = now_us() - t0;
    if (ok) {
        r->nslots = pick_fds(r, o->max_fds);
        r->slots = calloc(r->nslots, sizeof *r->slots);
        if (!r->slots) set_why(why, why_size, "%s", "out of memory"), ok = false;
        for (uint32_t i = 0; ok && i < r->nslots; i++) r->slots[i].fd = -1;
    }
    if (!ok) { syshost_romfs_close(r); return NULL; }
    return r;
}

void syshost_romfs_close(SyshostRomfs *r) {
    if (!r) return;
    for (uint32_t i = 0; r->slots && i < r->nslots; i++) if (r->slots[i].fd >= 0) close(r->slots[i].fd);
    for (uint32_t i = 0; r->files && i < r->nfiles; i++) free(r->files[i].path), free(r->files[i].host);
    free(r->files), free(r->by_path), free(r->tables), free(r->head), free(r->slots), free(r->source);
    for (uint32_t i = 0; r->layer_names && i < r->n_layers; i++) free(r->layer_names[i]);
    for (uint32_t i = 0; i < r->n_conflicts; i++) free((void *)r->conflicts[i].losers);
    free(r->layer_names), free(r->conflicts);
    if (r->has_src && r->src.close) r->src.close(r->src.ctx);
    pthread_mutex_destroy(&r->lock);
    free(r);
}

uint64_t syshost_romfs_size(const SyshostRomfs *r) { return r ? r->size : 0; }
uint32_t syshost_romfs_file_count(const SyshostRomfs *r) { return r ? r->nfiles : 0; }

int syshost_romfs_file(const SyshostRomfs *r, uint32_t i, SyshostRomfsFile *out) {
    if (!r || !out || i >= r->nfiles) return -1;
    *out = (SyshostRomfsFile){r->files[i].path, r->files[i].host, r->files[i].start, r->files[i].size};
    return 0;
}

int64_t syshost_romfs_find(const SyshostRomfs *r, const char *path) {
    if (!r || !path) return -1;
    while (*path == '/') path++;
    uint32_t lo = 0, hi = r->nfiles;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int c = strcmp(r->files[r->by_path[mid]].path, path);
        if (!c) return r->by_path[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

// the first file ending after off (files are by start, and don't overlap)
static uint32_t first_after(const SyshostRomfs *r, uint64_t off) {
    uint32_t lo = 0, hi = r->nfiles;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (r->files[mid].start + r->files[mid].size > off) hi = mid;
        else lo = mid + 1;
    }
    return lo;
}

int64_t syshost_romfs_file_at(const SyshostRomfs *r, uint64_t off) {
    if (!r) return -1;
    uint32_t i = first_after(r, off);
    return i < r->nfiles && r->files[i].start <= off ? (int64_t)i : -1;
}

// ---- host file descriptors: an LRU of nslots, pinned while a read uses one
static int slot_get(SyshostRomfs *r, uint32_t file, int *slot) {
    pthread_mutex_lock(&r->lock);
    int victim = -1;
    for (uint32_t k = 0; k < r->nslots; k++) {
        Slot *s = &r->slots[k];
        if (s->fd >= 0 && s->file == file) {
            s->pins++, s->used = ++r->tick, *slot = (int)k;
            pthread_mutex_unlock(&r->lock);
            return s->fd;
        }
        if (s->pins) continue;
        uint64_t age = s->fd < 0 ? 0 : s->used;  // a free slot first, else the least recently used
        if (victim < 0 || age < (r->slots[victim].fd < 0 ? 0 : r->slots[victim].used)) victim = (int)k;
    }
    int old = -1;
    if (victim >= 0) {
        Slot *s = &r->slots[victim];
        old = s->fd;
        if (old >= 0) r->open_fds--;
        s->fd = -1, s->pins = 1, s->file = file, s->used = ++r->tick;  // claimed: no one else takes it while we open
    }
    r->opens++;
    pthread_mutex_unlock(&r->lock);
    if (old >= 0) close(old);
    int fd = host_open(r->files[file].host);
    int err = errno;
    pthread_mutex_lock(&r->lock);
    if (victim >= 0) {
        if (fd >= 0) {
            r->slots[victim].fd = fd;
            if (++r->open_fds > r->peak_fds) r->peak_fds = r->open_fds;
        } else {
            r->slots[victim].pins = 0;
        }
    }
    pthread_mutex_unlock(&r->lock);
    *slot = fd >= 0 ? victim : -1;  // -1 with an fd: every slot pinned, a one-off descriptor (closed after the read)
    errno = err;
    return fd;
}
static void slot_put(SyshostRomfs *r, int slot, int fd) {
    if (slot < 0) { if (fd >= 0) close(fd); return; }
    pthread_mutex_lock(&r->lock);
    r->slots[slot].pins--;
    pthread_mutex_unlock(&r->lock);
}

// a base-source file's bytes (version 4): timed and counted without the lock
static int64_t src_read(SyshostRomfs *r, uint64_t sid, void *dst, uint64_t n, uint64_t off) {
    uint64_t t0 = now_us();
    int64_t k = r->src.read(r->src.ctx, sid, dst, n, off);
    int err = errno;
    __atomic_fetch_add(&r->src_reads, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&r->src_read_us, now_us() - t0, __ATOMIC_RELAXED);
    if (k > 0) __atomic_fetch_add(&r->src_read_bytes, (uint64_t)k, __ATOMIC_RELAXED);
    errno = err;
    return k;
}

int64_t syshost_romfs_read(SyshostRomfs *r, void *dst_, uint64_t n, uint64_t off) {
    if (!r || (!dst_ && n)) { errno = EINVAL; return -1; }
    if (off >= r->size || !n) return 0;
    if (n > r->size - off) n = r->size - off;
    uint8_t *dst = dst_;
    int64_t got = 0;
    uint64_t pos = off, end = off + n;
    if (pos < r->head_size) {
        uint64_t b = end < r->head_size ? end : r->head_size;
        memcpy(dst, r->head + pos, (size_t)(b - pos));
        pos = b;
    }
    uint32_t i = first_after(r, pos);
    while (pos < end && pos < r->tables_off) {
        const Entry *f = i < r->nfiles ? &r->files[i] : NULL;
        if (f && f->start <= pos && !f->size) { i++; continue; }  // (an empty file: no bytes, no open)
        if (f && f->start <= pos) {  // inside file i
            uint64_t b = f->start + f->size < end ? f->start + f->size : end;
            int64_t k;
            if (f->host) {
                int slot, fd = slot_get(r, i, &slot);
                k = fd >= 0 ? host_pread(fd, dst + (pos - off), b - pos, pos - f->start) : -1;
                int err = errno;
                slot_put(r, slot, fd);
                if (k < 0) { errno = err; return -1; }
            } else {
                k = src_read(r, f->sid, dst + (pos - off), b - pos, pos - f->start);
                if (k < 0) return -1;
            }
            if ((uint64_t)k < b - pos) memset(dst + (pos - off) + k, 0, (size_t)(b - pos - (uint64_t)k));  // (shrank meanwhile)
            pos = b, i++;
        } else {  // padding up to the next file (or the tables)
            uint64_t b = f && f->start < r->tables_off ? f->start : r->tables_off;
            if (b > end) b = end;
            memset(dst + (pos - off), 0, (size_t)(b - pos));
            pos = b;
        }
    }
    if (pos < end) memcpy(dst + (pos - off), r->tables + (pos - r->tables_off), (size_t)(end - pos));
    got = (int64_t)n;
    if (got >= 0) {
        pthread_mutex_lock(&r->lock);
        r->reads++, r->read_bytes += (uint64_t)got;
        pthread_mutex_unlock(&r->lock);
    }
    return got;
}

uint32_t syshost_romfs_conflicts(const SyshostRomfs *r, const SyshostRomfsConflict **rows) {
    if (rows) *rows = r && r->n_conflicts ? r->conflicts : NULL;
    return r ? r->n_conflicts : 0;
}
const char *syshost_romfs_layer_name(const SyshostRomfs *r, uint32_t layer) {
    return r && layer < r->n_layers ? r->layer_names[layer] : "";
}
int32_t syshost_romfs_file_layer(const SyshostRomfs *r, uint32_t i) { return r && i < r->nfiles ? r->files[i].layer : -1; }
int syshost_romfs_file_replaced(const SyshostRomfs *r, uint32_t i) {
    return r && i < r->nfiles ? (r->files[i].layer >= 0 && r->files[i].replaced) : -1;
}

void syshost_romfs_stats(SyshostRomfs *r, SyshostRomfsStats *out) {
    // (a version 2 caller's smaller struct gets the fields it has)
    if (!out || out->size < offsetof(SyshostRomfsStats, mod_layers)) return;
    uint32_t sz = out->size < sizeof(SyshostRomfsStats) ? out->size : (uint32_t)sizeof(SyshostRomfsStats);
    SyshostRomfsStats full = {.size = out->size};
    SyshostRomfsStats *s = &full;
    if (r) {
        pthread_mutex_lock(&r->lock);
        s->files = r->nfiles, s->dirs = r->ndirs;
        s->image_bytes = r->size, s->data_bytes = r->data_bytes;
        s->tables_bytes = r->head_size + r->tables_size;
        s->layout = r->layout;
        s->data_start = r->layout == SYSHOST_ROMFS_LAYOUT_CTR ? r->head_size : DATA_START;
        s->layout_us = r->layout_us;
        s->max_fds = r->nslots, s->open_fds = r->open_fds, s->peak_fds = r->peak_fds;
        s->nofile_soft = r->nofile_soft, s->nofile_hard = r->nofile_hard;
        s->reads = r->reads, s->read_bytes = r->read_bytes, s->opens = r->opens;
        s->mod_layers = r->n_layers, s->mod_files = r->mod_files, s->mod_replaced = r->mod_replaced;
        s->mod_added = r->mod_added, s->mod_shadowed = r->mod_shadowed, s->mod_skipped = r->mod_skipped;
        s->mod_ambiguous = r->mod_ambiguous, s->mod_dirs = r->mod_dirs;
        pthread_mutex_unlock(&r->lock);
        if (r->has_src) {
            s->src_kind = 1;
            s->src_generation = r->src.generation ? r->src.generation(r->src.ctx) : 0;
            s->src_reads = __atomic_load_n(&r->src_reads, __ATOMIC_RELAXED);
            s->src_read_bytes = __atomic_load_n(&r->src_read_bytes, __ATOMIC_RELAXED);
            s->src_read_us = __atomic_load_n(&r->src_read_us, __ATOMIC_RELAXED);
            if (r->src.stats) r->src.stats(r->src.ctx, s);
        }
    }
    memcpy(out, &full, sz);
}

void syshost_romfs_describe(SyshostRomfs *r, char *buf, size_t n) {
    if (!buf || !n) return;
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    if (!r) { snprintf(buf, n, "romfs: none"); return; }
    char soft[24], hard[24];
    if (s.nofile_soft == UINT64_MAX) snprintf(soft, sizeof soft, "unlimited");
    else snprintf(soft, sizeof soft, "%llu", (unsigned long long)s.nofile_soft);
    if (s.nofile_hard == UINT64_MAX) snprintf(hard, sizeof hard, "unlimited");
    else snprintf(hard, sizeof hard, "%llu", (unsigned long long)s.nofile_hard);
    int k = snprintf(buf, n, "romfs: %s %s%s: %u files, %u dirs, %llu MB, tables %llu KB, layout %llu ms, fds %u (nofile %s/%s)",
                     r->has_src ? "source" : "folder", r->source ? r->source : "?",
                     r->layout == SYSHOST_ROMFS_LAYOUT_CTR ? ", 3ds layout" : "", s.files, s.dirs,
                     (unsigned long long)(s.data_bytes >> 20), (unsigned long long)(s.tables_bytes >> 10),
                     (unsigned long long)(s.layout_us / 1000), s.max_fds, soft, hard);
    if (s.mod_layers && k >= 0 && (size_t)k < n)
        snprintf(buf + k, n - (size_t)k, "; mods: %u layers, %u files, %u replaced, %u added, %u shadowed, %u skipped",
                 s.mod_layers, s.mod_files, s.mod_replaced, s.mod_added, s.mod_shadowed, s.mod_skipped);
}
