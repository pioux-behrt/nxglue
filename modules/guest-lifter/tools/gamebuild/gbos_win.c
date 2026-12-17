// tools/gamebuild/gbos_win.c: gbos.h for Windows (zig x86_64-windows-gnu: mingw-w64 headers, UCRT). Compiled by the xos
// rows; first run on Windows in W4 (windows-android plan 2.8). SPDX-License-Identifier: MIT
//
// Children: each runs in its own job object (KILL_ON_JOB_CLOSE): stopping one ends its whole tree, and every job
// ends with this process (its handles close). There is no --child runner. Paths go to the wide (W) API as UTF-8.
#define WIN32_LEAN_AND_MEAN
#include "gbos.h"
#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define GBOS_MAXW 32768
static wchar_t *wide(const char *s) {  // (malloc'd; '/' kept: the W API takes it, except where noted)
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)n) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}
static bool narrow(const wchar_t *w, char *out, size_t n) {
    int k = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL);
    if (k <= 0) { if (n) out[0] = 0; return false; }
    for (char *c = out; *c; c++) if (*c == '\\') *c = '/';
    return true;
}

double gbos_now(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
void gbos_sleep_ms(int ms) { Sleep((DWORD)ms); }
long gbos_pid(void) { return (long)GetCurrentProcessId(); }
void gbos_self_exe(const char *argv0, char *out, size_t n) {
    static wchar_t w[GBOS_MAXW];
    DWORD k = GetModuleFileNameW(NULL, w, GBOS_MAXW);
    if (k > 0 && k < GBOS_MAXW && narrow(w, out, n)) return;
    if (!gbos_realpath(argv0, out, n)) snprintf(out, n, "%s", argv0);
}
const char *gbos_host_triple(void) {
#if defined(__x86_64__)
    return "x86_64-windows-gnu";
#elif defined(__aarch64__)
    return "aarch64-windows-gnu";
#else
    return "";
#endif
}
const char *gbos_exe(void) { return ".exe"; }
// Windows' own tar.exe (bsdtar, Windows 10 1803+) reads zip but has no xz: the Windows kit packs zig as a zip
const char *gbos_zig_pack(void) { return "zig.zip"; }
void gbos_user_data(char *out, size_t n) {
    out[0] = 0;
    const wchar_t *w = _wgetenv(L"LOCALAPPDATA");
    if (w && *w) narrow(w, out, n);
}
static volatile sig_atomic_t *g_flag;
static BOOL WINAPI on_ctrl(DWORD ev) {
    (void)ev;
    if (g_flag) *g_flag = 1;
    return TRUE;  // (handled: the build loop sees the flag and stops as on a cancel)
}
void gbos_on_stop(volatile sig_atomic_t *flag) {
    g_flag = flag;
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    // (the parent's death: the setup engine starts this tool inside its own KILL_ON_JOB_CLOSE job)
}

int gbos_ncores(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors < 1 ? 1 : (int)si.dwNumberOfProcessors;
}
long gbos_mem_available_mb(void) {
    MEMORYSTATUSEX m = {.dwLength = sizeof m};
    return GlobalMemoryStatusEx(&m) ? (long)(m.ullAvailPhys >> 20) : -1;
}
long gbos_free_mb(const char *path) {
    wchar_t *w = wide(path);
    ULARGE_INTEGER avail;
    BOOL ok = w && GetDiskFreeSpaceExW(w, &avail, NULL, NULL);
    free(w);
    return ok ? (long)(avail.QuadPart >> 20) : -1;
}

bool gbos_realpath(const char *p, char *out, size_t n) {
    wchar_t *w = wide(p);
    static wchar_t full[GBOS_MAXW];
    DWORD k = w ? GetFullPathNameW(w, GBOS_MAXW, full, NULL) : 0;
    free(w);
    if (!k || k >= GBOS_MAXW || GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) return false;
    return narrow(full, out, n);
}
bool gbos_is_abs(const char *p) {
    return ((p[0] | 0x20) >= 'a' && (p[0] | 0x20) <= 'z' && p[1] == ':' && (p[2] == '/' || p[2] == '\\')) ||
           ((p[0] == '/' || p[0] == '\\') && (p[1] == '/' || p[1] == '\\'));
}
int gbos_mkdir(const char *p) {
    wchar_t *w = wide(p);
    BOOL ok = w && CreateDirectoryW(w, NULL);
    DWORD e = ok ? 0 : GetLastError();
    free(w);
    if (ok) return 0;
    errno = e == ERROR_ALREADY_EXISTS ? EEXIST : e == ERROR_PATH_NOT_FOUND ? ENOENT : e == ERROR_ACCESS_DENIED ? EACCES : EIO;
    return -1;
}
bool gbos_rename(const char *from, const char *to) {
    wchar_t *a = wide(from), *b = wide(to);
    BOOL ok = a && b && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    free(a), free(b);
    return ok;
}
bool gbos_link(const char *from, const char *to) {
    wchar_t *a = wide(from), *b = wide(to);
    BOOL ok = a && b && CreateHardLinkW(b, a, NULL);
    free(a), free(b);
    return ok;
}
bool gbos_fsync(int fd) { return _commit(fd) == 0; }
// (a program path may leave out ".exe", as profiles and kits write {builder}/zig/zig: CreateProcess adds it too)
bool gbos_can_run(const char *p) {
    char q[MAX_PATH * 4];
    for (int k = 0; k < 2; k++) {
        snprintf(q, sizeof q, "%s%s", p, k ? ".exe" : "");
        wchar_t *w = wide(q);
        DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
        free(w);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return true;
    }
    return false;
}
bool gbos_can_write(const char *dir) {
    char p[MAX_PATH * 4];
    snprintf(p, sizeof p, "%s/.gbos-w-%lu", dir, GetCurrentProcessId());
    wchar_t *w = wide(p);
    HANDLE h = w ? CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}
void gbos_touch(const char *p) {
    wchar_t *w = wide(p);
    HANDLE h = w ? CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    SetFileTime(h, NULL, NULL, &ft);
    CloseHandle(h);
}
static double ft_s(FILETIME t) { return (double)(((unsigned long long)t.dwHighDateTime << 32) | t.dwLowDateTime) / 1e7; }
bool gbos_stamp(const char *p, char *out, size_t n) {
    wchar_t *w = wide(p);
    HANDLE h = w ? CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION fi;
    BOOL ok = GetFileInformationByHandle(h, &fi);
    CloseHandle(h);
    if (!ok) return false;
    snprintf(out, n, "%lu:%llu:%llu:%.7f", fi.dwVolumeSerialNumber,
             ((unsigned long long)fi.nFileIndexHigh << 32) | fi.nFileIndexLow,
             ((unsigned long long)fi.nFileSizeHigh << 32) | fi.nFileSizeLow, ft_s(fi.ftLastWriteTime));
    return true;
}
static bool walk_dir(const char *dir, GbosWalkFn cb, void *ctx) {
    char pat[MAX_PATH * 4];
    snprintf(pat, sizeof pat, "%s/*", dir);
    wchar_t *w = wide(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = w ? FindFirstFileW(w, &fd) : INVALID_HANDLE_VALUE;
    free(w);
    bool go = true;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            char nm[MAX_PATH * 4], p[MAX_PATH * 8];
            if (!narrow(fd.cFileName, nm, sizeof nm)) continue;
            snprintf(p, sizeof p, "%s/%s", dir, nm);
            // (a junction or symlink to a folder is removed / listed as itself, never followed)
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                go = walk_dir(p, cb, ctx);
            else
                go = cb(p, ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow, ft_s(fd.ftLastWriteTime),
                        (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, ctx);
        } while (go && FindNextFileW(h, &fd));
        FindClose(h);
    }
    return go && cb(dir, 0, 0, true, ctx);
}
void gbos_walk(const char *dir, GbosWalkFn cb, void *ctx) {
    wchar_t *w = wide(dir);
    DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { cb(dir, 0, 0, false, ctx); return; }
    walk_dir(dir, cb, ctx);
}

int gbos_lock_open(const char *path) {
    wchar_t *w = wide(path);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int fd = _open_osfhandle((intptr_t)h, _O_RDWR);
    if (fd < 0) CloseHandle(h);
    return fd;
}
int gbos_lock(int fd, int how) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) { errno = EBADF; return -1; }
    OVERLAPPED ov = {0};
    UnlockFileEx(h, 0, 1, 0, &ov);  // (flock changes a held lock's kind; LockFileEx would stack a second one)
    memset(&ov, 0, sizeof ov);
    DWORD fl = (how & GBOS_LOCK_EX ? LOCKFILE_EXCLUSIVE_LOCK : 0) | (how & GBOS_LOCK_NB ? LOCKFILE_FAIL_IMMEDIATELY : 0);
    if (LockFileEx(h, fl, 0, 1, 0, &ov)) return 0;
    errno = GetLastError() == ERROR_LOCK_VIOLATION ? EWOULDBLOCK : EIO;
    return -1;
}

