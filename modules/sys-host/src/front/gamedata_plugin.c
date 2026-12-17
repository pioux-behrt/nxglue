// sys-host: the game-data plug-in loader and the index store (include/nxglue_gamedata.h, CONTRACTS 4.15, M3).
// A plug-in turns a game file nxglue does not read into the bytes of a RomFS image; this file loads it (dlopen of a
// named file next to the executable or at the description file's explicit path, never a system search path),
// checks its table and wraps its program image as a SyshostImageReader for the image source. Nothing here knows any
// game file format: the plug-in is opaque native code behind the C ABI.
//
// The index store: a plug-in may save bytes (its file table, a seek / extent table) to skip a scan at the next open.
// They live in <data root>/.gamedata-index/<name>.idx, beside the game data (the data root: internal storage by the
// install rules, never the SD card), with a header holding the full key (plug-in name + version, its index format,
// the game files' paths + size + mtime, the description file's fingerprint, the options) and an FNV-1a 64 hash of
// the bytes. A different key or a bad hash = no index (the plug-in scans and saves a new one). Written to a
// temporary file in the same folder and renamed into place: two runs that start at once each see a whole index.
// SPDX-License-Identifier: MIT
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#define _FILE_OFFSET_BITS 64
#include "nxplat_dl.h"     // (shared/plat: plug-in loading)
#include "gamedata_int.h"
#include "syshost_plat.h"
#include "nxglue_gamedata.h"

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#  include <direct.h>
#  include <process.h>
#  include <windows.h>
#  define PLUG_EXT ".dll"
#else
#  include <unistd.h>
#  ifdef __APPLE__
#    define PLUG_EXT ".dylib"
#  else
#    define PLUG_EXT ".so"
#  endif
#endif

#define IDX_MAGIC "NXGDIDX1"
#define IDX_HDR_VERSION 1u
#define IDX_MAX (1ull << 30)   // an index of 1 GiB or more is refused (a damaged file, not an index)

static void why_set(char *why, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void why_set(char *why, size_t n, const char *fmt, ...) {
    if (!why || !n) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, n, fmt, ap);
    va_end(ap);
}
static uint64_t fnv(uint64_t h, const void *p, uint64_t n) {
    const uint8_t *b = p;
    for (uint64_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}
#define FNV0 0xCBF29CE484222325ull

// ---------------------------------------------------------------- the index store
typedef struct {
    char magic[8];
    uint32_t hdr_version, format;
    uint64_t key_len, data_len, key_hash, data_hash;
} IdxHdr;

static void idx_path(char *out, size_t n, const char *root, const char *name, bool dir_only) {
    if (dir_only) snprintf(out, n, "%s/%s", root, SYSHOST_GDIDX_DIR);
    else snprintf(out, n, "%s/%s/%s.idx", root, SYSHOST_GDIDX_DIR, name);
}

int syshost_gdidx_load(const char *data_root, const char *name, const char *key, uint32_t format, void **data,
                       uint64_t *size) {
    char p[2400];
    *data = NULL, *size = 0;
    idx_path(p, sizeof p, data_root, name, false);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    IdxHdr h;
    uint64_t kl = strlen(key);
    int ok = 0;
    char *kb = NULL;
    void *db = NULL;
    if (fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, IDX_MAGIC, 8) && h.hdr_version == IDX_HDR_VERSION &&
        h.format == format && h.key_len == kl && h.key_hash == fnv(FNV0, key, kl) && h.data_len < IDX_MAX &&
        (kb = malloc((size_t)kl + 1)) && fread(kb, 1, (size_t)kl, f) == kl && !memcmp(kb, key, (size_t)kl) &&
        (db = malloc(h.data_len ? (size_t)h.data_len : 1)) && fread(db, 1, (size_t)h.data_len, f) == h.data_len &&
        fnv(FNV0, db, h.data_len) == h.data_hash)
        ok = 1;
    fclose(f);
    free(kb);
    if (!ok) { free(db); return 0; }
    *data = db, *size = h.data_len;
    return 1;
}

