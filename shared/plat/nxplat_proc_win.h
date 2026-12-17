// shared/plat/nxplat_proc_win.h: nxplat_proc.h on Windows (was sys-host plat/windows.c). SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY
#define PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY 0x00020007
#endif
#ifndef PROCESS_CREATION_MITIGATION_POLICY_CONTROL_FLOW_GUARD_ALWAYS_OFF
#define PROCESS_CREATION_MITIGATION_POLICY_CONTROL_FLOW_GUARD_ALWAYS_OFF (0x00000002ull << 40)
#endif
NXPLAT_FN int nxplat_pid(void) { return (int)GetCurrentProcessId(); }
#ifndef _CRT_RAND_S
int __cdecl rand_s(unsigned int *v);   // (stdlib.h declares it only with _CRT_RAND_S)
#endif
NXPLAT_FN int nxplat_random(void *p, size_t n) {
    unsigned char *b = (unsigned char *)p;
    for (size_t i = 0; i < n; i += sizeof(unsigned)) {
        unsigned v;
        if (rand_s(&v)) return -1;
        memcpy(b + i, &v, n - i < sizeof v ? n - i : sizeof v);
    }
    return 0;
}
NXPLAT_FN bool nxplat_self_exe(char *buf, size_t size) {
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)size);
    return n > 0 && n < size;
}
NXPLAT_FN char **nxplat_self_argv(void) {
    static char *argv[256];
    static char buf[32768];
    int n = 0;
    wchar_t **w = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!w) return NULL;
    size_t at = 0;
    int k = 0;
    for (int i = 0; i < n && k < 255; i++) {
        int l = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, buf + at, (int)(sizeof buf - at), NULL, NULL);
        if (l <= 0) break;
        argv[k++] = buf + at, at += (size_t)l;
    }
    argv[k] = NULL;
    LocalFree(w);
    return argv;
}
// Quote one argument the way CommandLineToArgvW / the CRT parse it back.
NXPLAT_FN void nxplat__append_arg(char *out, size_t cap, const char *a) {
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
// No exec() on Windows: start the new process with the same console / standard handles and stand in for it until it
// ends (its exit code becomes ours). A job object takes it down with this process: whoever started us (a script's
// kill, a closed console) stops the game, not just this stand-in.
NXPLAT_FN void nxplat_exec(char *const argv[]) {
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    BOOL ok;
    fflush(stdout);
    fflush(stderr);
    if (!argv) {
        ok = CreateProcessW(NULL, GetCommandLineW(), NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi);
    } else {
        static char cmd[32768];
        cmd[0] = 0;
        for (int i = 0; argv[i]; i++) nxplat__append_arg(cmd, sizeof cmd, argv[i]);
        static wchar_t wcmd[32768];
        MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, 32768);
        ok = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &si, &pi);
    }
    if (!ok) return;
    HANDLE job = CreateJobObjectW(NULL, NULL);  // (kept open until we exit: closing it kills the job's processes)
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE};
    if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li))
        AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    ExitProcess(code);
}
// Every child in one job that ends with this process (a compiler's own children too: no leftovers on quit).
NXPLAT_FN NxplatProc nxplat_spawn(const char *const argv[], const NxplatSpawn *o) {
    static __thread char cmd[32768];
    cmd[0] = 0;
    for (int i = 0; argv[i]; i++) nxplat__append_arg(cmd, sizeof cmd, argv[i]);
    static __thread wchar_t wcmd[32768], wlog[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, 32768);
    MultiByteToWideChar(CP_UTF8, 0, o->log_path ? o->log_path : "NUL", -1, wlog, MAX_PATH);
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
    HANDLE log = o->inherit_out ? GetStdHandle(STD_OUTPUT_HANDLE) : CreateFileW(wlog, o->append_log ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             o->append_log ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (log == INVALID_HANDLE_VALUE) return 0;
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = NULL, .hStdOutput = log,
                       .hStdError = o->inherit_out || o->keep_stderr ? GetStdHandle(STD_ERROR_HANDLE) : log};
    PROCESS_INFORMATION pi;
    // CreateProcess doesn't resolve relative paths written with '/': pass the program as a full path
    static __thread wchar_t wprog[MAX_PATH], wfull[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[0], -1, wprog, MAX_PATH);
    for (wchar_t *p = wprog; *p; p++) if (*p == L'/') *p = L'\\';
    const wchar_t *app = GetFullPathNameW(wprog, MAX_PATH, wfull, NULL) ? wfull : NULL;
    if (app && GetFileAttributesW(wfull) == INVALID_FILE_ATTRIBUTES && wcslen(wfull) + 5 < MAX_PATH) wcscat(wfull, L".exe");  // (a program named without .exe)
    BOOL ok = FALSE;
    if (o->no_cfg) {
        unsigned long *no_cfg = o->no_cfg;
        *no_cfg = ERROR_NOT_SUPPORTED;
        STARTUPINFOEXW six = {.StartupInfo = si};
        six.StartupInfo.cb = sizeof six;
        DWORD64 policy[2] = {PROCESS_CREATION_MITIGATION_POLICY_CONTROL_FLOW_GUARD_ALWAYS_OFF, 0};
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(NULL, 1, 0, &size);
        six.lpAttributeList = size ? (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(size) : NULL;
        if (!six.lpAttributeList || !InitializeProcThreadAttributeList(six.lpAttributeList, 1, 0, &size)) {
            *no_cfg = six.lpAttributeList ? GetLastError() : ERROR_NOT_ENOUGH_MEMORY;
            free(six.lpAttributeList);
            six.lpAttributeList = NULL;
        } else if (!UpdateProcThreadAttribute(six.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, policy, sizeof policy,
                                              NULL, NULL)) {
            *no_cfg = GetLastError();
        } else {
            ok = CreateProcessW(app, wcmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, NULL,
                                NULL, &six.StartupInfo, &pi);
            *no_cfg = ok ? 0 : GetLastError();  // (older Windows: ERROR_INVALID_PARAMETER; or a policy refuses it)
        }
        if (six.lpAttributeList) {
            DeleteProcThreadAttributeList(six.lpAttributeList);
            free(six.lpAttributeList);
        }
    }
    if (!ok) ok = CreateProcessW(app, wcmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &pi);
    if (!ok) fprintf(stderr, "[plat] could not start %s (error %lu)\n", argv[0], GetLastError());
    if (!o->inherit_out) CloseHandle(log);
    if (!ok) return 0;
    static HANDLE job;
    if (!job && (job = CreateJobObjectW(NULL, NULL))) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {0};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return (NxplatProc)pi.hProcess;
}
NXPLAT_FN int nxplat_proc_wait(NxplatProc p, bool block, NxplatExit *e) {
    HANDLE h = (HANDLE)p;
    DWORD w = WaitForSingleObject(h, block ? INFINITE : 0);
    if (w == WAIT_TIMEOUT) return 0;
    if (w != WAIT_OBJECT_0) return -1;
    DWORD code = 255;
    GetExitCodeProcess(h, &code);
    CloseHandle(h);
    if (e) e->signal = 0, e->code = code > 255 ? 255 : (int)code;  // (a crash's NTSTATUS, e.g. 0xC0000409: 255)
    return 1;
}
NXPLAT_FN void nxplat_proc_stop(NxplatProc p, bool hard) { (void)hard; TerminateProcess((HANDLE)p, 255); }
// The progress pipe: one inbound byte-mode instance, not inherited; the child connects by opening the name (CreateFile),
// so no ConnectNamedPipe is needed. Until it connects, PeekNamedPipe fails with "listening" (a wait times out); after
// its last handle closes, "broken" (the pipe reads as ended).
NXPLAT_FN intptr_t nxplat_pipe_named(const char *dir, char *name, size_t n) {
    (void)dir;
    static LONG seq;
    snprintf(name, n, "\\\\.\\pipe\\nxglue-%lu-%ld", (unsigned long)GetCurrentProcessId(), (long)InterlockedIncrement(&seq));
    HANDLE h = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                1, 0, 65536, 0, NULL);
    return h == INVALID_HANDLE_VALUE ? -1 : (intptr_t)h;
}
NXPLAT_FN void nxplat_pipe_unname(const char *name) { (void)name; }  // (a pipe name goes with its last handle)
NXPLAT_FN int nxplat_pipe_wait(intptr_t fd, int timeout_ms) {
    HANDLE h = (HANDLE)fd;
    DWORD t0 = GetTickCount();
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
            if (avail) return 1;
        } else {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE) return 1;                                  // (ended: the read returns 0)
            if (e != ERROR_PIPE_LISTENING && e != ERROR_BAD_PIPE) return -1;     // (listening: the child is not there yet)
        }
        if ((int)(GetTickCount() - t0) >= timeout_ms) return 0;
        Sleep(10);
    }
}
NXPLAT_FN long nxplat_pipe_read(intptr_t fd, void *buf, size_t n) {
    DWORD got = 0;
    if (ReadFile((HANDLE)fd, buf, (DWORD)n, &got, NULL)) return (long)got;
    return GetLastError() == ERROR_BROKEN_PIPE ? 0 : -1;
}
NXPLAT_FN void nxplat_pipe_close(intptr_t fd) { if (fd != -1 && fd) CloseHandle((HANDLE)fd); }
