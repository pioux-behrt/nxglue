// sys-host: the player's dump check (proposal prop/main/dump-check, 2026-11-15). Is a folder a complete dump of one
// game version: exefs/ (main, main.npdm and the parts the port names), romfs/ (the folder; an older version's romfs.bin only when the folder is missing, until v0.4), the title id (main.npdm's
// ACI0 program id), the executable's build id, the romfs size against a floor. File reads only: no instance, no
// Horizon calls, any thread. The problem bits are the same values as gfx-host's GFXHOST_SETUP_DUMP_* (gfxhost_setup.h),
// so a port's setup-screen check can hand them on as they are. Not part of SYSHOST_ABI (its own version below).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#if defined(_WIN32)
#  define SYSHOST_DUMP_API
#else
#  define SYSHOST_DUMP_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif


// problems (SyshostDumpReport.problems; 0: a complete dump of the expected game and version)
#define SYSHOST_DUMP_NO_DIR       0x001u  // the folder itself is not there
#define SYSHOST_DUMP_NO_EXEFS     0x002u  // no exefs/ folder
#define SYSHOST_DUMP_NO_MAIN      0x004u  // no exefs/main, or it is not an executable (NSO0)
#define SYSHOST_DUMP_EXEFS_PART   0x008u  // main.npdm or a part the port names is missing (missing_part says which)
#define SYSHOST_DUMP_NO_ROMFS     0x010u  // no romfs/ folder (with romfs_marker in it, when set)
#define SYSHOST_DUMP_ROMFS_SMALL  0x020u  // the romfs is smaller than romfs_floor
#define SYSHOST_DUMP_TITLE        0x040u  // another title id
#define SYSHOST_DUMP_VERSION_BAD  0x080u  // the expected title (or no main.npdm to tell), another build id

typedef struct SyshostDumpExpect {
    uint32_t size;                        // sizeof(SyshostDumpExpect)
    uint32_t n_build_ids;                 // entries in build_ids (0: any build id is fine)
    const char *title_id;                 // 16 hex digits, any case (NULL: any title)
    const uint8_t (*build_ids)[8];        // the accepted versions: the first 8 bytes of exefs/main's build id
    const char *const *exefs_parts;       // more files exefs/ must have besides main and main.npdm ("sdk"), NULL-ended
    const char *romfs_marker;             // a folder or file a real romfs/ has at its top ("StageData"; NULL: any)
    uint64_t romfs_floor;                 // bytes (0: no floor)
    uint32_t measure_dir;                 // 1: walk romfs/ for its size (a few thousand stats)
    uint32_t reserved;
} SyshostDumpExpect;

typedef struct SyshostDumpReport {
    uint32_t size;                        // sizeof(SyshostDumpReport)
    uint32_t problems;                    // SYSHOST_DUMP_* bits
    char title_id[20];                    // read from main.npdm, upper-case hex ("" none)
    uint8_t build_id[32];                 // exefs/main's (all zero: not read)
    int32_t build_index;                  // which of build_ids matched (-1 none)
    uint32_t reserved_romfs_image;        // ignored, always 0 (lib-rename F6: was romfs_image; folder only since 11-18)
    uint64_t romfs_bytes;                 // 0: none, or a folder not measured
    char missing_part[64];                // the first exefs part missing ("main.npdm", "sdk"; "" none)
} SyshostDumpReport;

// Checks dir against e. Returns r->problems (0: complete); r is filled whatever the result. e or r NULL, or a size
// below the version-1 struct: returns SYSHOST_DUMP_NO_DIR with r untouched.
SYSHOST_DUMP_API uint32_t syshost_dump_check(const char *dir, const SyshostDumpExpect *e, SyshostDumpReport *r);
// The total size of the files under dir (links not followed; 0 for a missing folder)
SYSHOST_DUMP_API uint64_t syshost_dump_dir_bytes(const char *dir);
// Version 2. Copies the folder tree src into dst (made as needed) for a port's setup page that copies the player's
// exefs/ or romfs/ folder into its data root: per file a copy-on-write clone (APFS), else a hard link (same volume),
// else a byte copy, so a 6 GB romfs is not copied twice where the file system allows. Names starting with '.' (".DS_Store",
// "._x") are skipped, as the game never asks for them; links are not followed. progress (may be NULL): bytes done so far
// and the total (the bytes it will copy), after each file and each MB copied. Returns 0, or -1 (src unreadable, a
// folder or file that could not be made: the copy stops there, dst holds what was done).
SYSHOST_DUMP_API int syshost_dump_copy_tree(const char *src, const char *dst,
                                            void (*progress)(void *ctx, uint64_t done, uint64_t total), void *ctx);

#ifdef __cplusplus
}
#endif
