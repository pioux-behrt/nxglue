// gfx-host util: the default cache folder and the explicit "clear cache" action (gfxhost_util.h; CONTRACTS §2.5 r7
// "Locks"). Port side: this file reads the environment and paths; the core does neither.
// SPDX-License-Identifier: MIT
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "util.h"

GfxhostResult gfxhost_util_default_cache_root(char *buf, uint32_t n) {
    static const char *call = "gfxhost_util_default_cache_root";
    if (!buf || !n) return gfxhost__fail(GFXHOST_E_INVALID, call, "%s", buf ? "n is 0" : "buf is NULL");
    buf[0] = 0;
    const char *base, *tail;
#if defined(__APPLE__)
    const char *home = getenv("HOME");
    if (home && *home) base = home, tail = "/Library/Caches/gfx-host";
    else return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "HOME is not set");
#else
    const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    if (xdg && *xdg) base = xdg, tail = "/gfx-host";
    else if (home && *home) base = home, tail = "/.cache/gfx-host";
    else return gfxhost__fail(GFXHOST_E_NOT_FOUND, call, "neither XDG_CACHE_HOME nor HOME is set");
#endif
    size_t need = strlen(base) + strlen(tail) + 1;
    if (need > n) return gfxhost__fail(GFXHOST_E_LIMIT, call, "the path needs %zu bytes, buf has %u", need, n);
    snprintf(buf, n, "%s%s", base, tail);
    return gfxhost__ok(GFXHOST_OK);
}

// a cache format folder: "v" and one or more decimal digits
static int is_version_dir(const char *name) {
    if (name[0] != 'v' || !name[1]) return 0;
    for (const char *p = name + 1; *p; p++)
        if (*p < '0' || *p > '9') return 0;
    return 1;
}

// removes name (in the folder dfd) and everything below it; keeps going after a failure, returns the failures
static unsigned remove_tree(int dfd, const char *name, char *first, size_t first_n) {
    unsigned fails = 0;
    int fd = openat(dfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        DIR *d = fdopendir(fd);
        if (!d) {
            close(fd);
            fails++;
        } else {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                fails += remove_tree(dirfd(d), de->d_name, first, first_n);
            }
            closedir(d);
        }
        if (unlinkat(dfd, name, AT_REMOVEDIR) != 0) {
            if (!first[0]) snprintf(first, first_n, "%s: %s", name, strerror(errno));
            fails++;
        }
        return fails;
    }
    if (unlinkat(dfd, name, 0) != 0) {
        if (!first[0]) snprintf(first, first_n, "%s: %s", name, strerror(errno));
        fails++;
    }
    return fails;
}

GfxhostResult gfxhost_util_cache_clear(const char *root, uint32_t flags) {
    static const char *call = "gfxhost_util_cache_clear";
    if (!root) return gfxhost__fail(GFXHOST_E_INVALID, call, "root is NULL");
    if (flags) return gfxhost__fail(GFXHOST_E_INVALID, call, "flags 0x%x: reserved, must be 0", flags);
    struct stat st;
    if (stat(root, &st) != 0) {
        if (errno == ENOENT) return gfxhost__ok(GFXHOST_OK);   // nothing to clear
        return gfxhost__fail(GFXHOST_E_IO, call, "stat %s: %s", root, strerror(errno));
    }
    if (!S_ISDIR(st.st_mode)) return gfxhost__fail(GFXHOST_E_IO, call, "%s is not a folder", root);
    int rfd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rfd < 0) return gfxhost__fail(GFXHOST_E_IO, call, "open %s: %s", root, strerror(errno));
    int lfd = openat(rfd, ".lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd < 0) {
        int err = errno;
        close(rfd);
        return gfxhost__fail(GFXHOST_E_IO, call, "open %s/.lock: %s", root, strerror(err));
    }
    if (flock(lfd, LOCK_EX | LOCK_NB) != 0) {
        int err = errno;
        close(lfd), close(rfd);
        if (err == EWOULDBLOCK) return gfxhost__fail(GFXHOST_E_BUSY, call, "%s/.lock is held: another process is writing", root);
        return gfxhost__fail(GFXHOST_E_IO, call, "flock %s/.lock: %s", root, strerror(err));
    }
    unsigned fails = 0;
    char first[512] = "";
    int dfd = dup(rfd);
    DIR *d = dfd >= 0 ? fdopendir(dfd) : NULL;
    if (!d) {
        if (dfd >= 0) close(dfd);
        snprintf(first, sizeof first, "%s: %s", root, strerror(errno));
        fails++;
    } else {
        struct dirent *de;
        // collect first: removing while reading the same folder may skip entries
        char **names = NULL;
        size_t nn = 0, cap = 0;
        while ((de = readdir(d)) != NULL) {
            if (!is_version_dir(de->d_name)) continue;
            if (nn == cap) {
                size_t c = cap ? cap * 2 : 8;
                char **g = realloc(names, c * sizeof *g);
                if (!g) { fails++; break; }
                names = g, cap = c;
            }
            if (!(names[nn] = strdup(de->d_name))) { fails++; break; }
            nn++;
        }
        closedir(d);
        for (size_t i = 0; i < nn; i++) {
            fails += remove_tree(rfd, names[i], first, sizeof first);
            free(names[i]);
        }
        free(names);
    }
    flock(lfd, LOCK_UN);
    close(lfd), close(rfd);
    if (fails) return gfxhost__fail(GFXHOST_E_IO, call, "%u entries under %s couldn't be removed (first: %s)", fails, root, first);
    return gfxhost__ok(GFXHOST_OK);
}
