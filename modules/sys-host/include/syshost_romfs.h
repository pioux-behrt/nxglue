// sys-host: the game's RomFS as one raw image without writing one (proposal prop/main/romfs-virtual, 2026-11-17).
// The game reads its data through IStorage (fsp-srv OpenDataStorageByCurrentProcess) at any offset and parses the
// RomFS tables itself, so a port has to serve the bytes of a RomFS image. From the player's extracted romfs/ folder
// this builds only the header and the directory/file tables in memory, and serves every other byte from the host file
// that holds it (pread), with the zero padding a real image has; the image is byte-identical to the one the ports'
// romfs_build() wrote (same order, alignment and hashes). Folder first: no image file is written; a romfs.bin beside
// the folder is ignored. Only when the folder is missing, an older version's <folder>.bin is read in place, read only, with
// a line on stderr asking for the folder back (owner 12-05; removed in v0.4). File reads only: no instance, no Horizon calls, any thread (reads are
// thread-safe). Not part of SYSHOST_ABI (its own version below). Design reference: LASRecomp beta 6 fs.c (MIT).
// Version 3 (modding API M1, CONTRACTS 4.12): mod layers over the folder (SyshostRomfsOpen.layers, size-gated; the
// scan that makes them is syshost_mods.h). No layer: the image is byte-identical to version 2.
// Version 4 (game-data sources M1, CONTRACTS 4.15, SYSHOST_ABI 10): the base may be a source instead of the folder
// (SyshostRomfsOpen.source, size-gated): any reader of the game's files, such as a RomFS image (syshost_gamedata.h).
// Its files go into the same tree as the folder walk's, so the layout, the layers and the image rules are unchanged;
// with no source the image is byte-identical to version 3.
// Version 5 (3DS RomFS, hostsplit A, CONTRACTS 4.15.2, SYSHOST_ABI 11): the image may be laid out as a 3DS RomFS
// (SyshostRomfsOpen.layout, the former reserved field = SYSHOST_ROMFS_LAYOUT_CTR): the level-3 bytes a 3DS game reads from its RomFS
// archive. Same tree, layers and sources; only the header, the names and the order of the parts differ. Layout NX
// (0, the default and every older caller): byte-identical to version 4.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#if defined(_WIN32)
#  define SYSHOST_ROMFS_API
#else
#  define SYSHOST_ROMFS_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif


#define SYSHOST_ROMFS_FDS_MIN 4u
#define SYSHOST_ROMFS_FDS_MAX 1024u
#define SYSHOST_ROMFS_DATA_START 0x200u  // where file data starts in an NX image (header 0x50 bytes, then zeros)

// ---- layouts (version 5). The tree is the same; the bytes served differ.
//  NX:  a 0x50-byte header of ten u64 (header size 0x50, then offset / size of the dir hash, dir entries, file hash,
//       file entries, then the data offset 0x200), zeros to 0x200, the file data, then the four tables. Names UTF-8.
//  CTR: the 3DS level-3 image (what sits inside the IVFC hash tree, the bytes a 3DS game reads from its RomFS archive
//       at offset 0): a 0x28-byte header of ten u32 (header size 0x28, the same four offset / size pairs, the data
//       offset), the four tables right after it, then the file data from the next 16-byte boundary. Names UTF-16LE,
//       hashed per UTF-16 unit (the same hash and bucket counts as NX). A folder or file name that is not valid UTF-8
//       is stored with U+FFFD for each bad byte. No IVFC levels are served: the hash tree is the reader's business on
//       the console, and a port serves the level-3 bytes. Tables and the data offset must fit u32 (else the open
//       fails, "too many names for a RomFS"). Entry shapes (u32 parent, sibling, child, first file, hash, name length
//       for folders; u32 parent, sibling, u64 data offset, u64 size, u32 hash, name length for files) are shared.
#define SYSHOST_ROMFS_LAYOUT_NX  0u
#define SYSHOST_ROMFS_LAYOUT_CTR 1u
// The format of an image source (SyshostRomfsStats.src_format; syshost_gamedata_image_source detects it):
#define SYSHOST_ROMFS_FMT_NONE     0u   // the folder, or a source that does not say
#define SYSHOST_ROMFS_FMT_NX       1u   // an NX RomFS image (0x50 header)
#define SYSHOST_ROMFS_FMT_CTR_L3   2u   // a 3DS level-3 image (0x28 header)
#define SYSHOST_ROMFS_FMT_CTR_IVFC 3u   // a 3DS RomFS with its IVFC header (level 3 found through it; hashes not checked)

