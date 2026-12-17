// shared/plat/nxplat_time_win.h: nxplat_time.h on Windows (was sys-host plat/windows.c). SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif
NXPLAT_FN uint64_t nxplat_now_ns(void) {
    static LARGE_INTEGER qpf;
    if (!qpf.QuadPart) QueryPerformanceFrequency(&qpf);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)((unsigned __int128)t.QuadPart * 1000000000u / (uint64_t)qpf.QuadPart);
}
NXPLAT_FN uint64_t nxplat_wall_ns(void) {  // (FILETIME: 100 ns since 1601)
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (t - 116444736000000000ull) * 100u;
}
NXPLAT_FN uint64_t nxplat_thread_cpu_ns(void) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) return 0;
    return ((((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime)) * 100u;
}
// a high-resolution waitable timer per thread (Windows 10 1803+; else a plain one, at least a timer tick)
NXPLAT_FN HANDLE nxplat__sleep_timer(void) {
    static __thread HANDLE timer;
    if (!timer) {
        timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
    }
    return timer;
}
// until t: asleep on the timer, the last 0.2 ms spun (timer slack; frame pacing wants the deadline itself)
NXPLAT_FN void nxplat_sleep_until_ns(uint64_t t) {
    HANDLE timer = nxplat__sleep_timer();
    for (;;) {
        uint64_t now = nxplat_now_ns();
        if (now >= t) return;
        uint64_t left = t - now;
        if (left < 200000) { YieldProcessor(); continue; }
        LARGE_INTEGER due = {.QuadPart = -(LONGLONG)((left - 100000) / 100)};  // relative, 100 ns units
        if (!timer || !SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) { Sleep(1); continue; }
        WaitForSingleObject(timer, INFINITE);
    }
}
// at least ns, asleep the whole time (never spins: short polling back-offs of 10-200 us must cost no CPU;
// winpthreads' nanosleep is Sleep(ms) and would round them to nothing)
NXPLAT_FN void nxplat_sleep_ns(uint64_t ns) {
    HANDLE timer = nxplat__sleep_timer();
    LARGE_INTEGER due = {.QuadPart = -(LONGLONG)((ns + 99) / 100)};
    if (!due.QuadPart) due.QuadPart = -1;
    if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
    else Sleep((DWORD)((ns + 999999) / 1000000));
}
NXPLAT_FN void nxplat_yield(void) { SwitchToThread(); }
