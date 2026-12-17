// shared/plat/nxplat_time.h: clocks and sleeps (nxplat.h). SPDX-License-Identifier: MIT
#pragma once
#include "nxplat.h"
NXPLAT_FN uint64_t nxplat_now_ns(void);                 // monotonic
NXPLAT_FN uint64_t nxplat_wall_ns(void);                // wall clock (Unix epoch)
NXPLAT_FN uint64_t nxplat_thread_cpu_ns(void);          // CPU time of the calling thread
NXPLAT_FN void nxplat_sleep_ns(uint64_t ns);            // relative; restarts after a signal
NXPLAT_FN void nxplat_sleep_until_ns(uint64_t t);       // absolute, on nxplat_now_ns's clock; restarts after a signal
NXPLAT_FN void nxplat_yield(void);
#if NXPLAT_WIN
#include "nxplat_time_win.h"
#else
#include "nxplat_time_posix.h"
#endif
