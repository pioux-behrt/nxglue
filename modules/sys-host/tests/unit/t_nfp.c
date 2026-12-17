// tests/unit/t_nfp.c: the amiibo reader (include/syshost_nfp.h, CONTRACTS 4.6). Synthetic tag files only: a made-up
// NTAG215 dump (UID, magic, write counter, amiibo id; every other byte a filler pattern) and .amiibo id files. No
// real dump, no key. SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#include "syshost_nfp.h"
#include "syshost_services.h"
#include <pthread.h>
#include <time.h>
#include "../../src/front/nxglue_debug.h"

#define RC(d) (115u | ((uint32_t)(d) << 9))
static const uint8_t ID[8] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x02 };   // (made up)

static void write_bytes(const char *path, const void *p, size_t n) {
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    CHECK_EQ(fwrite(p, 1, n, f), n);
    fclose(f);
}
static void make_dump(uint8_t *t, size_t n, uint8_t u1) {
    for (size_t i = 0; i < n; i++) t[i] = (uint8_t)(0x5A ^ i);   // filler ("encrypted" bytes are never read)
    t[0] = 0x04, t[1] = u1, t[2] = 0x22, t[3] = (uint8_t)(0x88 ^ 0x04 ^ u1 ^ 0x22);
    t[4] = 0x33, t[5] = 0x44, t[6] = 0x55, t[7] = 0x66;
    t[0x10] = 0xA5, t[0x11] = 0x01, t[0x12] = 0x02;
    memcpy(t + 0x54, ID, 8);
}
static char g_dir[256];
static void tag_dir(void) {
    snprintf(g_dir, sizeof g_dir, "%s/amiibo", th_tmpdir());
    mkdir(g_dir, 0777);
}
static void put_dump(const char *name, uint8_t u1) {
    uint8_t t[540];
    make_dump(t, sizeof t, u1);
    char p[512];
    snprintf(p, sizeof p, "%s/%s", g_dir, name);
    write_bytes(p, t, sizeof t);
}
static SyshostInstance *mk(FakeHost *f, int enable) {
    fake_host_init(f, SYSHOST_GUEST_LP64, 1 << 20);
    SyshostInstance *inst = fake_instance(f, "TST");
    SyshostNfpConfig c = { sizeof c, (uint32_t)enable, g_dir };
    CHECK_EQ(syshost_nfp_setup(inst, &c), SYSHOST_OK);
    return inst;
}

