// src/front/rt.c: real-time scheduling for the library's two producer threads, the audren timer (one frame per
// sample_count / sample_rate, 5 ms at 240 / 48000) and the audout timer (1 ms). SPDX-License-Identifier: MIT
//
// Under ordinary time-sharing a timer thread that wakes for a short burst every 5 ms waits behind the guest's threads
// when they load every core (the boards' A55 / A76 clusters); the device queue then runs dry and the player hears a
// gap. A producer asks for real time once, on its first tick, on its own thread:
//   - Linux: SCHED_FIFO priority 1 (the lowest real-time priority: above every time-sharing thread, below anything
//     else real-time, such as the sound server's own threads). Granted to root or CAP_SYS_NICE, or within
//     RLIMIT_RTPRIO (limits.conf). Refused, the thread asks for nice -10 instead (granted within RLIMIT_NICE), else it
//     stays as it was. SCHED_RESET_ON_FORK: a process started from the producer begins at the normal policy; a thread
//     started there with pthread_create's default (inherit) attribute keeps SCHED_FIFO 1 under glibc (VERIFIED on
//     ROCKNIX, t_rt). The only such thread is the device back end's, when a library output stream reopens on the
//     producer (the back end raises that thread itself anyway). Where the kernel's real-time throttling is on
//     (sched_rt_runtime_us below the period) it bounds a runaway thread; the overrun rule below covers the rest.
//   - macOS: a preemptible time-constraint policy for the period (granted to every process).
//   - elsewhere: nothing (reported as refused).
// A refusal never stops the audio: the producer keeps its pacing at normal priority. The policy ends with the timer
// thread (each timer owns its thread, joined at timer_stop), so there is nothing to restore at teardown. A producer
// whose ticks keep running a whole period or more (it cannot keep up: a slow core, a huge voice count) goes back to the
// normal policy, so it never holds a core from the guest's threads (Batocera runs with sched_rt_runtime_us equal to the
// period, which turns the kernel's own throttling off).
// NXGLUE_AUDIO_RT=0 turns the request off (A/B runs, or a system where real time is unwanted).
// The idea follows seedds/nxnative 2edad18 (MIT, "give the audio producer a real-time deadline"); this is our own code.
#define _GNU_SOURCE 1
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#endif
#include "front_internal.h"

int audiohost__thread_rt(uint64_t period_ns, int *err) {
    *err = 0;
#if defined(__linux__)
    (void)period_ns;
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = 1;
    id_t tid = (id_t)syscall(SYS_gettid);
    if (sched_setscheduler((pid_t)tid, SCHED_FIFO | SCHED_RESET_ON_FORK, &sp) == 0) return AUDIOHOST_RT_FIFO;   // (per thread)
    *err = errno;
    errno = 0;
    int cur = getpriority(PRIO_PROCESS, tid);   // (per thread on Linux)
    if (errno == 0 && cur <= -10) return AUDIOHOST_RT_NICE;   // (already that high: keep it, never lower it)
    if (setpriority(PRIO_PROCESS, tid, -10) == 0) return AUDIOHOST_RT_NICE;
    return AUDIOHOST_RT_NONE;
#elif defined(__APPLE__)
    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) != KERN_SUCCESS || !tb.numer) { *err = ENOSYS; return AUDIOHOST_RT_NONE; }
    uint64_t period = period_ns * tb.denom / tb.numer;
    thread_time_constraint_policy_data_t pol;
    pol.period = (uint32_t)period;
    pol.computation = (uint32_t)(period / 4);
    pol.constraint = (uint32_t)(period / 2);
    pol.preemptible = 1;
    kern_return_t k = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                                        (thread_policy_t)&pol, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (k == KERN_SUCCESS) return AUDIOHOST_RT_FIFO;
    *err = EPERM;
    return AUDIOHOST_RT_NONE;
#else
    (void)period_ns;
    *err = ENOSYS;
    return AUDIOHOST_RT_NONE;
#endif
}

void audiohost__thread_rt_drop(void) {
#if defined(__linux__)
    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
#elif defined(__APPLE__)
    thread_standard_policy_data_t pol = {0};
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_STANDARD_POLICY, (thread_policy_t)&pol,
                      THREAD_STANDARD_POLICY_COUNT);
#endif
}

// The producer's request, on its own thread (its first tick). Each outcome is logged once per instance.
void audiohost__producer_rt(AudiohostInstance *inst, ProducerRt *p, const char *who, uint64_t period_ns) {
    int err = 0;
    int got = inst->thread_rt ? inst->thread_rt(period_ns, &err) : AUDIOHOST_RT_NONE;
    p->on = got == AUDIOHOST_RT_FIFO, p->over = 0;
    int bit = 1 << got;
    if (atomic_fetch_or(&inst->rt_logged, bit) & bit) return;
    double ms = (double)period_ns / 1e6;
    if (got == AUDIOHOST_RT_FIFO)
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audio] %s thread: real-time scheduling on (period %.2f ms)", who, ms);
    else if (got == AUDIOHOST_RT_NICE)
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audio] %s thread: real time refused (%s); raised priority (nice -10) instead",
                       who, strerror(err));
    else
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audio] %s thread: real time refused (%s); normal priority (the audio keeps "
                       "playing; real time needs CAP_SYS_NICE or an RLIMIT_RTPRIO grant)", who, strerror(err));
}

// After each tick of a producer that has real time: AUDIOHOST_RT_OVER ticks in a row of a period or more = drop it.
void audiohost__producer_rt_tick(AudiohostInstance *inst, ProducerRt *p, const char *who, uint64_t busy_ns, uint64_t period_ns) {
    if (!p->on) return;
    p->over = busy_ns >= period_ns ? p->over + 1 : 0;
    if (p->over < AUDIOHOST_RT_OVER) return;
    p->on = 0;
    if (inst->thread_rt_drop) inst->thread_rt_drop();
    audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audio] %s thread: %u ticks in a row ran a whole period (%.2f ms) or more; "
                   "real time dropped, normal priority from here", who, (unsigned)AUDIOHOST_RT_OVER, (double)period_ns / 1e6);
}
