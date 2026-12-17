// Windows-only host facts the kernel asks (windows-android plan W3; the shared OS primitives move to shared/plat in
// P2). Elsewhere this file is empty. SPDX-License-Identifier: MIT
#include "internal.h"

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00   // (GetCurrentThreadStackLimits: Windows 8 and later; the floor is Windows 10 1903)
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// The calling thread's host stack reserve: [DeallocationStack, StackBase) of the stack it runs on now.
uint64_t nxrt_os_stack_reserve(void) {
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    return hi > lo ? (uint64_t)(hi - lo) : 0;
}

#else
typedef int nxrt_winos_unused;   // (an empty unit is not ISO C)
#endif
