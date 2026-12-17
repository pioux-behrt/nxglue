// tests/unit/t_services.c: the library services (syshost_services.h, CONTRACTS 4.17). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../th.h"
#include "../fake/fake.h"
#include "svc.h"
#include "mii_rec.h"
#include "syshost_services.h"
#include "syshost_nfp.h"
#include "syshost_sysdata.h"
#include "syshost_romfs.h"
#include "syshost_setup.h"
#include <sys/wait.h>
#include "../../src/front/nxglue_debug.h"

typedef struct Rig { FakeHost f; FakeClock clock; SyshostInstance *inst; int quits, vib; uint32_t vib_handle; float vib_lo, vib_hi; } Rig;

static void hook_quit(void *ctx, const char *why) { (void)why; ((Rig *)ctx)->quits++; }
static void hook_vib(void *ctx, uint32_t h, float lo, float hi) {
    Rig *g = (Rig *)ctx;
    g->vib++, g->vib_handle = h, g->vib_lo = lo, g->vib_hi = hi;
}
static int romfs_calls;
static struct SyshostRomfs *hook_romfs(void *ctx, char *why, size_t n) { (void)ctx; romfs_calls++; snprintf(why, n, "no game here"); return NULL; }

static void rig_open(Rig *g, uint32_t port_services) {
    memset(g, 0, sizeof *g);
    fake_host_init(&g->f, SYSHOST_GUEST_LP64, 2u << 20);
    fake_clock_init(&g->clock, 0, 1700000000);
    g->inst = fake_instance(&g->f, NULL);
    SyshostBack b;
    fake_back(&b, &g->clock, NULL, NULL, NULL);
    syshost__test_set_back(g->inst, &b);
    SyshostServicesConfig c = {sizeof c, port_services, 0x0100ABCD00004000ull, "1.0.2", g, hook_romfs, hook_quit, hook_vib, 0, 0, NULL, NULL, NULL, NULL};
    CHECK_EQ(syshost_services_setup(g->inst, &c), port_services == 0);
}
static void rig_close(Rig *g) {
    syshost_destroy(g->inst);
    fake_host_free(&g->f);
}