// one request: data words, an optional A (in) and B / C (out) buffer
typedef struct R { SyshostReq q; SyshostResp r; uint8_t data[32]; } R;
static uint32_t call(SyshostInstance *inst, uint32_t obj, uint32_t cmd, const uint32_t *w, int nw, R *x) {
    (void)inst, (void)obj;
    memset(x, 0, sizeof *x);
    x->q.size = sizeof x->q, x->r.size = sizeof x->r, x->q.cmd = cmd;
    if (nw) memcpy(x->data, w, (size_t)nw * 4);
    x->q.data = x->data, x->q.data_size = (uint32_t)nw * 4;
    return 0;
}
static uint32_t go(SyshostInstance *inst, uint32_t obj, R *x) {
    CHECK_EQ(syshost_object_request(inst, obj, &x->q, &x->r), SYSHOST_OK);
    return x->r.result;
}
static uint32_t simple(SyshostInstance *inst, uint32_t obj, uint32_t cmd, uint32_t a0, uint32_t a2, uint32_t a3) {
    R x;
    uint32_t w[4] = { a0, 0, a2, a3 };
    call(inst, obj, cmd, w, 4, &x);
    return go(inst, obj, &x);
}
static uint32_t user(SyshostInstance *inst) {   // nfp:user -> IUser, Initialize
    uint32_t root = syshost_service_open(inst, "nfp:user");
    CHECK(root != 0);
    R x;
    call(inst, root, 0, NULL, 0, &x);
    CHECK_EQ(go(inst, root, &x), 0);
    CHECK_EQ(x.r.nobjects, 1);
    uint32_t u = x.r.objects[0];
    CHECK_EQ(simple(inst, u, 0, 0, 0, 0), 0);
    return u;
}
static uint32_t with_out(SyshostInstance *inst, FakeHost *f, uint32_t u, uint32_t cmd, uint32_t size, int b, uint8_t **out, R *x) {
    uint64_t ga;
    *out = (uint8_t *)fake_guest_alloc(f, size, &ga);
    memset(*out, 0xEE, size);
    uint32_t w[2] = { 0, 0 };
    call(inst, u, cmd, w, 2, x);
    if (b) x->q.b[0].addr = ga, x->q.b[0].size = size, x->q.nb = 1;
    else x->q.c[0].addr = ga, x->q.c[0].size = size, x->q.nc = 1;
    return go(inst, u, x);
}
static uint32_t with_in(SyshostInstance *inst, FakeHost *f, uint32_t u, uint32_t cmd, uint32_t id, const void *p, uint32_t size) {
    uint64_t ga;
    uint8_t *h = (uint8_t *)fake_guest_alloc(f, size, &ga);
    memcpy(h, p, size);
    R x;
    uint32_t w[3] = { 0, 0, id };
    call(inst, u, cmd, w, 3, &x);
    x.q.a[0].addr = ga, x.q.a[0].size = size, x.q.na = 1;
    return go(inst, u, &x);
}
static uint32_t dev_state(SyshostInstance *inst, uint32_t u) {
    R x;
    uint32_t w[2] = { 0, 0 };
    call(inst, u, 20, w, 2, &x);
    CHECK_EQ(go(inst, u, &x), 0);
    uint32_t s;
    memcpy(&s, x.r.data, 4);
    return s;
}
static uint32_t attach(SyshostInstance *inst, uint32_t u, uint32_t cmd) {
    R x;
    uint32_t w[2] = { 0, 0 };
    call(inst, u, cmd, w, 2, &x);
    CHECK_EQ(go(inst, u, &x), 0);
    CHECK_EQ(x.r.ncopy, 1);
    return x.r.copy_handles[0] - 0x1000;   // (the fake's readable handle = 0x1000 + event id)
}

// ------------------------------------------------------------------ cases
static void t_off_by_default(void) {
    tag_dir();
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostInstance *inst = fake_instance(&f, NULL);
    CHECK_EQ(syshost_service_open(inst, "nfp:user"), 0);   // no setup: off (the port keeps its own answers)
    CHECK_EQ(syshost_service_open(inst, "nfc:user"), 0);
    SyshostNfpConfig c = { sizeof c, 0, g_dir };
    CHECK_EQ(syshost_nfp_setup(inst, &c), SYSHOST_OK);
    CHECK_EQ(syshost_service_open(inst, "nfp:user"), 0);   // profile value 0: off
    setenv("SYSHOST_NFP", "1", 1);                         // a port value: no environment name (owner 12-06)
    CHECK_EQ(syshost_service_open(inst, "nfp:user"), 0);
    unsetenv("SYSHOST_NFP");
    c.enable = 1;
    CHECK_EQ(syshost_nfp_setup(inst, &c), SYSHOST_OK);
    CHECK(syshost_service_open(inst, "nfp:user") != 0);
    c.size = 4;
    CHECK_EQ(syshost_nfp_setup(inst, &c), SYSHOST_E_INVALID);
    syshost_destroy(inst);
    fake_host_free(&f);
}

