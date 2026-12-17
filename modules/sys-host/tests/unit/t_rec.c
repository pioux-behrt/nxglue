// tests/unit/t_rec.c: the characterisation recorder (tools/rec/hhrec.h) and the replay engine (tools/rec/replay.c),
// on synthetic data only. SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"
#include "../golden/synth.h"
#include "../../tools/rec/hhrec.h"
#include "../../tools/rec/replay.h"
#include "../../src/front/nxglue_debug.h"

static char path_in_tmp[300];
static const char *tmp_path(const char *name) {
    snprintf(path_in_tmp, sizeof path_in_tmp, "%s/%s", th_tmpdir(), name);
    return path_in_tmp;
}

static void t_writer_env_roundtrip(void) {   // the port-side calls, as a port would make them
    const char *p = tmp_path("w.hhrec");
    nxglue_debug_setenv("NXGLUE_DEBUG_TRACE:rec", p);
    nxglue_debug_setenv("NXGLUE_DEBUG_TRACE:rec_services", "audren:u,time:");
    nxglue_debug_setenv("NXGLUE_DEBUG_TRACE:rec_max", "2");
    nxglue_debug_setenv("NXGLUE_DEBUG_TRACE:rec_buf_kb", "1");
    static int svc_audren, svc_renderer, svc_time, svc_clock, svc_fs;
    CHECK(hhrec_on());
    hhrec_meta("port", "test");
    uint32_t params[4] = { 48000, 240, 2, 0x39564552 };
    HhrecIpc *r = hhrec_ipc_begin(&svc_audren, "audren:u", 4, 0, params, sizeof params, 1, 0);
    CHECK(r != NULL);
    const void *objs[1] = { &svc_renderer };
    const char *names[1] = { "IAudioRenderer" };
    hhrec_ipc_end(r, 0, NULL, 0, 0, 0, objs, names, 1);
    static uint8_t in[3000], out[64];
    for (int i = 0; i < 3000; i++) in[i] = (uint8_t)i;
    for (int k = 0; k < 3; k++) {   // (NXGLUE_DEBUG_TRACE=rec_max=2: the third is not kept)
        r = hhrec_ipc_begin(&svc_renderer, "IAudioRenderer", 4, 4, NULL, 0, 0, 0);
        if (k == 2) { CHECK(r == NULL); break; }
        CHECK(r != NULL);
        hhrec_ipc_buf(r, 'a', 0, 0x7100000000ull, in, sizeof in, 0);
        memset(out, 0x40 + k, sizeof out);
        hhrec_ipc_buf(r, 'b', 0, 0x7100004000ull, out, sizeof out, 1);
        uint32_t resp = 0x1234;
        hhrec_ipc_end(r, 0, &resp, 4, 0, 0, NULL, NULL, 0);
    }
    CHECK(hhrec_ipc_begin(&svc_fs, "fsp-srv", 4, 1, NULL, 0, 0, 0) == NULL);   // (filtered out)
    r = hhrec_ipc_begin(&svc_time, "time:u", 4, 0, NULL, 0, 0, 0);
    const void *co[1] = { &svc_clock };
    const char *cn[1] = { "ISystemClock" };
    hhrec_ipc_end(r, 0, NULL, 0, 0, 1, co, cn, 1);
    uint64_t t = 1700000000;
    r = hhrec_ipc_begin(&svc_clock, "ISystemClock", 4, 0, NULL, 0, 0, 0);
    CHECK(r != NULL);   // (a child of a wanted root is wanted)
    hhrec_ipc_end(r, 0, &t, 8, 0, 0, NULL, NULL, 0);
    float pcm[480] = { 0 };
    pcm[5] = 0.5f;
    hhrec_pcm(&svc_renderer, 0, pcm, 240, 2, 1);
    hhrec_shm("hid", in, 64);
    hhrec_close();

    HhrecReader rd;
    CHECK(hhrec_read_open(&rd, p) == 0);
    HhrecRecord rec;
    int kinds[8] = { 0 }, ipc = 0;
    while (hhrec_read_next(&rd, &rec) == 1) {
        kinds[rec.kind]++;
        if (rec.kind != HHREC_IPC) continue;
        ipc++;
        if (ipc == 1) {
            CHECK_STR(rec.name, "audren:u");
            CHECK_STR(rec.root, "audren:u");
            CHECK(rec.obj == 1 && rec.req_size == 16 && memcmp(rec.req, params, 16) == 0 && rec.ncopy_in == 1);
            CHECK(rec.nobj == 1 && rec.obj_id[0] == 2);
            CHECK_STR(rec.obj_name[0], "IAudioRenderer");
        } else if (ipc <= 3) {
            CHECK_STR(rec.root, "audren:u");
            CHECK(rec.obj == 2 && rec.cmd == 4 && rec.nbuf == 2);
            CHECK(rec.buf[0].kind == 'a' && rec.buf[0].phase == 0 && rec.buf[0].size == 3000 && rec.buf[0].stored == 1024);
            CHECK_EQ(rec.buf[0].hash, hhrec_fnv(HHREC_FNV_SEED, in, 3000));   // (the hash covers all of it)
            CHECK(rec.buf[1].kind == 'b' && rec.buf[1].phase == 1 && rec.buf[1].stored == 64 && rec.buf[1].bytes[0] == 0x40 + ipc - 2);
            CHECK(rec.resp_size == 4 && rec.resp[0] == 0x34);
        } else if (ipc == 5) {
            CHECK_STR(rec.name, "ISystemClock");
            CHECK_STR(rec.root, "time:u");
            CHECK(rec.resp_size == 8 && memcmp(rec.resp, &t, 8) == 0);
        }
    }
    CHECK_EQ(ipc, 5);
    CHECK_EQ(kinds[HHREC_META], 2);   // (port=, and the closing dropped_over_cap=)
    CHECK_EQ(kinds[HHREC_PCM], 1);
    CHECK_EQ(kinds[HHREC_SHM], 1);
    hhrec_read_close(&rd);
}
static void t_writer_off_is_noop(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_TRACE:rec", NULL);
    static int s;
    CHECK(!hhrec_on());
    CHECK(hhrec_ipc_begin(&s, "audren:u", 4, 0, NULL, 0, 0, 0) == NULL);
    hhrec_ipc_end(NULL, 0, NULL, 0, 0, 0, NULL, NULL, 0);
    hhrec_pcm(&s, 0, NULL, 0, 2, 1);
    hhrec_close();
}
static void t_reader_rejects_bad_files(void) {
    const char *p = tmp_path("bad.hhrec");
    FILE *f = fopen(p, "wb");
    fputs("NOTHHREC", f);
    fclose(f);
    HhrecReader rd;
    CHECK(hhrec_read_open(&rd, p) == -1 && strstr(rd.error, "not an HHREC001"));
    f = fopen(p, "wb");
    hhrec_write_header(f);
    uint8_t short_ipc[10] = { 0 };
    hhrec_write_record(f, HHREC_IPC, short_ipc, sizeof short_ipc);
    fclose(f);
    CHECK(hhrec_read_open(&rd, p) == 0);
    HhrecRecord r;
    CHECK(hhrec_read_next(&rd, &r) == -1 && strstr(rd.error, "too short"));
    hhrec_read_close(&rd);
}