static uint32_t call(Rig *g, uint32_t obj, uint32_t cmd, const void *in, uint32_t in_size, SyshostReq *q, SyshostResp *r) {
    SyshostReq local;
    if (!q) { memset(&local, 0, sizeof local); q = &local; }
    q->size = sizeof *q, q->type = 4, q->cmd = cmd, q->data = (const uint8_t *)in, q->data_size = in_size;
    memset(r, 0xCC, sizeof *r);
    r->size = sizeof *r, r->data_size = 0, r->ncopy = r->nmove = r->nobjects = 0;
    CHECK_EQ(syshost_object_request(g->inst, obj, q, r), SYSHOST_OK);
    return r->result;
}
static uint32_t sub(Rig *g, uint32_t obj, uint32_t cmd) {   // a command that hands out one object
    SyshostResp r;
    CHECK_EQ(call(g, obj, cmd, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    return r.objects[0];
}
static uint64_t u64_at(const SyshostResp *r, uint32_t off) { uint64_t v; memcpy(&v, r->data + off, 8); return v; }
static uint32_t u32_at(const SyshostResp *r, uint32_t off) { uint32_t v; memcpy(&v, r->data + off, 4); return v; }

static void t_off_unless_template(void) {
    Rig g;
    rig_open(&g, 6);   // a port with its own six service files: auto = off, names answer 0 as before
    CHECK_EQ(syshost_services_on(g.inst), 0);
    CHECK_EQ(syshost_service_open(g.inst, "acc:u0"), 0);
    CHECK_EQ(syshost_service_open(g.inst, "fsp-srv"), 0);
    CHECK(syshost_service_open(g.inst, "csrng") != 0);   // (the services that were there before stay)
    rig_close(&g);
    FakeHost f;   // no setup at all: off
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 20);
    SyshostInstance *inst = fake_instance(&f, NULL);
    CHECK_EQ(syshost_services_on(inst), 0);
    CHECK_EQ(syshost_service_open(inst, "time:u"), 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}
static void t_setting_forces(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", "on");
    Rig g;
    memset(&g, 0, sizeof g);
    fake_host_init(&g.f, SYSHOST_GUEST_LP64, 1u << 20);
    g.inst = fake_instance(&g.f, NULL);
    SyshostServicesConfig c = {sizeof c, 6, 0, NULL, &g, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL};
    CHECK_EQ(syshost_services_setup(g.inst, &c), 1);
    CHECK(syshost_service_open(g.inst, "set") != 0);
    rig_close(&g);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", "off");
    rig_open(&g, 6);   // (rig_open expects off for port_services != 0)
    CHECK_EQ(syshost_service_open(g.inst, "set"), 0);
    rig_close(&g);
}

// version 2: a list turns on only the families it names; the port value (syshost_services_select) is used when the
// setting is not set; nfp in the list turns the amiibo reader on ("on" does not); with the services on and the reader off,
// nfp:user still opens (version 2 of the reader: "no reader" answers, CONTRACTS 4.6)
static int reader_on(SyshostInstance *inst) {
    SyshostNfpStatus st;
    memset(&st, 0, sizeof st), st.size = sizeof st;
    return syshost_nfp_status(inst, &st) == SYSHOST_OK && st.enabled;
}
static void t_list_select(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", NULL), unsetenv("SYSHOST_NFP");
    Rig g;
    rig_open(&g, 6);   // auto: off for a port with its own copies
    CHECK_EQ(syshost_services_select(g.inst, "acc,nfp"), 1);
    CHECK_EQ(syshost_services_on(g.inst), 1);
    CHECK(syshost_service_open(g.inst, "acc:u0") != 0);
    const char *others[] = {"lm", "apm", "appletOE", "aoc:u", "pctl", "pctl:s", "fsp-srv", "set", "set:sys", "time:u", "hid", "caps:u", "nim:eca", "btm:u"};
    for (size_t i = 0; i < sizeof others / sizeof others[0]; i++) CHECK_EQ(syshost_service_open(g.inst, others[i]), 0);
    CHECK(syshost_service_open(g.inst, "nfp:user") != 0);   // nfp in the list: the reader on (no syshost_nfp_setup)
    CHECK_EQ(reader_on(g.inst), 1);
    CHECK_EQ(syshost_services_select(g.inst, "time:u set"), 1);   // a service name selects its family; space separates too
    CHECK(syshost_service_open(g.inst, "time:s") != 0);
    CHECK(syshost_service_open(g.inst, "set:sys") != 0);
    CHECK_EQ(syshost_service_open(g.inst, "acc:u0"), 0);
    CHECK(syshost_service_open(g.inst, "nfp:user") != 0 && !reader_on(g.inst));   // (no reader)
    CHECK_EQ(syshost_services_select(g.inst, "on"), 1);       // on = every IPC family, not nfp
    CHECK(syshost_service_open(g.inst, "pctl:r") != 0);
    CHECK(syshost_service_open(g.inst, "nfp:user") != 0 && !reader_on(g.inst));
    CHECK_EQ(syshost_services_select(g.inst, "nfp"), 0);      // nfp alone: no IPC family
    CHECK_EQ(syshost_services_on(g.inst), 0);
    CHECK(syshost_service_open(g.inst, "nfp:user") != 0);
    CHECK_EQ(syshost_services_select(g.inst, "bogus"), 0);    // names nothing: WARN, auto (off here)
    CHECK_EQ(syshost_service_open(g.inst, "acc:u0"), 0);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", "aoc");                     // the setting wins over the port value
    CHECK_EQ(syshost_services_select(g.inst, "acc"), 1);
    CHECK(syshost_service_open(g.inst, "aoc:u") != 0);
    CHECK_EQ(syshost_service_open(g.inst, "acc:u0"), 0);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", "off");
    CHECK_EQ(syshost_services_select(g.inst, "acc"), 0);
    CHECK_EQ(syshost_service_open(g.inst, "acc:u0"), 0);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", NULL);
    setenv("SYSHOST_NFP", "0", 1);                            // a port value: the environment is not read (owner 12-06)
    CHECK_EQ(syshost_services_select(g.inst, "acc,nfp"), 1);
    CHECK(syshost_service_open(g.inst, "nfp:user") != 0 && reader_on(g.inst));
    unsetenv("SYSHOST_NFP");
    rig_close(&g);
    // select before setup: the value holds through the setup
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 20);
    SyshostInstance *inst = fake_instance(&f, NULL);
    CHECK_EQ(syshost_services_select(inst, "acc"), 1);
    CHECK(syshost_service_open(inst, "acc:u0") != 0);
    SyshostServicesConfig c = {sizeof c, 6, 0, NULL, NULL, NULL, NULL, NULL, 0, 0, NULL, NULL, NULL, NULL};
    CHECK_EQ(syshost_services_setup(inst, &c), 1);
    CHECK(syshost_service_open(inst, "acc:u0") != 0);
    CHECK_EQ(syshost_service_open(inst, "set"), 0);
    char big[200];
    memset(big, 0x61, sizeof big - 1), big[sizeof big - 1] = 0;
    CHECK_EQ(syshost_services_select(inst, big), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_services_select(NULL, "acc"), SYSHOST_E_INVALID);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_account(void) {
    Rig g;
    rig_open(&g, 0);
    uint32_t acc = syshost_service_open(g.inst, "acc:u0");
    CHECK(acc != 0);
    SyshostResp r;
    CHECK_EQ(call(&g, acc, 0, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.data_size, 4);
    CHECK_EQ(u32_at(&r, 0), 1);
    CHECK_EQ(call(&g, acc, 4, NULL, 0, NULL, &r), 0);   // GetLastOpenedUser = the local user
    uint8_t uid[16];
    memcpy(uid, r.data, 16);
    CHECK(uid[0] != 0);
    CHECK_EQ(call(&g, acc, 1, uid, 16, NULL, &r), 0);
    CHECK_EQ(r.data[0], 1);
    uint32_t prof = sub(&g, acc, 5);
    CHECK_EQ(call(&g, prof, 1, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.data_size, 0x38);
    CHECK(!memcmp(r.data, uid, 16));
    CHECK_STR((const char *)r.data + 24, "Player");
    // ListOpenContextStoredUsers writes zeros over the whole buffer
    SyshostReq q;
    memset(&q, 0, sizeof q);
    uint64_t ga;
    uint8_t *buf = (uint8_t *)fake_guest_alloc(&g.f, 0x80, &ga);
    memset(buf, 0xAB, 0x80);
    q.nb = 1, q.b[0].addr = ga, q.b[0].size = 0x80;
    CHECK_EQ(call(&g, acc, 131, NULL, 0, &q, &r), 0);
    for (int i = 0; i < 0x80; i++) CHECK_EQ(buf[i], 0);
    syshost_object_release(g.inst, prof);
    syshost_object_release(g.inst, acc);
    rig_close(&g);
}

static void t_applet(void) {
    Rig g;
    rig_open(&g, 0);
    uint32_t oe = syshost_service_open(g.inst, "appletOE");
    uint32_t proxy = sub(&g, oe, 0), common = sub(&g, proxy, 0), self = sub(&g, proxy, 1), fns = sub(&g, proxy, 20);
    SyshostResp r;
    CHECK_EQ(call(&g, common, 0, NULL, 0, NULL, &r), 0);   // GetEventHandle: signalled, FocusStateChanged waiting
    CHECK_EQ(r.ncopy, 1);
    uint32_t ev = r.copy_handles[0] - 0x1000;
    CHECK_EQ(g.f.event_signaled[ev], 1);
    CHECK_EQ(call(&g, common, 1, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 15);
    CHECK_EQ(g.f.event_signaled[ev], 0);
    CHECK_EQ(call(&g, common, 1, NULL, 0, NULL, &r), (128u | 3u << 9));   // no message
    CHECK_EQ(call(&g, common, 60, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 1920);
    CHECK_EQ(u32_at(&r, 4), 1080);
    // PopLaunchParameter(PreselectedUser) once: an IStorage of 0x88 bytes with the local user
    uint32_t kind = 2;
    CHECK_EQ(call(&g, fns, 1, &kind, 4, NULL, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    uint32_t st = r.objects[0], acc = sub(&g, st, 0);
    syshost_object_release(g.inst, st);   // (the accessor keeps the bytes)
    CHECK_EQ(call(&g, acc, 0, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 0x88);
    SyshostReq q;
    memset(&q, 0, sizeof q);
    uint64_t ga;
    uint8_t *buf = (uint8_t *)fake_guest_alloc(&g.f, 0x88, &ga);
    q.nb = 1, q.b[0].addr = ga, q.b[0].size = 0x88;
    uint64_t off = 0;
    CHECK_EQ(call(&g, acc, 11, &off, 8, &q, &r), 0);
    uint32_t magic;
    memcpy(&magic, buf, 4);
    CHECK_EQ(magic, 0xC79497CA);
    syshost_object_release(g.inst, acc);
    CHECK_EQ(call(&g, fns, 1, &kind, 4, NULL, &r), (128u | 2u << 9));   // popped already
    CHECK_EQ(call(&g, fns, 23, NULL, 0, NULL, &r), 0);
    CHECK_STR((const char *)r.data, "1.0.2");
    CHECK_EQ(call(&g, fns, 21, NULL, 0, NULL, &r), 0);   // GetDesiredLanguage: syshost_system's code
    CHECK(u64_at(&r, 0) != 0);
    // library applets: the launchable event is signalled (CreateLibraryApplet waits on it); a created applet has finished
    CHECK_EQ(call(&g, self, 9, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.ncopy, 1);
    CHECK_EQ(g.f.event_signaled[r.copy_handles[0] - 0x1000], 1);
    uint32_t lac = sub(&g, proxy, 11);
    uint64_t ssz = 0x20;
    CHECK_EQ(call(&g, lac, 10, &ssz, 8, NULL, &r), 0);   // CreateStorage (in-data)
    CHECK_EQ(r.nobjects, 1);
    syshost_object_release(g.inst, r.objects[0]);
    uint32_t aid[2] = {0x0c, 0};
    CHECK_EQ(call(&g, lac, 0, aid, 8, NULL, &r), 0);   // CreateLibraryApplet(controller)
    CHECK_EQ(r.nobjects, 1);
    uint32_t la = r.objects[0];
    CHECK_EQ(call(&g, la, 0, NULL, 0, NULL, &r), 0);   // GetAppletStateChangedEvent: signalled
    CHECK_EQ(g.f.event_signaled[r.copy_handles[0] - 0x1000], 1);
    CHECK_EQ(call(&g, la, 10, NULL, 0, NULL, &r), 0);  // Start
    CHECK_EQ(call(&g, la, 1, NULL, 0, NULL, &r), 0);   // IsCompleted
    CHECK_EQ(r.data[0], 1);
    CHECK_EQ(call(&g, la, 101, NULL, 0, NULL, &r), 0);   // PopOutData: ControllerSupportResultInfo
    CHECK_EQ(r.nobjects, 1);
    uint32_t os = r.objects[0], oacc = sub(&g, os, 0);
    CHECK_EQ(call(&g, oacc, 0, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 0xc);
    syshost_object_release(g.inst, oacc);
    syshost_object_release(g.inst, os);
    CHECK_EQ(call(&g, la, 101, NULL, 0, NULL, &r), (128u | 2u << 9));   // once
    CHECK_EQ(call(&g, la, 30, NULL, 0, NULL, &r), 0);   // GetResult
    syshost_object_release(g.inst, la);
    CHECK_EQ(call(&g, self, 0, NULL, 0, NULL, &r), 0);   // Exit -> the port's quit hook
    CHECK_EQ(g.quits, 1);
    // a reset starts the queue over
    CHECK_EQ(syshost_reset(g.inst), SYSHOST_OK);
    CHECK_EQ(call(&g, common, 1, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 15);
    rig_close(&g);
}

static void t_fs(void) {
    char dir[] = "/tmp/hh-svc-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("NXGLUE_SAVE_DIR", dir, 1);
    Rig g;
    rig_open(&g, 0);
    uint32_t fsp = syshost_service_open(g.inst, "fsp-srv");
    SyshostResp r;
    CHECK_EQ(call(&g, fsp, 200, NULL, 0, NULL, &r), (2u | 1001u << 9));   // the hook gave no RomFS
    CHECK_EQ(romfs_calls, 1);
    CHECK_EQ(call(&g, fsp, 200, NULL, 0, NULL, &r), (2u | 1001u << 9));   // (once per boot)
    CHECK_EQ(romfs_calls, 1);
    uint8_t attr[0x48] = {0};
    attr[0x8 + 0x18] = 1;   // SaveDataType Account
    CHECK_EQ(call(&g, fsp, 51, attr, sizeof attr, NULL, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    uint32_t fs = r.objects[0];
    uint64_t pa;
    char *path = (char *)fake_guest_alloc(&g.f, 0x301, &pa);
    snprintf(path, 0x301, "/game.sav");
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.nx = 1, q.x[0].addr = pa, q.x[0].size = 0x301;
    uint64_t create[2] = {0, 16};
    CHECK_EQ(call(&g, fs, 0, create, 16, &q, &r), 0);   // CreateFile(size 16)
    CHECK_EQ(call(&g, fs, 0, create, 16, &q, &r), (2u | 2u << 9));   // exists
    CHECK_EQ(call(&g, fs, 7, NULL, 0, &q, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 1);
    uint32_t mode = 3;
    CHECK_EQ(call(&g, fs, 8, &mode, 4, &q, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    uint32_t file = r.objects[0];
    uint64_t da;
    char *data = (char *)fake_guest_alloc(&g.f, 16, &da);
    memcpy(data, "hello, services", 16);
    SyshostReq w;
    memset(&w, 0, sizeof w);
    w.na = 1, w.a[0].addr = da, w.a[0].size = 16;
    uint64_t wr[3] = {0, 0, 16};
    CHECK_EQ(call(&g, file, 1, wr, 24, &w, &r), 0);
    memset(data, 0, 16);
    SyshostReq rd;
    memset(&rd, 0, sizeof rd);
    rd.nb = 1, rd.b[0].addr = da, rd.b[0].size = 16;
    CHECK_EQ(call(&g, file, 0, wr, 24, &rd, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 16);
    CHECK_STR(data, "hello, services");
    syshost_object_release(g.inst, file);
    // the host file is where every port kept it: <save root>/save_1/game.sav
    char host[512];
    snprintf(host, sizeof host, "%s/save_1/game.sav", dir);
    CHECK(access(host, F_OK) == 0);
    // OpenDirectory("/", files) -> one entry
    snprintf(path, 0x301, "/");
    mode = 2;
    CHECK_EQ(call(&g, fs, 9, &mode, 4, &q, &r), 0);
    uint32_t d = r.objects[0];
    CHECK_EQ(call(&g, d, 1, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 1);
    uint64_t ea;
    uint8_t *ents = (uint8_t *)fake_guest_alloc(&g.f, 0x310 * 2, &ea);
    SyshostReq dr;
    memset(&dr, 0, sizeof dr);
    dr.nb = 1, dr.b[0].addr = ea, dr.b[0].size = 0x310 * 2;
    CHECK_EQ(call(&g, d, 0, NULL, 0, &dr, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 1);
    CHECK_STR((const char *)ents, "game.sav");
    CHECK_EQ(ents[0x304], 1);
    syshost_object_release(g.inst, d);
    snprintf(path, 0x301, "/../escape");   // never outside the folder
    CHECK_EQ(call(&g, fs, 2, NULL, 0, &q, &r), (2u | 6001u << 9));
    syshost_object_release(g.inst, fs);
    rig_close(&g);
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    CHECK_EQ(system(cmd), 0);
}

static void t_time_set_misc(void) {
    Rig g;
    rig_open(&g, 0);
    uint32_t tu = syshost_service_open(g.inst, "time:u");
    uint32_t clock = sub(&g, tu, 0), tz = sub(&g, tu, 3);
    SyshostResp r;
    CHECK_EQ(call(&g, clock, 0, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 1700000000);   // the back-end clock's wall time
    int64_t t = 86400 + 3600;              // 1970-01-02 01:00:00 UTC
    CHECK_EQ(call(&g, tz, 100, &t, 8, NULL, &r), 0);
    CHECK_EQ(r.data_size, 0x20);
    CHECK_EQ(r.data[0] | r.data[1] << 8, 1970);
    CHECK_EQ(r.data[2], 1);
    CHECK_EQ(r.data[3], 2);
    CHECK_EQ(r.data[4], 1);
    CHECK_EQ(call(&g, tu, 20, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.ncopy, 1);
    CHECK(r.copy_handles[0] != 0);
    uint32_t set = syshost_service_open(g.inst, "set");
    uint32_t one = 1;
    CHECK_EQ(call(&g, set, 2, &one, 4, NULL, &r), 0);   // MakeLanguageCode(AmericanEnglish)
    CHECK(!memcmp(r.data, "en-US", 5));
    CHECK_EQ(call(&g, set, 0, NULL, 0, NULL, &r), 0);
    CHECK(u64_at(&r, 0) != 0);
    uint32_t aoc = syshost_service_open(g.inst, "aoc:u");
    CHECK_EQ(call(&g, aoc, 5, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 0x0100ABCD00005000ull);
    uint32_t pctl = syshost_service_open(g.inst, "pctl:a");
    uint32_t ps = sub(&g, pctl, 0);
    CHECK_EQ(call(&g, ps, 1031, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.data[0], 0);
    uint32_t btm = syshost_service_open(g.inst, "btm:u");   // GetCore -> IBtmUserCore; Acquire*Event = true + an event
    CHECK(btm != 0);
    uint32_t core = sub(&g, btm, 0);
    CHECK(core != 0);
    static const uint32_t acq[4] = {0, 17, 26, 33};
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(call(&g, core, acq[i], NULL, 0, NULL, &r), 0);
        CHECK_EQ(r.data[0], 1);
        CHECK_EQ(r.ncopy, 1);
        CHECK(r.copy_handles[0] != 0);
    }
    CHECK_EQ(call(&g, core, 5, NULL, 0, NULL, &r), 0);   // any other command: success
    rig_close(&g);
}

static void t_hid_vibration_vsync(void) {
    Rig g;
    rig_open(&g, 0);
    uint32_t hid = syshost_service_open(g.inst, "hid");
    uint32_t res = sub(&g, hid, 0);
    SyshostResp r;
    uint64_t hold[2] = {0, 1};   // aruid, horizontal
    CHECK_EQ(call(&g, hid, 120, hold, 16, NULL, &r), 0);
    CHECK_EQ(call(&g, res, 0, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.ncopy, 1);
    CHECK(g.inst->svc->hid_map != NULL);
    uint32_t ht;
    memcpy(&ht, g.inst->svc->hid_map + 0x3E200 + 8, 4);
    CHECK_EQ(ht, 1);
    CHECK_EQ(g.inst->svc->hid_map[0x3E200 + 0x0C], 1);
    uint8_t vib[20] = {0};
    uint32_t h = 0x03000001;
    float v[4] = {0.5f, 160.f, 0.25f, 320.f};
    memcpy(vib, &h, 4), memcpy(vib + 4, v, 16);
    CHECK_EQ(call(&g, hid, 201, vib, 20, NULL, &r), 0);
    CHECK_EQ(g.vib, 1);
    CHECK_EQ(g.vib_handle, 0x03000001);
    CHECK(g.vib_lo == 0.5f && g.vib_hi == 0.25f);
    // the vsync event: one event, signalled at 60 Hz on the back-end clock
    uint32_t rd = 0, rd2 = 0;
    CHECK_EQ(syshost_vsync_event(g.inst, &rd), SYSHOST_OK);
    CHECK_EQ(syshost_vsync_event(g.inst, &rd2), SYSHOST_OK);
    CHECK_EQ(rd, rd2);
    fake_clock_advance(&g.clock, 51000000);   // 51 ms: 3 vsyncs (16.7, 33.3, 50.0 ms)
    CHECK_EQ(g.f.event_signals[rd - 0x1000], 3);
    rig_close(&g);
}

// h2-lite (version 3): the gaps the 14 ports' own copies filled (proposal sys-host/20261205-h2-lite)
static void t_h2lite_mii(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", NULL);
    Rig g;
    rig_open(&g, 0);   // auto: on, mii included (version 5, shape sdk-rows-2 h)
    CHECK(syshost_service_open(g.inst, "mii:e") != 0);
    CHECK_EQ(syshost_services_select(g.inst, "off"), 0);
    CHECK_EQ(syshost_service_open(g.inst, "mii:e"), 0);   // off: no mii
    CHECK_EQ(syshost_services_select(g.inst, "acc,hid"), 1);
    CHECK_EQ(syshost_service_open(g.inst, "mii:u"), 0);   // a list without mii: no mii
    CHECK(syshost_service_open(g.inst, "acc:u0") != 0);
    CHECK_EQ(syshost_services_select(g.inst, "on"), 1);
    CHECK(syshost_service_open(g.inst, "mii:u") != 0);    // on: mii
    CHECK_EQ(syshost_services_select(g.inst, "mii"), 1);   // mii alone is an IPC family: services on
    CHECK_EQ(syshost_services_on(g.inst), 1);
    CHECK_EQ(syshost_service_open(g.inst, "acc:u0"), 0);
    CHECK_EQ(syshost_services_select(g.inst, "acc,mii:e"), 1);   // a service name selects the family
    uint32_t mu = syshost_service_open(g.inst, "mii:u"), me = syshost_service_open(g.inst, "mii:e");
    CHECK(mu != 0 && me != 0);
    uint32_t db = sub(&g, mu, 0);   // GetDatabaseService
    SyshostResp r;
    SyshostReq q;
    uint32_t flag;
    CHECK_EQ(call(&g, db, 0, NULL, 0, NULL, &r), 0);   // IsUpdated: false
    CHECK_EQ(r.data_size, 1);
    CHECK_EQ(r.data[0], 0);
    flag = 1;   // GetCount: the database source holds the one placeholder; the default source the six defaults
    CHECK_EQ(call(&g, db, 2, &flag, 4, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 1);
    flag = 2;
    CHECK_EQ(call(&g, db, 2, &flag, 4, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 6);
    flag = 3;
    CHECK_EQ(call(&g, db, 2, &flag, 4, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 7);
    // Get1(database): one CharInfo, the placeholder; a buffer too small for the defaults too: BufferTooSmall
    uint64_t ga;
    uint8_t *buf = (uint8_t *)fake_guest_alloc(&g.f, 0x80 * 8, &ga);
    memset(&q, 0, sizeof q);
    q.nb = 1, q.b[0].addr = ga, q.b[0].size = 0x58;
    flag = 1;
    CHECK_EQ(call(&g, db, 4, &flag, 4, &q, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 1);
    CHECK_EQ(syshost__mii_charinfo_verify(buf), 0);
    CHECK(!memcmp(buf, syshost__mii_placeholder_id(), 16));
    flag = 3;
    CHECK_EQ(call(&g, db, 4, &flag, 4, &q, &r), 126u | 2u << 9);
    // Get(all): CharInfoElement 0x5c, source word 0 (database) then 1 (default)
    q.b[0].size = 0x5c * 7;
    CHECK_EQ(call(&g, db, 3, &flag, 4, &q, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 7);
    uint32_t src;
    memcpy(&src, buf + 0x58, 4);
    CHECK_EQ(src, 0);
    memcpy(&src, buf + 0x5c + 0x58, 4);
    CHECK_EQ(src, 1);
    // Get3(database): one StoreData with both CRCs
    q.b[0].size = 0x44;
    flag = 1;
    CHECK_EQ(call(&g, db, 9, &flag, 4, &q, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 1);
    CHECK(syshost__mii_storedata_valid(buf));
    // UpdateLatest(placeholder, database): NotUpdated; a stranger: NotFound; the default source only: NotFound
    uint8_t in[0x5c];
    syshost__mii_charinfo(MII_PLACEHOLDER, in);
    flag = 1;
    memcpy(in + 0x58, &flag, 4);
    CHECK_EQ(call(&g, db, 5, in, sizeof in, NULL, &r), 126u | 3u << 9);
    flag = 2;
    memcpy(in + 0x58, &flag, 4);
    CHECK_EQ(call(&g, db, 5, in, sizeof in, NULL, &r), 126u | 4u << 9);
    syshost__mii_charinfo(0, in);
    flag = 1;
    memcpy(in + 0x58, &flag, 4);
    CHECK_EQ(call(&g, db, 5, in, sizeof in, NULL, &r), 126u | 4u << 9);
    // BuildDefault(5): a valid CharInfo; BuildDefault(6): InvalidArgument; BuildRandom(female): valid, gender 1
    uint32_t a3[3] = {5, 0, 0};
    CHECK_EQ(call(&g, db, 7, a3, 4, NULL, &r), 0);
    CHECK_EQ(r.data_size, 0x58);
    CHECK_EQ(syshost__mii_charinfo_verify(r.data), 0);
    a3[0] = 6;
    CHECK_EQ(call(&g, db, 7, a3, 4, NULL, &r), 126u | 1u << 9);
    a3[0] = 3, a3[1] = 1, a3[2] = 3;   // (age all, female, race all)
    CHECK_EQ(call(&g, db, 6, a3, 12, NULL, &r), 0);
    CHECK_EQ(syshost__mii_charinfo_verify(r.data), 0);
    CHECK_EQ(r.data[0x28], 1);
    // FindIndex(placeholder id): 0; another id: -1
    uint8_t fi[0x14] = {0};
    memcpy(fi, syshost__mii_placeholder_id(), 16);
    CHECK_EQ(call(&g, db, 11, fi, sizeof fi, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 0);
    fi[0] ^= 1;
    CHECK_EQ(call(&g, db, 11, fi, sizeof fi, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 0xFFFFFFFFu);
    CHECK_EQ(call(&g, db, 99, NULL, 0, NULL, &r), 0);  // unknown: ok, 0x10 zero bytes
    CHECK_EQ(r.data_size, 0x10);
    CHECK_EQ(g.inst->svc->mii_root, 1);
    CHECK_EQ(g.inst->svc->mii_db[2], 3);
    CHECK_EQ(g.inst->svc->mii_db_other, 1);
    CHECK_EQ(call(&g, me, 3, NULL, 0, NULL, &r), 0);   // the root's other commands: ok
    syshost_reset(g.inst);   // the counts are logged and cleared at a reset
    CHECK_EQ(g.inst->svc->mii_root, 0);
    CHECK_EQ(g.inst->svc->mii_db[2], 0);
    rig_close(&g);
}

static void t_h2lite_values(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", NULL);
    Rig g;
    rig_open(&g, 0);
    SyshostResp r;
    // acc: the user_name menu row (owner 12-06: default Player, the player types it; read at each call; at most 31
    // bytes, NUL kept, cut at a whole UTF-8 character, control characters dropped, "" = Player)
    uint32_t acc = syshost_service_open(g.inst, "acc:u0");
    uint32_t prof = sub(&g, acc, 5);
    CHECK_EQ(call(&g, prof, 1, NULL, 0, NULL, &r), 0);
    CHECK_EQ(r.data_size, 0x38);
    CHECK_STR((const char *)r.data + 24, "Player");
    CHECK_EQ(syshost_menu_set(g.inst, "user_name", "Zelda", SYSHOST_ORIGIN_MENU), SYSHOST_OK);
    CHECK_EQ(call(&g, prof, 1, NULL, 0, NULL, &r), 0);
    CHECK_STR((const char *)r.data + 24, "Zelda");
    CHECK_EQ(syshost_menu_set(g.inst, "user_name", "0123456789abcdef0123456789abcdefXYZ", SYSHOST_ORIGIN_INI), SYSHOST_OK);
    CHECK_EQ(call(&g, prof, 1, NULL, 0, NULL, &r), 0);
    CHECK_EQ(memcmp(r.data + 24, "0123456789abcdef0123456789abcde", 31), 0);
    CHECK_EQ(r.data[24 + 31], 0);
    CHECK_EQ(syshost_menu_set(g.inst, "user_name", "  A\x01" "b\xff c \t", SYSHOST_ORIGIN_MENU), SYSHOST_OK);
    CHECK_EQ(call(&g, prof, 0, NULL, 0, NULL, &r), 0);
    CHECK_STR((const char *)r.data + 24, "Ab c");
    // 16 x U+00E9 = 32 bytes: cut to 15 (30 bytes), never half a character
    CHECK_EQ(syshost_menu_set(g.inst, "user_name", "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"
                                                   "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", SYSHOST_ORIGIN_MENU), SYSHOST_OK);
    CHECK_EQ(call(&g, prof, 0, NULL, 0, NULL, &r), 0);
    CHECK_EQ(strlen((const char *)r.data + 24), 30u);
    CHECK_EQ(syshost_menu_set(g.inst, "user_name", "", SYSHOST_ORIGIN_MENU), SYSHOST_OK);
    CHECK_EQ(call(&g, prof, 0, NULL, 0, NULL, &r), 0);
    CHECK_STR((const char *)r.data + 24, "Player");
    // am GetDefaultDisplayResolution: NXGLUE_DEBUG_FACT=display_w (default 1920; out of range = 1920), height 1080
    uint32_t oe = syshost_service_open(g.inst, "appletOE");
    uint32_t proxy = sub(&g, oe, 0), common = sub(&g, proxy, 0);
    CHECK_EQ(call(&g, common, 60, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 1920);
    CHECK_EQ(u32_at(&r, 4), 1080);
    nxglue_debug_setenv("NXGLUE_DEBUG_FACT:display_w", "2560");
    CHECK_EQ(call(&g, common, 60, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 2560);
    CHECK_EQ(u32_at(&r, 4), 1080);
    nxglue_debug_setenv("NXGLUE_DEBUG_FACT:display_w", "-5");
    CHECK_EQ(call(&g, common, 60, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u32_at(&r, 0), 1920);
    nxglue_debug_setenv("NXGLUE_DEBUG_FACT:display_w", NULL);
    // aoc:u GetAddOnContentBaseId = the program id + 0x1000 (the per-port value the copies hard-coded)
    uint32_t aoc = syshost_service_open(g.inst, "aoc:u");
    CHECK_EQ(call(&g, aoc, 5, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 0x0100ABCD00005000ull);
    // am GetDisplayVersion = the port's display_version
    uint32_t fns = sub(&g, proxy, 20);
    CHECK_EQ(call(&g, fns, 23, NULL, 0, NULL, &r), 0);
    CHECK_STR((const char *)r.data, "1.0.2");
    rig_close(&g);
    // NXGLUE_USER_NAME env (read at start) still wins and locks the row
    setenv("NXGLUE_USER_NAME", "Link", 1);
    rig_open(&g, 0);
    acc = syshost_service_open(g.inst, "acc:u0");
    prof = sub(&g, acc, 5);
    CHECK_EQ(syshost_menu_set(g.inst, "user_name", "Zelda", SYSHOST_ORIGIN_MENU), SYSHOST_E_LOCKED);
    CHECK_EQ(call(&g, prof, 1, NULL, 0, NULL, &r), 0);
    CHECK_STR((const char *)r.data + 24, "Link");
    unsetenv("NXGLUE_USER_NAME");
    rig_close(&g);
}

static void t_h2lite_sysdata(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:services", NULL), nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin", NULL), nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", NULL);
    char dir[] = "/tmp/hh-sysdata-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("NXGLUE_SYSDATA_DIR", dir, 1);
    char path[256];
    snprintf(path, sizeof path, "%s/0100000000000806.romfs", dir);
    FILE *fp = fopen(path, "wb");
    CHECK(fp != NULL);
    for (int i = 0; i < 300; i++) fputc(i & 0xFF, fp);
    fclose(fp);
    Rig g;
    rig_open(&g, 0);
    uint32_t fsp = syshost_service_open(g.inst, "fsp-srv");
    SyshostResp r;
    uint8_t in[16] = {0};
    uint64_t id = 0x0100000000000802ull;   // not dumped, not listed: (2, 1001) as before
    memcpy(in + 8, &id, 8);
    CHECK_EQ(call(&g, fsp, 202, in, sizeof in, NULL, &r), (2u | 1001u << 9));
    CHECK_EQ(r.nobjects, 0);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", "0100000000000802");   // listed: the empty stand-in
    CHECK_EQ(call(&g, fsp, 202, in, sizeof in, NULL, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    uint32_t st = r.objects[0];
    CHECK_EQ(call(&g, st, 4, NULL, 0, NULL, &r), 0);   // GetSize
    CHECK_EQ(u64_at(&r, 0), SYSHOST_SYSDATA_EMPTY_SIZE);
    syshost_object_release(g.inst, st);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:sysdata_standin_ids", NULL);
    id = 0x0100000000000806ull;   // the player's dumped archive
    memcpy(in + 8, &id, 8);
    CHECK_EQ(call(&g, fsp, 202, in, sizeof in, NULL, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    st = r.objects[0];
    CHECK_EQ(call(&g, st, 4, NULL, 0, NULL, &r), 0);
    CHECK_EQ(u64_at(&r, 0), 300);
    SyshostReq q;
    memset(&q, 0, sizeof q);
    uint64_t ga;
    uint8_t *buf = (uint8_t *)fake_guest_alloc(&g.f, 0x40, &ga);
    memset(buf, 0xEE, 0x40);
    q.nb = 1, q.b[0].addr = ga, q.b[0].size = 0x40;
    uint64_t rd[2] = {0x100, 0x40};   // Read(offset 0x100, size 0x40): 44 bytes left in the file
    CHECK_EQ(call(&g, st, 0, rd, sizeof rd, &q, &r), 0);
    CHECK_EQ(buf[0], 0x00);
    CHECK_EQ(buf[43], 43);
    syshost_object_release(g.inst, st);
    rig_close(&g);
    unlink(path);
    rmdir(dir);
    unsetenv("NXGLUE_SYSDATA_DIR");
}

// version 4 (proposal sys-host/20261206-fs-open-hook): the defaults a NULL hook falls back to, the file-opened hook
// (once per file change, in read order), the game-data floor (a short RomFS: the library's message and exit 3)
static char v4_dir[64];
static char v4_seen[8][64];
static int v4_nseen, v4_def_vib, v4_def_open;
static struct SyshostRomfs *v4_open(void *ctx, char *why, size_t n) {
    (void)ctx;
    v4_def_open++;
    SyshostRomfsOpen o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o, o.folder = v4_dir;
    return syshost_romfs_open(&o, why, n);
}
static void v4_file(void *ctx, const char *path) {
    (void)ctx;
    if (v4_nseen < 8) snprintf(v4_seen[v4_nseen++], sizeof v4_seen[0], "%s", path);
}
static void v4_vib(void *ctx, uint32_t h, float lo, float hi) { (void)ctx, (void)h, (void)lo, (void)hi; v4_def_vib++; }
static void v4_write(const char *rel, char fill) {
    char p[160];
    snprintf(p, sizeof p, "%s/%s", v4_dir, rel);
    FILE *f = fopen(p, "wb");
    CHECK(f != NULL);
    for (int i = 0; i < 64; i++) fputc(fill, f);
    fclose(f);
}
static SyshostInstance *v4_setup(FakeHost *f, uint32_t min) {
    fake_host_init(f, SYSHOST_GUEST_LP64, 2u << 20);
    SyshostInstance *inst = fake_instance(f, NULL);
    SyshostServicesConfig d;
    memset(&d, 0, sizeof d);
    d.size = sizeof d, d.romfs_open = v4_open, d.vibration = v4_vib;
    CHECK_EQ(syshost_services_defaults(inst, &d), SYSHOST_OK);
    SyshostServicesConfig c;   // no romfs_open / vibration of its own: the defaults answer
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.title_id = 0x0100ABCD00001000ull, c.romfs_files_min = min, c.romfs_file = v4_file;
    c.romfs_expected = "the test game's has 2", c.app_name = "t_services";
    CHECK_EQ(syshost_services_setup(inst, &c), 1);
    return inst;
}
static uint32_t v4_call(FakeHost *f, SyshostInstance *inst, uint32_t obj, uint32_t cmd, const void *in, uint32_t n,
                        SyshostReq *q, SyshostResp *r) {
    (void)f;
    SyshostReq local;
    if (!q) { memset(&local, 0, sizeof local); q = &local; }
    q->size = sizeof *q, q->type = 4, q->cmd = cmd, q->data = (const uint8_t *)in, q->data_size = n;
    memset(r, 0, sizeof *r);
    r->size = sizeof *r;
    CHECK_EQ(syshost_object_request(inst, obj, q, r), SYSHOST_OK);
    return r->result;
}
static void t_fs_v4(void) {
    snprintf(v4_dir, sizeof v4_dir, "/tmp/hh-v4-XXXXXX");
    CHECK(mkdtemp(v4_dir) != NULL);
    v4_write("a.bin", 'a');
    v4_write("b.bin", 'b');
    FakeHost f;
    SyshostInstance *inst = v4_setup(&f, 2);
    uint32_t fsp = syshost_service_open(inst, "fsp-srv");
    SyshostResp r;
    CHECK_EQ(v4_call(&f, inst, fsp, 200, NULL, 0, NULL, &r), 0);   // the default open (no port hook)
    CHECK_EQ(v4_def_open, 1);
    CHECK_EQ(r.nobjects, 1);
    uint32_t st = r.objects[0];
    struct SyshostRomfs *img = inst->svc->romfs;
    CHECK(img != NULL);
    SyshostRomfsFile fa, fb;
    CHECK_EQ(syshost_romfs_file(img, (uint32_t)syshost_romfs_find(img, "a.bin"), &fa), 0);
    CHECK_EQ(syshost_romfs_file(img, (uint32_t)syshost_romfs_find(img, "b.bin"), &fb), 0);
    uint64_t ba;
    uint8_t *buf = (uint8_t *)fake_guest_alloc(&f, 64, &ba);
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.nb = 1, q.b[0].addr = ba, q.b[0].size = 64;
    uint64_t rd[2] = {fa.start, 16};
    CHECK_EQ(v4_call(&f, inst, st, 0, rd, sizeof rd, &q, &r), 0);
    CHECK_EQ(buf[0], 'a');
    rd[0] = fa.start + 16;   // the same file: no second call
    CHECK_EQ(v4_call(&f, inst, st, 0, rd, sizeof rd, &q, &r), 0);
    rd[0] = fb.start;
    CHECK_EQ(v4_call(&f, inst, st, 0, rd, sizeof rd, &q, &r), 0);
    CHECK_EQ(buf[0], 'b');
    rd[0] = fa.start;
    CHECK_EQ(v4_call(&f, inst, st, 0, rd, sizeof rd, &q, &r), 0);
    CHECK_EQ(v4_nseen, 3);
    CHECK(!strcmp(v4_seen[0], "a.bin") && !strcmp(v4_seen[1], "b.bin") && !strcmp(v4_seen[2], "a.bin"));
    // hid SendVibrationValue with no port hook: the default
    uint32_t hid = syshost_service_open(inst, "hid");
    uint8_t vv[20] = {0};
    CHECK_EQ(v4_call(&f, inst, hid, 201, vv, sizeof vv, NULL, &r), 0);
    CHECK_EQ(v4_def_vib, 1);
    syshost_object_release(inst, st);
    syshost_destroy(inst);
    fake_host_free(&f);
    // the floor: 2 files, 3 needed -> the library's message and exit 3 (in a child)
    fflush(NULL);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        FakeHost cf;
        SyshostInstance *ci = v4_setup(&cf, 3);
        uint32_t cfsp = syshost_service_open(ci, "fsp-srv");
        SyshostResp cr;
        v4_call(&cf, ci, cfsp, 200, NULL, 0, NULL, &cr);
        _exit(0);   // (not reached: the check exits 3)
    }
    int ws = 0;
    CHECK_EQ(waitpid(pid, &ws, 0), pid);
    CHECK(WIFEXITED(ws));
    CHECK_EQ(WEXITSTATUS(ws), SYSHOST_EXIT_NO_GAMEDATA);
    char p[160];
    snprintf(p, sizeof p, "%s/a.bin", v4_dir), unlink(p);
    snprintf(p, sizeof p, "%s/b.bin", v4_dir), unlink(p);
    rmdir(v4_dir);
}

static const th_case cases[] = {
    TH_CASE(t_off_unless_template, "CONTRACTS 4.17"),
    TH_CASE(t_setting_forces, "CONTRACTS 4.17"),
    TH_CASE(t_list_select, "CONTRACTS 4.17 (version 2)"),
    TH_CASE(t_account, "CONTRACTS 4.17"),
    TH_CASE(t_applet, "CONTRACTS 4.17"),
    TH_CASE(t_fs, "CONTRACTS 4.17"),
    TH_CASE(t_time_set_misc, "CONTRACTS 4.17"),
    TH_CASE(t_hid_vibration_vsync, "CONTRACTS 4.17"),
    TH_CASE(t_h2lite_mii, "CONTRACTS 4.17 (version 5)"),
    TH_CASE(t_h2lite_values, "CONTRACTS 4.17 (version 3)"),
    TH_CASE(t_h2lite_sysdata, "CONTRACTS 4.17 (version 3)"),
    TH_CASE(t_fs_v4, "CONTRACTS 4.17 (version 4)"),
};
TH_MAIN(cases)