int syshost_gdidx_save(const char *data_root, const char *name, const char *key, uint32_t format, const void *data,
                       uint64_t size) {
    static unsigned seq;
    char dir[2400], p[2400], tmp[2500];
    if (size >= IDX_MAX) return -1;
    idx_path(dir, sizeof dir, data_root, name, true);
    idx_path(p, sizeof p, data_root, name, false);
#ifdef _WIN32
    _mkdir(dir);
    snprintf(tmp, sizeof tmp, "%s.tmp.%d.%u", p, _getpid(), __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED));
#else
    mkdir(dir, 0755);
    snprintf(tmp, sizeof tmp, "%s.tmp.%d.%u", p, (int)getpid(), __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED));
#endif
    IdxHdr h = {{0}, IDX_HDR_VERSION, format, strlen(key), size, 0, 0};
    memcpy(h.magic, IDX_MAGIC, 8);
    h.key_hash = fnv(FNV0, key, h.key_len), h.data_hash = fnv(FNV0, data, size);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    bool ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(key, 1, (size_t)h.key_len, f) == h.key_len &&
              (!size || fwrite(data, 1, (size_t)size, f) == size) && fflush(f) == 0;
#ifndef _WIN32
    ok = ok && fsync(fileno(f)) == 0;
#endif
    ok = fclose(f) == 0 && ok;
#ifdef _WIN32
    ok = ok && MoveFileExA(tmp, p, MOVEFILE_REPLACE_EXISTING);
#else
    ok = ok && rename(tmp, p) == 0;
#endif
    if (!ok) { remove(tmp); return -1; }
    return 0;
}

// ---------------------------------------------------------------- the plug-in as an image reader
typedef struct {
    void *dl;
    const NxgdPlugin *p;
    NxgdSet *set;
    NxgdImage *im;
    char *desc;
    uint64_t gen;
    // the index store handed to open (valid during open only)
    NxgdIndexStore store;
    const char *root, *key;
    void *loaded;
    uint32_t idx_loads, idx_saves;
} PlugRd;

static int64_t plug_read(void *ctx, void *dst, uint64_t n, uint64_t off) {
    PlugRd *r = ctx;
    return r->p->image_read(r->im, dst, n, off);
}
static uint64_t plug_gen(void *ctx) { return ((PlugRd *)ctx)->gen; }
static void plug_describe(void *ctx, char *buf, size_t n) { snprintf(buf, n, "%s", ((PlugRd *)ctx)->desc); }
static void dl_close(void *dl) { nxplat_dl_close(dl); }
static void plug_close(void *ctx) {
    PlugRd *r = ctx;
    if (!r) return;
    if (r->im) r->p->image_close(r->im);
    if (r->set) r->p->close(r->set);
    dl_close(r->dl);
    free(r->loaded), free(r->desc), free(r);
}
static void plug_log(void *ctx, const char *line) {
    fprintf(stderr, "gamedata: plug-in %s: %s\n", ctx ? (const char *)ctx : "?", line ? line : "");
}
static int store_load(void *ctx, uint32_t format, const void **data, uint64_t *size) {
    PlugRd *r = ctx;
    void *d;
    uint64_t n;
    *data = NULL, *size = 0;
    free(r->loaded), r->loaded = NULL;
    if (!syshost_gdidx_load(r->root, r->p->name, r->key, format, &d, &n)) return 0;
    r->loaded = d, *data = d, *size = n, r->idx_loads++;
    return 1;
}
static int store_save(void *ctx, uint32_t format, const void *data, uint64_t size) {
    PlugRd *r = ctx;
    if (!data && size) return -1;
    int rc = syshost_gdidx_save(r->root, r->p->name, r->key, format, data, size);
    if (rc == 0) r->idx_saves++;
    return rc;
}

