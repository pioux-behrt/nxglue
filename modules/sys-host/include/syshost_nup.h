// sys-host: the game's files from a NUP package (NX Package format version 1, a55uka/nup SPEC.md "1.0-draft", MIT;
// an unencrypted container the player makes from their own dump with the existing tools). Design: research
// nup-format-20261125.md s5-7 (owner N1-N6 11-25). A NUP holds a base package and updates as plain file trees
// (exefs/, romfs/), each file raw or one zstd frame. It is read in place and never changed.
// - Version 1 only: any other magic byte, header version or flag is refused (N1).
// - The newest update is laid over the base, path by path (N3); add-on packages are not served (no port asks).
// - romfs: a base source for SyshostRomfs (syshost_romfs.h version 4), like the image source of syshost_gamedata.h;
//   exefs: copied out to a folder (syshost_nup_extract), where the loader and the code phase read it (N4).
// - zstd files decode on read (vendored libzstd decompress side, BSD-3-Clause; shared/third_party/zstd). Reads go forward
//   cheaply; a read behind a stream's window restarts it, from the nearest checkpoint of our own seek index when
//   one was written (syshost_nup_index_write, at build/setup time, beside the NUP: the NUP stays untouched, N2),
//   else from the file's start.
// Own version SYSHOST_NUP_VERSION, outside SYSHOST_ABI (like syshost_setup.h): new calls only, no struct of
// another header changed. Thread-safe source reads; the other calls run on any thread. CONTRACTS 4.15.1.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#include "syshost_romfs.h"

