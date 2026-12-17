// src/front/svc_fs.c: fsp-srv (CONTRACTS 4.17). SPDX-License-Identifier: MIT
// The game's RomFS as one IStorage (SyshostServicesConfig.romfs_open: sys-host's image with the port's mods), save
// data and the SD card as host folders under the save root (setting NXGLUE_SAVE_DIR, default "save" in the data
// root, which syshost_paths made the working directory): save/save_<type>/ per SaveDataType, save/sdcard/. The same
// layout every port's services/fs.c used, so existing saves stay where they are. IFileSystem / IFile / IDirectory
// command ids and the 0x310-byte DirectoryEntry after Switchbrew's Filesystem services page.
// OpenDataStorageByDataId (system data archives, h2-lite): syshost_sysdata.h from the folder NXGLUE_SYSDATA_DIR (default
// "sysdata" in the data root), the dumped archive
// or the listed empty stand-in; neither = result (2, 1001), as before.
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef _WIN32
#  include <direct.h>
#  include <io.h>
#else
#  include <unistd.h>
#endif
#include "svc.h"
#include "syshost_paths.h"
#include "syshost_romfs.h"
#include "syshost_setup.h"     // (SYSHOST_EXIT_NO_GAMEDATA)
#include "syshost_sysdata.h"

#define FS_PATH_NOT_FOUND HH_RC(2, 1)
#define FS_PATH_EXISTS HH_RC(2, 2)
#define FS_NOT_EMPTY HH_RC(2, 8)
#define FS_NO_STORAGE HH_RC(2, 1001)
#define FS_OTHER HH_RC(2, 4000)
#define FS_BAD_PATH HH_RC(2, 6001)

#ifdef _WIN32
#  define hh_mkdir(p) _mkdir(p)
#  define OPEN_FLAGS O_BINARY
static int64_t hh_pread(int fd, void *b, uint64_t n, int64_t off) { return _lseeki64(fd, off, SEEK_SET) < 0 ? -1 : _read(fd, b, (unsigned)n); }
static int64_t hh_pwrite(int fd, const void *b, uint64_t n, int64_t off) { return _lseeki64(fd, off, SEEK_SET) < 0 ? -1 : _write(fd, b, (unsigned)n); }
static int hh_truncate(int fd, int64_t n) { return _chsize_s(fd, n) ? -1 : 0; }
static int hh_sync(int fd) { return _commit(fd); }
#else
#  define hh_mkdir(p) mkdir(p, 0755)
#  define OPEN_FLAGS 0
static int64_t hh_pread(int fd, void *b, uint64_t n, int64_t off) { return pread(fd, b, (size_t)n, off); }
static int64_t hh_pwrite(int fd, const void *b, uint64_t n, int64_t off) { return pwrite(fd, b, (size_t)n, off); }
static int hh_truncate(int fd, int64_t n) { return ftruncate(fd, n); }
static int hh_sync(int fd) { return fsync(fd); }
#endif

static uint32_t errno_result(void) {
    if (errno == ENOENT || errno == ENOTDIR) return FS_PATH_NOT_FOUND;
    if (errno == EEXIST) return FS_PATH_EXISTS;
    if (errno == ENOTEMPTY) return FS_NOT_EMPTY;
    return FS_OTHER;
}