// ---- replay against test doubles
typedef struct Echo { FakeHost *mem; int broken; } Echo;
static uint32_t echo_open(void *ctx, const char *name) { (void)ctx; return strcmp(name, "hhtest:echo") ? 0 : 100; }
static int echo_request(void *ctx, uint32_t obj, const SyshostReq *q, SyshostResp *r) {
    Echo *e = (Echo *)ctx;
    if (obj == 100 && q->cmd == 0) { r->objects[r->nobjects++] = 200; return SYSHOST_OK; }
    if (obj != 200 || q->cmd != 1) return SYSHOST_E_NOT_FOUND;
    for (uint32_t i = 0; i < q->data_size; i++) r->data[i] = q->data[q->data_size - 1 - i];
    r->data_size = q->data_size;
    const uint8_t *in = (const uint8_t *)fake_h(e->mem, q->a[0].addr);
    uint8_t *out = (uint8_t *)fake_h(e->mem, q->b[0].addr);
    for (uint64_t i = 0; i < q->b[0].size; i++) out[i] = (uint8_t)(in[i] ^ (e->broken ? 0xFE : 0xFF));
    return SYSHOST_OK;
}
static void t_replay_synthetic_same(void) {
    const char *p = tmp_path("s.hhrec");
    CHECK(synth_write(p, 0) == 0);
    FakeHost mem;
    fake_host_init(&mem, SYSHOST_GUEST_LP64, 1 << 20);
    Echo e = { &mem, 0 };
    ReplayTarget t = { &e, echo_open, echo_request, NULL, NULL };
    ReplayStats st;
    CHECK(replay_file(p, &t, &mem, NULL, &st) == 0);
    CHECK_EQ(st.ipc, 4);
    CHECK_EQ(st.compared, 4);
    CHECK_EQ(st.same, 4);
    CHECK_EQ(st.differ, 0);
    CHECK(st.pcm == 1 && st.shm == 1 && st.meta == 1);
    CHECK_EQ(mem.arena_used, 0);   // (buffers are freed after each record)
    fake_host_free(&mem);
}
static void t_replay_finds_differences(void) {
    const char *p = tmp_path("c.hhrec");
    CHECK(synth_write(p, 1) == 0);   // the recorded reply of the last call is wrong
    FakeHost mem;
    fake_host_init(&mem, SYSHOST_GUEST_LP64, 1 << 20);
    Echo e = { &mem, 0 };
    ReplayTarget t = { &e, echo_open, echo_request, NULL, NULL };
    ReplayStats st;
    CHECK(replay_file(p, &t, &mem, NULL, &st) == 0);
    CHECK(st.same == 3 && st.differ == 1 && strstr(st.first_diff, "reply byte 0x0"));
    // a mask on that byte hides it
    ReplayMask m;
    CHECK(replay_parse_mask("hhtest:echo:IEcho:1:r:0:1", &m) == 0);
    CHECK_STR(m.root, "hhtest:echo");
    CHECK_STR(m.name, "IEcho");
    CHECK(m.cmd == 1 && m.where == 'r' && m.off == 0 && m.len == 1);
    ReplayOptions o = { 0 };
    o.masks = &m, o.nmasks = 1;
    CHECK(replay_file(p, &t, &mem, &o, &st) == 0 && st.same == 4 && st.differ == 0);
    // a target that writes the wrong out-buffer
    CHECK(synth_write(p, 0) == 0);
    e.broken = 1;
    CHECK(replay_file(p, &t, &mem, NULL, &st) == 0);
    CHECK(st.same == 1 && st.differ == 3 && strstr(st.first_diff, "out buffer byte 0x0"));
    fake_host_free(&mem);
}
static uint32_t hos_open(void *ctx, const char *name) { return syshost_service_open((SyshostInstance *)ctx, name); }
static int hos_request(void *ctx, uint32_t obj, const SyshostReq *q, SyshostResp *r) {
    return syshost_object_request((SyshostInstance *)ctx, obj, q, r);
}
static void t_replay_against_syshost_is_unimplemented(void) {   // M0: no service is in the library yet
    const char *p = tmp_path("h.hhrec");
    CHECK(synth_write(p, 0) == 0);
    FakeHost mem;
    fake_host_init(&mem, SYSHOST_GUEST_LP64, 1 << 20);
    SyshostInstance *inst = fake_instance(&mem, NULL);
    ReplayTarget t = { inst, hos_open, hos_request, NULL, NULL };
    ReplayStats st;
    CHECK(replay_file(p, &t, &mem, NULL, &st) == 0);
    CHECK_EQ(st.compared, 0);
    CHECK_EQ(st.unimplemented, 1);   // the root's own record
    CHECK_EQ(st.skipped, 3);         // its child's records: the object was never created
    CHECK_EQ(mem.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&mem);
}
static void t_mask_parse_buffers(void) {
    ReplayMask m;
    CHECK(replay_parse_mask("audren:u:IAudioRenderer:4:b0:64:8", &m) == 0);
    CHECK_STR(m.root, "audren:u");
    CHECK_STR(m.name, "IAudioRenderer");
    CHECK(m.cmd == 4 && m.where == 'b' && m.index == 0 && m.off == 64 && m.len == 8);
    CHECK(replay_parse_mask("time:u:ISteadyClock:0:c1:0:24", &m) == 0 && m.where == 'c' && m.index == 1);
    CHECK(replay_parse_mask("nonsense", &m) == -1);
    CHECK(replay_parse_mask("a:b:1:z:0:1x", &m) == -1);
}
static uint64_t mem_seen_addr, mem_seen_size;
static uint8_t mem_seen_first;
static void mem_cb(void *ctx, uint64_t addr, uint64_t size, const uint8_t *bytes) {
    (void)ctx;
    mem_seen_addr = addr, mem_seen_size = size, mem_seen_first = bytes[0];
}
static void t_mem_record_roundtrip_and_replay(void) {   // kind 5: guest memory a service read, mapped again by a replay
    const char *p = tmp_path("mem.hhrec");
    FILE *f = fopen(p, "wb");
    CHECK(f && hhrec_write_header(f) == 0);
    uint8_t b[8 + 8 + 8 + 4 + 16] = { 0 };
    uint64_t addr = 0x7100123000ull, size = 16, h = 7;
    uint32_t stored = 16;
    memcpy(b, &addr, 8), memcpy(b + 8, &size, 8), memcpy(b + 16, &h, 8), memcpy(b + 24, &stored, 4);   // (little-endian host)
    b[28] = 0x5A;
    CHECK(hhrec_write_record(f, HHREC_MEM, b, sizeof b) == 0);
    fclose(f);
    HhrecReader rd;
    CHECK(hhrec_read_open(&rd, p) == 0);
    HhrecRecord rec;
    CHECK(hhrec_read_next(&rd, &rec) == 1 && rec.kind == HHREC_MEM && rec.addr == addr && rec.size == 16 && rec.stored == 16 && rec.bytes[0] == 0x5A);
    CHECK(hhrec_read_next(&rd, &rec) == 0);
    hhrec_read_close(&rd);
    FakeHost fh;
    fake_host_init(&fh, SYSHOST_GUEST_LP64, 1u << 20);
    ReplayTarget t = { NULL, echo_open, echo_request, NULL, mem_cb };
    ReplayStats st;
    CHECK(replay_file(p, &t, &fh, NULL, &st) == 0);
    CHECK(st.mem == 1 && mem_seen_addr == addr && mem_seen_size == 16 && mem_seen_first == 0x5A);
    fake_host_free(&fh);
}
static const th_case cases[] = {
    TH_CASE(t_mem_record_roundtrip_and_replay, "tools/rec/hhrec.h kind 5"),
    TH_CASE(t_writer_env_roundtrip, "tools/rec/hhrec.h"),
    TH_CASE(t_writer_off_is_noop, "tools/rec/hhrec.h"),
    TH_CASE(t_reader_rejects_bad_files, "tools/rec/hhrec.h"),
    TH_CASE(t_replay_synthetic_same, "tools/rec/replay.h"),
    TH_CASE(t_replay_finds_differences, "tools/rec/replay.h"),
    TH_CASE(t_replay_against_syshost_is_unimplemented, "CONTRACTS 3.1"),
    TH_CASE(t_mask_parse_buffers, "tools/rec/replay.h"),
};
TH_MAIN(cases)
