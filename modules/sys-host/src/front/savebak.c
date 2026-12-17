// sys-host: rolling save backups (include/syshost_savebak.h). POSIX file calls; on Windows the entry points are stubs
// (skipped) until the files seam grows a copy call. Layout: <backup_dir>/<UTC stamp>/<copy of the save folder>.
// A copy is made in <backup_dir>/.tmp-<stamp> and renamed: a copy is whole or absent. File times are kept, so the
// stat signature of a copy equals the folder's when nothing changed (that is how "unchanged" is told, no reading).
// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "nxplat_time.h"     // (shared/plat)
#include "syshost_savebak.h"
#include "internal.h"

#if defined(__GNUC__)
#  pragma GCC diagnostic ignored "-Wformat-truncation"   // snprintf into path buffers: a too-long path just fails to open
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int syshost_savebak_keep_setting(const SyshostInstance *inst) {
    const char *e = syshost__setting(inst, "NXGLUE_SAVE_BACKUPS");
    char *end;
    long v = e && *e ? strtol(e, &end, 10) : -1;
    if (!e || !*e || *end) return SYSHOST_SAVEBAK_KEEP_DEFAULT;
    return v < 0 ? 0 : v > SYSHOST_SAVEBAK_KEEP_MAX ? SYSHOST_SAVEBAK_KEEP_MAX : (int)v;
}

#ifdef _WIN32
struct SyshostSaveBak { int unused; };
SyshostSaveBak *syshost_savebak_open(const SyshostSaveBakConfig *c) { (void)c; return NULL; }
int syshost_savebak_snapshot(SyshostSaveBak *b, uint32_t r) { (void)b; (void)r; return SYSHOST_SAVEBAK_SKIPPED; }
void syshost_savebak_wait(SyshostSaveBak *b) { (void)b; }
void syshost_savebak_close(SyshostSaveBak *b) { (void)b; }
int syshost_savebak_list(SyshostSaveBak *b, char n[][SYSHOST_SAVEBAK_NAME_MAX], int m) { (void)b; (void)n; (void)m; return 0; }
const char *syshost_savebak_dir(const SyshostSaveBak *b) { (void)b; return ""; }
int syshost_savebak_keep(const SyshostSaveBak *b) { (void)b; return 0; }
void syshost_savebak_stats(const SyshostSaveBak *b, SyshostSaveBakStats *o) { (void)b; if (o) memset(o, 0, sizeof *o); }
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATHMAX 2048
#define DEF_INTERVAL 120u
#define DEF_CAP (256ull << 20)
#define DEF_SYNC (4ull << 20)

struct SyshostSaveBak {
    char save[PATHMAX], dir[PATHMAX];
    int keep;
    uint32_t flags, min_interval;
    uint64_t cap, sync_limit;
    time_t (*now)(void);
    pthread_mutex_t mu;              // stats, last_*, worker state
    pthread_t th;
    int worker, wdone;               // worker: th is running or not yet joined; wdone: it has finished
    time_t last_commit;              // when the last snapshot was made (COMMIT throttle)
    uint64_t last_sig;               // signature of the folder at the last snapshot (or of the newest copy at open)
    int have_sig;
    SyshostSaveBakStats st;
};

static time_t sys_now(void) { return time(NULL); }
static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const unsigned char *c = p;
    while (n--) { h ^= *c++; h *= 0x100000001b3ull; }
    return h;
}
static int is_dir(const char *p) { struct stat s; return stat(p, &s) == 0 && S_ISDIR(s.st_mode); }

static void mkdirs(const char *path) {
    char p[PATHMAX];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    mkdir(p, 0755);
}

static int name_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

// the visible entries of dir, sorted ascending (names that fit); returns the count
typedef char Name[SYSHOST_SAVEBAK_NAME_MAX];
static int read_names(const char *dir, Name **out) {
    DIR *d = opendir(dir);
    *out = NULL;
    if (!d) return 0;
    int n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof(Name)) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            Name *g = realloc(*out, (size_t)cap * sizeof(Name));
            if (!g) break;
            *out = g;
        }
        snprintf((*out)[n++], sizeof(Name), "%s", e->d_name);
    }
    closedir(d);
    if (n) qsort(*out, (size_t)n, sizeof(Name), name_cmp);
    return n;
}

static void rm_tree(const char *p) {
    struct stat s;
    if (lstat(p, &s) != 0) return;
    if (S_ISDIR(s.st_mode)) {
        DIR *d = opendir(p);
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char c[PATHMAX];
                snprintf(c, sizeof c, "%s/%s", p, e->d_name);
                rm_tree(c);
            }
            closedir(d);
        }
        rmdir(p);
    } else unlink(p);
}