// ---- the RomFS (once per boot, on first use; SyshostServicesConfig v4: the default open, the game-data check, the
// file-opened observer)
void hh_fs_reset(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    struct SyshostRomfs *r = s->romfs;
    s->romfs = NULL, s->romfs_tried = 0, s->last_file = -1;
    pthread_mutex_unlock(&s->lock);
    if (r) syshost_romfs_close(r);
}
// Game-data completeness (SyshostServicesConfig.romfs_files_min, v4; was each port's services/fs.c rom_index): the
// library's message and exit when the RomFS is short (an update's RomFS alone). Outside s->lock.
static void gamedata_check(SyshostInstance *inst, uint32_t nfiles) {
    struct SyshostSvc *s = inst->svc;
    uint32_t min = s->cfg.romfs_files_min;
    syshost__log(inst, SYSHOST_LOG_INFO, "[fs] romfs index: %u files%s", nfiles, min ? "" : " (no completeness check)");
    if (!min || nfiles >= min) return;
    char expected[300], msg[1600];
    if (s->gd_expected[0]) snprintf(expected, sizeof expected, "%s", s->gd_expected);
    else snprintf(expected, sizeof expected, "the game needs at least %u", min);
    const char *root = syshost_paths_data_root();
    snprintf(msg, sizeof msg,
             "The game files are incomplete: their romfs has %u files, %s.\n\nThis is probably the romfs of an update "
             "(it holds only the files the update changes). %s\n\nThen delete the folder \"extracted\" in %s and start %s "
             "again: the setup asks for the game files again.",
             nfiles, expected, s->gd_extract[0] ? s->gd_extract : "Extract the base game with its update applied over it.",
             root && *root ? root : "the data folder", s->gd_app[0] ? s->gd_app : "the game");
    syshost__log(inst, SYSHOST_LOG_ERROR, "[fs] game files incomplete: %u files, at least %u needed", nfiles, min);
    syshost__plat_message(s->gd_app[0] ? s->gd_app : NULL, msg);
    exit(SYSHOST_EXIT_NO_GAMEDATA);   // (syshost_setup.h: the game files are wrong)
}

static struct SyshostRomfs *romfs(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    int opened = 0;
    uint32_t nfiles = 0;
    pthread_mutex_lock(&s->lock);
    // the port's hook, else the default the linking layer set (syshost_services_defaults: core/rt's bridge)
    struct SyshostRomfs *(*open)(void *, char *, size_t) = s->cfg.romfs_open ? s->cfg.romfs_open : s->def.romfs_open;
    void *ctx = s->cfg.romfs_open ? s->cfg.ctx : s->def.ctx;
    if (!s->romfs_tried && open) {
        s->romfs_tried = 1;
        char why[512] = "";
        s->romfs = open(ctx, why, sizeof why);
        if (s->romfs) {
            char line[1400];
            syshost_romfs_describe(s->romfs, line, sizeof line);
            nfiles = syshost_romfs_file_count(s->romfs), opened = 1;
            syshost__log(inst, SYSHOST_LOG_INFO, "[fs] %s (%u files)%s", line, nfiles, s->cfg.romfs_open ? "" : " (library default open)");
        } else syshost__log(inst, SYSHOST_LOG_ERROR, "[fs] the game's RomFS: %s", why[0] ? why : "not available");
    }
    struct SyshostRomfs *r = s->romfs;
    pthread_mutex_unlock(&s->lock);
    if (opened) gamedata_check(inst, nfiles);
    return r;
}

// The file-opened observer (v4): the RomFS file the read at off starts in, when it changed since the last read.
static void file_opened(SyshostInstance *inst, struct SyshostRomfs *r, uint64_t off) {
    struct SyshostSvc *s = inst->svc;
    if (!s->cfg.romfs_file && !s->log_files) return;
    int64_t i = syshost_romfs_file_at(r, off);
    if (i < 0) return;
    pthread_mutex_lock(&s->lock);
    int fresh = i != s->last_file;
    s->last_file = i;
    if (fresh) {   // (under the lock: the hook is never called twice at once, in read order)
        SyshostRomfsFile f;
        if (syshost_romfs_file(r, (uint32_t)i, &f) == 0 && f.path) {
            if (s->log_files) syshost__log(inst, SYSHOST_LOG_INFO, "[fs] read %s", f.path);
            if (s->cfg.romfs_file) s->cfg.romfs_file(s->cfg.ctx, f.path);
        }
    }
    pthread_mutex_unlock(&s->lock);
}

