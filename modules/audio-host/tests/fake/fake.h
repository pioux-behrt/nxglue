// tests/fake/fake.h: test doubles for audio-host (no game, no device). SPDX-License-Identifier: MIT
//   FakeHost   an AudiohostHost over a guest memory arena, an event table, log capture and a setting table
//   FakeClock  an AudiohostClock on virtual time: fake_clock_advance fires timers in deadline order (ties: start order)
#ifndef AUDIOHOST_FAKE_H
#define AUDIOHOST_FAKE_H
#include <stdint.h>
#include "audiohost.h"

#define FAKE_MAX_EVENTS 64
#define FAKE_LOG_LINES 512
#define FAKE_MAX_SETTINGS 16
typedef struct FakeHost {
    AudiohostHost host;                  // host.ctx = this
    uint8_t *arena;
    uint64_t arena_base, arena_size, arena_used;
    uint32_t nevents, event_signals[FAKE_MAX_EVENTS + 1];
    char log[FAKE_LOG_LINES][256];
    int nlog;
    uint64_t os_writes;
    char last_thread_name[32];
    const char *set_name[FAKE_MAX_SETTINGS], *set_value[FAKE_MAX_SETTINGS];
    int nset;                            // > 0: the host has a setting hook answering only these
} FakeHost;
void fake_host_init(FakeHost *f, uint64_t arena_size);
void fake_host_free(FakeHost *f);
void *fake_guest_alloc(FakeHost *f, uint64_t size, uint64_t *guest_addr);
void fake_set(FakeHost *f, const char *name, const char *value);   // turns the setting hook on
int fake_log_count(const FakeHost *f, const char *needle);

#define FAKE_MAX_TIMERS 16
typedef struct FakeClock {
    AudiohostClock clock;                // clock.ctx = this
    uint64_t now_ns;
    int64_t wall_base_s;
    struct { int used; uint64_t period, next, seq; void (*fn)(void *); void *user; char name[16]; uint64_t fires; } t[FAKE_MAX_TIMERS];
    uint64_t seq;
} FakeClock;
void fake_clock_init(FakeClock *c, uint64_t start_ns, int64_t wall_base_s);
void fake_clock_advance(FakeClock *c, uint64_t ns);

// an instance on the fake host, with the given output and clock (NULL = null output, POSIX clock). Its producers'
// real-time request goes to fake_thread_rt (the fake clock ticks on the test's own thread, whose policy stays as it is):
// it answers fake_rt_result / fake_rt_err and counts the calls.
AudiohostInstance *fake_instance(FakeHost *f, AudiohostOut *out, const AudiohostClock *clock, const char *prefix);
extern int fake_rt_result, fake_rt_err, fake_rt_calls, fake_rt_drops;
extern uint64_t fake_rt_period;
int fake_thread_rt(uint64_t period_ns, int *err);
void fake_thread_rt_drop(void);
#endif
