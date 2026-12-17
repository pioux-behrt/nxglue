// shared/plat/nxplat_thread_win.h: nxplat_thread.h on Windows. SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <stdio.h>
#if defined(__MINGW32__)
#include <pthread.h>   // (winpthreads keeps its own name table: what pthread_getname_np reads)
#endif
NXPLAT_FN uint64_t nxplat_tid(void) { return GetCurrentThreadId(); }
// (SetThreadDescription: Windows 10 1607+, looked up so older kernels just skip names)
NXPLAT_FN void nxplat_thread_name(const char *name) {
#if defined(__MINGW32__)
    pthread_setname_np(pthread_self(), name ? name : "");
#endif
    typedef HRESULT(WINAPI * SetDesc)(HANDLE, PCWSTR);
    static SetDesc fn;
    static int looked;
    if (!looked) {
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        if (k) *(FARPROC *)&fn = GetProcAddress(k, "SetThreadDescription");
        looked = 1;
    }
    if (!fn) return;
    wchar_t w[64];
    MultiByteToWideChar(CP_UTF8, 0, name ? name : "", -1, w, 64);
    w[63] = 0;
    fn(GetCurrentThread(), w);
}
// (processor group 0 only: up to 64 cores, enough for every supported machine)
NXPLAT_FN int nxplat_thread_affinity_set(const NxplatCpuSet *s) {
    return s->bits[0] && SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)s->bits[0]) ? 0 : -1;
}
NXPLAT_FN int nxplat_process_affinity(NxplatCpuSet *s) {
    DWORD_PTR p, sys;
    nxplat_cpuset_zero(s);
    if (!GetProcessAffinityMask(GetCurrentProcess(), &p, &sys)) return -1;
    s->bits[0] = p;
    return 0;
}
NXPLAT_FN int nxplat_thread_affinity_get(NxplatCpuSet *s) {  // (Windows has no getter: set and put back)
    DWORD_PTR p, sys;
    nxplat_cpuset_zero(s);
    if (!GetProcessAffinityMask(GetCurrentProcess(), &p, &sys)) return -1;
    DWORD_PTR old = SetThreadAffinityMask(GetCurrentThread(), p);
    if (!old) return -1;
    SetThreadAffinityMask(GetCurrentThread(), old);
    s->bits[0] = old;
    return 0;
}
NXPLAT_FN void nxplat__name_pthread(void *t, size_t size, const char *name) {
#if defined(__MINGW32__)
    if (size == sizeof(pthread_t)) pthread_setname_np(*(pthread_t *)t, name ? name : "");
#else
    (void)t, (void)size, (void)name;
#endif
}
NXPLAT_FN int nxplat_cpu_count(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? (int)si.dwNumberOfProcessors : 1;
}
NXPLAT_FN int nxplat_thread_nice(int nice) {
    int p = nice <= -10 ? THREAD_PRIORITY_HIGHEST : nice < 0 ? THREAD_PRIORITY_ABOVE_NORMAL : nice == 0 ? THREAD_PRIORITY_NORMAL
          : nice < 10 ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_LOWEST;
    return SetThreadPriority(GetCurrentThread(), p) ? 0 : -1;
}
NXPLAT_FN int nxplat_thread_fifo(int prio) { (void)prio; return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) ? 0 : -1; }