static void storage(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    struct SyshostSvc *s = inst->svc;
    struct SyshostRomfs *r = romfs(inst);
    switch (req->cmd) {
    case 0: {   // Read(offset, size) -> B
        uint64_t off = IN64(0), size = IN64(8);
        const SyshostBuf *b = hh_out_buf(req, 0);
        if (b && size > b->size) size = b->size;
        uint8_t *p = b && size ? (uint8_t *)inst->host.g2h(inst->host.ctx, b->addr, size, 1) : NULL;
        if (!p || !r) { resp->result = FS_BAD_PATH; break; }
        if (inst->host.os_write) inst->host.os_write(inst->host.ctx, b->addr, size);
        if (syshost_romfs_read(r, p, size, off) < 0) syshost__log(inst, SYSHOST_LOG_ERROR, "[fs] RomFS read failed at %llx", (unsigned long long)off);
        file_opened(inst, r, off);
        pthread_mutex_lock(&s->lock);
        uint64_t n = ++s->rom_reads, kb = (s->rom_bytes += size) >> 10;
        pthread_mutex_unlock(&s->lock);
        if (!(n & (n - 1))) syshost__log(inst, SYSHOST_LOG_INFO, "[fs] romfs reads: %llu (%llu KB)", (unsigned long long)n, (unsigned long long)kb);
        break;
    }
    case 4: hh_out64(resp, 0, r ? syshost_romfs_size(r) : 0); break;   // GetSize
    default: hh_ok_log(inst, "IStorage", req, resp);
    }
}
static const HhIface k_storage = {"IStorage", storage, NULL};

// ---- system data archives (OpenDataStorageByDataId): one object per open, its archive closed with it
static void sysdata_storage(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    SyshostSysdata *d = (SyshostSysdata *)st;
    switch (req->cmd) {
    case 0: {   // Read(offset, size) -> B
        uint64_t off = IN64(0), size = IN64(8);
        const SyshostBuf *b = hh_out_buf(req, 0);
        if (b && size > b->size) size = b->size;
        uint8_t *p = b && size ? (uint8_t *)inst->host.g2h(inst->host.ctx, b->addr, size, 1) : NULL;
        if (!p) { if (size) resp->result = FS_BAD_PATH; break; }
        if (inst->host.os_write) inst->host.os_write(inst->host.ctx, b->addr, size);
        if (syshost_sysdata_read(d, p, size, off) < 0) syshost__log(inst, SYSHOST_LOG_ERROR, "[fs] system data read failed at %llx", (unsigned long long)off);
        break;
    }
    case 4: hh_out64(resp, 0, syshost_sysdata_size(d)); break;   // GetSize
    default: hh_ok_log(inst, "IStorage(system data)", req, resp);
    }
}
static void sysdata_release(SyshostInstance *inst, void *st) { (void)inst; syshost_sysdata_close((SyshostSysdata *)st); }
static const HhIface k_sysdata = {"IStorage", sysdata_storage, sysdata_release};

static void open_sysdata(SyshostInstance *inst, SyshostResp *resp, uint64_t id) {
    const char *dir = syshost__setting(inst, "NXGLUE_SYSDATA_DIR");
    SyshostSysdataOpen o = {sizeof o, -1, id, dir && *dir ? dir : "sysdata", NULL, NULL, NULL};
    char why[512] = "";
    SyshostSysdata *d = syshost_sysdata_open(&o, why, sizeof why);
    if (!d) {
        syshost__log(inst, SYSHOST_LOG_INFO, "[fs] OpenDataStorageByDataId %016llx: %s", (unsigned long long)id, why[0] ? why : "not available");
        resp->result = FS_NO_STORAGE;
        return;
    }
    char line[1200];
    syshost_sysdata_describe(d, line, sizeof line);
    syshost__log(inst, SYSHOST_LOG_INFO, "[fs] %s", line);
    hh_return(inst, resp, &k_sysdata, d);
}

