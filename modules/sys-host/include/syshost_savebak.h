// sys-host: rolling save backups (proposal prop/main/save-backups, 2026-11-17). Before and while the game saves, the
// save folder is copied into a sibling folder, newest N kept. File operations only: no instance, no Horizon calls; a
// port calls it from its save mount (open: a boot snapshot; the game's Commit: a throttled snapshot). Not part of
// SYSHOST_ABI (its own version below). Idea and the "keep N dated copies of the save folder" shape: nxrt save/save.c
// (Unlicense, credited in THIRD_PARTY.md); this is a new implementation (atomic rename, cap, worker, tests).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)
#include <time.h>

#if defined(_WIN32)
#  define SYSHOST_SAVEBAK_API
#else
#  define SYSHOST_SAVEBAK_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

#define SYSHOST_SAVEBAK_KEEP_DEFAULT 3     // setting NXGLUE_SAVE_BACKUPS (ini save_backups), 0 = off, 0..10
#define SYSHOST_SAVEBAK_KEEP_MAX 10
#define SYSHOST_SAVEBAK_NAME_MAX 40        // "YYYYmmdd-HHMMSS" (UTC) or "...-N" for a second that is taken

// why a snapshot is asked for
#define SYSHOST_SAVEBAK_BOOT   1u  // the save mount was opened: the state the game starts from (never throttled)
#define SYSHOST_SAVEBAK_COMMIT 2u  // the game committed (throttled by min_interval_s)
#define SYSHOST_SAVEBAK_NOW    3u  // the player asked ("Back up now"): not throttled, still skipped when nothing changed

// results of syshost_savebak_snapshot
#define SYSHOST_SAVEBAK_MADE     1   // a snapshot is in the backup folder
#define SYSHOST_SAVEBAK_ASYNC    2   // started in the worker (call syshost_savebak_wait or _close to be sure)
#define SYSHOST_SAVEBAK_SKIPPED  0   // off, throttled, unchanged since the last snapshot, empty folder, or worker busy
#define SYSHOST_SAVEBAK_FAILED  -1   // copy failed (nothing is left behind), too big for the cap, or bad arguments

// config flags
#define SYSHOST_SAVEBAK_F_SYNC_ONLY 1u   // never use the worker (tests, deterministic runs)
#define SYSHOST_SAVEBAK_F_FSYNC     2u   // fsync copied files (and folders) before the rename (slower; durable on power loss)

typedef struct SyshostSaveBakConfig {
    uint32_t size;               // sizeof(SyshostSaveBakConfig)
    uint32_t flags;              // SYSHOST_SAVEBAK_F_*
    const char *save_dir;        // the folder the game writes (required)
    const char *backup_dir;      // NULL = save_dir + ".backups" (a sibling folder)
    int32_t keep;                // 0..10 copies; 0 = off; -1 = the NXGLUE_SAVE_BACKUPS environment value, else the default 3
    uint32_t min_interval_s;     // COMMIT snapshots at least this far apart (0 = 120)
    uint64_t cap_bytes;          // all copies together stay under this (0 = 256 MiB); a folder bigger than the cap is not copied
    uint64_t sync_limit_bytes;   // folders up to this size are copied on the calling thread, bigger ones in the worker (0 = 4 MiB)
    time_t (*now)(void);         // NULL = time(); tests give a fake clock
} SyshostSaveBakConfig;

typedef struct SyshostSaveBak SyshostSaveBak;
typedef struct SyshostInstance SyshostInstance;   // syshost.h
typedef struct SyshostSaveBakStats {
    uint32_t made, skipped, failed, torn;   // torn: a file changed while the worker copied; the copy was thrown away
    uint32_t pruned;                        // copies deleted by rotation, the cap, or as crash leftovers
    uint64_t last_bytes;                    // size of the last copy made
    uint32_t last_us;                       // microseconds the calling thread spent in the last snapshot call
} SyshostSaveBakStats;

// The setting NXGLUE_SAVE_BACKUPS (environment, then the port prefix alias), clamped to 0..10; the default 3 when unset
// or not a number. inst may be NULL (then only the SYSHOST_ name is read). A port passes it as SyshostSaveBakConfig.keep.
SYSHOST_SAVEBAK_API int syshost_savebak_keep_setting(const SyshostInstance *inst);
// Opens (does not copy). Removes the leftovers of an interrupted copy (".tmp-*" in the backup folder). NULL on bad config.
SYSHOST_SAVEBAK_API SyshostSaveBak *syshost_savebak_open(const SyshostSaveBakConfig *cfg);
SYSHOST_SAVEBAK_API int syshost_savebak_snapshot(SyshostSaveBak *b, uint32_t reason);
// Waits for the worker (also done by _close).
SYSHOST_SAVEBAK_API void syshost_savebak_wait(SyshostSaveBak *b);
SYSHOST_SAVEBAK_API void syshost_savebak_close(SyshostSaveBak *b);
// Newest first; returns the count (<= max). names are folder names under syshost_savebak_dir().
SYSHOST_SAVEBAK_API int syshost_savebak_list(SyshostSaveBak *b, char names[][SYSHOST_SAVEBAK_NAME_MAX], int max);
SYSHOST_SAVEBAK_API const char *syshost_savebak_dir(const SyshostSaveBak *b);
SYSHOST_SAVEBAK_API int syshost_savebak_keep(const SyshostSaveBak *b);
SYSHOST_SAVEBAK_API void syshost_savebak_stats(const SyshostSaveBak *b, SyshostSaveBakStats *out);

#ifdef __cplusplus
}
#endif
