// sys-host: where a port keeps its files (the data root) and finds what it ships (H8, 11-22; was each port's
// runtime/paths.c, 14 copies). Not part of SYSHOST_ABI: its own version below (additive, like syshost_setup.h).
//
// Data root: everything the app writes or the player brings: extracted/ (game files), save/, cache/, mods/, fonts/,
// the ini. syshost_paths_init picks it once, makes it, checks it is writable and makes it the working directory, so
// the rest of the runtime opens files by their relative names. In order (first match wins):
//   1. env NXGLUE_DATA_ROOT (tests, scratch installs)
//   2. SyshostPathsConfig.root (a profile value: a launcher or a port that fixes its own folder)
//   3. dev / portable mode: the starting directory has <dev_marker>/ (a source checkout: ./build/<port>, the test
//      scripts), or the executable's parent has (build/<port>.exe started from a shortcut)
//   4. the platform default: Linux portable (v0.3.0, row 30): the executable's folder (a tarball), or for an AppImage
//      <the AppImage file's folder>/<data_dir_name> (SYSHOST_PATHS_F_PORTABLE_SUBDIR: <exe folder>/<data_dir_name>); XDG ($XDG_DATA_HOME/<data_dir_name>, ~/.local/share/<data_dir_name>)
//      when opted in (env NXGLUE_DATA_XDG=1 or SYSHOST_PATHS_F_XDG), when that XDG folder already exists (an install
//      from before v0.3.0 keeps its saves), or when the portable folder can't be written (a system-wide install);
//      macOS ~/Library/Application Support/<bundle_id>; Windows the folder of the .exe (portable, no installer)
//    Linux portable mode also points the driver shader caches into the data root before any Vulkan call, unless the
//    player set them: MESA_SHADER_CACHE_DIR=cache/driver (relative to the working directory = the data root, so a moved
//    folder keeps gfx-host's driver-env cache key) and __GL_SHADER_DISK_CACHE_PATH=<root>/cache/driver (NVIDIA). libmali
//    has no driver disk cache (gfx-host's pipeline cache files in <root>/cache are keyed per driver already).
// Resources: files that ship with the app (helper programs, the window icon): next to the executable, in a .app's
// Contents/Resources, or (dev_rel) in the source tree (the starting directory or the executable's parent).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#if defined(_WIN32)
#  define SYSHOST_PATHS_API
#else
#  define SYSHOST_PATHS_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif


#define SYSHOST_PATHS_OK         0
#define SYSHOST_PATHS_E_INVALID -1   // NULL, a size below the version-1 size, no env_prefix / data_dir_name
#define SYSHOST_PATHS_E_ROOT    -2   // the data root cannot be made, written or entered (why: the player's text; the
                                     // port shows it and exits SYSHOST_EXIT_DATA_ROOT, syshost_setup.h)

#define SYSHOST_PATHS_F_NO_CHDIR (1u << 0)   // keep the working directory (tests; a port that opens by absolute paths)
#define SYSHOST_PATHS_F_XDG      (1u << 1)   // Linux: rule 4 is XDG, not portable (a port or launcher that wants it)
#define SYSHOST_PATHS_F_PORTABLE_SUBDIR (1u << 2)   // Linux: the tarball portable root is <exe folder>/<data_dir_name>, not the exe
                                     // folder itself (an app package whose one executable holds many ports: one folder each)

// Where the root came from (syshost_paths_source)
#define SYSHOST_PATHS_SRC_ENV       1u
#define SYSHOST_PATHS_SRC_PROFILE   2u
#define SYSHOST_PATHS_SRC_DEV_START 3u   // dev mode: the starting directory
#define SYSHOST_PATHS_SRC_DEV_EXE   4u   // dev mode: the executable's parent
#define SYSHOST_PATHS_SRC_DEFAULT   5u   // the platform default (Linux: XDG)
#define SYSHOST_PATHS_SRC_PORTABLE  6u   // Linux: next to the executable / the AppImage file (rule 4)

typedef struct SyshostPathsConfig {
    uint32_t size, flags;               // size: sizeof(SyshostPathsConfig); flags SYSHOST_PATHS_F_*
    const char *env_prefix;             // "MYPORT": required; the data root reads NXGLUE_DATA_ROOT (one name for every port)
    const char *app_name;               // "myport-recomp": the message text (NULL: data_dir_name)
    const char *data_dir_name;          // Linux: $XDG_DATA_HOME/<this>
    const char *bundle_id;              // macOS: ~/Library/Application Support/<this> (NULL: data_dir_name)
    const char *root;                   // profile value: a fixed data root (NULL or "": none)
    const char *dev_marker;             // the folder that marks a source checkout (NULL: "extracted")
    const char *const *game_files;      // NULL-ended: what syshost_paths_remove_game_file may delete in <root>/<dev_marker>
                                        // (NULL: exefs, romfs, the setup's leftovers; the port adds its game library)
} SyshostPathsConfig;

// Once, first thing in main (after syshost_plat_init). 0 ok; SYSHOST_PATHS_E_* with why (may be NULL) filled.
// Logs "[paths] data: <root> (<source>)" to stderr.
SYSHOST_PATHS_API int syshost_paths_init(const SyshostPathsConfig *c, char *why, size_t n);
SYSHOST_PATHS_API const char *syshost_paths_data_root(void);   // absolute ("" before init)
SYSHOST_PATHS_API uint32_t syshost_paths_source(void);         // SYSHOST_PATHS_SRC_* (0 before init)
SYSHOST_PATHS_API int syshost_paths_dev_mode(void);            // 1: rule 3 (a source checkout or portable folder)
SYSHOST_PATHS_API const char *syshost_paths_exe_dir(void);     // the executable's folder ("" unknown)
// A shipped file: `name` next to the executable or in Contents/Resources, else `dev_rel` in the source tree (NULL:
// shipped builds only). 1: found, the path in out; 0: none (or out too small).
SYSHOST_PATHS_API int syshost_paths_resource(const char *name, const char *dev_rel, char *out, size_t n);
// The only way the app deletes game files: the named entry of game_dir only if game_dir is <data root>/<dev_marker>
// itself (links resolved; a linked folder is refused), the entry is in game_files and is not a link. 1 removed or not
// there, 0 refused or failed (logged).
SYSHOST_PATHS_API int syshost_paths_remove_game_file(const char *game_dir, const char *name);
// Every game_files entry, then the folder if empty. Saves, settings and anything else stay.
SYSHOST_PATHS_API int syshost_paths_remove_game_files(const char *game_dir);
// Bytes taken by the game_files entries in game_dir (links not followed).
SYSHOST_PATHS_API uint64_t syshost_paths_game_files_size(const char *game_dir);

#ifdef __cplusplus
}
#endif
