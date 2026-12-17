// shared/plat/nxplat_thread.h: thread identity, names, cores, priority (nxplat.h). SPDX-License-Identifier: MIT
#pragma once
#include "nxplat.h"
#if defined(__linux__) && !defined(_GNU_SOURCE)
#error "nxplat_thread.h: define _GNU_SOURCE before the file's first include"
#endif
#define NXPLAT_CPUS 1024
typedef struct { uint64_t bits[NXPLAT_CPUS / 64]; } NxplatCpuSet;
NXPLAT_FN void nxplat_cpuset_zero(NxplatCpuSet *s) { for (int i = 0; i < NXPLAT_CPUS / 64; i++) s->bits[i] = 0; }
NXPLAT_FN void nxplat_cpuset_set(NxplatCpuSet *s, int c) { if (c >= 0 && c < NXPLAT_CPUS) s->bits[c / 64] |= 1ull << (c % 64); }
NXPLAT_FN bool nxplat_cpuset_isset(const NxplatCpuSet *s, int c) { return c >= 0 && c < NXPLAT_CPUS && (s->bits[c / 64] >> (c % 64) & 1); }
NXPLAT_FN void nxplat_cpuset_and(NxplatCpuSet *d, const NxplatCpuSet *a, const NxplatCpuSet *b) {
    for (int i = 0; i < NXPLAT_CPUS / 64; i++) d->bits[i] = a->bits[i] & b->bits[i];
}
NXPLAT_FN int nxplat_cpuset_count(const NxplatCpuSet *s) {
    int n = 0;
    for (int i = 0; i < NXPLAT_CPUS / 64; i++) n += __builtin_popcountll(s->bits[i]);
    return n;
}
NXPLAT_FN uint64_t nxplat_tid(void);                                // the OS thread id of the caller
NXPLAT_FN void nxplat_thread_name(const char *name);                // the caller's name (Linux: cut to 15 bytes)
// another thread's name, by its pthread (Linux; elsewhere a thread names itself: no-op)
#define nxplat_thread_name_pthread(t, name) nxplat__name_pthread((void *)&(t), sizeof(t), (name))
NXPLAT_FN int nxplat_thread_affinity_set(const NxplatCpuSet *s);    // the caller's cores; 0 ok
NXPLAT_FN int nxplat_thread_affinity_get(NxplatCpuSet *s);          // the caller's cores; 0 ok
NXPLAT_FN int nxplat_process_affinity(NxplatCpuSet *s);             // the cores the process may use; 0 ok
NXPLAT_FN int nxplat_cpu_count(void);                               // online cores (>= 1)
NXPLAT_FN int nxplat_thread_nice(int nice);                         // the caller only; 0 ok (fails quietly without rights)
NXPLAT_FN int nxplat_thread_fifo(int prio);                         // real-time class for the caller; 0 ok
#if NXPLAT_WIN
#include "nxplat_thread_win.h"
#else
#include "nxplat_thread_posix.h"
#endif