// ---- mod layers (version 3). Rules (CONTRACTS 4.12, docs/MODDING.md s4): the first layer (the top of the player's
// list) wins a path; the base folder is always last. A layer file replaces the base file of the same path (exact
// bytes; else a single ASCII case-insensitive match in the base folder, served under the base spelling; two such
// matches: added as a new file and counted as ambiguous); other files and folders are added. No deletes: a name ending
// ".nxmod-delete" is skipped. Skipped too: names with a backslash or over 255 bytes, paths over
// SYSHOST_ROMFS_LAYER_PATH_MAX, symlinks whose target leaves the layer folder, anything but regular files and
// folders, names starting with '.' (as in the base folder). An alias serves the base file at `from` (its own bytes,
// even when a layer replaced it) at `path` (a base path, replaced, or a new one); a missing `from` or an unsafe path
// is skipped. Aliases apply after their layer's files, in the same first-wins order.
#define SYSHOST_ROMFS_LAYERS_MAX       256u      // layers an open takes (more: the open fails, "too many layers")
#define SYSHOST_ROMFS_LAYER_FILES_MAX  262144u   // layer files in all (more are skipped, counted in mod_skipped)
#define SYSHOST_ROMFS_LAYER_PATH_MAX   512u      // a RomFS path, bytes
typedef struct SyshostRomfsAlias {
    const char *path;       // the RomFS path served
    const char *from;       // the base RomFS path whose bytes are served there
} SyshostRomfsAlias;
typedef struct SyshostRomfsLayer {
    const char *folder;     // a mod's romfs/ folder (NULL: aliases only)
    const char *name;       // for the conflict report and the log (the mod id)
    const SyshostRomfsAlias *aliases;
    uint32_t n_aliases, reserved;
} SyshostRomfsLayer;

// ---- a base source (version 4): the game's files from something other than the extracted folder. The open copies
// the struct (size-gated) and owns the source from then on, also when the open fails: close(ctx) is called once, at
// syshost_romfs_close or before a failed open returns. syshost_gamedata.h makes them (a RomFS image file, M1).
typedef struct SyshostRomfsStats SyshostRomfsStats;
typedef struct SyshostRomfsSource {
    uint32_t size, reserved;   // sizeof(SyshostRomfsSource)
    void *ctx;
    // every file: fn(u, path, size, id), the id passed back to read; a path ending in '/' is a folder (so an empty one
    // is kept). Paths are '/'-separated, no leading '/'. fn returns 0 to go on. 0 ok, -1 error.
    int (*walk)(void *ctx, int (*fn)(void *u, const char *path, uint64_t size, uint64_t id), void *u);
    // n bytes at off of file id into dst (never past its size): bytes read, -1 error (errno set). Any thread.
    int64_t (*read)(void *ctx, uint64_t id, void *dst, uint64_t n, uint64_t off);
    uint64_t (*generation)(void *ctx);                  // changes when the content does (NULL: 0)
    void (*describe)(void *ctx, char *buf, size_t n);   // "image /x/game.romfs (plain, no cache)" (NULL: "source")
    void (*close)(void *ctx);                           // (NULL: nothing to free)
    void (*stats)(void *ctx, SyshostRomfsStats *s);     // fills the cache_* fields (NULL: none)
} SyshostRomfsSource;

typedef struct SyshostRomfsOpen {
    uint32_t size;          // sizeof(SyshostRomfsOpen); a version 2 caller's smaller size is accepted (no layers)
    uint32_t max_fds;       // host files kept open at once (least recently used closed first). 0: auto =
                            // RLIMIT_NOFILE soft / 8, within 16..256 (1024 -> 128): the rest is the process's
                            // (driver, audio, saves, sockets). Clamped to SYSHOST_ROMFS_FDS_MIN..MAX.
    const char *folder;     // the extracted romfs/ folder
    // version 3 (read only when size covers them)
    const SyshostRomfsLayer *layers;   // highest first (index 0 wins); copied during the open (not kept)
    uint32_t n_layers;
    uint32_t layout;        // version 5 (was `reserved`, 0): SYSHOST_ROMFS_LAYOUT_* (0 NX); another value: the open fails,
                            // "unknown layout". The struct's size and every other field are unchanged.
    // version 4
    const SyshostRomfsSource *source;  // the base (taken over, see above); NULL: `folder` as in version 3
} SyshostRomfsOpen;

typedef struct SyshostRomfs SyshostRomfs;

typedef struct SyshostRomfsFile {
    const char *path;       // in the RomFS, '/'-separated, no leading '/' ("StageData/x.szs"); valid until close
    const char *host;       // the host file serving it (NULL: the base source serves it, version 4)
    uint64_t start;         // its first byte in the image
    uint64_t size;
} SyshostRomfsFile;

