// src/movie/movie_tcman.h: the movie transcode cache's manifest (CONTRACTS 4.14.2), shared by the setup-time
// transcode (movie_sel.c) and the run-time lookup (movie.c). No FFmpeg types. A cached file stands for one original
// only while the original's size and key still match; the original itself is never written.
// <dir>/manifest.tsv, one line per transcoded movie:
//   tc1 <TAB> rel <TAB> original size <TAB> key (16 hex) <TAB> source codec <TAB> target codec <TAB> frames <TAB> file
// rel = the movie's path in the RomFS ("region_common/movie/title.mp4"); file = the cached copy, relative to <dir>.
// key = FNV-1a 64 over the original's size (8 bytes, little endian), its first and its last 64 KiB.
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_TCMAN_H
#define SYSHOST_MOVIE_TCMAN_H
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MOVIE_TC_SPAN 65536u
#define MOVIE_TC_MANIFEST "manifest.tsv"

// reads n bytes at off into dst; returns bytes read, -1 = error
typedef int64_t (*MovieTcRead)(void *u, void *dst, uint64_t n, uint64_t off);

static inline uint64_t movie_tc_fnv(uint64_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
// 0 = cannot read
static inline uint64_t movie_tc_key(MovieTcRead rd, void *u, uint64_t size) {
    uint8_t *b = malloc(MOVIE_TC_SPAN);
    if (!b) return 0;
    uint64_t h = 0xcbf29ce484222325ull;
    uint8_t sz[8];
    for (int i = 0; i < 8; i++) sz[i] = (uint8_t)(size >> (8 * i));
    h = movie_tc_fnv(h, sz, 8);
    uint64_t n = size < MOVIE_TC_SPAN ? size : MOVIE_TC_SPAN;
    bool ok = rd(u, b, n, 0) == (int64_t)n;
    if (ok) h = movie_tc_fnv(h, b, (size_t)n);
    if (ok) ok = rd(u, b, n, size - n) == (int64_t)n;
    if (ok) h = movie_tc_fnv(h, b, (size_t)n);
    free(b);
    return ok ? (h ? h : 1) : 0;
}
static inline int64_t movie_tc_fd_read(void *u, void *dst, uint64_t n, uint64_t off) {
    int fd = *(int *)u;
    uint64_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, (uint8_t *)dst + got, (size_t)(n - got), (off_t)(off + got));
        if (r < 0) return -1;
        if (r == 0) break;
        got += (uint64_t)r;
    }
    return (int64_t)got;
}
// a host file's size and key; false = cannot read
static inline bool movie_tc_file_key(const char *path, uint64_t *size, uint64_t *key) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    if (ok) *size = (uint64_t)st.st_size, *key = movie_tc_key(movie_tc_fd_read, &fd, *size);
    close(fd);
    return ok && *key;
}

typedef struct MovieTcEntry {
    char rel[512], src[16], dst[16], file[512];
    uint64_t size, key, frames;
} MovieTcEntry;

// one manifest line -> e; false = not a tc1 line
static inline bool movie_tc_parse(char *line, MovieTcEntry *e) {
    char *f[8];
    int n = 0;
    for (char *s = line, *t; n < 8 && s; s = t) {
        t = strchr(s, '\t');
        if (t) *t++ = 0;
        f[n++] = s;
    }
    if (n != 8 || strcmp(f[0], "tc1")) return false;
    char *nl = strchr(f[7], '\n');
    if (nl) *nl = 0;
    memset(e, 0, sizeof *e);
    snprintf(e->rel, sizeof e->rel, "%s", f[1]);
    e->size = strtoull(f[2], NULL, 10);
    e->key = strtoull(f[3], NULL, 16);
    snprintf(e->src, sizeof e->src, "%s", f[4]);
    snprintf(e->dst, sizeof e->dst, "%s", f[5]);
    e->frames = strtoull(f[6], NULL, 10);
    snprintf(e->file, sizeof e->file, "%s", f[7]);
    return e->rel[0] && e->file[0] && !strstr(e->file, "..") && e->file[0] != '/';
}
static inline void movie_tc_print(FILE *f, const MovieTcEntry *e) {
    fprintf(f, "tc1\t%s\t%llu\t%016llx\t%s\t%s\t%llu\t%s\n", e->rel, (unsigned long long)e->size,
            (unsigned long long)e->key, e->src, e->dst, (unsigned long long)e->frames, e->file);
}
// the entry for rel in <dir>/manifest.tsv whose cached file exists; false = none
static inline bool movie_tc_find(const char *dir, const char *rel, MovieTcEntry *out) {
    char p[1100];
    snprintf(p, sizeof p, "%s/" MOVIE_TC_MANIFEST, dir);
    FILE *f = fopen(p, "re");
    if (!f) return false;
    char line[1400];
    bool found = false;
    while (!found && fgets(line, sizeof line, f)) {
        MovieTcEntry e;
        if (!movie_tc_parse(line, &e) || strcmp(e.rel, rel)) continue;
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, e.file);
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) *out = e, found = true;
    }
    fclose(f);
    return found;
}
#endif
