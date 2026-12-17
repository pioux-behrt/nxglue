// tools/rec/hhreplay.c: list a recording, or replay it against sys-host (golden test). SPDX-License-Identifier: MIT
//   hhreplay list <file>                       per (root, object, cmd): records, request / reply sizes; PCM, SHM counts
//   hhreplay golden <file> [--root R] [--mask root:name:cmd:where:off:len]... [-v] [--pcm [--pcm-expect <hex>]]
//   --pcm: the renderers run in lockstep (NXGLUE_DEBUG_TEST=audio_lockstep: one frame per RequestUpdate) into the hashing sink on a
//   fake clock, and the FNV-1a 64 of every rendered frame is printed ("hhreplay pcm: frames N nonzero M hash H"), so two
//   builds compare their audio on one recording (audio-host design 8.2). The recording's own PCM records came from the
//   device clock and are not comparable; --pcm-expect H makes a different hash exit 1.
// golden exit status: 0 every compared record matched (and at least one was compared); 1 a record differed;
//   3 nothing compared because sys-host has none of the recorded services yet (M0: the expected answer); 2 error.
#define _GNU_SOURCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "hhrec.h"
#include "replay.h"
#include "internal.h"
#include "../../src/front/nxglue_debug.h"

typedef struct Row { char root[128], name[128]; uint32_t cmd; long n; uint64_t req_min, req_max, resp_max, buf_max; } Row;

static int cmd_list(const char *path) {
    HhrecReader rd;
    if (hhrec_read_open(&rd, path) != 0) { fprintf(stderr, "hhreplay: %s\n", rd.error); return 2; }
    static Row rows[4096];
    int nrows = 0, k;
    long pcm = 0, shm = 0, meta = 0, pcm_stored = 0, pcm_nonzero = 0;
    uint64_t pcm_frames = 0;
    static HhrecRecord r;
    while ((k = hhrec_read_next(&rd, &r)) == 1) {
        if (r.kind == HHREC_META) {
            meta++;
            printf("meta: %.*s", (int)r.len, (const char *)r.payload);
            if (r.len && r.payload[r.len - 1] != '\n') printf("\n");
            continue;
        }
        if (r.kind == HHREC_PCM) {
            pcm++, pcm_frames += r.nframes;
            if (r.stored) {
                pcm_stored++;
                for (uint32_t i = 0; i < r.stored; i++)
                    if (r.bytes[i]) { pcm_nonzero++; break; }
            }
            continue;
        }
        if (r.kind == HHREC_SHM) { shm++; continue; }
        Row *w = NULL;
        for (int i = 0; i < nrows; i++)
            if (rows[i].cmd == r.cmd && !strcmp(rows[i].root, r.root) && !strcmp(rows[i].name, r.name)) w = &rows[i];
        if (!w && nrows < 4096) {
            w = &rows[nrows++];
            memset(w, 0, sizeof *w);
            snprintf(w->root, sizeof w->root, "%s", r.root);
            snprintf(w->name, sizeof w->name, "%s", r.name);
            w->cmd = r.cmd, w->req_min = ~0ull;
        }
        if (!w) continue;
        w->n++;
        if (r.req_size < w->req_min) w->req_min = r.req_size;
        if (r.req_size > w->req_max) w->req_max = r.req_size;
        if (r.resp_size > w->resp_max) w->resp_max = r.resp_size;
        for (int i = 0; i < r.nbuf; i++)
            if (r.buf[i].size > w->buf_max) w->buf_max = r.buf[i].size;
    }
    if (k < 0) fprintf(stderr, "hhreplay: %s\n", rd.error);
    printf("%-14s %-22s %5s %7s %13s %9s %10s\n", "root", "object", "cmd", "records", "request bytes", "reply max", "buffer max");
    for (int i = 0; i < nrows; i++)
        printf("%-14s %-22s %5u %7ld %6llu-%-6llu %9llu %10llu\n", rows[i].root, rows[i].name, rows[i].cmd, rows[i].n,
               (unsigned long long)rows[i].req_min, (unsigned long long)rows[i].req_max,
               (unsigned long long)rows[i].resp_max, (unsigned long long)rows[i].buf_max);
    printf("records %ld: meta %ld, pcm %ld (%llu frames, %ld stored raw, %ld of those not silent), shm %ld\n", rd.records,
           meta, pcm, (unsigned long long)pcm_frames, pcm_stored, pcm_nonzero, shm);
    if (rd.truncated_tail) printf("(the last record was cut short: the run ended while it was written)\n");
    hhrec_read_close(&rd);
    return k < 0 ? 2 : 0;
}