// ---- host folders
typedef struct HostFs { char root[1100]; } HostFs;
typedef struct HostFile { int fd; pthread_mutex_t lock; char path[1400]; } HostFile;
typedef struct HostDir { DIR *d; uint32_t mode; char path[1400]; } HostDir;

// the guest path (X / A buffer i, NUL-terminated within 0x301 bytes) under the folder; 0 = refused (no "..")
static int host_path(SyshostInstance *inst, const HostFs *fs, const SyshostReq *req, int i, char *out, size_t n) {
    const SyshostBuf *b = hh_in_buf(req, i);
    const char *g = (const char *)hh_buf(inst, b, 0);
    char p[0x302];
    size_t len = 0;
    if (g) {
        size_t max = b->size < sizeof p - 1 ? (size_t)b->size : sizeof p - 1;
        while (len < max && g[len]) len++;
        memcpy(p, g, len);
    }
    p[len] = 0;
    if (strstr(p, "..")) return 0;
    snprintf(out, n, "%s%s%s", fs->root, p[0] == '/' ? "" : "/", p);
    return 1;
}

static void file(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    HostFile *f = (HostFile *)st;
    switch (req->cmd) {
    case 0: {   // Read(option, offset, size) -> B; out: bytes read
        int64_t off = (int64_t)IN64(8);
        uint64_t size = IN64(16);
        const SyshostBuf *b = hh_out_buf(req, 0);
        if (b && size > b->size) size = b->size;
        void *p = b && size ? inst->host.g2h(inst->host.ctx, b->addr, size, 1) : NULL;
        if (p && inst->host.os_write) inst->host.os_write(inst->host.ctx, b->addr, size);
        pthread_mutex_lock(&f->lock);
        int64_t n = p ? hh_pread(f->fd, p, size, off) : 0;
        pthread_mutex_unlock(&f->lock);
        hh_out64(resp, 0, n < 0 ? 0 : (uint64_t)n);
        break;
    }
    case 1: {   // Write(option, offset, size) <- A
        int64_t off = (int64_t)IN64(8);
        uint64_t size = IN64(16);
        const SyshostBuf *a = hh_in_buf(req, 0);
        if (a && size > a->size) size = a->size;
        const void *p = a && size ? inst->host.g2h(inst->host.ctx, a->addr, size, 0) : NULL;
        pthread_mutex_lock(&f->lock);
        if (p && hh_pwrite(f->fd, p, size, off) < 0) resp->result = errno_result();
        pthread_mutex_unlock(&f->lock);
        break;
    }
    case 2: hh_sync(f->fd); break;                                                         // Flush
    case 3: if (hh_truncate(f->fd, (int64_t)IN64(0))) resp->result = errno_result(); break;   // SetSize
    case 4: {                                                                              // GetSize
        struct stat sb;
        hh_out64(resp, 0, fstat(f->fd, &sb) ? 0 : (uint64_t)sb.st_size);
        break;
    }
    default: hh_ok_log(inst, "IFile", req, resp);
    }
}
static void file_release(SyshostInstance *inst, void *st) {
    (void)inst;
    HostFile *f = (HostFile *)st;
    if (!f) return;
    close(f->fd);
    pthread_mutex_destroy(&f->lock);
    free(f);
}
static const HhIface k_file = {"IFile", file, file_release};

