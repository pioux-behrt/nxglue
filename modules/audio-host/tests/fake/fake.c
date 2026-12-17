// tests/fake/fake.c: see fake.h. SPDX-License-Identifier: MIT
#include "fake.h"
#include "front_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void h_log(void *ctx, int level, const char *msg) {
    FakeHost *f = (FakeHost *)ctx;
    (void)level;
    if (f->nlog < FAKE_LOG_LINES) snprintf(f->log[f->nlog++], sizeof f->log[0], "%s", msg);
}
static void *h_g2h(void *ctx, uint64_t ga, uint64_t size, int write) {
    FakeHost *f = (FakeHost *)ctx;
    (void)write;
    if (ga < f->arena_base || ga + size > f->arena_base + f->arena_size || ga + size < ga) return NULL;
    return f->arena + (ga - f->arena_base);
}
static void h_os_write(void *ctx, uint64_t ga, uint64_t size) { (void)ga, (void)size; ((FakeHost *)ctx)->os_writes++; }
static uint32_t h_event_create(void *ctx, uint32_t *readable) {
    FakeHost *f = (FakeHost *)ctx;
    if (f->nevents >= FAKE_MAX_EVENTS) return 0;
    uint32_t id = ++f->nevents;
    *readable = 0x1000 + id;
    return id;
}
static void h_event_signal(void *ctx, uint32_t id) {
    FakeHost *f = (FakeHost *)ctx;
    if (id && id <= FAKE_MAX_EVENTS) f->event_signals[id]++;
}
static void h_thread_name(void *ctx, const char *name) { snprintf(((FakeHost *)ctx)->last_thread_name, 32, "%s", name); }
static const char *h_setting(void *ctx, const char *name) {
    FakeHost *f = (FakeHost *)ctx;
    for (int i = 0; i < f->nset; i++) if (!strcmp(f->set_name[i], name)) return f->set_value[i];
    return NULL;
}

void fake_host_init(FakeHost *f, uint64_t arena_size) {
    memset(f, 0, sizeof *f);
    f->arena = (uint8_t *)calloc(1, arena_size);
    f->arena_base = 0x7000000000ull, f->arena_size = arena_size;
    f->host.size = sizeof f->host, f->host.abi = NXGLUE_ABI, f->host.ctx = f;
    f->host.log = h_log, f->host.g2h = h_g2h, f->host.os_write = h_os_write, f->host.event_create = h_event_create;
    f->host.event_signal = h_event_signal, f->host.thread_name = h_thread_name;
}
void fake_host_free(FakeHost *f) { free(f->arena); f->arena = NULL; }
void *fake_guest_alloc(FakeHost *f, uint64_t size, uint64_t *ga) {
    uint64_t at = (f->arena_used + 63) & ~63ull;
    if (at + size > f->arena_size) return NULL;
    f->arena_used = at + size;
    *ga = f->arena_base + at;
    return f->arena + at;
}
void fake_set(FakeHost *f, const char *name, const char *value) {
    if (f->nset < FAKE_MAX_SETTINGS) f->set_name[f->nset] = name, f->set_value[f->nset] = value, f->nset++;
    f->host.setting = h_setting;
}
int fake_log_count(const FakeHost *f, const char *needle) {
    int n = 0;
    for (int i = 0; i < f->nlog; i++) if (strstr(f->log[i], needle)) n++;
    return n;
}
AudiohostInstance *fake_instance(FakeHost *f, AudiohostOut *out, const AudiohostClock *clock, const char *prefix) {
    AudiohostConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg, cfg.abi = NXGLUE_ABI, cfg.host = &f->host, cfg.out = out, cfg.clock = clock;
    cfg.settings_prefix = prefix;
    AudiohostInstance *inst = NULL;
    if (audiohost_create(&cfg, &inst) != AUDIOHOST_OK || !inst) { fprintf(stderr, "audiohost_create failed\n"); exit(1); }
    inst->thread_rt = fake_thread_rt, inst->thread_rt_drop = fake_thread_rt_drop;
    return inst;
}
int fake_rt_result = AUDIOHOST_RT_FIFO, fake_rt_err, fake_rt_calls, fake_rt_drops;
void fake_thread_rt_drop(void) { fake_rt_drops++; }
uint64_t fake_rt_period;
int fake_thread_rt(uint64_t period_ns, int *err) {
    fake_rt_calls++, fake_rt_period = period_ns;
    *err = fake_rt_err;
    return fake_rt_result;
}

// ---------------------------------------------------------------- FakeClock
// ---------------------------------------------------------------- FakeClock
static uint64_t c_mono(void *ctx) { return ((FakeClock *)ctx)->now_ns; }
static int64_t c_wall(void *ctx) { FakeClock *c = (FakeClock *)ctx; return c->wall_base_s + (int64_t)(c->now_ns / 1000000000ull); }
static void c_sleep_until(void *ctx, uint64_t deadline) {
    FakeClock *c = (FakeClock *)ctx;
    if (deadline > c->now_ns) fake_clock_advance(c, deadline - c->now_ns);
}
static uint32_t c_timer_start(void *ctx, const char *name, uint64_t period, void (*fn)(void *), void *user) {
    FakeClock *c = (FakeClock *)ctx;
    if (!period || !fn) return 0;
    for (int i = 0; i < FAKE_MAX_TIMERS; i++) {
        if (c->t[i].used) continue;
        memset(&c->t[i], 0, sizeof c->t[i]);
        c->t[i].used = 1, c->t[i].period = period, c->t[i].next = c->now_ns + period;
        c->t[i].fn = fn, c->t[i].user = user, c->t[i].seq = ++c->seq;
        snprintf(c->t[i].name, sizeof c->t[i].name, "%s", name ? name : "");
        return (uint32_t)i + 1;
    }
    return 0;
}
static void c_timer_stop(void *ctx, uint32_t id) {
    FakeClock *c = (FakeClock *)ctx;
    if (id && id <= FAKE_MAX_TIMERS) c->t[id - 1].used = 0;
}
void fake_clock_init(FakeClock *c, uint64_t start_ns, int64_t wall_base_s) {
    memset(c, 0, sizeof *c);
    c->now_ns = start_ns, c->wall_base_s = wall_base_s;
    c->clock.ctx = c, c->clock.monotonic_ns = c_mono, c->clock.wall_s = c_wall, c->clock.sleep_until = c_sleep_until;
    c->clock.timer_start = c_timer_start, c->clock.timer_stop = c_timer_stop;
}
void fake_clock_advance(FakeClock *c, uint64_t ns) {
    uint64_t end = c->now_ns + ns;
    for (;;) {
        int best = -1;
        for (int i = 0; i < FAKE_MAX_TIMERS; i++) {
            if (!c->t[i].used || c->t[i].next > end) continue;
            if (best < 0 || c->t[i].next < c->t[best].next || (c->t[i].next == c->t[best].next && c->t[i].seq < c->t[best].seq))
                best = i;
        }
        if (best < 0) break;
        c->now_ns = c->t[best].next;
        c->t[best].next += c->t[best].period;
        c->t[best].fires++;
        c->t[best].fn(c->t[best].user);   // (may stop or start timers)
    }
    c->now_ns = end;
}