int gbos_progress_open(const char *name) {
    wchar_t *w = wide(name);
    bool pipe = !strncmp(name, "\\\\.\\pipe\\", 9) || !strncmp(name, "//./pipe/", 9);
    HANDLE h = w ? CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, NULL, pipe ? OPEN_EXISTING : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL)
                 : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int fd = _open_osfhandle((intptr_t)h, _O_WRONLY | _O_BINARY);
    if (fd < 0) CloseHandle(h);
    return fd;
}

int gbos_child_main(int argc, char **argv) { (void)argc, (void)argv; return 127; }  // (no runner on Windows: jobs)

// Quote one argument the way CommandLineToArgvW / the CRT parse it back.
static void append_arg(char *out, size_t cap, const char *a) {
    size_t n = strlen(out);
    bool q = !*a || strpbrk(a, " \t\"") != NULL;
    if (n && n + 1 < cap) out[n++] = ' ';
    if (q && n + 1 < cap) out[n++] = '"';
    for (const char *p = a; *p; p++) {
        int bs = 0;
        while (*p == '\\') { bs++; p++; }
        int reps = !*p ? (q ? 2 * bs : bs) : *p == '"' ? 2 * bs + 1 : bs;
        for (int i = 0; i < reps && n + 1 < cap; i++) out[n++] = '\\';
        if (!*p) break;
        if (n + 1 < cap) out[n++] = *p;
    }
    if (q && n + 1 < cap) out[n++] = '"';
    out[n] = 0;
}
// this process's environment with the given name, value pairs set (UTF-16 block, malloc'd)
static wchar_t *env_block(const char *const *env) {
    if (!env || !env[0]) return NULL;
    wchar_t *cur = GetEnvironmentStringsW();
    size_t cl = 0;
    while (cur && cur[cl]) cl += wcslen(cur + cl) + 1;
    size_t add = 0;
    for (int i = 0; env[i]; i += 2) add += strlen(env[i]) + strlen(env[i + 1]) + 2;
    wchar_t *b = (wchar_t *)malloc(sizeof *b * (cl + add + 1)), *o = b;
    if (!b) { if (cur) FreeEnvironmentStringsW(cur); return NULL; }
    for (size_t at = 0; cur && cur[at]; at += wcslen(cur + at) + 1) {
        bool over = false;
        for (int i = 0; env[i] && !over; i += 2) {
            wchar_t *nm = wide(env[i]);
            size_t l = nm ? wcslen(nm) : 0;
            over = nm && !_wcsnicmp(cur + at, nm, l) && cur[at + l] == L'=';
            free(nm);
        }
        if (!over) { size_t l = wcslen(cur + at) + 1; memcpy(o, cur + at, sizeof *o * l); o += l; }
    }
    for (int i = 0; env[i]; i += 2) {
        char kv[4096];
        snprintf(kv, sizeof kv, "%s=%s", env[i], env[i + 1]);
        o += MultiByteToWideChar(CP_UTF8, 0, kv, -1, o, (int)(strlen(kv) + 1));
    }
    *o = 0;
    if (cur) FreeEnvironmentStringsW(cur);
    return b;
}
// a child's process handle -> its job (a small table: gamebuild runs at most jobs + generators children at once)
#define GBOS_MAXCH 256
static struct { HANDLE proc, job; } g_ch[GBOS_MAXCH];
static HANDLE job_of(GbosProc p, bool drop) {
    for (int i = 0; i < GBOS_MAXCH; i++)
        if (g_ch[i].proc == (HANDLE)p) {
            HANDLE j = g_ch[i].job;
            if (drop) g_ch[i].proc = g_ch[i].job = NULL;
            return j;
        }
    return NULL;
}
static HANDLE start(char *const *argv, HANDLE out, HANDLE err, const char *const *env, HANDLE *job) {
    static char cmd[GBOS_MAXW], a0[GBOS_MAXW];
    cmd[0] = 0;
    snprintf(a0, sizeof a0, "%s", argv[0]);
    for (char *c = a0; *c; c++) if (*c == '/') *c = '\\';  // (CreateProcess finds the program by a '\' path only)
    append_arg(cmd, sizeof cmd, a0);
    for (int i = 1; argv[i]; i++) append_arg(cmd, sizeof cmd, argv[i]);
    wchar_t *wcmd = wide(cmd), *envb = env_block(env);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &(SECURITY_ATTRIBUTES){sizeof(SECURITY_ATTRIBUTES), NULL, TRUE},
                             OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = nul, .hStdOutput = out, .hStdError = err};
    PROCESS_INFORMATION pi;
    BOOL ok = wcmd && CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                                     CREATE_NO_WINDOW | CREATE_SUSPENDED | (envb ? CREATE_UNICODE_ENVIRONMENT : 0), envb, NULL, &si, &pi);
    free(wcmd), free(envb);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) return NULL;
    *job = CreateJobObjectW(NULL, NULL);
    if (*job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {0};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(*job, JobObjectExtendedLimitInformation, &li, sizeof li);
        AssignProcessToJobObject(*job, pi.hProcess);
    }
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
GbosProc gbos_spawn(const char *self, char *const *argv, const char *log, const char *const *env) {
    (void)self;
    wchar_t *wl = wide(log);
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE lh = wl ? CreateFileW(wl, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL)
                   : INVALID_HANDLE_VALUE;
    free(wl);
    if (lh == INVALID_HANDLE_VALUE) return 0;
    HANDLE job = NULL, p = start(argv, lh, lh, env, &job);
    CloseHandle(lh);
    if (!p) { if (job) CloseHandle(job); return 0; }
    for (int i = 0; i < GBOS_MAXCH; i++)
        if (!g_ch[i].proc) { g_ch[i].proc = p, g_ch[i].job = job; job = NULL; break; }
    if (job) CloseHandle(job);  // (table full: the child stays without a job of its own; stop ends only it)
    return (GbosProc)p;
}
int gbos_poll(GbosProc p) {
    DWORD w = WaitForSingleObject((HANDLE)p, 0);
    if (w == WAIT_TIMEOUT) return -1;
    DWORD code = 255;
    if (w == WAIT_OBJECT_0) GetExitCodeProcess((HANDLE)p, &code);
    HANDLE j = job_of(p, true);
    if (j) CloseHandle(j);  // (KILL_ON_JOB_CLOSE: anything the child left behind goes with it)
    CloseHandle((HANDLE)p);
    return code > 255 ? 255 : (int)code;  // (a crash's NTSTATUS, e.g. 0xC0000005: 255)
}
void gbos_stop(GbosProc p, bool hard) {
    (void)hard;  // (no TERM on Windows: a stop ends the child's whole job at once)
    HANDLE j = job_of(p, false);
    if (j) TerminateJobObject(j, 130);
    else TerminateProcess((HANDLE)p, 130);
}
void gbos_reap(GbosProc p) {
    WaitForSingleObject((HANDLE)p, INFINITE);
    gbos_poll(p);
}
void gbos_capture(char *const *argv, char *out, size_t n) {
    out[0] = 0;
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    HANDLE job = NULL, p = start(argv, wr, nul, NULL, &job);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    size_t got = 0;
    DWORD k;
    while (p && got < n - 1 && ReadFile(rd, out + got, (DWORD)(n - 1 - got), &k, NULL) && k > 0) got += k;
    out[got] = 0;
    CloseHandle(rd);
    if (p) { WaitForSingleObject(p, INFINITE); CloseHandle(p); }
    if (job) CloseHandle(job);
}
// the zip with Windows' own tar.exe (System32, Windows 10 1803+)
void gbos_unpack_argv(const char *archive, const char *dir, char **argv, int max) {
    static char tar[MAX_PATH * 4];
    wchar_t sys[MAX_PATH];
    UINT k = GetSystemDirectoryW(sys, MAX_PATH);
    if (k && k < MAX_PATH) { narrow(sys, tar, sizeof tar - 16); strcat(tar, "/tar.exe"); }
    else snprintf(tar, sizeof tar, "tar.exe");
    const char *a[] = {tar, "-xf", archive, "-C", dir, NULL};
    int i = 0;
    for (; a[i] && i < max - 1; i++) argv[i] = (char *)a[i];
    argv[i] = NULL;
}
