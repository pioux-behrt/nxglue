// sys-host: system data archives (fsp-srv OpenDataStorageByDataId) from the player's dump, or a generated empty
// stand-in (proposal prop/main/sysarchive-empty, 2026-11-18). A game mounts a system archive by its data id (MiiModel
// 0100000000000802, ...) and the SDK aborts when the open fails. The archive is served from the player's own dump
// (<dir>/<16 hex digits>.romfs, a RomFS image); when that file is not there and the id is on the stand-in list (ids
// proven to work with an empty archive), an empty valid RomFS (root folder, no files, 256 bytes) is made in memory
// and served instead. A dumped archive always wins. Nothing from any console ships: the stand-in is built by code.
// File reads only: no instance, no Horizon calls, any thread (reads are thread-safe). Not part of SYSHOST_ABI (its
// own version below).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#if defined(_WIN32)
#  define SYSHOST_SYSDATA_API
#else
#  define SYSHOST_SYSDATA_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif


#define SYSHOST_SYSDATA_KIND_DUMP    1u  // syshost_sysdata_kind: the player's dumped archive file
#define SYSHOST_SYSDATA_KIND_STANDIN 2u  // the generated empty RomFS

#define SYSHOST_SYSDATA_EMPTY_SIZE 0x100u  // bytes of the empty RomFS stand-in

typedef struct SyshostSysdataOpen {
    uint32_t size;              // sizeof(SyshostSysdataOpen)
    int32_t stand_in;           // 1: stand-in allowed, 0: off (dump only, today's behaviour), -1: the setting
                                // NXGLUE_DEBUG_TEST=sysdata_standin (a library constant, default 1; -sysdata_standin: off)
    uint64_t data_id;           // the archive's data id (title id), e.g. 0x0100000000000802
    const char *dir;            // the player's system data folder (NULL or "": "sysdata")
    const char *prefix;         // the port's settings prefix for the alias ("MYPORT"; NULL: the profile's [port] prefix)
    void (*log)(void *user, const char *line);  // optional: one line per successful open (syshost_sysdata_describe)
    void *log_user;
} SyshostSysdataOpen;

typedef struct SyshostSysdata SyshostSysdata;

// The archive for o->data_id: the dump file if it is there, else the stand-in if the id is listed and the stand-in is
// on. NULL when neither (why set: "<path>: not there", "... no stand-in for <id>", "... stand-in off"); the port then
// answers the open with its error as before.
SYSHOST_SYSDATA_API SyshostSysdata *syshost_sysdata_open(const SyshostSysdataOpen *o, char *why, size_t why_size);
SYSHOST_SYSDATA_API void syshost_sysdata_close(SyshostSysdata *s);

SYSHOST_SYSDATA_API uint32_t syshost_sysdata_kind(const SyshostSysdata *s);  // SYSHOST_SYSDATA_*, 0 for NULL
SYSHOST_SYSDATA_API uint64_t syshost_sysdata_size(const SyshostSysdata *s);
// n bytes at off into dst, as pread on the image would give them: fewer past the end (0 at or past it).
// -1: the dump file could not be read (errno set).
SYSHOST_SYSDATA_API int64_t syshost_sysdata_read(SyshostSysdata *s, void *dst, uint64_t n, uint64_t off);
// "sysarchive 0100000000000802: stand-in (empty)" or "sysarchive 0100000000000802: dump <path> (5638 KB)"
SYSHOST_SYSDATA_API void syshost_sysdata_describe(const SyshostSysdata *s, char *buf, size_t n);

// 1 when an id may get the empty stand-in, else 0: the list NXGLUE_DEBUG_TEST=sysdata_standin_ids (environment, port alias,
// developer list id NXGLUE_DEBUG_TEST=sysdata_standin_ids; empty by default), e.g. 0100000000000802 (MiiModel).
SYSHOST_SYSDATA_API int syshost_sysdata_standin_listed(uint64_t data_id);
// Writes the empty RomFS image (SYSHOST_SYSDATA_EMPTY_SIZE bytes) into dst when n is large enough; returns its size.
SYSHOST_SYSDATA_API size_t syshost_sysdata_empty_romfs(void *dst, size_t n);

#ifdef __cplusplus
}
#endif
