// shared/plat/nxplat_fs.h: file locks, replace-renames, trees, known folders (nxplat.h). SPDX-License-Identifier: MIT
// Paths are UTF-8. Plain open / read / stat stay the C library's (the Windows CRT takes UTF-8 with the app's manifest).
#pragma once
#include "nxplat.h"
#include <sys/stat.h>
#if defined(__linux__) && !defined(_GNU_SOURCE)
#error "nxplat_fs.h: define _GNU_SOURCE before the file's first include"
#endif
enum { NXPLAT_DIR_HOME = 0, NXPLAT_DIR_DATA, NXPLAT_DIR_CONFIG, NXPLAT_DIR_CACHE, NXPLAT_DIR_N };
NXPLAT_FN int nxplat_fs_lock(int fd, bool exclusive, bool wait);  // whole-file advisory lock; 0 taken
NXPLAT_FN int nxplat_fs_unlock(int fd);
NXPLAT_FN int nxplat_fs_rename_replace(const char *from, const char *to);  // atomic where the OS allows; 0 ok
NXPLAT_FN bool nxplat_fs_remove_tree(const char *dir);                     // the folder and everything in it
// the user's folders (XDG on Linux; %USERPROFILE% / %APPDATA% / %LOCALAPPDATA% on Windows; Android: what the app set with
// nxplat_fs_set_known at start). 0 ok; the per-user base, without an app folder name
NXPLAT_FN int nxplat_fs_known(int which, char *buf, size_t n);
NXPLAT_FN int nxplat_fs_mkdir(const char *path);   // one folder (POSIX mode 0755); 0 ok, -1 + errno (EEXIST when there)
// a program file this process may start (Windows: path or path.exe, as nxplat_spawn starts it)
NXPLAT_FN bool nxplat_fs_can_run(const char *path);
// the absolute path ('/' separators on every OS; POSIX: links resolved, Windows: the full path), false when it does not exist
NXPLAT_FN bool nxplat_fs_realpath(const char *path, char *buf, size_t n);
NXPLAT_FN int nxplat_fs_sync(int fd);                 // the file's data to disk; 0 ok
NXPLAT_FN void nxplat_fs_sync_dir(const char *dir);   // a folder's entries to disk after a rename (Windows: the rename wrote through)
NXPLAT_FN long long nxplat_fs_free_bytes(const char *path);   // space this user may still write at path, -1 unknown
// stat without following a final link (Windows: stat; reparse points are not followed by the scans that use it)
NXPLAT_FN int nxplat_fs_lstat(const char *path, struct stat *st);
#if NXPLAT_WIN
#include "nxplat_fs_win.h"
#else
#include "nxplat_fs_posix.h"
#endif
