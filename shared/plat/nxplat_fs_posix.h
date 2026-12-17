// shared/plat/nxplat_fs_posix.h: nxplat_fs.h on Linux, Android, macOS. SPDX-License-Identifier: MIT
#pragma once
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/stat.h>
NXPLAT_FN int nxplat_fs_lock(int fd, bool exclusive, bool wait) {
    return flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | (wait ? 0 : LOCK_NB));
}
NXPLAT_FN int nxplat_fs_unlock(int fd) { return flock(fd, LOCK_UN); }
NXPLAT_FN int nxplat_fs_mkdir(const char *path) { return mkdir(path, 0755); }
#include <unistd.h>
NXPLAT_FN bool nxplat_fs_can_run(const char *path) { return access(path, X_OK) == 0; }
NXPLAT_FN int nxplat_fs_rename_replace(const char *from, const char *to) { return rename(from, to); }
NXPLAT_FN int nxplat__rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb, (void)flag, (void)ftw;
    return remove(path);
}
NXPLAT_FN bool nxplat_fs_remove_tree(const char *dir) { return nftw(dir, nxplat__rm_entry, 16, FTW_DEPTH | FTW_PHYS) == 0; }
#if NXPLAT_ANDROID
static char nxplat__known[NXPLAT_DIR_N][512];
NXPLAT_FN void nxplat_fs_set_known(int which, const char *path) {
    if (which >= 0 && which < NXPLAT_DIR_N) snprintf(nxplat__known[which], sizeof nxplat__known[which], "%s", path ? path : "");
}
NXPLAT_FN int nxplat_fs_known(int which, char *buf, size_t n) {
    if (which < 0 || which >= NXPLAT_DIR_N || !nxplat__known[which][0]) return -1;
    snprintf(buf, n, "%s", nxplat__known[which]);
    return 0;
}
#else
NXPLAT_FN int nxplat_fs_known(int which, char *buf, size_t n) {
    static const char *const env[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME"};
    static const char *const def[] = {"", "/.local/share", "/.config", "/.cache"};
    if (which < 0 || which >= NXPLAT_DIR_N) return -1;
    const char *e = getenv(env[which]);
    if (e && *e == '/') { snprintf(buf, n, "%s", e); return 0; }
    const char *h = getenv("HOME");
    if (!h || !*h) return -1;
    snprintf(buf, n, "%s%s", h, def[which]);
    return 0;
}
#endif
#include <fcntl.h>
#include <sys/statvfs.h>
#define NXPLAT_O_NOINHERIT O_CLOEXEC   // (open flag: not passed to children)
NXPLAT_FN bool nxplat_fs_realpath(const char *path, char *buf, size_t n) {
    char *r = realpath(path, NULL);
    if (!r) return false;
    bool fit = strlen(r) < n;
    if (fit) memcpy(buf, r, strlen(r) + 1);
    free(r);
    return fit;
}
NXPLAT_FN int nxplat_fs_sync(int fd) { return fsync(fd); }
NXPLAT_FN void nxplat_fs_sync_dir(const char *dir) {
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (d >= 0) fsync(d), close(d);
}
NXPLAT_FN long long nxplat_fs_free_bytes(const char *path) {
    struct statvfs v;
    return statvfs(path, &v) == 0 ? (long long)v.f_bavail * (long long)v.f_frsize : -1;
}
NXPLAT_FN int nxplat_fs_lstat(const char *path, struct stat *st) { return lstat(path, st); }