// signature (names, sizes, mtimes) and byte total of a folder; regular files and folders only, links skipped
static void walk_sig(const char *dir, const char *rel, uint64_t *h, uint64_t *bytes, uint32_t *files) {
    Name *names;
    (void)rel;
    int n = read_names(dir, &names);   // sorted: a stable order
    for (int i = 0; i < n; i++) {
        char p[PATHMAX];
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        struct stat s;
        if (lstat(p, &s) != 0) continue;
        if (S_ISDIR(s.st_mode)) {
            *h = fnv(*h, names[i], strlen(names[i]));
            *h = fnv(*h, "/", 1);
            walk_sig(p, names[i], h, bytes, files);
        } else if (S_ISREG(s.st_mode)) {
            int64_t sz = (int64_t)s.st_size, mt = (int64_t)s.st_mtim.tv_sec, mn = (int64_t)s.st_mtim.tv_nsec;
            *h = fnv(*h, names[i], strlen(names[i]));
            *h = fnv(*h, &sz, sizeof sz);
            *h = fnv(*h, &mt, sizeof mt);
            *h = fnv(*h, &mn, sizeof mn);
            *bytes += (uint64_t)sz;
            (*files)++;
        }
    }
    free(names);
}
static uint64_t tree_sig(const char *dir, uint64_t *bytes, uint32_t *files) {
    uint64_t h = 0xcbf29ce484222325ull, b = 0;
    uint32_t f = 0;
    walk_sig(dir, "", &h, &b, &f);
    if (bytes) *bytes = b;
    if (files) *files = f;
    return h;
}

static int copy_file(const char *s, const char *t, const struct stat *st, int do_fsync) {
    int in = open(s, O_RDONLY), out = in < 0 ? -1 : open(t, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int rc = -1;
    if (in >= 0 && out >= 0) {
        static __thread char buf[65536];
        ssize_t got;
        rc = 0;
        while ((got = read(in, buf, sizeof buf)) > 0) {
            ssize_t off = 0;
            while (off < got) {
                ssize_t w = write(out, buf + off, (size_t)(got - off));
                if (w <= 0) { rc = -1; break; }
                off += w;
            }
            if (rc) break;
        }
        if (got < 0) rc = -1;
        if (rc == 0 && do_fsync) fsync(out);
        struct timespec ts[2] = {st->st_atim, st->st_mtim};
        if (rc == 0) futimens(out, ts);
    }
    if (in >= 0) close(in);
    if (out >= 0 && close(out) != 0) rc = -1;
    return rc;
}
static int copy_tree(const char *src, const char *dst, int do_fsync) {
    if (mkdir(dst, 0755) != 0 && errno != EEXIST) return -1;
    Name *names;
    int n = read_names(src, &names), rc = 0;
    for (int i = 0; i < n && !rc; i++) {
        char s[PATHMAX], t[PATHMAX];
        snprintf(s, sizeof s, "%s/%s", src, names[i]);
        snprintf(t, sizeof t, "%s/%s", dst, names[i]);
        struct stat st;
        if (lstat(s, &st) != 0) { rc = -1; break; }   // vanished while copying
        if (S_ISDIR(st.st_mode)) rc = copy_tree(s, t, do_fsync);
        else if (S_ISREG(st.st_mode)) rc = copy_file(s, t, &st, do_fsync);
    }
    free(names);
    if (rc == 0 && do_fsync) { int fd = open(dst, O_RDONLY); if (fd >= 0) { fsync(fd); close(fd); } }
    return rc;
}

static uint64_t dir_bytes(const char *dir) {
    uint64_t b = 0;
    uint32_t f;
    tree_sig(dir, &b, &f);
    return b;
}

static int env_keep(void) {
    const char *e = getenv("NXGLUE_SAVE_BACKUPS");
    if (!e || !*e) return SYSHOST_SAVEBAK_KEEP_DEFAULT;
    int v = atoi(e);
    return v < 0 ? 0 : v;
}

// removes crash leftovers; rotation: drop the oldest beyond keep and beyond the cap (the newest copy always stays)
static void prune(SyshostSaveBak *b, int *pruned_out) {
    Name *names;
    int n = read_names(b->dir, &names), pruned = 0;
    DIR *d = opendir(b->dir);   // ".tmp-*" are hidden from read_names
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)))
            if (!strncmp(e->d_name, ".tmp-", 5)) {
                char p[PATHMAX];
                snprintf(p, sizeof p, "%s/%s", b->dir, e->d_name);
                rm_tree(p);
                pruned++;
            }
        closedir(d);
    }
    for (int i = 0; i + b->keep < n; i++) {
        char p[PATHMAX];
        snprintf(p, sizeof p, "%s/%s", b->dir, names[i]);
        rm_tree(p);
        names[i][0] = 0;
        pruned++;
    }
    uint64_t total = 0;
    uint64_t sz[SYSHOST_SAVEBAK_KEEP_MAX + 64] = {0};
    for (int i = 0; i < n; i++) {
        if (!names[i][0]) continue;
        char p[PATHMAX];
        snprintf(p, sizeof p, "%s/%s", b->dir, names[i]);
        uint64_t v = dir_bytes(p);
        if (i < (int)(sizeof sz / sizeof sz[0])) sz[i] = v;
        total += v;
    }
    for (int i = 0; i < n && total > b->cap; i++) {
        if (!names[i][0]) continue;
        int newest = 1;
        for (int j = i + 1; j < n; j++) if (names[j][0]) { newest = 0; break; }
        if (newest) break;
        char p[PATHMAX];
        snprintf(p, sizeof p, "%s/%s", b->dir, names[i]);
        rm_tree(p);
        total -= i < (int)(sizeof sz / sizeof sz[0]) ? sz[i] : 0;
        names[i][0] = 0;
        pruned++;
    }
    free(names);
    *pruned_out = pruned;
}