static bool name_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 32) return false;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_' || s[i] == '-')) return false;
    return true;
}
static bool is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }
// The folders searched for nxglue-gamedata-<name><ext>, in order (never a system search path): $APPIMAGE's folder's
// plugins/ (an AppImage's own folder is its read-only mount: the plug-in stays a separate file beside it, owner 12-03
// P), <exe dir>/plugins/, <exe dir>/, <data root>/plugins/, and the plugins/ of the data root's parent (the port's data
// folder when setup made the game folder inside it).
// Android (windows-android plan 2.9): first the app's native library folder (the folder of the module this code is in,
// nxplat_dl_addr), holding lib<file name>: the package installer extracts only lib*.so from the APK's lib/<abi>/ folder
// (and only when the APK lets it extract native libraries: a library mapped straight from the APK has no folder).
#define PLUG_PRE "nxglue-gamedata-"
#define PLUG_DIRS (5 + NXPLAT_ANDROID)
// the file name prefix in folder i: lib + PLUG_PRE in the first nlib folders (Android's native library folder)
static const char *plug_pre(int i, int nlib) { return i < nlib ? "lib" PLUG_PRE : PLUG_PRE; }
static int plugin_dirs(const char *data_root, char dirs[PLUG_DIRS][2100], int *nlib) {
    int n = 0;
    *nlib = 0;
    if (NXPLAT_ANDROID) {
        static const char anchor;   // an address inside this module (a data address: ISO C has no function -> void *)
        NxplatDlInfo di;
        if (!nxplat_dl_addr(&anchor, &di) && di.module && di.module[0] == '/' && strlen(di.module) < 2100) {
            snprintf(dirs[n], 2100, "%s", di.module);
            char *sl = strrchr(dirs[n], '/');
            if (sl && sl != dirs[n]) *sl = 0, n++, *nlib = 1;
        }
    }
    const char *ai = getenv("APPIMAGE");
    char t[2048];
    if (ai && ai[0] == '/' && strlen(ai) < sizeof t) {
        snprintf(t, sizeof t, "%s", ai);
        char *sl = strrchr(t, '/');
        if (sl) *sl = 0, snprintf(dirs[n++], 2100, "%s/plugins", t[0] ? t : "");
    }
    char exe[2048];
    if (syshost_plat_exe_path(exe, sizeof exe)) {
        char *slash = strrchr(exe, '/');
#ifdef _WIN32
        char *bs = strrchr(exe, '\\');
        if (!slash || (bs && bs > slash)) slash = bs;
#endif
        if (slash) {
            *slash = 0;
            snprintf(dirs[n++], 2100, "%s/plugins", exe);
            snprintf(dirs[n++], 2100, "%s", exe);
        }
    }
    if (data_root && data_root[0] && strlen(data_root) < 2048) {
        snprintf(dirs[n++], 2100, "%s/plugins", data_root);
        snprintf(t, sizeof t, "%s", data_root);
        size_t l = strlen(t);
        while (l > 1 && t[l - 1] == '/') t[--l] = 0;
        char *sl = strrchr(t, '/');
        if (sl && sl != t) *sl = 0, snprintf(dirs[n++], 2100, "%s/plugins", t);
    }
    return n;
}
// the plug-in file: the explicit path, else the first of the folders above that holds it
static bool find_plugin(const SyshostGdPlugReq *q, char *out, size_t n) {
    if (q->plugin_path) { snprintf(out, n, "%s", q->plugin_path); return is_file(out); }
    char dirs[PLUG_DIRS][2100];
    int nlib, nd = plugin_dirs(q->data_root, dirs, &nlib);
    for (int i = 0; i < nd; i++) {
        snprintf(out, n, "%s/%s%s%s", dirs[i], plug_pre(i, nlib), q->name, PLUG_EXT);
        if (is_file(out)) return true;
    }
    return false;
}
// the options a plug-in sees: data_root= (ABI 1.1) then the description file's own
#define OPT_MAX 40
static void host_options(const char *data_root, const char *const *opts, char *buf, size_t bn, const char **out) {
    int k = 0;
    snprintf(buf, bn, "data_root=%s", data_root ? data_root : "");
    out[k++] = buf;
    for (const char *const *o = opts; o && *o && k < OPT_MAX; o++) out[k++] = *o;
    out[k] = NULL;
}
static void *dl_open(const char *path, char *err, size_t n) {
    void *h = nxplat_dl_open(path, NXPLAT_DL_LOCAL);   // (Windows: a full path searches its own folder first)
    if (!h) why_set(err, n, "%s", nxplat_dl_error());
    return h;
}
static NxgdEntryV1 dl_entry(void *dl) {
    NxgdEntryV1 e;
    void *f = nxplat_dl_sym(dl, NXGD_ENTRY_V1);
    memcpy(&e, &f, sizeof e);
    return e;
}
static void stat_key(char *out, size_t n, const char *tag, const char *path) {
    struct stat st;
    if (path && stat(path, &st) == 0)
        snprintf(out, n, "%s=%s %llu:%llu\n", tag, path, (unsigned long long)st.st_size, (unsigned long long)st.st_mtime);
    else snprintf(out, n, "%s=%s\n", tag, path ? path : "-");
}

