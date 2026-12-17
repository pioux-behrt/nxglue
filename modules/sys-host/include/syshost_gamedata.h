// sys-host: where the game's files come from (game-data sources, design research/gamedata-vfs-design-20261122.md,
// M1 2026-11-22, CONTRACTS 4.15). The game's RomFS (syshost_romfs.h) is laid out over a base source: the extracted
// romfs/ folder (as before), or a RomFS image file read through a block cache. One call for ports picks the source
// from the game folder: syshost_gamedata_open_root. No game data, keys or package formats here: an image is a plain
// RomFS image (the bytes syshost_romfs_read serves); packaged game files are a separate, optional plug-in (M3+).
// Part of SYSHOST_ABI 10 (with syshost_romfs.h version 4). File reads only: no instance, no Horizon calls, any thread.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#include "syshost_romfs.h"

#ifdef __cplusplus
extern "C" {
#endif


// ---- an image reader: the bytes of one RomFS image. The source made from it owns it (close is called once).
#define SYSHOST_IMAGE_F_DIRECT 1u   // reads cost what a pread does (a plain file): no block cache in front of it
typedef struct SyshostImageReader {
    uint32_t size, flags;           // sizeof(SyshostImageReader), SYSHOST_IMAGE_F_*
    void *ctx;
    uint64_t image_size;
    uint32_t unit, reserved;        // the reader's natural block (a compressed frame), 0: byte-addressable
    // n bytes at off into dst (fewer only at the end): bytes read, -1 error (errno set). Any thread.
    int64_t (*read)(void *ctx, void *dst, uint64_t n, uint64_t off);
    uint64_t (*generation)(void *ctx);                  // changes when the content does (NULL: 0)
    void (*describe)(void *ctx, char *buf, size_t n);   // "/x/game.romfs (plain)" (NULL: "image")
    void (*close)(void *ctx);
} SyshostImageReader;

// A plain RomFS image file: NX (0x50 header), or 3DS (version 2: an IVFC header, or the bare level-3 image with its
// 0x28 header); a compressed image is refused with its reason until M2. NULL on failure, why set.
SYSHOST_ROMFS_API SyshostImageReader *syshost_gamedata_open_file(const char *path, char *why, size_t why_size);
// Frees a reader no source took over (calls its close).
SYSHOST_ROMFS_API void syshost_gamedata_reader_free(SyshostImageReader *rd);

// The source over a RomFS image: its header and tables are read and checked here (every entry inside the image, no
// loops, names and file data in bounds) and its file list kept; a bad image is refused with the reason, never
// indexed. File bytes go through a block cache unless the reader is SYSHOST_IMAGE_F_DIRECT: reads of whole blocks
// go straight into the caller's buffer (on the first loads that is 80-100 % of bytes, M0), the rest through
// cache_mb MiB of decoded blocks (0: SYSHOST_GAMEDATA_CACHE_MB_DEFAULT; SYSHOST_GAMEDATA_CACHE_OFF: none) in
// SYSHOST_GAMEDATA_CACHE_SHARDS shards, each lock held for lookup and insert only (reads run outside it).
// rd (from malloc, as syshost_gamedata_open_file gives it) is taken over, also on failure. Hand the result to SyshostRomfsOpen.source; free it with
// syshost_gamedata_source_free only if it was never given to an open.
#define SYSHOST_GAMEDATA_CACHE_MB_DEFAULT 16u
#define SYSHOST_GAMEDATA_CACHE_OFF 0xFFFFFFFFu
#define SYSHOST_GAMEDATA_CACHE_SHARDS 8u
#define SYSHOST_GAMEDATA_BLOCK 0x40000u     // block size for a byte-addressable reader (256 KiB)
SYSHOST_ROMFS_API SyshostRomfsSource *syshost_gamedata_image_source(SyshostImageReader *rd, uint32_t cache_mb,
                                                                    char *why, size_t why_size);
SYSHOST_ROMFS_API void syshost_gamedata_source_free(SyshostRomfsSource *s);

// ---- choosing the source (CONTRACTS 4.15). Order: override (NXGLUE_GAMEDATA: "folder", a description
// file or an image path) > <data root>/gamedata.src > <data root>/romfs/. gamedata.src is an ini file, no secrets:
//   source = folder | image | plugin:<name>     base = <path> (relative: to the data root)
//   fingerprint = <size>:<mtime>                (optional; checked for an image)    [options] ... (for a plug-in)
// A source that can't be used (a plug-in not installed: none can be in this version; a missing, changed or bad
// image): if <data root>/romfs/ exists it is used and `note` says why; else the open fails with the reason.
#define SYSHOST_GAMEDATA_AUTO   0u    // [hos] gamedata = auto (default)
#define SYSHOST_GAMEDATA_FOLDER 1u    // [hos] gamedata = folder: romfs/ only, gamedata.src and the override unread
typedef struct SyshostGamedataOpen {
    uint32_t size, max_fds;           // sizeof(SyshostGamedataOpen); max_fds as SyshostRomfsOpen
    const char *data_root;            // the game folder (exefs/, romfs/, gamedata.src)
    const SyshostRomfsLayer *layers;  // as SyshostRomfsOpen
    uint32_t n_layers;
    uint32_t mode;                    // SYSHOST_GAMEDATA_AUTO / _FOLDER
    uint32_t cache_mb;                // as syshost_gamedata_image_source ([hos] gamedata_cache_mb); for a NUP its
                                      // decoded-file cache (syshost_nup_source_open; 0: that default, 128 MiB)
    uint32_t layout;                  // version 2 (was `reserved`, 0): SYSHOST_ROMFS_LAYOUT_* of the served image (0 NX;
                                      // a 3DS port: _CTR), passed to every source this open picks
    const char *override;             // NULL: none
    char *note;                       // out (may be NULL): "" or one line on a fallback
    size_t note_size;
} SyshostGamedataOpen;
SYSHOST_ROMFS_API SyshostRomfs *syshost_gamedata_open(const SyshostGamedataOpen *o, char *why, size_t why_size);
// The same with the defaults (auto, no override, auto fds, default cache, no note).
SYSHOST_ROMFS_API SyshostRomfs *syshost_gamedata_open_root(const char *data_root, const SyshostRomfsLayer *layers,
                                                           uint32_t n_layers, char *why, size_t why_size);

// ---- version 3: no extracted folders (design s6, M4 2026-12-02).
// The game's code files: when the description the run uses (override as above, else <data root>/gamedata.src)
// names a plug-in, <data root>/exefs/ is made to hold exactly the plug-in's code files (written beside their place
// and renamed in; files the plug-in does not list are removed). The loader, the setup checks and the code generator
// keep reading exefs/ by path. Cheap when current (each file's size + main's first 0x100 bytes against the
// plug-in's): call it before anything reads exefs/ (the dump check and the port's start-up check do).
// 1: written, 0: nothing to do (a folder or image install, or already the same), -1: error, why set (the plug-in
// is missing or refused, the game file moved, a write failed).
SYSHOST_ROMFS_API int syshost_gamedata_exefs(const char *data_root, const char *override, char *why, size_t why_size);
// Whether the game's RomFS holds path (a file, or a folder: any file under it) through the source a run would use:
// <data root>/romfs/<path> when it exists (no open), else the opened source. 1 yes, 0 no, -1 no source can be opened.
SYSHOST_ROMFS_API int syshost_gamedata_has(const char *data_root, const char *override, const char *path);

#ifdef __cplusplus
}
#endif
