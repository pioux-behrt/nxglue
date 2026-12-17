// sys-host: system data archives (include/syshost_sysdata.h). File reads only.
// SPDX-License-Identifier: MIT
//
// The empty stand-in is the public RomFS layout with nothing in it: the 0x50-byte header (ten u64: header size, dir
// hash offset/size, dir entries offset/size, file hash offset/size, file entries offset/size, data offset), one dir
// hash bucket pointing at the root entry (offset 0), the root entry (parent 0, sibling / child dir / child file /
// next-in-bucket all 0xFFFFFFFF, name length 0), one empty file hash bucket, an empty file table and the data offset
// at the image end (0x100). A game that only mounts such an archive to list its contents (a system service that
// reports nothing) runs with it; which archives a game may get it for is the port's profile value.
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#define _FILE_OFFSET_BITS 64
#include "syshost_sysdata.h"
#include "internal.h"
#include "nxglue_debug.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#  include <io.h>
#  include <windows.h>
#else
#  include <unistd.h>
#endif
#ifndef O_CLOEXEC
#  define O_CLOEXEC 0
#endif
#ifndef O_BINARY
#  define O_BINARY 0
#endif

struct SyshostSysdata {
    uint32_t kind;
    int fd;
    uint64_t id, size;
    char path[1100];
    uint8_t empty[SYSHOST_SYSDATA_EMPTY_SIZE];
};

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }

size_t syshost_sysdata_empty_romfs(void *dst, size_t n) {
    enum { DH = 0x50, DM = 0x58, DM_SIZE = 0x18, FH = 0x70, FM = 0x78, DATA = SYSHOST_SYSDATA_EMPTY_SIZE };
    if (!dst || n < DATA) return DATA;
    uint8_t *b = dst;
    memset(b, 0, DATA);
    const uint64_t hdr[10] = {0x50, DH, 4, DM, DM_SIZE, FH, 4, FM, 0, DATA};
    for (int i = 0; i < 10; i++) put64(b + 8 * i, hdr[i]);
    put32(b + DH, 0);                                       // bucket 0 -> the root entry
    const uint32_t root[6] = {0, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0};
    for (int i = 0; i < 6; i++) put32(b + DM + 4 * i, root[i]);
    put32(b + FH, 0xFFFFFFFFu);                             // no files
    return DATA;
}

// A setting through the environment (the port alias first: the caller's prefix, else the profile's [port] prefix; then
// the library name), then the port profile's [hos] value.
static const char *syshost__setting_pfx(const char *prefix, const char *name) {
    if (nxglue_debug_is_key(name)) return nxglue_debug_key(name);   // (a library constant: its developer list id alone, no port alias, no profile value)
    int nx = !strncmp(name, "NXGLUE_", 7);   // (name: SYSHOST_<X>, or NXGLUE_<X>: a player setting, no port alias)
    const char *v, *x = name + (nx ? 7 : 8);
    if (!prefix || !*prefix) prefix = syshost__profile_prefix();
    if (!nx && prefix && *prefix) {
        char alias[96];
        snprintf(alias, sizeof alias, "%s_%s", prefix, x);
        if ((v = getenv(alias))) return v;
    }
    if ((v = getenv(name))) return v;
    return syshost__profile_get(x);
}

// The ids that may get the empty stand-in: NXGLUE_DEBUG_TEST=sysdata_standin_ids, hex ids (0x optional) separated by commas or
// blanks. Empty by default: a port lists an id in its profile only after a run shows its game gets
// past the mount with an empty archive.
static int ids_list(const char *prefix, uint64_t id) {
    const char *v = syshost__setting_pfx(prefix, "NXGLUE_DEBUG_TEST:sysdata_standin_ids");
    for (const char *c = v; c && *c;) {
        while (*c == ',' || *c == ' ' || *c == '\t' || *c == ';') c++;
        if (!*c) break;
        char *e;
        unsigned long long x = strtoull(c, &e, 16);
        if (e == c) { while (*c && *c != ',' && *c != ' ' && *c != ';') c++; continue; }   // (not hex: skipped)
        if (x == id) return 1;
        c = e;
    }
    return 0;
}

int syshost_sysdata_standin_listed(uint64_t id) { return id && ids_list(NULL, id); }

static int standin_setting(const char *prefix) {
    const char *v = syshost__setting_pfx(prefix, "NXGLUE_DEBUG_TEST:sysdata_standin");
    if (!v || !*v) return 1;
    return !(strcmp(v, "0") == 0 || strcmp(v, "off") == 0 || strcmp(v, "false") == 0 || strcmp(v, "no") == 0);
}