// dlopen + table checks. The table, or NULL (why set; *dl closed).
static const NxgdPlugin *plug_load(const char *path, const char *name, void **dl, char *why, size_t why_size) {
    char err[512] = "";
    if (!(*dl = dl_open(path, err, sizeof err))) {
        why_set(why, why_size, "plug-in %s can't be loaded: %s", path, err);
        return NULL;
    }
    NxgdEntryV1 entry = dl_entry(*dl);
    const NxgdPlugin *p = entry ? entry(NXGLUE_GAMEDATA_ABI_MAJOR, NXGLUE_GAMEDATA_ABI_MINOR) : NULL;
    const char *bad = NULL;
    if (!entry) bad = "it has no " NXGD_ENTRY_V1;
    else if (!p) bad = "it needs a newer nxglue (it refused this game-data ABI)";
    else if (p->abi_major != NXGLUE_GAMEDATA_ABI_MAJOR) bad = "its game-data ABI major differs";
    else if (p->size < NXGD_PLUGIN_SIZE_V1_0) bad = "its table is too short";
    else if (!p->name || !p->open || !p->close || !p->image_open || !p->image_size || !p->image_read || !p->image_close)
        bad = "its table lacks a required call";
    else if (name && strcmp(p->name, name)) bad = "it is a different plug-in";
    if (bad) {
        why_set(why, why_size, "plug-in %s refused: %s", path, bad);
        dl_close(*dl), *dl = NULL;
        return NULL;
    }
    return p;
}