// Guest memory the recording's MEM records (kind 5) carry: one reserved window over their address span, mapped at the
// recorded guest addresses (g2h = window + (addr - lo)), next to the FakeHost arena (moved above the window if it overlaps).
static uint8_t *g_win;
static uint64_t g_lo, g_hi;
static void *rp_g2h(void *ctx, uint64_t a, uint64_t size, int write) {
    FakeHost *f = (FakeHost *)ctx;
    (void)write;
    if (a >= f->arena_base && a - f->arena_base <= f->arena_size && size <= f->arena_size - (a - f->arena_base))
        return f->arena + (a - f->arena_base);
    if (g_win && a >= g_lo && a + size >= a && a + size <= g_hi) return g_win + (a - g_lo);
    return NULL;
}
static void rp_mem(void *ctx, uint64_t addr, uint64_t size, const uint8_t *bytes) {
    (void)ctx;
    if (g_win && addr >= g_lo && addr + size <= g_hi) memcpy(g_win + (addr - g_lo), bytes, (size_t)size);
}
static int mem_prescan(const char *path, FakeHost *host) {
    HhrecReader rd;
    if (hhrec_read_open(&rd, path) != 0) return 0;   // (replay_file reports it)
    static HhrecRecord r;
    uint64_t lo = ~0ull, hi = 0;
    long n = 0;
    int k;
    while ((k = hhrec_read_next(&rd, &r)) == 1)
        if (r.kind == HHREC_MEM && r.stored) {
            n++;
            if (r.addr < lo) lo = r.addr;
            if (r.addr + r.stored > hi) hi = r.addr + r.stored;
        }
    hhrec_read_close(&rd);
    if (!n) return 0;
    lo &= ~0xFFFull, hi = (hi + 0xFFF) & ~0xFFFull;
    if (hi - lo > (1ull << 38) || hi >= (1ull << 47)) { fprintf(stderr, "hhreplay: MEM span 0x%llx-0x%llx too wide\n", (unsigned long long)lo, (unsigned long long)hi); return 1; }
    g_win = (uint8_t *)mmap(NULL, (size_t)(hi - lo), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (g_win == MAP_FAILED) { g_win = NULL; fprintf(stderr, "hhreplay: cannot reserve the MEM window\n"); return 1; }
    g_lo = lo, g_hi = hi;
    if (host->arena_base < hi && host->arena_base + host->arena_size > lo) {
        if (host->guest_abi == SYSHOST_GUEST_ILP32) { fprintf(stderr, "hhreplay: MEM span overlaps the 32-bit arena\n"); return 1; }
        host->arena_base = hi;
    }
    host->host.g2h = rp_g2h;
    return 0;
}

typedef struct HosTarget { SyshostInstance *inst; } HosTarget;
static uint32_t hos_open(void *ctx, const char *name) { return syshost_service_open(((HosTarget *)ctx)->inst, name); }
static int hos_request(void *ctx, uint32_t obj, const SyshostReq *q, SyshostResp *r) {
    return syshost_object_request(((HosTarget *)ctx)->inst, obj, q, r);
}
static void hos_release(void *ctx, uint32_t obj) { syshost_object_release(((HosTarget *)ctx)->inst, obj); }

static int cmd_golden(int argc, char **argv) {
    const char *path = argv[2];
    static ReplayMask masks[64];
    ReplayOptions o = { 0 };
    o.masks = masks;
    int pcm = 0;
    const char *pcm_expect = NULL;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc) o.only_root = argv[++i];
        else if (!strcmp(argv[i], "--mask") && i + 1 < argc && o.nmasks < 64) {
            if (replay_parse_mask(argv[++i], &masks[o.nmasks]) != 0) { fprintf(stderr, "hhreplay: bad mask %s\n", argv[i]); return 2; }
            o.nmasks++;
        } else if (!strcmp(argv[i], "-v")) o.verbose = 1;
        else if (!strcmp(argv[i], "--pcm")) pcm = 1;
        else if (!strcmp(argv[i], "--pcm-expect") && i + 1 < argc) pcm = 1, pcm_expect = argv[++i];
        else { fprintf(stderr, "hhreplay: unknown argument %s\n", argv[i]); return 2; }
    }
    FakeHost host;
    fake_host_init(&host, SYSHOST_GUEST_LP64, 256u << 20);
    if (mem_prescan(path, &host) != 0) return 2;
    if (pcm) nxglue_debug_setenv("NXGLUE_DEBUG_TEST:audio_lockstep", "1");
    HosTarget ht = { fake_instance(&host, NULL) };
    FakeClock clock;
    SyshostBackHashSink sink;
    if (pcm) {
        fake_clock_init(&clock, 0, 1700000000);
        syshost__back_sink_hash_init(&sink);
        SyshostBack b;
        fake_back(&b, &clock, &sink.sink, NULL, NULL);
        syshost__test_set_back(ht.inst, &b);
    }
    ReplayTarget t = { &ht, hos_open, hos_request, hos_release, rp_mem };
    ReplayStats st;
    int rc = replay_file(path, &t, &host, &o, &st);
    printf("hhreplay mem: %ld blocks mapped, replies hash %016llx\n", st.mem, (unsigned long long)st.reply_hash);
    printf("hhreplay golden %s%s%s: ipc %ld, compared %ld, same %ld, differ %ld, unimplemented %ld, skipped %ld, truncated in-buffers %ld (%s)\n",
           path, o.only_root ? " root " : "", o.only_root ? o.only_root : "", st.ipc, st.compared, st.same, st.differ,
           st.unimplemented, st.skipped, st.truncated, syshost_version_string());
    if (rc != 0) { fprintf(stderr, "hhreplay: %s\n", st.first_diff); rc = 2; }
    else if (st.differ) rc = 1;
    else if (!st.compared) rc = st.unimplemented ? 3 : 2;
    syshost_destroy(ht.inst);
    if (pcm) {
        char hex[20];
        snprintf(hex, sizeof hex, "%016llx", (unsigned long long)sink.hash);
        printf("hhreplay pcm: frames %llu nonzero %llu submits %llu streams %u hash %s\n", (unsigned long long)sink.frames,
               (unsigned long long)sink.nonzero_frames, (unsigned long long)sink.submits, sink.opened, hex);
        if (pcm_expect && strcmp(pcm_expect, hex) != 0) {
            printf("hhreplay pcm: hash %s, expected %s\n", hex, pcm_expect);
            if (rc == 0) rc = 1;
        }
    }
    fake_host_free(&host);
    return rc;
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "list")) return cmd_list(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "golden")) return cmd_golden(argc, argv);
    fprintf(stderr, "usage: hhreplay list <file> | golden <file> [--root R] [--mask root:name:cmd:where:off:len] [-v] [--pcm [--pcm-expect H]]\n");
    return 2;
}