// version 2 (shape sdk-rows d): reader off, library services on: a console with no reader, never a 0 from open
static void t_off_no_reader(void) {
    tag_dir();
    put_dump("a.bin", 0x11);
    FakeHost f;
    SyshostInstance *inst = mk(&f, 0);
    CHECK_EQ(syshost_service_open(inst, "nfp:user"), 0);    // services off: the port keeps its own answers (version 1)
    CHECK_EQ(syshost_services_select(inst, "on"), 1);
    CHECK(syshost_service_open(inst, "nfc:user") != 0);
    CHECK_EQ(syshost_nfp_place(inst, "a.bin"), SYSHOST_OK);   // (a tag on a reader that is off: never seen)
    uint32_t u = user(inst);                                  // nfp:user -> IUser, Initialize ok
    R x;
    uint8_t *out;
    CHECK_EQ(with_out(inst, &f, u, 2, 8, 0, &out, &x), 0);   // ListDevices: 0 devices, the buffer not written
    uint32_t count = 99;
    memcpy(&count, x.r.data, 4);
    CHECK_EQ(count, 0);
    CHECK_EQ(out[0], 0xEE);
    const uint32_t not_found = 115u | 64u << 9;
    CHECK_EQ(simple(inst, u, 3, 0, 0, 0), not_found);          // StartDetection
    CHECK_EQ(simple(inst, u, 5, 0, 0, 0), not_found);          // Mount
    CHECK_EQ(simple(inst, u, 21, 0, 0, 0), not_found);         // GetNpadId
    CHECK_EQ(simple(inst, u, 17, 0, 0, 0), not_found);         // AttachActivateEvent
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_UNAVAILABLE);
    uint32_t ev = attach(inst, u, 23);                         // AttachAvailabilityChangeEvent: an event, never signalled
    CHECK(ev != 0);
    CHECK_EQ(f.event_signals[ev], 0);
    CHECK_EQ(simple(inst, u, 1, 0, 0, 0), 0);                  // Finalize
    SyshostNfpStatus st;
    memset(&st, 0, sizeof st), st.size = sizeof st;
    CHECK_EQ(syshost_nfp_status(inst, &st), SYSHOST_OK);
    CHECK_EQ(st.enabled, 0);
    // a list without nfp is "services on" too; the reader turned on (the port value) lists its one device again
    CHECK_EQ(syshost_services_select(inst, "acc,fs"), 1);
    CHECK(syshost_service_open(inst, "nfp:user") != 0);
    SyshostNfpConfig on = { sizeof on, 1, g_dir };
    CHECK_EQ(syshost_nfp_setup(inst, &on), SYSHOST_OK);
    u = user(inst);
    CHECK_EQ(with_out(inst, &f, u, 2, 8, 0, &out, &x), 0);
    memcpy(&count, x.r.data, 4);
    CHECK_EQ(count, 1);
    on.enable = 0;
    CHECK_EQ(syshost_nfp_setup(inst, &on), SYSHOST_OK);
    CHECK_EQ(syshost_services_select(inst, "off"), 0);
    CHECK_EQ(syshost_service_open(inst, "nfp:user"), 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_parse_dump_clear_fields(void) {
    uint8_t t[572];
    SyshostAmiibo a;
    a.size = sizeof a;
    for (size_t n = 532; n <= 572; n += 4) {
        if (n != 532 && n != 540 && n != 572) continue;
        make_dump(t, n, 0x11);
        CHECK_EQ(syshost_amiibo_parse(t, n, "x.bin", &a), SYSHOST_OK);
        CHECK_EQ(a.source, SYSHOST_AMIIBO_SRC_DUMP);
        CHECK_EQ(a.uid_len, 7);
        const uint8_t uid[7] = { 0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };   // (BCC0 skipped)
        CHECK(!memcmp(a.uid, uid, 7));
        CHECK(!memcmp(a.id, ID, 8));
        CHECK_EQ(a.write_counter, 0x0102);
    }
    make_dump(t, 540, 0x11);
    t[3] ^= 1;   // bad check byte
    CHECK_EQ(syshost_amiibo_parse(t, 540, "x.bin", &a), SYSHOST_E_INVALID);
    make_dump(t, 540, 0x11);
    t[0x10] = 0;  // no magic
    CHECK_EQ(syshost_amiibo_parse(t, 540, "x.bin", &a), SYSHOST_E_INVALID);
    make_dump(t, 540, 0x11);
    CHECK_EQ(syshost_amiibo_parse(t, 0x200, "x.bin", &a), SYSHOST_E_INVALID);   // short
    memset(t + 0x54, 0, 8);
    CHECK_EQ(syshost_amiibo_parse(t, 540, "x.bin", &a), SYSHOST_E_INVALID);     // no id
    a.size = 4;
    CHECK_EQ(syshost_amiibo_parse(t, 540, "x.bin", &a), SYSHOST_E_INVALID);
}

static void t_parse_id_file(void) {
    SyshostAmiibo a, b;
    a.size = b.size = sizeof a;
    const char *s1 = "# a comment\n0x0102030405060702\n";
    CHECK_EQ(syshost_amiibo_parse(s1, strlen(s1), "one.amiibo", &a), SYSHOST_OK);
    CHECK_EQ(a.source, SYSHOST_AMIIBO_SRC_ID);
    CHECK(!memcmp(a.id, ID, 8));
    CHECK_EQ(a.uid_len, 7);
    CHECK_EQ(a.uid[0], 0x04);
    CHECK_EQ(syshost_amiibo_parse(s1, strlen(s1), "one.amiibo", &b), SYSHOST_OK);
    CHECK(!memcmp(a.uid, b.uid, 7));                         // stable per name
    CHECK_EQ(syshost_amiibo_parse(s1, strlen(s1), "two.amiibo", &b), SYSHOST_OK);
    CHECK(memcmp(a.uid, b.uid, 7) != 0);
    const char *s2 = "0102030405060702 04AABBCCDDEEFF";
    CHECK_EQ(syshost_amiibo_parse(s2, strlen(s2), "x", &a), SYSHOST_OK);
    const uint8_t uid[7] = { 0x04, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
    CHECK(!memcmp(a.uid, uid, 7));
    CHECK_EQ(syshost_amiibo_parse("hello", 5, "x", &a), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_amiibo_parse("01020304", 8, "x", &a), SYSHOST_E_INVALID);   // too short an id
}

static void t_scan_mount_read(void) {
    tag_dir();
    put_dump("tag_a.bin", 0x11);
    FakeHost f;
    SyshostInstance *inst = mk(&f, 1);
    uint32_t u = user(inst);
    // ListDevices: one device, handle 0
    uint8_t *o;
    R x;
    CHECK_EQ(with_out(inst, &f, u, 2, 8 * 4, 0, &o, &x), 0);
    uint32_t cnt;
    memcpy(&cnt, x.r.data, 4);
    CHECK_EQ(cnt, 1);
    uint64_t h;
    memcpy(&h, o, 8);
    CHECK_EQ(h, 0);
    uint32_t act = attach(inst, u, 17), deact = attach(inst, u, 18);
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_INITIALIZED);
    CHECK_EQ(simple(inst, u, 3, 0, 0, 0), 0);                // StartDetection: no tag yet
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_SEARCHING);
    CHECK_EQ(f.event_signals[act], 0);
    CHECK_EQ(simple(inst, u, 5, 0, 0, 3), RC(73));           // Mount before a tag: wrong state
    CHECK_EQ(syshost_nfp_place(inst, "tag_a.bin"), SYSHOST_OK);
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_TAG_FOUND);
    CHECK(f.event_signals[act] >= 1);
    // GetTagInfo works on a found tag
    CHECK_EQ(with_out(inst, &f, u, 13, 0x58, 0, &o, &x), 0);
    const uint8_t uid[7] = { 0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    CHECK(!memcmp(o, uid, 7));
    CHECK_EQ(o[0x0A], 7);
    uint32_t proto, type;
    memcpy(&proto, o + 0x20, 4), memcpy(&type, o + 0x24, 4);
    CHECK_EQ(proto, 1); CHECK_EQ(type, 2);
    CHECK_EQ(o[0x57], 0);                                    // zero-filled to 0x58
    CHECK_EQ(with_out(inst, &f, u, 16, 0x40, 0, &o, &x), RC(73));   // ModelInfo needs a mount
    CHECK_EQ(simple(inst, u, 5, 0, 1, 3), RC(65));           // model type 1: wrong argument
    CHECK_EQ(simple(inst, u, 5, 0, 0, 0), RC(65));           // no target
    CHECK_EQ(simple(inst, u, 5, 0, 0, 1), 0);                // Mount (ROM)
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_TAG_MOUNTED);
    CHECK_EQ(with_out(inst, &f, u, 16, 0x40, 0, &o, &x), 0);
    const uint8_t model[7] = { 0x01, 0x02, 0x03, 0x07, 0x06, 0x05, 0x04 };   // char id (tag order), variant, series, model LE, type
    CHECK(!memcmp(o, model, 7));
    CHECK_EQ(o[0x3F], 0);
    CHECK_EQ(with_out(inst, &f, u, 15, 0x40, 0, &o, &x), 0);
    uint16_t wc, ver, year;
    uint32_t asz;
    memcpy(&year, o, 2), memcpy(&wc, o + 4, 2), memcpy(&ver, o + 6, 2), memcpy(&asz, o + 8, 4);
    CHECK(year >= 2000);
    CHECK_EQ(wc, 0x0102); CHECK_EQ(ver, 1); CHECK_EQ(asz, 0xD8);
    CHECK_EQ(with_out(inst, &f, u, 14, 0x100, 0, &o, &x), 0);
    CHECK(!memcmp(o + 0x5C, "tag_a", 6));                   // nickname = the file name
    // GetNpadId, GetApplicationAreaSize, GetState
    R y;
    uint32_t w[2] = { 0, 0 };
    call(inst, u, 21, w, 2, &y);
    CHECK_EQ(go(inst, u, &y), 0);
    CHECK_EQ(y.r.data_size, 4); CHECK_EQ(y.r.data[0], 0);
    call(inst, u, 22, NULL, 0, &y);
    CHECK_EQ(go(inst, u, &y), 0);
    CHECK_EQ(y.r.data[0], 0xD8);
    call(inst, u, 19, NULL, 0, &y);
    CHECK_EQ(go(inst, u, &y), 0);
    CHECK_EQ(y.r.data[0], 1);
    // wrong handle
    CHECK_EQ(simple(inst, u, 6, 5, 0, 0), RC(64));
    // Unmount, then the tag is taken off: TagRemoved + deactivate
    CHECK_EQ(simple(inst, u, 6, 0, 0, 0), 0);
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_TAG_FOUND);
    CHECK_EQ(f.event_signals[deact], 0);
    CHECK_EQ(syshost_nfp_place(inst, NULL), SYSHOST_OK);
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_TAG_REMOVED);
    CHECK_EQ(f.event_signals[deact], 1);
    CHECK_EQ(simple(inst, u, 5, 0, 0, 3), RC(97));           // Mount: tag not found
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_application_area_sidecar(void) {
    tag_dir();
    put_dump("link.bin", 0x12);
    uint8_t data[0xD8], back[0xD8];
    for (int i = 0; i < 0xD8; i++) data[i] = (uint8_t)(i * 7);
    for (int round = 0; round < 2; round++) {
        FakeHost f;
        SyshostInstance *inst = mk(&f, 1);
        uint32_t u = user(inst);
        CHECK_EQ(syshost_nfp_place(inst, "link.bin"), SYSHOST_OK);
        CHECK_EQ(simple(inst, u, 3, 0, 0, 0), 0);
        CHECK_EQ(simple(inst, u, 5, 0, 0, 3), 0);
        uint8_t *o;
        R x;
        if (round == 0) {
            CHECK_EQ(simple(inst, u, 7, 0, 0x1234, 0), RC(128));   // OpenApplicationArea: need create
            CHECK_EQ(with_out(inst, &f, u, 8, 0xD8, 1, &o, &x), RC(128));
            CHECK_EQ(with_in(inst, &f, u, 12, 0x1234, data, 0xD8), 0);        // Create
            CHECK_EQ(with_in(inst, &f, u, 12, 0x1234, data, 0xD8), RC(168));  // ... twice
            CHECK_EQ(simple(inst, u, 7, 0, 0x1234, 0), 0);
            CHECK_EQ(with_out(inst, &f, u, 8, 0xD8, 1, &o, &x), 0);
            CHECK(!memcmp(o, data, 0xD8));
            data[5] = 0x99;
            CHECK_EQ(with_in(inst, &f, u, 9, 0, data, 0xD8), 0);              // Set: until Flush
            uint8_t big[0xE0] = { 0 };
            CHECK_EQ(with_in(inst, &f, u, 9, 0, big, sizeof big), RC(65));    // too big
            CHECK_EQ(simple(inst, u, 10, 0, 0, 0), 0);                        // Flush
        } else {
            CHECK_EQ(simple(inst, u, 7, 0, 0x9999, 0), RC(128));   // another access id: none
            CHECK_EQ(simple(inst, u, 7, 0, 0x1234, 0), 0);         // the first instance's area, from the sidecar
            CHECK_EQ(with_out(inst, &f, u, 8, 0xD8, 1, &o, &x), 0);
            memcpy(back, o, 0xD8);
            CHECK(!memcmp(back, data, 0xD8));
            uint32_t sz;
            memcpy(&sz, x.r.data, 4);
            CHECK_EQ(sz, 0xD8);
        }
        syshost_destroy(inst);
        fake_host_free(&f);
    }
    char p[512];
    snprintf(p, sizeof p, "%s/link.bin.appdata", g_dir);
    struct stat st;
    CHECK(stat(p, &st) == 0);
    // the dump itself is never written
    snprintf(p, sizeof p, "%s/link.bin", g_dir);
    CHECK(stat(p, &st) == 0 && st.st_size == 540);
}