// Loads and checks the plug-in, probes and opens the game files (the index store valid during open). path: the
// plug-in file. NULL, why set, on failure.
static PlugRd *plug_open_set(const SyshostGdPlugReq *q, char *path, size_t path_size, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (!q || !q->name || !q->base || !q->data_root) { why_set(why, why_size, "bad arguments"); return NULL; }
    // (order: the name, the plug-in's presence, then the game file: "not installed" is the line a player needs first)
    if (!name_ok(q->name)) {
        why_set(why, why_size, "plug-in name '%s': only a-z, 0-9, '_' and '-', 1 to 32 of them", q->name);
        return NULL;
    }
    if (!find_plugin(q, path, path_size)) {
        why_set(why, why_size, "this install plays from a game file through the optional plug-in '%s', which is not "
                "installed; install it or extract the game to folders", q->name);
        return NULL;
    }
    if (!q->base[0]) { why_set(why, why_size, "gamedata.src: source = plugin:%s needs base = <game file>", q->name); return NULL; }
    PlugRd *r = calloc(1, sizeof *r);
    if (!r) { why_set(why, why_size, "out of memory"); return NULL; }
    const NxgdPlugin *p = plug_load(path, q->name, &r->dl, why, why_size);
    if (!p) { free(r); return NULL; }
    r->p = p;
    char obuf[2100];
    const char *opts[OPT_MAX + 2];
    host_options(q->data_root, q->options, obuf, sizeof obuf, opts);
    if (p->probe) {
        char pw[300] = "";
        int k = p->probe(q->base, opts, NULL, pw, sizeof pw);
        if (k <= 0) {
            if (k < 0) why_set(why, why_size, "plug-in %s can't use %s: %s", p->name, q->base, pw[0] ? pw : "unusable");
            else why_set(why, why_size, "plug-in %s does not read %s", p->name, q->base);
            dl_close(r->dl), free(r);
            return NULL;
        }
    }
    // the index key: everything that decides the plug-in's index bytes
    char key[8192], a[2600], b[2600];
    stat_key(a, sizeof a, "base", q->base), stat_key(b, sizeof b, "update", q->update);
    int kl = snprintf(key, sizeof key, "nxgd-index 1\nplugin=%s %s\n%s%sfingerprint=%s\n", p->name,
                      p->version ? p->version : "-", a, b, q->fingerprint ? q->fingerprint : "");
    for (const char *const *o = q->options; o && *o && kl > 0 && (size_t)kl < sizeof key; o++)
        kl += snprintf(key + kl, sizeof key - (size_t)kl, "option=%s\n", *o);
    r->gen = fnv(FNV0, key, strlen(key));
    r->root = q->data_root, r->key = key;
    r->store = (NxgdIndexStore){sizeof r->store, 0, r, store_load, store_save};
    NxgdOpen o = {sizeof o, 0, q->base, q->update, opts, plug_log, (void *)p->name, &r->store};
    char pw[400] = "";
    r->set = p->open(&o, pw, sizeof pw);
    free(r->loaded), r->loaded = NULL, r->key = NULL;   // (the store is valid during open only)
    if (!r->set) {
        why_set(why, why_size, "plug-in %s can't open %s: %s", p->name, q->base, pw[0] ? pw : "failed");
        plug_close(r);
        return NULL;
    }
    return r;
}

SyshostImageReader *syshost_gdplug_reader(const SyshostGdPlugReq *q, char *why, size_t why_size) {
    char path[2400], pw[400] = "";
    PlugRd *r = plug_open_set(q, path, sizeof path, why, why_size);
    if (!r) return NULL;
    const NxgdPlugin *p = r->p;
    r->im = p->image_open(r->set, NXGD_IMAGE_PROGRAM, pw, sizeof pw);
    if (!r->im) {
        why_set(why, why_size, "plug-in %s can't open %s: %s", p->name, q->base, pw[0] ? pw : "failed");
        plug_close(r);
        return NULL;
    }
    uint64_t usz = 0, ust = 0;
    uint32_t unit = p->image_unit ? p->image_unit(r->im, 0, &ust, &usz) : 0;
    if (unit > (64u << 20)) unit = 0;   // (a unit past 64 MiB: treated as byte-addressable)
    char d[3000];
    snprintf(d, sizeof d, "plug-in %s %s (%s, %s; index %s): %s", p->name, p->version ? p->version : "?",
             p->licence ? p->licence : "?", path, r->idx_loads ? "loaded" : r->idx_saves ? "built" : "none", q->base);
    SyshostImageReader *rd = calloc(1, sizeof *rd);
    if (!rd || !(r->desc = malloc(strlen(d) + 1))) {
        free(rd);
        why_set(why, why_size, "out of memory");
        plug_close(r);
        return NULL;
    }
    memcpy(r->desc, d, strlen(d) + 1);
    *rd = (SyshostImageReader){sizeof *rd, 0, r, p->image_size(r->im), unit, 0, plug_read, plug_gen, plug_describe, plug_close};
    return rd;
}