static int entry_is_dir(const char *dir, const char *name, int64_t *size) {
    char p[2048];
    struct stat sb;
    snprintf(p, sizeof p, "%s/%s", dir, name);
    if (stat(p, &sb)) return -1;
    if (size) *size = (int64_t)sb.st_size;
    return S_ISDIR(sb.st_mode) ? 1 : 0;
}
static void directory(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    HostDir *d = (HostDir *)st;
    switch (req->cmd) {
    case 0: {   // Read -> B: DirectoryEntry 0x310 {name[0x301], ..., u8 type @0x304 (0 dir, 1 file), s64 size @0x308}
        const SyshostBuf *b = hh_out_buf(req, 0);
        uint8_t *out = (uint8_t *)hh_buf(inst, b, 1);
        int64_t max = out ? (int64_t)(b->size / 0x310) : 0, n = 0;
        struct dirent *e;
        while (n < max && (e = readdir(d->d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            int64_t size = 0;
            int isdir = entry_is_dir(d->path, e->d_name, &size);
            if (isdir < 0 || (isdir && !(d->mode & 1)) || (!isdir && !(d->mode & 2))) continue;
            uint8_t *ent = out + n * 0x310;
            memset(ent, 0, 0x310);
            snprintf((char *)ent, 0x301, "%s", e->d_name);
            ent[0x304] = isdir ? 0 : 1;
            if (!isdir) memcpy(ent + 0x308, &size, 8);
            n++;
        }
        hh_out64(resp, 0, (uint64_t)n);
        break;
    }
    case 1: {   // GetEntryCount (the mode's kinds)
        DIR *c = opendir(d->path);
        int64_t n = 0;
        struct dirent *e;
        while (c && (e = readdir(c))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            int isdir = entry_is_dir(d->path, e->d_name, NULL);
            n += isdir >= 0 && ((isdir && (d->mode & 1)) || (!isdir && (d->mode & 2)));
        }
        if (c) closedir(c);
        hh_out64(resp, 0, (uint64_t)n);
        break;
    }
    default: hh_ok_log(inst, "IDirectory", req, resp);
    }
}
static void dir_release(SyshostInstance *inst, void *st) {
    (void)inst;
    HostDir *d = (HostDir *)st;
    if (!d) return;
    closedir(d->d);
    free(d);
}
static const HhIface k_dir = {"IDirectory", directory, dir_release};

static int rm_rf(const char *p, int keep_root) {
    DIR *d = opendir(p);
    if (!d) return remove(p);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char c[2048];
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        rm_rf(c, 0);
    }
    closedir(d);
    return keep_root ? 0 : rmdir(p);
}

static void filesystem(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    HostFs *fs = (HostFs *)st;
    char p[1400], p2[1400];
    if (req->cmd <= 9 || req->cmd == 13 || req->cmd == 14) {
        if (!host_path(inst, fs, req, 0, p, sizeof p)) { resp->result = FS_BAD_PATH; return; }
    }
    switch (req->cmd) {
    case 0: {   // CreateFile(option, size)
        int fd = open(p, O_CREAT | O_EXCL | O_RDWR | OPEN_FLAGS, 0644);
        if (fd < 0) { resp->result = errno_result(); break; }
        if (hh_truncate(fd, (int64_t)IN64(8))) resp->result = errno_result();
        close(fd);
        break;
    }
    case 1: if (remove(p)) resp->result = errno_result(); break;       // DeleteFile
    case 2: if (hh_mkdir(p)) resp->result = errno_result(); break;     // CreateDirectory
    case 3: if (rmdir(p)) resp->result = errno_result(); break;        // DeleteDirectory
    case 4: if (rm_rf(p, 0)) resp->result = errno_result(); break;     // DeleteDirectoryRecursively
    case 5: case 6:                                                     // RenameFile / RenameDirectory
        if (!host_path(inst, fs, req, 1, p2, sizeof p2)) { resp->result = FS_BAD_PATH; break; }
        if (rename(p, p2)) resp->result = errno_result();
        break;
    case 7: {   // GetEntryType: 0 directory, 1 file
        struct stat sb;
        if (stat(p, &sb)) { resp->result = FS_PATH_NOT_FOUND; break; }
        hh_out32(resp, 0, S_ISDIR(sb.st_mode) ? 0 : 1);
        break;
    }
    case 8: {   // OpenFile(mode: 1 read, 2 write, 4 append)
        int fd = open(p, ((IN32(0) & 6) ? O_RDWR : O_RDONLY) | OPEN_FLAGS);
        if (fd < 0) { resp->result = errno_result(); break; }
        HostFile *f = (HostFile *)calloc(1, sizeof *f);
        if (!f) { close(fd); resp->result = FS_OTHER; break; }
        f->fd = fd;
        pthread_mutex_init(&f->lock, NULL);
        snprintf(f->path, sizeof f->path, "%s", p);
        hh_return(inst, resp, &k_file, f);
        break;
    }
    case 9: {   // OpenDirectory(mode: 1 directories, 2 files)
        DIR *d = opendir(p);
        if (!d) { resp->result = errno_result(); break; }
        HostDir *hd = (HostDir *)calloc(1, sizeof *hd);
        if (!hd) { closedir(d); resp->result = FS_OTHER; break; }
        hd->d = d, hd->mode = IN32(0);
        snprintf(hd->path, sizeof hd->path, "%s", p);
        hh_return(inst, resp, &k_dir, hd);
        break;
    }
    case 10: break;                                         // Commit (the host files are written through)
    case 11: case 12: hh_out64(resp, 0, 0x40000000); break;   // GetFreeSpaceSize / GetTotalSpaceSize
    case 13: rm_rf(p, 1); break;                            // CleanDirectoryRecursively
    case 14: hh_size(resp, 0x20); break;                    // GetFileTimeStampRaw
    default: hh_ok_log(inst, "IFileSystem", req, resp);
    }
}
static void fs_release(SyshostInstance *inst, void *st) { (void)inst; free(st); }
static const HhIface k_fs = {"IFileSystem", filesystem, fs_release};

static void open_host_fs(SyshostInstance *inst, SyshostResp *resp, const char *sub) {
    HostFs *fs = (HostFs *)calloc(1, sizeof *fs);
    if (!fs) { resp->result = FS_OTHER; return; }
    snprintf(fs->root, sizeof fs->root, "%s/%s", inst->svc->save_root, sub);
    char t[sizeof fs->root];
    snprintf(t, sizeof t, "%s", fs->root);
    for (char *q = t + 1; *q; q++)
        if (*q == '/') { *q = 0; hh_mkdir(t); *q = '/'; }
    hh_mkdir(t);
    syshost__log(inst, SYSHOST_LOG_INFO, "[fs] mounted host folder %s", fs->root);
    hh_return(inst, resp, &k_fs, fs);
}

static void fsp_srv(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    switch (req->cmd) {
    case 1: break;                                          // SetCurrentProcess
    case 18: open_host_fs(inst, resp, "sdcard"); break;     // OpenSdCardFileSystem
    case 22: break;                                         // CreateSaveDataFileSystem
    case 51: case 53: {                                     // OpenSaveDataFileSystem(space, SaveDataAttribute)
        char sub[32];
        snprintf(sub, sizeof sub, "save_%u", (unsigned)hh_in(req, 0x8 + 0x18, 1));   // attribute.type
        open_host_fs(inst, resp, sub);
        break;
    }
    case 200:                                               // OpenDataStorageByCurrentProcess
        if (romfs(inst)) hh_return(inst, resp, &k_storage, NULL);
        else resp->result = FS_NO_STORAGE;
        break;
    case 202:                                               // OpenDataStorageByDataId (system data archives)
        open_sysdata(inst, resp, IN64(8));   // (u8 storage id, u64 data id)
        break;
    case 1005: hh_out32(resp, 0, 0); break;                 // GetGlobalAccessLogMode
    case 1003: case 1004: case 1006: break;
    case 1011: hh_size(resp, 0x10); break;                  // GetProgramIndexForAccessLog
    default: hh_ok_log(inst, "fsp-srv", req, resp);
    }
}
const HhIface hh_fsp_srv = {"fsp-srv", fsp_srv, NULL};