struct SyshostRomfsStats {
    uint32_t size;          // sizeof(SyshostRomfsStats)
    uint32_t files, dirs;
    uint64_t image_bytes;   // syshost_romfs_size()
    uint64_t data_bytes;    // file bytes (sum of the sizes)
    uint64_t tables_bytes;  // header + tables held in memory
    uint64_t layout_us;     // the folder walk and table build at open
    uint32_t max_fds, open_fds, peak_fds, reserved;
    uint64_t nofile_soft, nofile_hard;  // RLIMIT_NOFILE at open (0: unknown)
    uint64_t reads, read_bytes, opens;  // syshost_romfs_read calls, bytes, host file opens (evictions = opens - peak)
    // version 3 (filled only when size covers them; a version 2 caller's smaller size is accepted)
    uint32_t mod_layers;    // layers given
    uint32_t mod_files;     // layer files seen (aliases included)
    uint32_t mod_replaced;  // of them: serving a base path
    uint32_t mod_added;     // new paths
    uint32_t mod_shadowed;  // a path a higher layer already took (listed in syshost_romfs_conflicts)
    uint32_t mod_skipped;   // unsafe names / paths, symlinks out, ".nxmod-delete", aliases from a missing base file
    uint32_t mod_ambiguous; // case-insensitive matches with two base candidates (added as new files)
    uint32_t mod_dirs;      // folders added
    // version 4 (filled only when size covers them)
    uint32_t src_kind;      // 0 the folder, 1 a source
    uint32_t cache_blocks;  // block cache slots (0: no cache)
    uint64_t src_generation;
    uint64_t src_reads, src_read_bytes, src_read_us;  // base-source reads that reached the source (time in them)
    uint64_t cache_block_bytes;                       // block size
    uint64_t cache_hits, cache_misses;                // small reads (part of a block)
    uint64_t cache_bypass_bytes;                      // whole blocks read straight into the caller's buffer (M3: also
                                                      // parts of a block whose shard had every slot being filled)
    uint64_t cache_fill_bytes;                        // bytes the misses read (whole blocks)
    // version 5 (filled only when size covers them)
    uint32_t layout;        // SYSHOST_ROMFS_LAYOUT_* served
    uint32_t src_format;    // SYSHOST_ROMFS_FMT_* of the base source
    uint64_t data_start;    // where file data starts in the served image (0x200 NX; after the tables CTR)
};

// The conflict report (version 3): one row per RomFS path that more than one layer provides. Indices are layer
// indices (SyshostRomfsOpen.layers; syshost_romfs_layer_name). Rows in the order found; valid until close.
typedef struct SyshostRomfsConflict {
    const char *path;       // RomFS path (as served)
    uint32_t winner;        // the layer serving it
    uint32_t n_losers;
    const uint32_t *losers; // the layers shadowed there, in layer order
} SyshostRomfsConflict;

// Opens o->folder laid out as an image. NULL on failure, why set ("no files in <folder>", "can't read <folder>"...).
SYSHOST_ROMFS_API SyshostRomfs *syshost_romfs_open(const SyshostRomfsOpen *o, char *why, size_t why_size);
SYSHOST_ROMFS_API void syshost_romfs_close(SyshostRomfs *r);

SYSHOST_ROMFS_API uint64_t syshost_romfs_size(const SyshostRomfs *r);
// n bytes at off into dst, as pread on the image file would give them: fewer past the end (0 at or past it).
// -1: a host file could not be read (errno set; it was moved or deleted while the game ran).
SYSHOST_ROMFS_API int64_t syshost_romfs_read(SyshostRomfs *r, void *dst, uint64_t n, uint64_t off);

// The files, in image order (by start).
SYSHOST_ROMFS_API uint32_t syshost_romfs_file_count(const SyshostRomfs *r);
SYSHOST_ROMFS_API int syshost_romfs_file(const SyshostRomfs *r, uint32_t i, SyshostRomfsFile *out);  // 0 ok, -1
// The file at a RomFS path ("a/b.bin" or "/a/b.bin"; exact bytes, case matters): its index, -1 none.
SYSHOST_ROMFS_API int64_t syshost_romfs_find(const SyshostRomfs *r, const char *path);
// The file holding image offset off: its index, -1 none (header, padding, tables).
SYSHOST_ROMFS_API int64_t syshost_romfs_file_at(const SyshostRomfs *r, uint64_t off);

SYSHOST_ROMFS_API void syshost_romfs_stats(SyshostRomfs *r, SyshostRomfsStats *s);
// Version 3: the conflict rows (*rows NULL when none) and their count; a layer's name ("" past the end).
SYSHOST_ROMFS_API uint32_t syshost_romfs_conflicts(const SyshostRomfs *r, const SyshostRomfsConflict **rows);
SYSHOST_ROMFS_API const char *syshost_romfs_layer_name(const SyshostRomfs *r, uint32_t layer);
// The layer serving file i (-1: the base folder, or no such file)
SYSHOST_ROMFS_API int32_t syshost_romfs_file_layer(const SyshostRomfs *r, uint32_t i);
// Version 4: 1 when file i is a layer file serving a path the base has (replaced), 0 not (base or added), -1 no file
SYSHOST_ROMFS_API int syshost_romfs_file_replaced(const SyshostRomfs *r, uint32_t i);
// One log line ("romfs: source <describe>: ..." for a source): "romfs: folder <dir>: 2090 files, 26 dirs, 2547 MB, tables 412 KB, layout 38 ms, fds 128 (nofile 1024/524288)"
// Layout CTR adds ", 3ds layout" after the source. With layers it goes on: "; mods: 2 layers, 5 files, 3 replaced, 2 added, 1 shadowed, 0 skipped"
SYSHOST_ROMFS_API void syshost_romfs_describe(SyshostRomfs *r, char *buf, size_t n);

#ifdef __cplusplus
}
#endif