static void t_tap_and_hold(void) {
    tag_dir();
    put_dump("a.bin", 0x13);
    for (int tap = 1; tap >= 0; tap--) {
        setenv("NXGLUE_AMIIBO_TAP", tap ? "1" : "0", 1);
        setenv("NXGLUE_AMIIBO", "a.bin", 1);     // on the reader from the start
        FakeHost f;
        SyshostInstance *inst = mk(&f, 1);
        uint32_t u = user(inst);
        uint32_t act = attach(inst, u, 17);
        CHECK_EQ(simple(inst, u, 3, 0, 0, 0), 0);
        CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_TAG_FOUND);
        CHECK(f.event_signals[act] >= 1);
        CHECK_EQ(simple(inst, u, 4, 0, 0, 0), 0);  // StopDetection
        SyshostNfpStatus s;
        s.size = sizeof s;
        CHECK_EQ(syshost_nfp_status(inst, &s), SYSHOST_OK);
        CHECK_EQ(s.enabled, 1);
        CHECK_EQ(s.placed, tap ? 0u : 1u);
        CHECK_EQ(simple(inst, u, 3, 0, 0, 0), 0);
        CHECK_EQ(dev_state(inst, u), tap ? SYSHOST_NFP_SEARCHING : SYSHOST_NFP_TAG_FOUND);
        if (tap) {   // placed again during a detection: found at once
            CHECK_EQ(syshost_nfp_place(inst, "a.bin"), SYSHOST_OK);
            CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_TAG_FOUND);
        }
        syshost_destroy(inst);
        fake_host_free(&f);
    }
    unsetenv("NXGLUE_AMIIBO_TAP"), unsetenv("NXGLUE_AMIIBO");
}

