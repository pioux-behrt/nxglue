// tests/unit/t_back.c: the real back end (src/back): posix clock and timers, null and hashing sinks. SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_back.h"
#include <pthread.h>

static void t_clock_monotonic(void) {
    const SyshostBackClock *c = syshost__back_clock_posix();
    uint64_t a = c->monotonic_ns(c->ctx);
    c->sleep_until(c->ctx, a + 2000000);
    uint64_t b = c->monotonic_ns(c->ctx);
    CHECK(b >= a + 2000000);
    CHECK(c->wall_s(c->ctx) > 1700000000);   // (after 2023)
}
typedef struct Tick { volatile int n; char name[16]; } Tick;
static void tick(void *u) {
    Tick *t = (Tick *)u;
    if (!t->n) pthread_getname_np(pthread_self(), t->name, sizeof t->name);
    __atomic_add_fetch(&t->n, 1, __ATOMIC_RELAXED);
}
static void t_timer_runs_named_and_stops(void) {
    const SyshostBackClock *c = syshost__back_clock_posix();
    Tick t = { 0, "" };
    uint32_t id = c->timer_start(c->ctx, "hhtick", 1000000, tick, &t);   // 1 ms
    CHECK(id != 0);
    c->sleep_until(c->ctx, c->monotonic_ns(c->ctx) + 30000000);
    c->timer_stop(c->ctx, id);
    int n = __atomic_load_n(&t.n, __ATOMIC_RELAXED);
    CHECK(n >= 5);
    CHECK_STR(t.name, "hhtick");
    c->sleep_until(c->ctx, c->monotonic_ns(c->ctx) + 5000000);
    CHECK_EQ(__atomic_load_n(&t.n, __ATOMIC_RELAXED), n);   // (never after stop)
    CHECK_EQ(c->timer_start(c->ctx, "x", 0, tick, &t), 0);
}
static void t_hash_sink(void) {
    SyshostBackHashSink a, b;
    syshost__back_sink_hash_init(&a);
    syshost__back_sink_hash_init(&b);
    float frames[240 * 2];
    for (int i = 0; i < 480; i++) frames[i] = (i % 7) ? 0.25f * (float)(i % 5) : 0.0f;
    CHECK(a.sink.submit(a.sink.ctx, &a, frames, 240) == -1);   // (not open yet)
    void *sa = a.sink.open(a.sink.ctx, "a", 48000, 2), *sb = b.sink.open(b.sink.ctx, "b", 48000, 2);
    CHECK(sa == &a && sb == &b);
    for (int k = 0; k < 3; k++) a.sink.submit(a.sink.ctx, sa, frames, 240), b.sink.submit(b.sink.ctx, sb, frames, 240);
    CHECK(a.hash == b.hash && a.hash != SYSHOST_BACK_FNV_SEED);
    CHECK_EQ(a.frames, 720);
    CHECK_EQ(a.submits, 3);
    CHECK(a.nonzero_frames > 0 && a.nonzero_frames <= 720);
    CHECK_EQ(a.sink.queued(a.sink.ctx, sa), SYSHOST_BACK_SINK_NO_QUEUE);   // (no device queue: real-time pacing)
    frames[17] += 1.0f;
    b.sink.submit(b.sink.ctx, sb, frames, 240);
    CHECK(a.hash != b.hash);
    a.sink.close(a.sink.ctx, sa);
    CHECK_EQ(a.closed, 1);
    CHECK(a.sink.submit(a.sink.ctx, sa, frames, 240) == -1);   // (closed)
    SyshostBackSink n;
    syshost__back_sink_null(&n);
    CHECK(n.open(n.ctx, "n", 48000, 2) == NULL);   // (no stream: audio off)
    CHECK_EQ(n.submit(n.ctx, NULL, frames, 240), 0);
    CHECK_EQ(n.queued(n.ctx, NULL), SYSHOST_BACK_SINK_NO_QUEUE);
}
static void t_fnv_known_values(void) {   // FNV-1a 64 reference values
    CHECK_EQ(syshost__back_fnv1a64(SYSHOST_BACK_FNV_SEED, "", 0), 0xcbf29ce484222325ull);
    CHECK_EQ(syshost__back_fnv1a64(SYSHOST_BACK_FNV_SEED, "a", 1), 0xaf63dc4c8601ec8cull);
    CHECK_EQ(syshost__back_fnv1a64(SYSHOST_BACK_FNV_SEED, "foobar", 6), 0x85944171f73967e8ull);
}
static void t_default_set(void) {
    SyshostBack b;
    syshost__back_default(&b);
    CHECK(b.clock == syshost__back_clock_posix());
    CHECK(b.sink && b.sink->submit);
    CHECK(b.files == NULL);   // (M5)
    CHECK(b.fonts && b.fonts->query && b.fonts->read_file && b.fonts->bundled && b.fonts->bundled_size > 1000000);
}
static const th_case cases[] = {
    TH_CASE(t_clock_monotonic, "CONTRACTS 5"),
    TH_CASE(t_timer_runs_named_and_stops, "CONTRACTS 5"),
    TH_CASE(t_hash_sink, "CONTRACTS 5"),
    TH_CASE(t_fnv_known_values, "CONTRACTS 5"),
    TH_CASE(t_default_set, "CONTRACTS 5"),
};
TH_MAIN(cases)