SyshostSaveBak *syshost_savebak_open(const SyshostSaveBakConfig *c) {
    if (!c || c->size < sizeof(SyshostSaveBakConfig) || !c->save_dir || !*c->save_dir) return NULL;
    SyshostSaveBak *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    snprintf(b->save, sizeof b->save, "%s", c->save_dir);
    size_t L = strlen(b->save);
    while (L > 1 && b->save[L - 1] == '/') b->save[--L] = 0;
    if (c->backup_dir && *c->backup_dir) snprintf(b->dir, sizeof b->dir, "%s", c->backup_dir);
    else snprintf(b->dir, sizeof b->dir, "%s.backups", b->save);
    int keep = c->keep < 0 ? env_keep() : c->keep;
    b->keep = keep > SYSHOST_SAVEBAK_KEEP_MAX ? SYSHOST_SAVEBAK_KEEP_MAX : keep;
    b->flags = c->flags;
    b->min_interval = c->min_interval_s ? c->min_interval_s : DEF_INTERVAL;
    b->cap = c->cap_bytes ? c->cap_bytes : DEF_CAP;
    b->sync_limit = c->sync_limit_bytes ? c->sync_limit_bytes : DEF_SYNC;
    b->now = c->now ? c->now : sys_now;
    pthread_mutex_init(&b->mu, NULL);
    if (b->keep > 0 && is_dir(b->dir)) {
        int pr = 0;
        prune(b, &pr);
        b->st.pruned += (uint32_t)pr;
        Name *names;   // the newest copy's signature: "unchanged since the last boot" is then a stat walk
        int n = read_names(b->dir, &names);
        if (n) {
            char p[PATHMAX];
            snprintf(p, sizeof p, "%s/%s", b->dir, names[n - 1]);
            b->last_sig = tree_sig(p, NULL, NULL);
            b->have_sig = 1;
        }
        free(names);
    }
    return b;
}

static uint32_t usec_since(uint64_t a) {
    uint64_t n = nxplat_now_ns();
    return n > a ? (uint32_t)((n - a) / 1000) : 0;
}

// the copy itself: temp folder, signature check around it (torn), rename, rotate. 1 made, 0 torn/empty, -1 failed
static int do_copy(SyshostSaveBak *b, uint64_t sig0, uint64_t bytes) {
    mkdirs(b->dir);
    time_t t = b->now();
    struct tm tm;
    gmtime_r(&t, &tm);
    char stamp[32], tmp[PATHMAX], fin[PATHMAX];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    snprintf(fin, sizeof fin, "%s/%s", b->dir, stamp);
    for (int k = 2; is_dir(fin) && k < 1000; k++) snprintf(fin, sizeof fin, "%s/%s-%d", b->dir, stamp, k);
    snprintf(tmp, sizeof tmp, "%s/.tmp-%s", b->dir, stamp);
    rm_tree(tmp);
    int rc = copy_tree(b->save, tmp, (b->flags & SYSHOST_SAVEBAK_F_FSYNC) != 0);
    uint64_t sig1 = rc == 0 ? tree_sig(b->save, NULL, NULL) : 0;
    if (rc != 0 || sig1 != sig0) {
        rm_tree(tmp);
        pthread_mutex_lock(&b->mu);
        if (rc == 0) b->st.torn++; else b->st.failed++;
        pthread_mutex_unlock(&b->mu);
        return rc == 0 ? 0 : -1;
    }
    if (rename(tmp, fin) != 0) { rm_tree(tmp); pthread_mutex_lock(&b->mu); b->st.failed++; pthread_mutex_unlock(&b->mu); return -1; }
    if (b->flags & SYSHOST_SAVEBAK_F_FSYNC) { int fd = open(b->dir, O_RDONLY); if (fd >= 0) { fsync(fd); close(fd); } }
    int pr = 0;
    prune(b, &pr);
    pthread_mutex_lock(&b->mu);
    b->st.made++;
    b->st.pruned += (uint32_t)pr;
    b->st.last_bytes = bytes;
    b->last_sig = sig0;
    b->have_sig = 1;
    b->last_commit = t;
    pthread_mutex_unlock(&b->mu);
    return 1;
}