#ifdef __cplusplus
extern "C" {
#endif


// 1 when the file starts with the NUP version 1 magic ("NUP" 01), else 0.
SYSHOST_ROMFS_API int syshost_nup_sniff(const char *path);

typedef struct SyshostNupInfo {
    uint32_t size;               // sizeof(SyshostNupInfo)
    uint32_t packages;           // all package records
    uint64_t title_id;           // the base package's
    uint32_t base_version;       // NCM versions, opaque (display_version says how to show them)
    uint32_t update_version;     // the update laid over the base (0: none)
    uint32_t updates, addons;    // update / add-on packages present
    uint64_t files;              // files in the served romfs view (update over base)
    uint64_t raw_files, zstd_files;
    uint64_t raw_bytes, zstd_bytes, zstd_stored;   // uncompressed / stored bytes of the served romfs files
    uint64_t zstd_over[3];       // zstd files over 4, 16, 64 MiB (the ones a seek index covers)
    uint64_t zstd_max;           // largest zstd file
    uint32_t window_max;         // (filled by syshost_nup_index_write only: largest zstd window seen)
    uint32_t reserved;
    uint8_t uuid[16];
    char name[128];              // title name TLV of the base (UTF-8, "" when absent)
    char display_version[32];
} SyshostNupInfo;
// Opens and checks the NUP (superblock, TOC SHA-256, every record in bounds), fills info. 0 ok, -1 why set.
SYSHOST_ROMFS_API int syshost_nup_info(const char *path, SyshostNupInfo *info, char *why, size_t why_size);

// The romfs of the NUP as a base source (SyshostRomfsOpen.source; free with syshost_gamedata_source_free if never
// given to an open). index: our seek index file; NULL = the default place (syshost_nup_index_path) when the file
// is there, "" = none. An index that does not match this NUP (or this decoder build) is not used (the source still
// opens; describe says so). streams: zstd decoding streams kept (0: SYSHOST_NUP_STREAMS_DEFAULT). The decoded-file
// cache (version 2, below) is on at its defaults.
#define SYSHOST_NUP_STREAMS_DEFAULT 8u
SYSHOST_ROMFS_API SyshostRomfsSource *syshost_nup_source(const char *path, const char *index, uint32_t streams,
                                                         char *why, size_t why_size);

// Version 2: the source with options, and its counters. The decoded-file cache (owner item nup-zstd-random-fu1):
// a zstd file of at most cache_file_max_mb that a read would decode from its first byte again (it was started
// before, or the read starts inside the file) keeps what is decoded from its start, in cache_mb MiB made when the
// source opens (the read path never allocates; pages are touched only as files fill it). Reads inside that prefix
// copy from it; a read past it extends it (from the stream at its end when still there), never decoding more than
// the read would without the cache. A first read at byte 0 (a whole-file load) does not join it. Least recently
// used files are evicted first, never one being read. Raw files never use it.
// cache_mb: 0 = SYSHOST_NUP_CACHE_MB_DEFAULT, SYSHOST_NUP_CACHE_OFF = none (the gamedata chooser passes
// SyshostGamedataOpen.cache_mb, [hos] gamedata_cache_mb). cache_file_max_mb: 0 = SYSHOST_NUP_CACHE_FILE_MAX_MB;
// at most a quarter of the cache either way. streams and index as syshost_nup_source. o NULL: all defaults.
#define SYSHOST_NUP_CACHE_MB_DEFAULT 128u
#define SYSHOST_NUP_CACHE_MB_MAX 4096u
#define SYSHOST_NUP_CACHE_FILE_MAX_MB 16u      // = the default seek index interval: smaller files have no checkpoints
#define SYSHOST_NUP_CACHE_OFF 0xFFFFFFFFu      // (= SYSHOST_GAMEDATA_CACHE_OFF)
typedef struct SyshostNupSourceOpen {
    uint32_t size;               // sizeof(SyshostNupSourceOpen)
    uint32_t streams;
    uint32_t cache_mb, cache_file_max_mb;
    const char *index;
} SyshostNupSourceOpen;
SYSHOST_ROMFS_API SyshostRomfsSource *syshost_nup_source_open(const char *path, const SyshostNupSourceOpen *o,
                                                              char *why, size_t why_size);
// The counters of a source from syshost_nup_source(_open) (the struct it returned; valid until the source is
// closed, also after it was given to a SyshostRomfsOpen). 0 ok, -1 not a NUP source or st->size too small.
typedef struct SyshostNupStats {
    uint32_t size, streams;      // sizeof(SyshostNupStats); decoding streams
    uint64_t zstd_reads, ring_hits, starts, restores, restore_fail, decoded_bytes;   // stream reads
    uint64_t raw_reads, raw_bytes;
    uint64_t cache_bytes_max, cache_file_max;        // 0: no decoded-file cache
    uint64_t cache_files, cache_bytes, cache_peak_bytes;
    uint64_t cache_hits, cache_misses;               // reads of files the cache may hold
    uint64_t cache_fills, cache_extends;             // files that joined it; prefixes grown
    uint64_t cache_fill_bytes;                       // bytes decoded into it
    uint64_t cache_evictions, cache_evicted_bytes;
    uint64_t cache_nofit;                            // fills given up (every other file being read)
    uint64_t cache_waits;                            // reads that waited for another thread's fill of the file
    uint64_t cache_fill_fail;                        // fills that failed (the read failed, EIO)
} SyshostNupStats;
SYSHOST_ROMFS_API int syshost_nup_source_stats(const SyshostRomfsSource *src, SyshostNupStats *st);

// Writes the files of one tree of the NUP ("exefs", "romfs" or "data"; the update over the base) into dest
// (created; files written whole then renamed, so a stopped copy leaves no half file). 0 ok, -1 why set.
SYSHOST_ROMFS_API int syshost_nup_extract(const char *path, const char *tree, const char *dest, char *why, size_t why_size);

// The seek index file of a NUP. With a data root (the game folder): "<data root>/.gamedata-index/nup-<NUP file
// name>.nxidx", the game-data index folder of CONTRACTS 4.15 (M3); without one: "<path>.nxidx" beside the NUP.
// The file itself is bound to the NUP's size and TOC SHA-256, so a stale one is never used. 0 ok, -1 out too small.
SYSHOST_ROMFS_API int syshost_nup_index_path(const char *path, const char *data_root, char *out, size_t out_size);
// Writes our seek index for the NUP's zstd romfs files over interval_mb MiB: one checkpoint every interval_mb MiB
// of output (the decoder state and the last window of output, so a read decodes at most interval_mb MiB).
// out: NULL = beside the NUP (syshost_nup_index_path without a data root); its folder is made when missing. Reads (decodes) every such file once. stats (may be NULL): checkpoints, index
// bytes. Written to a temporary name, then renamed. 0 ok, -1 why set.
typedef struct SyshostNupIndexStats {
    uint32_t size, files;        // sizeof; files with checkpoints
    uint64_t checkpoints, index_bytes, decoded_bytes, us;
    uint32_t window_max, reserved;
} SyshostNupIndexStats;
SYSHOST_ROMFS_API int syshost_nup_index_write(const char *path, const char *out, uint32_t interval_mb,
                                              SyshostNupIndexStats *stats, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