// ---------------------------------------------------------------- the code files (design s6, M4)
// The loader, the setup checks and the code generator read <data root>/exefs/ by path (core/rt, separate tools), so
// the plug-in's code files are written there once and kept: a few tens of MB, checked at every call against the
// plug-in's own bytes (each file's size and the first 0x100 bytes of main: its header with the build id), rewritten
// when the game file changes (an update added, a new version).
#define CODE_MAX_FILES 64
#define CODE_MAX_BYTES (512ull << 20)
#define CODE_HEAD 0x100u
static bool code_name_ok(const char *s) {
    size_t n = strlen(s);
    if (!n || n > 64 || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return false;
    }
    return true;
}
static bool file_size_is(const char *p, uint64_t n) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && (uint64_t)st.st_size == n;
}
static bool head_same(PlugRd *r, int i, const char *path, uint64_t size) {
    uint8_t a[CODE_HEAD], b[CODE_HEAD];
    uint64_t n = size < CODE_HEAD ? size : CODE_HEAD;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool ok = fread(a, 1, (size_t)n, f) == n;
    fclose(f);
    return ok && r->p->code_read(r->set, i, b, n, 0) == (int64_t)n && !memcmp(a, b, (size_t)n);
}
static int code_write(PlugRd *r, int i, const char *name, uint64_t size, const char *dir, char *why, size_t why_size) {
    char tmp[2600], dst[2600];
    snprintf(dst, sizeof dst, "%s/%s", dir, name);
    snprintf(tmp, sizeof tmp, "%s/.%s.part", dir, name);
    FILE *f = fopen(tmp, "wb");
    if (!f) { why_set(why, why_size, "can't write %s: %s", tmp, strerror(errno)); return -1; }
    enum { CHUNK = 1u << 20 };
    uint8_t *buf = malloc(CHUNK);
    bool ok = buf != NULL;
    for (uint64_t off = 0; ok && off < size;) {
        uint64_t n = size - off < CHUNK ? size - off : CHUNK;
        ok = r->p->code_read(r->set, i, buf, n, off) == (int64_t)n && fwrite(buf, 1, (size_t)n, f) == n;
        off += n;
    }
    free(buf);
    if (fclose(f) != 0) ok = false;
#ifdef _WIN32
    if (ok) remove(dst);
#endif
    if (!ok || rename(tmp, dst) != 0) {
        why_set(why, why_size, "plug-in %s: code file %s not written to %s", r->p->name, name, dir);
        remove(tmp);
        return -1;
    }
    return 0;
}
int syshost_gdplug_code_sync(const SyshostGdPlugReq *q, const char *exefs_dir, char *why, size_t why_size) {
    char path[2400];
    if (!exefs_dir) { why_set(why, why_size, "bad arguments"); return -1; }
    PlugRd *r = plug_open_set(q, path, sizeof path, why, why_size);
    if (!r) return -1;
    const NxgdPlugin *p = r->p;
    int rc = -1, n = 0;
    const char *names[CODE_MAX_FILES];
    uint64_t sizes[CODE_MAX_FILES], total = 0;
    int main_i = -1;
    if (!p->code_count || !p->code_stat || !p->code_read) {
        why_set(why, why_size, "plug-in %s serves no code files; extract the game's exefs/ to %s", p->name, exefs_dir);
        goto out;
    }
    n = p->code_count(r->set);
    if (n == 0) {
        why_set(why, why_size, "plug-in %s serves no code files for %s; extract the game's exefs/ to %s", p->name, q->base, exefs_dir);
        goto out;
    }
    if (n < 0 || n > CODE_MAX_FILES) { why_set(why, why_size, "plug-in %s: %d code files in %s", p->name, n, q->base); goto out; }
    for (int i = 0; i < n; i++) {
        if (p->code_stat(r->set, i, &names[i], &sizes[i]) != 0 || !names[i] || !code_name_ok(names[i]) || sizes[i] > CODE_MAX_BYTES) {
            why_set(why, why_size, "plug-in %s: code file %d of %s is not usable", p->name, i, q->base);
            goto out;
        }
        if (!strcmp(names[i], "main")) main_i = i;
        total += sizes[i];
    }
    if (main_i < 0) { why_set(why, why_size, "plug-in %s: %s has no main code file", p->name, q->base); goto out; }
    // current? every file at its size, main's header the same
    bool same = true;
    char fp[2600];
    for (int i = 0; i < n && same; i++) {
        snprintf(fp, sizeof fp, "%s/%s", exefs_dir, names[i]);
        same = file_size_is(fp, sizes[i]);
    }
    if (same) {
        snprintf(fp, sizeof fp, "%s/main", exefs_dir);
        same = head_same(r, main_i, fp, sizes[main_i]);
    }
    if (same) { rc = 0; goto out; }
#ifdef _WIN32
    _mkdir(exefs_dir);
#else
    mkdir(exefs_dir, 0755);
#endif
    for (int i = 0; i < n; i++)
        if (code_write(r, i, names[i], sizes[i], exefs_dir, why, why_size)) goto out;
    // files the plug-in does not list (another version's modules) would be loaded as optional modules: removed
    DIR *d = opendir(exefs_dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        bool listed = e->d_name[0] == '.';
        for (int i = 0; i < n && !listed; i++) listed = !strcmp(e->d_name, names[i]);
        snprintf(fp, sizeof fp, "%s/%s", exefs_dir, e->d_name);
        struct stat st;
        if (!listed && stat(fp, &st) == 0 && S_ISREG(st.st_mode)) remove(fp);
    }
    if (d) closedir(d);
    fprintf(stderr, "gamedata: plug-in %s: wrote %d code files (%llu bytes) of %s to %s\n", p->name, n,
            (unsigned long long)total, q->base, exefs_dir);
    rc = 1;
out:
    plug_close(r);
    return rc;
}