typedef struct { SyshostSaveBak *b; uint64_t sig, bytes; } Job;
static void *worker(void *arg) {
    Job j = *(Job *)arg;
    free(arg);
    do_copy(j.b, j.sig, j.bytes);
    pthread_mutex_lock(&j.b->mu);
    j.b->wdone = 1;
    pthread_mutex_unlock(&j.b->mu);
    return NULL;
}
static void join_worker(SyshostSaveBak *b) {
    pthread_mutex_lock(&b->mu);
    int w = b->worker;
    b->worker = 0;
    b->wdone = 0;
    pthread_mutex_unlock(&b->mu);
    if (w) pthread_join(b->th, NULL);
}
void syshost_savebak_wait(SyshostSaveBak *b) { if (b) join_worker(b); }

int syshost_savebak_snapshot(SyshostSaveBak *b, uint32_t reason) {
    if (!b) return SYSHOST_SAVEBAK_FAILED;
    uint64_t t0 = nxplat_now_ns();
    int res = SYSHOST_SAVEBAK_SKIPPED;
    pthread_mutex_lock(&b->mu);
    int done_w = b->worker && b->wdone;
    pthread_mutex_unlock(&b->mu);
    if (done_w) join_worker(b);   // a finished worker is joined here; one still copying makes this call skip
    pthread_mutex_lock(&b->mu);
    int busy = b->worker;
    time_t last = b->last_commit;
    int have = b->have_sig;
    uint64_t lsig = b->last_sig;
    pthread_mutex_unlock(&b->mu);
    if (b->keep <= 0 || !is_dir(b->save)) goto done;
    if (busy) goto done;
    if (reason == SYSHOST_SAVEBAK_COMMIT && have && (uint64_t)(b->now() - last) < b->min_interval) goto done;
    uint64_t bytes = 0;
    uint32_t files = 0;
    uint64_t sig = tree_sig(b->save, &bytes, &files);
    if (files == 0 || (have && sig == lsig)) goto done;
    if (bytes > b->cap) { res = SYSHOST_SAVEBAK_FAILED; pthread_mutex_lock(&b->mu); b->st.failed++; pthread_mutex_unlock(&b->mu); goto done; }
    if (!(b->flags & SYSHOST_SAVEBAK_F_SYNC_ONLY) && bytes > b->sync_limit) {
        Job *j = malloc(sizeof *j);
        if (!j) goto done;
        j->b = b; j->sig = sig; j->bytes = bytes;
        pthread_mutex_lock(&b->mu);
        b->worker = 1;
        b->wdone = 0;
        pthread_mutex_unlock(&b->mu);
        if (pthread_create(&b->th, NULL, worker, j) != 0) {
            free(j);
            pthread_mutex_lock(&b->mu); b->worker = 0; pthread_mutex_unlock(&b->mu);
            goto done;
        }
        res = SYSHOST_SAVEBAK_ASYNC;
        goto done;
    }
    res = do_copy(b, sig, bytes) == 1 ? SYSHOST_SAVEBAK_MADE : SYSHOST_SAVEBAK_FAILED;
done:
    pthread_mutex_lock(&b->mu);
    if (res == SYSHOST_SAVEBAK_SKIPPED) b->st.skipped++;
    b->st.last_us = usec_since(t0);
    pthread_mutex_unlock(&b->mu);
    return res;
}

void syshost_savebak_close(SyshostSaveBak *b) {
    if (!b) return;
    join_worker(b);
    pthread_mutex_destroy(&b->mu);
    free(b);
}

int syshost_savebak_list(SyshostSaveBak *b, char names[][SYSHOST_SAVEBAK_NAME_MAX], int max) {
    if (!b || !names || max <= 0) return 0;
    Name *v;
    int n = read_names(b->dir, &v), out = 0;
    for (int i = n - 1; i >= 0 && out < max; i--) memcpy(names[out++], v[i], sizeof(Name));
    free(v);
    return out;
}
const char *syshost_savebak_dir(const SyshostSaveBak *b) { return b ? b->dir : ""; }
int syshost_savebak_keep(const SyshostSaveBak *b) { return b ? b->keep : 0; }
void syshost_savebak_stats(const SyshostSaveBak *b, SyshostSaveBakStats *o) {
    if (!b || !o) return;
    SyshostSaveBak *m = (SyshostSaveBak *)b;
    pthread_mutex_lock(&m->mu);
    *o = b->st;
    pthread_mutex_unlock(&m->mu);
}
#endif