static void t_folder_list_cycle(void) {
    tag_dir();
    put_dump("b.bin", 0x14);
    char p[512];
    snprintf(p, sizeof p, "%s/a.amiibo", g_dir);
    write_bytes(p, "0102030405060702\n", 17);
    snprintf(p, sizeof p, "%s/b.bin.appdata", g_dir);   // not a tag
    write_bytes(p, "x", 1);
    snprintf(p, sizeof p, "%s/readme.txt", g_dir);      // not a tag
    write_bytes(p, "x", 1);
    snprintf(p, sizeof p, "%s/c.bin", g_dir);           // a .bin that is no dump: listed, refused when placed
    write_bytes(p, "garbage", 7);
    FakeHost f;
    SyshostInstance *inst = mk(&f, 1);
    char name[SYSHOST_NFP_NAME_MAX];
    CHECK_EQ(syshost_nfp_list(inst, 0, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "a.amiibo");
    CHECK_EQ(syshost_nfp_list(inst, 1, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "b.bin");
    CHECK_EQ(syshost_nfp_list(inst, 2, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "c.bin");
    CHECK_EQ(syshost_nfp_list(inst, 3, name, sizeof name), SYSHOST_E_NOT_FOUND);
    CHECK_EQ(syshost_nfp_cycle(inst, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "a.amiibo");
    CHECK_EQ(syshost_nfp_cycle(inst, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "b.bin");
    CHECK_EQ(syshost_nfp_cycle(inst, name, sizeof name), SYSHOST_E_INVALID);   // c.bin: not a tag, b stays
    SyshostNfpStatus s;
    s.size = sizeof s;
    CHECK_EQ(syshost_nfp_status(inst, &s), SYSHOST_OK);
    CHECK_STR(s.name, "b.bin");
    CHECK_EQ(syshost_nfp_place(inst, "c.bin"), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_nfp_place(inst, "nope.bin"), SYSHOST_E_NOT_FOUND);
    CHECK_EQ(syshost_nfp_place(inst, NULL), SYSHOST_OK);
    CHECK_EQ(syshost_nfp_cycle(inst, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "a.amiibo");
    snprintf(p, sizeof p, "%s/c.bin", g_dir);
    remove(p);
    CHECK_EQ(syshost_nfp_cycle(inst, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "b.bin");
    CHECK_EQ(syshost_nfp_cycle(inst, name, sizeof name), SYSHOST_OK); CHECK_STR(name, "");   // after the last: none
    CHECK_EQ(syshost_nfp_status(inst, &s), SYSHOST_OK);
    CHECK_EQ(s.placed, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_finalize_reset_and_nfc(void) {
    tag_dir();
    FakeHost f;
    SyshostInstance *inst = mk(&f, 1);
    uint32_t u = user(inst);
    CHECK_EQ(simple(inst, u, 1, 0, 0, 0), 0);                 // Finalize
    uint8_t *o;
    R x;
    CHECK_EQ(with_out(inst, &f, u, 2, 8, 0, &o, &x), RC(64)); // ListDevices: none
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_UNAVAILABLE);
    CHECK_EQ(simple(inst, u, 0, 0, 0, 0), 0);
    CHECK_EQ(simple(inst, u, 3, 0, 0, 0), 0);
    CHECK_EQ(syshost_reset(inst), SYSHOST_OK);                // the guest restarted
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_UNAVAILABLE);
    // nfc:user
    uint32_t root = syshost_service_open(inst, "nfc:user");
    CHECK(root != 0);
    call(inst, root, 0, NULL, 0, &x);
    CHECK_EQ(go(inst, root, &x), 0);
    CHECK_EQ(x.r.nobjects, 1);
    uint32_t c = x.r.objects[0];
    CHECK_EQ(simple(inst, c, 400, 0, 0, 0), 0);
    call(inst, c, 403, NULL, 0, &x);
    CHECK_EQ(go(inst, c, &x), 0);
    CHECK_EQ(x.r.data_size, 1); CHECK_EQ(x.r.data[0], 1);
    syshost_object_release(inst, c);
    syshost_object_release(inst, root);
    // unknown commands: success, logged once
    CHECK_EQ(simple(inst, u, 77, 0, 0, 0), 0);
    CHECK(fake_host_log_has(&f, "IUser cmd 77: unknown"));
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_strict_unknown_is_fatal(void) {
    tag_dir();
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", "1");
    FakeHost f;
    SyshostInstance *inst = mk(&f, 1);
    uint32_t u = user(inst);
    jmp_buf jb;
    f.fatal_jmp = &jb;
    if (!setjmp(jb)) {
        simple(inst, u, 77, 0, 0, 0);
        CHECK(0);
    }
    f.fatal_jmp = NULL;
    CHECK_EQ(f.fatal_calls, 1);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", NULL);
    // (the instance's nfp lock was released before fatal: the reader still answers)
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_INITIALIZED);
    syshost_destroy(inst);
    fake_host_free(&f);
}

// G1 stand-in (no port reaches nfp:user over IPC yet): the call order of a game's SDK client, with the player's hotkey
// on another thread while the game thread polls GetDeviceState.
static void *hotkey(void *arg) {
    SyshostInstance *inst = (SyshostInstance *)arg;
    struct timespec ts = { 0, 2000000 };
    nanosleep(&ts, NULL);
    char name[SYSHOST_NFP_NAME_MAX];
    syshost_nfp_cycle(inst, name, sizeof name);
    return NULL;
}
static void t_game_sequence_threaded(void) {
    tag_dir();
    put_dump("tag_b.bin", 0x15);
    FakeHost f;
    SyshostInstance *inst = mk(&f, 1);
    uint32_t root = syshost_service_open(inst, "nfp:user");
    R x;
    call(inst, root, 0, NULL, 0, &x);
    CHECK_EQ(go(inst, root, &x), 0);
    uint32_t u = x.r.objects[0];
    uint64_t ga;
    uint8_t *mcu = (uint8_t *)fake_guest_alloc(&f, 0x20, &ga);
    memset(mcu, 0, 0x20);
    uint32_t w[4] = { 0x1, 0, 0x2, 0 };   // aruid, mcu version
    call(inst, u, 0, w, 4, &x);
    x.q.a[0].addr = ga, x.q.a[0].size = 0x20, x.q.na = 1;
    CHECK_EQ(go(inst, u, &x), 0);
    call(inst, u, 23, NULL, 0, &x);
    CHECK_EQ(go(inst, u, &x), 0);
    CHECK_EQ(x.r.ncopy, 1);
    uint8_t *o;
    CHECK_EQ(with_out(inst, &f, u, 2, 8 * 10, 0, &o, &x), 0);
    uint32_t act = attach(inst, u, 17), deact = attach(inst, u, 18);
    CHECK_EQ(simple(inst, u, 3, 0, 0, 0), 0);
    pthread_t th;
    CHECK_EQ(pthread_create(&th, NULL, hotkey, inst), 0);
    int polls = 0;
    while (dev_state(inst, u) != SYSHOST_NFP_TAG_FOUND && polls < 5000) {
        struct timespec ts = { 0, 200000 };
        nanosleep(&ts, NULL);
        polls++;
    }
    pthread_join(th, NULL);
    CHECK_EQ(dev_state(inst, u), SYSHOST_NFP_TAG_FOUND);
    CHECK(f.event_signals[act] >= 1);
    CHECK_EQ(simple(inst, u, 5, 0, 0, 3), 0);
    CHECK_EQ(with_out(inst, &f, u, 16, 0x40, 0, &o, &x), 0);
    CHECK_EQ(o[0], ID[0]);
    CHECK_EQ(simple(inst, u, 7, 0, 0xABCD, 0), RC(128));
    uint8_t d[0xD8] = { 1, 2, 3 };
    CHECK_EQ(with_in(inst, &f, u, 12, 0xABCD, d, sizeof d), 0);
    CHECK_EQ(simple(inst, u, 10, 0, 0, 0), 0);
    CHECK_EQ(simple(inst, u, 6, 0, 0, 0), 0);
    CHECK_EQ(simple(inst, u, 4, 0, 0, 0), 0);
    CHECK_EQ(f.event_signals[deact], 1);                      // tap: lifted after the read
    CHECK_EQ(simple(inst, u, 1, 0, 0, 0), 0);
    CHECK(fake_host_log_has(&f, "[nfp] tag tag_b.bin found"));
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_off_by_default, "CONTRACTS 4.6"),
    TH_CASE(t_off_no_reader, "CONTRACTS 4.6 (version 2), 4.17"),
    TH_CASE(t_parse_dump_clear_fields, "CONTRACTS 4.6, docs/NFP.md"),
    TH_CASE(t_parse_id_file, "CONTRACTS 4.6, docs/NFP.md"),
    TH_CASE(t_scan_mount_read, "CONTRACTS 4.6"),
    TH_CASE(t_application_area_sidecar, "CONTRACTS 4.6"),
    TH_CASE(t_tap_and_hold, "CONTRACTS 4.6"),
    TH_CASE(t_folder_list_cycle, "CONTRACTS 4.6"),
    TH_CASE(t_finalize_reset_and_nfc, "CONTRACTS 4.6, 2.3"),
    TH_CASE(t_strict_unknown_is_fatal, "CONTRACTS 3.2"),
    TH_CASE(t_game_sequence_threaded, "CONTRACTS 4.6 (G1 stand-in)"),
};
TH_MAIN(cases)