// ---------------------------------------------------------------- setup: game files (nsp-import, owner 12-03 I)
struct SyshostGdPlug { void *dl; const NxgdPlugin *p; };

int syshost_gdplug_list(const char *data_root, char names[][33], char paths[][2400], int cap) {
    char dirs[PLUG_DIRS][2100];
    int nlib, nd = plugin_dirs(data_root, dirs, &nlib), n = 0;
    const size_t el = strlen(PLUG_EXT);
    for (int i = 0; i < nd && n < cap; i++) {
        const char *pre = plug_pre(i, nlib);
        const size_t pl = strlen(pre);
        DIR *d = opendir(dirs[i]);
        for (struct dirent *e; d && n < cap && (e = readdir(d));) {
            size_t l = strlen(e->d_name);
            if (l <= pl + el || strncmp(e->d_name, pre, pl) || strcmp(e->d_name + l - el, PLUG_EXT)) continue;
            char nm[40];
            if (l - pl - el >= sizeof nm) continue;
            snprintf(nm, sizeof nm, "%.*s", (int)(l - pl - el), e->d_name + pl);
            bool dup = !name_ok(nm);
            for (int k = 0; k < n && !dup; k++) dup = !strcmp(names[k], nm);
            snprintf(paths[n], 2400, "%s/%s", dirs[i], e->d_name);
            if (dup || !is_file(paths[n])) continue;
            snprintf(names[n++], 33, "%s", nm);
        }
        if (d) closedir(d);
    }
    return n;
}

