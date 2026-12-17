// shared/plat/nxplat_fs_win.h: nxplat_fs.h on Windows. SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <io.h>
#include <direct.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
NXPLAT_FN int nxplat_fs_lock(int fd, bool exclusive, bool wait) {
    OVERLAPPED ov = {0};
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    DWORD f = (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0) | (wait ? 0 : LOCKFILE_FAIL_IMMEDIATELY);
    return h != INVALID_HANDLE_VALUE && LockFileEx(h, f, 0, MAXDWORD, MAXDWORD, &ov) ? 0 : -1;
}
NXPLAT_FN int nxplat_fs_mkdir(const char *path) { return _mkdir(path); }
NXPLAT_FN int nxplat_fs_unlock(int fd) {
    OVERLAPPED ov = {0};
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    return h != INVALID_HANDLE_VALUE && UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov) ? 0 : -1;
}
NXPLAT_FN int nxplat_fs_rename_replace(const char *from, const char *to) {
    wchar_t a[MAX_PATH], b[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, from, -1, a, MAX_PATH) || !MultiByteToWideChar(CP_UTF8, 0, to, -1, b, MAX_PATH)) return -1;
    return MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 0 : -1;
}
// (SHFileOperation wants a double-NUL-terminated path with backslashes)
NXPLAT_FN bool nxplat_fs_remove_tree(const char *dir) {
    static __thread wchar_t w[MAX_PATH + 2];
    int n = MultiByteToWideChar(CP_UTF8, 0, dir, -1, w, MAX_PATH);
    if (n <= 1) return false;
    w[n] = 0;
    for (wchar_t *p = w; *p; p++) if (*p == L'/') *p = L'\\';
    SHFILEOPSTRUCTW op = {.wFunc = FO_DELETE, .pFrom = w, .fFlags = FOF_NO_UI};
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}
NXPLAT_FN int nxplat_fs_known(int which, char *buf, size_t n) {
    static const char *const env[] = {"USERPROFILE", "APPDATA", "APPDATA", "LOCALAPPDATA"};
    if (which < 0 || which >= NXPLAT_DIR_N) return -1;
    const char *e = getenv(env[which]);
    if (!e || !*e) return -1;
    snprintf(buf, n, "%s", e);
    return 0;
}
NXPLAT_FN bool nxplat_fs_can_run(const char *path) {
    char p[MAX_PATH * 4];
    for (int k = 0; k < 2; k++) {
        snprintf(p, sizeof p, "%s%s", path, k ? ".exe" : "");
        wchar_t w[MAX_PATH * 2];
        if (!MultiByteToWideChar(CP_UTF8, 0, p, -1, w, MAX_PATH * 2)) return false;
        DWORD a = GetFileAttributesW(w);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return true;
    }
    return false;
}
#include <fcntl.h>
#define NXPLAT_O_NOINHERIT _O_NOINHERIT   // (open flag: not passed to children)
NXPLAT_FN bool nxplat_fs_realpath(const char *path, char *buf, size_t n) {
    wchar_t w[MAX_PATH * 2], f[MAX_PATH * 2];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, MAX_PATH * 2)) return false;
    DWORD k = GetFullPathNameW(w, MAX_PATH * 2, f, NULL);
    if (!k || k >= MAX_PATH * 2 || GetFileAttributesW(f) == INVALID_FILE_ATTRIBUTES) return false;
    if (!WideCharToMultiByte(CP_UTF8, 0, f, -1, buf, (int)n, NULL, NULL)) return false;
    for (char *c = buf; *c; c++) if (*c == '\\') *c = '/';
    return true;
}
NXPLAT_FN int nxplat_fs_sync(int fd) { return _commit(fd); }
NXPLAT_FN void nxplat_fs_sync_dir(const char *dir) { (void)dir; }
NXPLAT_FN long long nxplat_fs_free_bytes(const char *path) {
    wchar_t w[MAX_PATH * 2];
    ULARGE_INTEGER a;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, MAX_PATH * 2) || !GetDiskFreeSpaceExW(w, &a, NULL, NULL)) return -1;
    return (long long)a.QuadPart;
}
NXPLAT_FN int nxplat_fs_lstat(const char *path, struct stat *st) { return stat(path, st); }
