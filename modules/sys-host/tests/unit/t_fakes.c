// tests/unit/t_fakes.c: the fakes behave as fake.h says (they are the oracle's ground, so they get tests too).
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"

typedef struct Order { char seq[64]; int n; FakeClock *c; uint32_t stop_id; } Order;
static void ta(void *u) { Order *o = (Order *)u; if (o->n < 63) o->seq[o->n++] = 'a'; }
static void tb(void *u) { Order *o = (Order *)u; if (o->n < 63) o->seq[o->n++] = 'b'; }
static void tc(void *u) {
    Order *o = (Order *)u;
    if (o->n < 63) o->seq[o->n++] = 'c';
    o->c->clock.timer_stop(o->c, o->stop_id);   // (a timer may stop itself)
}
static void t_clock_timers_ordered(void) {
    FakeClock c;
    fake_clock_init(&c, 1000, 1700000000);
    Order o = { "", 0, &c, 0 };
    uint32_t a = c.clock.timer_start(&c, "a", 10, ta, &o);
    uint32_t b = c.clock.timer_start(&c, "b", 15, tb, &o);
    o.stop_id = c.clock.timer_start(&c, "c", 25, tc, &o);
    CHECK(a && b && o.stop_id);
    fake_clock_advance(&c, 60);
    // a at 10,20,30,40,50,60; b at 15,30,45,60; c at 25 (then stopped). Ties: start order.
    CHECK_STR(o.seq, "abacababaab");
    CHECK_EQ(c.now_ns, 1060);
    CHECK_EQ(c.clock.monotonic_ns(&c), 1060);
    c.clock.sleep_until(&c, 1080);
    CHECK_EQ(c.now_ns, 1080);
    CHECK_STR(o.seq, "abacababaababa");
    CHECK_EQ(c.clock.wall_s(&c), 1700000000);
    fake_clock_advance(&c, 3000000000ull);
    CHECK_EQ(c.clock.wall_s(&c), 1700000003);
    c.clock.timer_stop(&c, a), c.clock.timer_stop(&c, b);
}
static void lst(void *u, const char *name, int is_dir) {
    char *s = (char *)u;
    strcat(s, name);
    strcat(s, is_dir ? "/," : ",");
}
static void t_vfs_layers_and_saves(void) {
    FakeVfs v;
    fake_vfs_init(&v);
    fake_vfs_put(&v, SYSHOST_BACK_ROOT_DATA, FAKE_VFS_LAYER_BASE, "Sound/a.bin", "base", 4);
    fake_vfs_put(&v, SYSHOST_BACK_ROOT_DATA, FAKE_VFS_LAYER_BASE, "Sound/b.bin", "bbbb", 4);
    fake_vfs_put(&v, SYSHOST_BACK_ROOT_DATA, FAKE_VFS_LAYER_MODS, "Sound/a.bin", "modded", 6);
    fake_vfs_put(&v, SYSHOST_BACK_ROOT_DATA, FAKE_VFS_LAYER_MODS, "Extra/c.bin", "c", 1);
    const SyshostBackFiles *f = &v.files;
    uint64_t sz = 0;
    int dir = -1;
    char buf[16] = "";
    CHECK(f->stat(&v, SYSHOST_BACK_ROOT_DATA, "Sound/a.bin", &sz, &dir) == 0 && sz == 6 && dir == 0);
    CHECK_EQ(f->read(&v, SYSHOST_BACK_ROOT_DATA, "Sound/a.bin", 2, buf, 10), 4);
    CHECK(memcmp(buf, "dded", 4) == 0);
    CHECK(f->stat(&v, SYSHOST_BACK_ROOT_DATA, "Sound", &sz, &dir) == 0 && dir == 1);
    CHECK(f->stat(&v, SYSHOST_BACK_ROOT_DATA, "nope", NULL, NULL) == -1);
    CHECK(f->write(&v, SYSHOST_BACK_ROOT_DATA, "Sound/a.bin", "x", 1) == -1);   // (read-only)
    char names[256] = "";
    CHECK_EQ(f->list(&v, SYSHOST_BACK_ROOT_DATA, "", lst, names), 2);
    CHECK_STR(names, "Extra/,Sound/,");
    names[0] = 0;
    CHECK_EQ(f->list(&v, SYSHOST_BACK_ROOT_DATA, "Sound", lst, names), 2);
    CHECK_STR(names, "a.bin,b.bin,");
    CHECK(f->write(&v, SYSHOST_BACK_ROOT_SAVE, "save/slot0.bin", "hello", 5) == 0);
    CHECK(f->write(&v, SYSHOST_BACK_ROOT_SAVE, "save/slot0.bin", "hi", 2) == 0);   // (replaces)
    CHECK(f->stat(&v, SYSHOST_BACK_ROOT_SAVE, "save/slot0.bin", &sz, NULL) == 0 && sz == 2);
    CHECK(f->stat(&v, SYSHOST_BACK_ROOT_DATA, "save/slot0.bin", NULL, NULL) == -1);   // (roots are separate)
    CHECK(f->remove(&v, SYSHOST_BACK_ROOT_SAVE, "save/slot0.bin") == 0);
    CHECK(f->stat(&v, SYSHOST_BACK_ROOT_SAVE, "save/slot0.bin", NULL, NULL) == -1);
    fake_vfs_free(&v);
}
static void t_fonts_and_sfnt(void) {
    FakeFonts ff;
    fake_fonts_init(&ff);
    SyshostBackFontCandidate out[4];
    CHECK_EQ(ff.src.query(&ff, "ja", NULL, out, 4), 0);   // (no OS fonts by default)
    CHECK(ff.src.bundled != NULL && ff.src.bundled_size > 1000000);   // the real embedded font
    CHECK_EQ(ff.src.query(&ff, "", NULL, out, 4), 0);
    const char *tt[] = { "cmap", "glyf", "head", "loca", NULL };
    uint64_t len;
    uint8_t *f = fake_font_sfnt(0x00010000, tt, 1, &len);
    CHECK(len == 12 + 16 * 4 + 12 + FAKE_FONT_CMAP_LEN && f[0] == 0 && f[1] == 1 && memcmp(f + 12, "cmap", 4) == 0);
    fake_fonts_add_file(&ff, "/fake/a.ttf", f, len);
    fake_fonts_add_system(&ff, "ja", "/fake/a.ttf", 0);
    CHECK_EQ(ff.src.query(&ff, "ja", NULL, out, 4), 1);
    CHECK_STR(out[0].path, "/fake/a.ttf");
    CHECK_EQ(out[0].source, SYSHOST_BACK_FONT_SRC_SYSTEM);
    CHECK_EQ(ff.src.query(&ff, "ko", NULL, out, 4), 0);
    uint8_t *d = NULL;
    uint64_t dl = 0;
    CHECK(ff.src.read_file(&ff, "/fake/a.ttf", &d, &dl) == 0 && dl == len && memcmp(d, f, len) == 0);
    free(d), d = NULL;
    CHECK(ff.src.read_file(&ff, "/fake/none.ttf", &d, &dl) == -1);
    free(f);
    const char *cff[] = { "CFF ", "cmap", NULL };
    f = fake_font_sfnt(0x4F54544F, cff, 1, &len);
    CHECK(memcmp(f, "OTTO", 4) == 0);
    free(f);
    f = fake_font_sfnt(0x00010000, tt, 2, &len);
    CHECK(memcmp(f, "ttcf", 4) == 0 && f[11] == 2);
    uint32_t off1 = (uint32_t)f[16] << 24 | f[17] << 16 | f[18] << 8 | f[19];
    CHECK(off1 + 12 < len && f[off1 + 1] == 1 && memcmp(f + off1 + 12, "cmap", 4) == 0);
    free(f);
    fake_fonts_free(&ff);
}
static void on_map(void *user, void *host, uint64_t size) { *(uint64_t *)user = size; memset(host, 0xAB, 16); }
static void t_host_memory_events(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_ILP32, 1 << 20);
    uint64_t ga = 0;
    void *p = f.host.guest_alloc(&f, 100, 16, &ga);
    CHECK(p && ga >= 0x10000000 && ga < 0x100000000ull);   // (ILP32: below 4 GB)
    CHECK(f.host.g2h(&f, ga, 100, 1) == p);
    CHECK(fake_g(&f, p) == ga && fake_h(&f, ga) == p);
    CHECK(f.host.g2h(&f, ga, 2u << 20, 0) == NULL);
    CHECK(f.host.g2h(&f, 0x1000, 4, 0) == NULL);
    uint32_t rh = 0;
    uint32_t e = f.host.event_create(&f, &rh);
    CHECK(e == 1 && rh != 0);
    f.host.event_signal(&f, e), f.host.event_clear(&f, e), f.host.event_signal(&f, e);
    CHECK(f.nevlog == 4 && f.evlog[0].op == 'c' && f.evlog[1].op == 's' && f.evlog[2].op == 'x' && f.evlog[3].op == 's');
    CHECK(f.event_signaled[e] == 1 && f.event_signals[e] == 2);
    uint64_t mapped = 0;
    CHECK(f.host.shmem_create(&f, 0x4000, on_map, &mapped) != 0 && mapped == 0x4000);
    uint32_t th = fake_tmem_add(&f, 0x8000);
    uint64_t ta = 0, ts = 0;
    CHECK(f.host.tmem_resolve(&f, th, &ta, &ts) == 0 && ts == 0x8000 && f.host.g2h(&f, ta, ts, 1));
    CHECK(f.host.tmem_resolve(&f, 0x9999, &ta, &ts) == -1);
    f.host.os_write(&f, ga, 64);
    CHECK(f.os_writes == 1 && f.os_write_bytes == 64);
    f.host.block_begin(&f), f.host.block_end(&f);
    CHECK(f.blocks_begun == 1 && f.blocks_ended == 1);
    f.host.thread_name(&f, "audren");
    CHECK_STR(f.last_thread_name, "audren");
    fake_host_free(&f);
}
static void t_host_fatal_and_ui(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    jmp_buf jb;
    f.fatal_jmp = &jb;
    if (setjmp(jb) == 0) {
        f.host.fatal(&f, "boom");
        CHECK(0);   // (fatal never returns)
    }
    CHECK(f.fatal_calls == 1);
    CHECK_STR(f.fatal_msg, "boom");
    char out[16];
    CHECK(f.host.ui_keyboard(&f, "", 8, out, sizeof out) == -1);   // (cancelled)
    f.keyboard_answer = "Explorer123";
    CHECK(f.host.ui_keyboard(&f, "", 8, out, sizeof out) == 0);
    CHECK_STR(out, "Explorer");
    f.host.ui_notice(&f, "t", "x");
    CHECK(f.notices == 1);
    FakePadState got;
    CHECK(f.host.pad_poll(&f, 0, (struct SyshostPad *)&got) == -1);   // (not connected)
    f.pads[1].connected = 1, f.pads[1].buttons = 0x11, f.pads[1].stick[0] = -32768;
    CHECK(f.host.pad_poll(&f, 1, (struct SyshostPad *)&got) == 0 && got.buttons == 0x11 && got.stick[0] == -32768);
    CHECK(f.pad_polls == 2);
    fake_host_free(&f);
}
static void t_fake_back_set(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    SyshostBackHashSink hs;
    syshost__back_sink_hash_init(&hs);
    FakeVfs v;
    fake_vfs_init(&v);
    FakeFonts ff;
    fake_fonts_init(&ff);
    SyshostBack b;
    fake_back(&b, &c, &hs.sink, &v, &ff);
    CHECK(b.clock == &c.clock && b.sink == &hs.sink && b.files == &v.files && b.fonts == &ff.src);
    fake_back(&b, NULL, NULL, NULL, NULL);
    CHECK(b.clock == syshost__back_clock_posix() && b.files == NULL);
    fake_host_free(&f);
}
static const th_case cases[] = {
    TH_CASE(t_clock_timers_ordered, "fake.h FakeClock"),
    TH_CASE(t_vfs_layers_and_saves, "fake.h FakeVfs"),
    TH_CASE(t_fonts_and_sfnt, "fake.h FakeFonts"),
    TH_CASE(t_host_memory_events, "fake.h FakeHost"),
    TH_CASE(t_host_fatal_and_ui, "fake.h FakeHost"),
    TH_CASE(t_fake_back_set, "fake.h fake_back"),
};
TH_MAIN(cases)
