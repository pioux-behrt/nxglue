// sys-host: the player's dump check (include/syshost_dump.h). File reads only.
// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#include "syshost_dump.h"
#include "syshost_gamedata.h"

#include <ctype.h>
#include <stdbool.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <stdlib.h>
#ifdef _WIN32
#  include <direct.h>
#  include <windows.h>
#  define dump_mkdir(p) _mkdir(p)
#else
#  include <unistd.h>
#  define dump_mkdir(p) mkdir((p), 0755)
#endif
#ifdef __APPLE__
#  include <sys/clonefile.h>
#endif

static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }

uint64_t syshost_dump_dir_bytes(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    uint64_t sum = 0;
    struct dirent *e;
    char p[4096];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
#ifdef _WIN32
        if (stat(p, &st) != 0) continue;
#else
        if (lstat(p, &st) != 0 || S_ISLNK(st.st_mode)) continue;
#endif
        if (S_ISDIR(st.st_mode)) sum += syshost_dump_dir_bytes(p);
        else if (S_ISREG(st.st_mode)) sum += (uint64_t)st.st_size;
    }
    closedir(d);
    return sum;
}

static int read_at(const char *path, long off, void *buf, size_t n) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    int ok = fseek(f, off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
    fclose(f);
    return ok;
}
static uint32_t le32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

uint32_t syshost_dump_check(const char *dir, const SyshostDumpExpect *e, SyshostDumpReport *r) {
    if (!dir || !e || !r || e->size < sizeof(SyshostDumpExpect) || r->size < sizeof(SyshostDumpReport)) return SYSHOST_DUMP_NO_DIR;
    uint32_t size = r->size;
    memset(r, 0, sizeof *r);
    r->size = size, r->build_index = -1;
    char p[4096];
    if (!is_dir(dir)) return r->problems = SYSHOST_DUMP_NO_DIR;
    // a game played from a game file through a plug-in (gamedata.src): its code files are written to exefs/ first
    // (nothing to do when current; a failure leaves exefs/ as it is and the checks below report it)
    char gw[600];
    if (syshost_gamedata_exefs(dir, NULL, gw, sizeof gw) < 0) fprintf(stderr, "gamedata: %s\n", gw);
    // exefs
    snprintf(p, sizeof p, "%s/exefs", dir);
    int have_npdm = 0;
    if (!is_dir(p)) r->problems |= SYSHOST_DUMP_NO_EXEFS;
    else {
        uint8_t h[0x60];
        snprintf(p, sizeof p, "%s/exefs/main", dir);
        if (!read_at(p, 0, h, sizeof h) || memcmp(h, "NSO0", 4)) r->problems |= SYSHOST_DUMP_NO_MAIN;
        else memcpy(r->build_id, h + 0x40, 32);
        snprintf(p, sizeof p, "%s/exefs/main.npdm", dir);
        uint8_t m[0x80], a[0x18];
        if (read_at(p, 0, m, sizeof m) && !memcmp(m, "META", 4) && read_at(p, (long)le32(m + 0x70), a, sizeof a) &&
            !memcmp(a, "ACI0", 4)) {
            uint64_t id = 0;
            for (int i = 7; i >= 0; i--) id = id << 8 | a[0x10 + i];
            snprintf(r->title_id, sizeof r->title_id, "%016llX", (unsigned long long)id);
            have_npdm = 1;
        } else {
            if (!is_file(p)) snprintf(r->missing_part, sizeof r->missing_part, "main.npdm");
            else snprintf(r->missing_part, sizeof r->missing_part, "main.npdm (not readable)");
            r->problems |= SYSHOST_DUMP_EXEFS_PART;
        }
        for (const char *const *q = e->exefs_parts; q && *q; q++) {
            snprintf(p, sizeof p, "%s/exefs/%s", dir, *q);
            if (!is_file(p)) {
                if (!r->missing_part[0]) snprintf(r->missing_part, sizeof r->missing_part, "%s", *q);
                r->problems |= SYSHOST_DUMP_EXEFS_PART;
            }
        }
        // title, then version
        int title_ok = 1;
        if (e->title_id && have_npdm) {
            char want[20] = {0};
            for (int i = 0; e->title_id[i] && i < 19; i++) want[i] = (char)toupper((unsigned char)e->title_id[i]);
            title_ok = !strcmp(want, r->title_id);
            if (!title_ok) r->problems |= SYSHOST_DUMP_TITLE;
        }
        if (!(r->problems & SYSHOST_DUMP_NO_MAIN) && e->n_build_ids) {
            for (uint32_t i = 0; i < e->n_build_ids; i++)
                if (!memcmp(r->build_id, e->build_ids[i], 8)) { r->build_index = (int32_t)i; break; }
            if (r->build_index < 0 && title_ok) r->problems |= SYSHOST_DUMP_VERSION_BAD;
        }
    }
    // romfs: the extracted folder (ports read it in place through syshost_romfs.h). With no folder, an older version's
    // romfs.bin passes too: syshost_romfs_open reads it read only with a notice (owner 12-05; removed in v0.4)
    struct stat st;
    bool folder = false;
    {
        snprintf(p, sizeof p, e->romfs_marker ? "%s/romfs/%s" : "%s/romfs", dir, e->romfs_marker ? e->romfs_marker : "");
        folder = stat(p, &st) == 0;
        snprintf(p, sizeof p, "%s/romfs.bin", dir);
        bool old_bin = false;   // (an NX RomFS image: its first u64 is the 0x50 header size)
        if (!folder && stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
            FILE *f = fopen(p, "rb");
            uint8_t h[8] = {0};
            old_bin = f && fread(h, 1, 8, f) == 8 && h[0] == 0x50 && !h[1] && !h[2] && !h[3] && !h[4] && !h[5] && !h[6] && !h[7];
            if (f) fclose(f);
        }
        if (!folder && !old_bin && syshost_gamedata_has(dir, NULL, e->romfs_marker ? e->romfs_marker : "") != 1)
            r->problems |= SYSHOST_DUMP_NO_ROMFS;   // (no folder: the game file's RomFS, when gamedata.src names one)
        else if (folder && e->measure_dir) {
            snprintf(p, sizeof p, "%s/romfs", dir);
            r->romfs_bytes = syshost_dump_dir_bytes(p);
        }
    }
    if (folder && e->romfs_floor && e->measure_dir && !(r->problems & SYSHOST_DUMP_NO_ROMFS) &&
        r->romfs_bytes < e->romfs_floor)
        r->problems |= SYSHOST_DUMP_ROMFS_SMALL;
    return r->problems;
}

