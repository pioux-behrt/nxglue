// tests/unit/t_rt.c: the producers' real-time request (CONTRACTS 3, r4): asked once per producer thread with its
// period, each outcome logged once, a refusal changes no PCM, AUDIO_RT=0 and lockstep do not ask, and the real call
// (on a thread of its own) answers one of the three outcomes; a producer that cannot keep up drops real time. SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"
#include <pthread.h>
#include <sched.h>
#include "front_internal.h"

#define REVW(n) (0x00564552u | (uint32_t)('0' + (n)) << 24)

static int req(AudiohostInstance *inst, uint32_t obj, AudiohostReq *q, AudiohostResp *r) {
    q->size = sizeof *q;
    memset(r, 0, sizeof *r);
    r->size = sizeof *r;
    return audiohost_object_request(inst, obj, q, r);
}
static uint32_t open_renderer(AudiohostInstance *inst, uint32_t samples) {
    uint32_t svc = audiohost_service_open(inst, "audren:u");
    uint32_t p[0x40 / 4] = { 0 };
    p[0] = 48000, p[1] = samples, p[2] = 2, p[5] = 1, p[12] = REVW(8);
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 0, q.data = (const uint8_t *)p, q.data_size = sizeof p;
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_OK);
    return r.nobjects ? r.objects[0] : 0;
}
static uint32_t open_audout(AudiohostInstance *inst) {
    uint32_t svc = audiohost_service_open(inst, "audout:u");
    uint8_t d[8] = { 0 };
    uint32_t rate = 48000;
    uint16_t ch = 2;
    memcpy(d, &rate, 4), memcpy(d + 4, &ch, 2);
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 1, q.data = d, q.data_size = 8;
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_OK);
    return r.nobjects ? r.objects[0] : 0;
}
static void rt_reset(int result, int err) { fake_rt_result = result, fake_rt_err = err, fake_rt_calls = 0, fake_rt_period = 0; }

