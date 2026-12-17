// shared/plat/nxplat_thread_posix.h: nxplat_thread.h on Linux, Android, macOS. SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <sys/resource.h>
#include <unistd.h>
#if NXPLAT_LINUX || NXPLAT_ANDROID
#include <sys/syscall.h>
NXPLAT_FN uint64_t nxplat_tid(void) { return (uint64_t)gettid(); }
// (sched_setaffinity on the caller's tid = pthread_setaffinity_np(pthread_self()); bionic has only the former)
NXPLAT_FN int nxplat__aff(int set, NxplatCpuSet *s, pid_t who) {
    cpu_set_t c;
    CPU_ZERO(&c);
    if (set) {
        for (int i = 0; i < NXPLAT_CPUS && i < CPU_SETSIZE; i++) if (nxplat_cpuset_isset(s, i)) CPU_SET(i, &c);
        return sched_setaffinity(who, sizeof c, &c) == 0 ? 0 : -1;
    }
    if (sched_getaffinity(who, sizeof c, &c) != 0) return -1;
    nxplat_cpuset_zero(s);
    for (int i = 0; i < NXPLAT_CPUS && i < CPU_SETSIZE; i++) if (CPU_ISSET(i, &c)) nxplat_cpuset_set(s, i);
    return 0;
}
NXPLAT_FN int nxplat_thread_affinity_set(const NxplatCpuSet *s) { return nxplat__aff(1, (NxplatCpuSet *)s, (pid_t)gettid()); }
NXPLAT_FN int nxplat_thread_affinity_get(NxplatCpuSet *s) { return nxplat__aff(0, s, (pid_t)gettid()); }
NXPLAT_FN int nxplat_process_affinity(NxplatCpuSet *s) { return nxplat__aff(0, s, 0); }
NXPLAT_FN void nxplat_thread_name(const char *name) {
    char n[16];
    snprintf(n, sizeof n, "%s", name ? name : "");
    pthread_setname_np(pthread_self(), n);
}
NXPLAT_FN int nxplat_thread_nice(int nice) { return setpriority(PRIO_PROCESS, (id_t)gettid(), nice); }  // (per thread on Linux)
NXPLAT_FN void nxplat__name_pthread(void *t, size_t size, const char *name) {
    char n[16];
    snprintf(n, sizeof n, "%s", name ? name : "");
    if (size == sizeof(pthread_t)) pthread_setname_np(*(pthread_t *)t, n);
}
#else  // macOS
NXPLAT_FN uint64_t nxplat_tid(void) { uint64_t t = 0; pthread_threadid_np(NULL, &t); return t; }
NXPLAT_FN int nxplat_thread_affinity_set(const NxplatCpuSet *s) { (void)s; return NXPLAT_ENOTSUP; }
NXPLAT_FN int nxplat_thread_affinity_get(NxplatCpuSet *s) { (void)s; return NXPLAT_ENOTSUP; }
NXPLAT_FN int nxplat_process_affinity(NxplatCpuSet *s) { (void)s; return NXPLAT_ENOTSUP; }
NXPLAT_FN void nxplat_thread_name(const char *name) { pthread_setname_np(name ? name : ""); }
NXPLAT_FN int nxplat_thread_nice(int nice) { (void)nice; return NXPLAT_ENOTSUP; }
NXPLAT_FN void nxplat__name_pthread(void *t, size_t size, const char *name) { (void)t, (void)size, (void)name; }
#endif
NXPLAT_FN int nxplat_cpu_count(void) {
    long c = sysconf(_SC_NPROCESSORS_ONLN);
    return c > 0 ? (int)c : 1;
}
NXPLAT_FN int nxplat_thread_fifo(int prio) {
    struct sched_param sp = {.sched_priority = prio};
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) == 0 ? 0 : -1;
}