SyshostGdPlug *syshost_gdplug_load(const char *path, char *why, size_t why_size) {
    SyshostGdPlug *g = calloc(1, sizeof *g);
    if (!g) { why_set(why, why_size, "out of memory"); return NULL; }
    if (!(g->p = plug_load(path, NULL, &g->dl, why, why_size)) || !name_ok(g->p->name)) {
        if (g->p) why_set(why, why_size, "plug-in %s refused: a bad name", path), dl_close(g->dl);
        free(g);
        return NULL;
    }
    return g;
}
const char *syshost_gdplug_name(const SyshostGdPlug *g) { return g ? g->p->name : ""; }
void syshost_gdplug_free(SyshostGdPlug *g) {
    if (!g) return;
    dl_close(g->dl);
    free(g);
}

int syshost_gdplug_probe(SyshostGdPlug *g, const char *data_root, const char *file, SyshostGdProbe *out, char *why,
                         size_t why_size) {
    memset(out, 0, sizeof *out);
    if (why && why_size) why[0] = 0;
    if (!g->p->probe) return 0;
    char obuf[2100];
    const char *opts[OPT_MAX + 2];
    host_options(data_root, NULL, obuf, sizeof obuf, opts);
    NxgdInfo info;
    memset(&info, 0, sizeof info);
    info.size = sizeof info;
    int k = g->p->probe(file, opts, &info, why, why_size);
    out->kind = info.kind, out->title_id = info.title_id, out->version = info.version;
    snprintf(out->display_version, sizeof out->display_version, "%.31s", info.display_version);
    if (k < 0) {
        snprintf(out->need_option, sizeof out->need_option, "%.31s", info.need_option);
        snprintf(out->need_label, sizeof out->need_label, "%.63s", info.need_label);
    }
    return k < 0 ? -1 : k > 0 ? 1 : 0;
}

typedef struct { SyshostGdVariant *out; int cap, n; const char *const *updates; } VarCtx;
static void var_cb(void *ctx, const NxgdVariant *v) {
    VarCtx *c = ctx;
    if (!v || v->size < offsetof(NxgdVariant, options) + sizeof v->options || c->n >= c->cap) return;
    SyshostGdVariant *x = &c->out[c->n++];
    memset(x, 0, sizeof *x);
    x->kind = v->kind, x->version = v->version, x->title_id = v->title_id;
    x->has_build_id = v->has_build_id != 0;
    memcpy(x->build_id, v->build_id, 32);
    snprintf(x->display_version, sizeof x->display_version, "%.31s", v->display_version);
    x->update = -1;
    for (int i = 0; v->update && c->updates && c->updates[i]; i++)
        if (v->update == c->updates[i] || !strcmp(v->update, c->updates[i])) { x->update = i; break; }
    for (int i = 0; v->options && v->options[i] && x->n_options < 4; i++) {
        const char *o = v->options[i];
        const char *eq = strchr(o, '=');
        if (!eq || eq == o || strlen(o) >= sizeof x->options[0] || strchr(o, '\n') || !strncmp(o, "data_root=", 10)) continue;
        snprintf(x->options[x->n_options++], sizeof x->options[0], "%s", o);
    }
}
int syshost_gdplug_variants(SyshostGdPlug *g, const char *data_root, const char *base, const char *const *updates,
                            SyshostGdVariant *out, int cap, char *why, size_t why_size) {
    if (why && why_size) why[0] = 0;
    if (g->p->size < NXGD_PLUGIN_SIZE_V1_1 || !g->p->variants) {   // a 1.0 plug-in: the game file as it opens
        why_set(why, why_size, "plug-in %s %s lists no versions (game-data ABI 1.0)", g->p->name, g->p->version ? g->p->version : "");
        return -2;
    }
    char obuf[2100];
    const char *opts[OPT_MAX + 2];
    host_options(data_root, NULL, obuf, sizeof obuf, opts);
    VarCtx c = {out, cap, 0, updates};
    int k = g->p->variants(base, updates, opts, var_cb, &c, why, why_size);
    return k < 0 ? -1 : c.n;
}