static void t_asked_once_per_producer(void) {
    rt_reset(AUDIOHOST_RT_FIFO, 0);
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    AudiohostInstance *inst = fake_instance(&f, NULL, &c.clock, NULL);
    CHECK(open_renderer(inst, 240));
    CHECK_EQ(fake_rt_calls, 0);                  // (on the timer's thread, at its first tick: not at open)
    fake_clock_advance(&c, 20 * 5000000ull);
    CHECK_EQ(fake_rt_calls, 1);                  // once, not every tick
    CHECK_EQ(fake_rt_period, 5000000);           // 240 / 48000
    CHECK_EQ(fake_log_count(&f, "[audio] audren thread: real-time scheduling on (period 5.00 ms)"), 1);
    CHECK(open_audout(inst));
    fake_clock_advance(&c, 5 * 1000000ull);
    CHECK_EQ(fake_rt_calls, 2);
    CHECK_EQ(fake_rt_period, 1000000);           // the audout timer: 1 ms
    CHECK_EQ(fake_log_count(&f, "real-time scheduling on"), 1);   // (one line per outcome and instance)
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// the same PCM with the request refused as with no request at all; one log line for two refused renderers
static uint64_t run_hash(int rt_setting, int result, int err, FakeHost *f) {
    rt_reset(result, err);
    fake_host_init(f, 1u << 20);
    if (!rt_setting) fake_set(f, "NXGLUE_AUDIO_RT", "0");
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    AudiohostOutHash h;
    audiohost_out_hash_init(&h);
    AudiohostInstance *inst = fake_instance(f, &h.out, &c.clock, NULL);
    CHECK(open_renderer(inst, 240));
    CHECK(open_renderer(inst, 240));
    fake_clock_advance(&c, 40 * 5000000ull);
    CHECK_EQ(h.frames, 2 * 40 * 240);
    audiohost_destroy(inst);
    return h.hash;
}
static void t_refused_plays_on(void) {
    FakeHost a, b;
    uint64_t off = run_hash(0, AUDIOHOST_RT_FIFO, 0, &a);
    CHECK_EQ(fake_rt_calls, 0);                  // AUDIO_RT=0: never asked
    CHECK_EQ(fake_log_count(&a, "[audio] audren thread"), 0);
    uint64_t refused = run_hash(1, AUDIOHOST_RT_NONE, EPERM, &b);
    CHECK_EQ(fake_rt_calls, 2);
    CHECK_EQ(refused, off);
    CHECK_EQ(fake_log_count(&b, "[audio] audren thread: real time refused"), 1);
    CHECK_EQ(fake_log_count(&b, "normal priority"), 1);
    fake_host_free(&a), fake_host_free(&b);
    FakeHost n;
    run_hash(1, AUDIOHOST_RT_NICE, EPERM, &n);
    CHECK_EQ(fake_log_count(&n, "raised priority (nice -10) instead"), 1);
    fake_host_free(&n);
}

static void t_lockstep_does_not_ask(void) {
    rt_reset(AUDIOHOST_RT_FIFO, 0);
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    fake_set(&f, "NXGLUE_DEBUG_TEST:audio_lockstep", "1");
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    AudiohostInstance *inst = fake_instance(&f, NULL, &c.clock, NULL);
    CHECK(open_renderer(inst, 240));
    fake_clock_advance(&c, 10 * 5000000ull);
    CHECK_EQ(fake_rt_calls, 0);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// a producer that keeps running a whole period drops real time (8 ticks in a row); one that keeps up keeps it
static uint64_t g_step, g_skew;
static uint64_t slow_mono(void *ctx) { return ((FakeClock *)ctx)->now_ns + (g_skew += g_step); }   // (each read: + step)
static int overrun_drops(uint64_t step_ns, FakeHost *f) {
    rt_reset(AUDIOHOST_RT_FIFO, 0);
    fake_rt_drops = 0, g_step = step_ns, g_skew = 0;
    fake_host_init(f, 1u << 20);
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    AudiohostClock slow = c.clock;
    slow.monotonic_ns = slow_mono;
    AudiohostInstance *inst = fake_instance(f, NULL, &slow, NULL);
    CHECK(open_renderer(inst, 240));
    fake_clock_advance(&c, 20 * 5000000ull);
    CHECK_EQ(fake_rt_calls, 1);
    int d = fake_rt_drops;
    audiohost_destroy(inst);
    return d;
}
static void t_overrun_drops_real_time(void) {
    FakeHost a, b;
    CHECK_EQ(overrun_drops(6000000, &a), 1);   // busy 6 ms per 5 ms tick: dropped once, after 8 ticks
    CHECK_EQ(fake_log_count(&a, "[audio] audren thread: 8 ticks in a row ran a whole period (5.00 ms) or more; real time dropped"), 1);
    CHECK_EQ(overrun_drops(1000000, &b), 0);   // busy 1 ms: kept
    CHECK_EQ(fake_log_count(&b, "real time dropped"), 0);
    fake_host_free(&a), fake_host_free(&b);
}

// the real request, on a thread of its own (the test's thread keeps its policy)
typedef struct { int got, err, policy, child, dropped; } RealRt;
static void *child_policy(void *arg) {
    struct sched_param sp;
    pthread_getschedparam(pthread_self(), (int *)arg, &sp);
    return NULL;
}
static void *real_rt(void *arg) {
    RealRt *x = (RealRt *)arg;
    x->got = audiohost__thread_rt(5000000, &x->err);
    struct sched_param sp;
    pthread_getschedparam(pthread_self(), &x->policy, &sp);
    pthread_t c;
    if (pthread_create(&c, NULL, child_policy, &x->child) == 0) pthread_join(c, NULL);
    audiohost__thread_rt_drop();
    pthread_getschedparam(pthread_self(), &x->dropped, &sp);
    return NULL;
}
static void t_real_call_answers(void) {
    RealRt x = { -1, 0, -1, -1, -1 };
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, real_rt, &x), 0);
    pthread_join(th, NULL);
    CHECK(x.got == AUDIOHOST_RT_NONE || x.got == AUDIOHOST_RT_NICE || x.got == AUDIOHOST_RT_FIFO);
#if defined(__linux__)
    if (x.got == AUDIOHOST_RT_FIFO) CHECK_EQ(x.policy, SCHED_FIFO | SCHED_RESET_ON_FORK);   // (the flag reads back with the policy)
    else CHECK(x.err != 0 && x.policy != SCHED_FIFO);
    CHECK_EQ(x.dropped, SCHED_OTHER);
    // (a process forked from the producer starts at SCHED_OTHER; a pthread_create child with the default inherit
    // attribute keeps the policy under glibc, which applies it again: reported, not checked; CONTRACTS 3)
    printf("# a thread started from the producer: policy 0x%x\n", (unsigned)x.child);
#endif
    printf("# real request here: %s (%s)\n", x.got == AUDIOHOST_RT_FIFO ? "real time" : x.got == AUDIOHOST_RT_NICE ? "nice -10" : "refused",
           x.err ? strerror(x.err) : "-");
    // a default instance points at the real call; AUDIO_RT unset = on
    FakeHost f;
    fake_host_init(&f, 1u << 16);
    AudiohostConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg, cfg.abi = NXGLUE_ABI, cfg.host = &f.host;
    AudiohostInstance *inst = NULL;
    CHECK_EQ(audiohost_create(&cfg, &inst), AUDIOHOST_OK);
    CHECK(inst->thread_rt == audiohost__thread_rt && inst->thread_rt_drop == audiohost__thread_rt_drop);
    CHECK_EQ(inst->rt, 1);
    audiohost_destroy(inst);
    fake_set(&f, "NXGLUE_AUDIO_RT", "0");
    CHECK_EQ(audiohost_create(&cfg, &inst), AUDIOHOST_OK);
    CHECK_EQ(inst->rt, 0);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_asked_once_per_producer, "CONTRACTS 3 producer threads (r4)"),
    TH_CASE(t_refused_plays_on, "CONTRACTS 3 producer threads (r4): refusal; 6 AUDIO_RT=0"),
    TH_CASE(t_lockstep_does_not_ask, "CONTRACTS 3 producer threads (r4): lockstep"),
    TH_CASE(t_overrun_drops_real_time, "CONTRACTS 3 producer threads (r4): overrun guard"),
    TH_CASE(t_real_call_answers, "CONTRACTS 3 producer threads (r4): the real request"),
};
TH_MAIN(cases)