// ---- copying a folder tree (version 2)
typedef struct { void (*progress)(void *, uint64_t, uint64_t); void *ctx; uint64_t done, total; } CopyRun;
static int copy_one(const char *src, const char *dst, uint64_t size, CopyRun *r) {
    remove(dst);
#ifdef __APPLE__
    if (clonefile(src, dst, 0) == 0) goto linked;    // (APFS: a copy-on-write clone)
#endif
#ifdef _WIN32
    if (CreateHardLinkA(dst, src, NULL)) goto linked;  // (same NTFS volume)
#else
    if (link(src, dst) == 0) goto linked;              // (same volume)
#endif
    {
        FILE *in = fopen(src, "rb"), *out = in ? fopen(dst, "wb") : NULL;
        int ok = in && out;
        char *buf = ok ? malloc(1u << 20) : NULL;
        if (!buf) ok = 0;
        while (ok) {
            size_t n = fread(buf, 1, 1u << 20, in);
            if (!n) { ok = !ferror(in); break; }
            if (fwrite(buf, 1, n, out) != n) ok = 0;
            r->done += n;
            if (r->progress) r->progress(r->ctx, r->done, r->total);
        }
        free(buf);
        if (in) fclose(in);
        if (out && fclose(out) != 0) ok = 0;
        return ok ? 0 : -1;
    }
linked:
    r->done += size;
    if (r->progress) r->progress(r->ctx, r->done, r->total);
    return 0;
}
static int copy_dir(const char *src, const char *dst, CopyRun *r, int depth) {
    if (depth > 32) return -1;
    DIR *d = opendir(src);
    if (!d) return -1;
    if (!is_dir(dst) && dump_mkdir(dst) != 0) { closedir(d); return -1; }
    int rc = 0;
    struct dirent *e;
    char s[4096], t[4096];
    while (!rc && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;   // (".", "..", and hidden files are not the game's)
        snprintf(s, sizeof s, "%s/%s", src, e->d_name);
        snprintf(t, sizeof t, "%s/%s", dst, e->d_name);
        struct stat st;
#ifdef _WIN32
        if (stat(s, &st) != 0) continue;
#else
        if (lstat(s, &st) != 0 || S_ISLNK(st.st_mode)) continue;
#endif
        if (S_ISDIR(st.st_mode)) rc = copy_dir(s, t, r, depth + 1);
        else if (S_ISREG(st.st_mode)) rc = copy_one(s, t, (uint64_t)st.st_size, r);
    }
    closedir(d);
    return rc;
}
static uint64_t tree_bytes(const char *dir, int depth) {   // what copy_dir copies: hidden names skipped
    DIR *d = depth > 32 ? NULL : opendir(dir);
    if (!d) return 0;
    uint64_t sum = 0;
    struct dirent *e;
    char p[4096];
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
#ifdef _WIN32
        if (stat(p, &st) != 0) continue;
#else
        if (lstat(p, &st) != 0 || S_ISLNK(st.st_mode)) continue;
#endif
        if (S_ISDIR(st.st_mode)) sum += tree_bytes(p, depth + 1);
        else if (S_ISREG(st.st_mode)) sum += (uint64_t)st.st_size;
    }
    closedir(d);
    return sum;
}
int syshost_dump_copy_tree(const char *src, const char *dst, void (*progress)(void *ctx, uint64_t done, uint64_t total),
                           void *ctx) {
    if (!src || !dst || !is_dir(src)) return -1;
    CopyRun r = {progress, ctx, 0, tree_bytes(src, 0)};
    return copy_dir(src, dst, &r, 0);
}