static void say(char *why, size_t n, const char *fmt, const char *a, uint64_t id, const char *b) {
    if (why && n) snprintf(why, n, fmt, a, (unsigned long long)id, b);
}

SyshostSysdata *syshost_sysdata_open(const SyshostSysdataOpen *o, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!o || o->size < sizeof *o) { errno = EINVAL; return NULL; }
    SyshostSysdata *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->id = o->data_id;
    s->fd = -1;
    const char *dir = o->dir && *o->dir ? o->dir : "sysdata";
    const char *const forms[2] = {"%s/%016llx.romfs", "%s/%016llX.romfs"};
    for (int i = 0; i < 2 && s->fd < 0; i++) {
        snprintf(s->path, sizeof s->path, forms[i], dir, (unsigned long long)o->data_id);
        s->fd = open(s->path, O_RDONLY | O_CLOEXEC | O_BINARY);
    }
    if (s->fd >= 0) {
        struct stat sb;
        if (fstat(s->fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
            close(s->fd);
            say(why, why_size, "%s: not a file (sysarchive %016llx)%s", s->path, o->data_id, "");
            free(s);
            return NULL;
        }
        s->kind = SYSHOST_SYSDATA_KIND_DUMP;
        s->size = (uint64_t)sb.st_size;
    } else {
        snprintf(s->path, sizeof s->path, "%s/%016llx.romfs", dir, (unsigned long long)o->data_id);
        int on = o->stand_in < 0 ? standin_setting(o->prefix) : o->stand_in != 0;
        if (!o->data_id || !ids_list(o->prefix, o->data_id) || !on) {
            say(why, why_size, "%s: not there; sysarchive %016llx: %s", s->path, o->data_id,
                !on ? "stand-in off (NXGLUE_DEBUG_TEST=-sysdata_standin)" : "no stand-in for this id (NXGLUE_DEBUG_TEST=sysdata_standin_ids)");
            free(s);
            return NULL;
        }
        s->kind = SYSHOST_SYSDATA_KIND_STANDIN;
        s->size = syshost_sysdata_empty_romfs(s->empty, sizeof s->empty);
    }
    if (o->log) {
        char line[1200];
        syshost_sysdata_describe(s, line, sizeof line);
        o->log(o->log_user, line);
    }
    return s;
}

void syshost_sysdata_close(SyshostSysdata *s) {
    if (!s) return;
    if (s->fd >= 0) close(s->fd);
    free(s);
}

uint32_t syshost_sysdata_kind(const SyshostSysdata *s) { return s ? s->kind : 0; }
uint64_t syshost_sysdata_size(const SyshostSysdata *s) { return s ? s->size : 0; }

int64_t syshost_sysdata_read(SyshostSysdata *s, void *dst, uint64_t n, uint64_t off) {
    if (!s || (!dst && n)) { errno = EINVAL; return -1; }
    if (off >= s->size) return 0;
    if (n > s->size - off) n = s->size - off;
    if (s->kind == SYSHOST_SYSDATA_KIND_STANDIN) {
        memcpy(dst, s->empty + off, (size_t)n);
        return (int64_t)n;
    }
    uint8_t *d = dst;
    uint64_t done = 0;
    while (done < n) {
#ifdef _WIN32
        OVERLAPPED ov = {0};
        ov.Offset = (DWORD)(off + done), ov.OffsetHigh = (DWORD)((off + done) >> 32);
        DWORD want = n - done > 0x40000000u ? 0x40000000u : (DWORD)(n - done), got = 0;
        if (!ReadFile((HANDLE)_get_osfhandle(s->fd), d + done, want, &got, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            errno = EIO;
            return -1;
        }
        if (!got) break;
#else
        ssize_t got = pread(s->fd, d + done, (size_t)(n - done), (off_t)(off + done));
        if (got < 0) { if (errno == EINTR) continue; return -1; }
        if (!got) break;
#endif
        done += (uint64_t)got;
    }
    return (int64_t)done;
}

void syshost_sysdata_describe(const SyshostSysdata *s, char *buf, size_t n) {
    if (!buf || !n) return;
    if (!s) { snprintf(buf, n, "sysarchive: none"); return; }
    if (s->kind == SYSHOST_SYSDATA_KIND_STANDIN)
        snprintf(buf, n, "sysarchive %016llx: stand-in (empty)", (unsigned long long)s->id);
    else
        snprintf(buf, n, "sysarchive %016llx: dump %s (%llu KB)", (unsigned long long)s->id, s->path,
                 (unsigned long long)(s->size >> 10));
}
