// tests/golden/synth.c: a synthetic recording (no game data): the committed fixture of the replay path. Written at test
// time, never stored. Service "hhtest:echo" (a test double, never a real service): cmd 0 returns an "IEcho" object;
// IEcho cmd 1 answers its request bytes reversed and writes out-buffer b0 = in-buffer a0 XOR 0xFF.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE 1
#include "synth.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../tools/rec/hhrec.h"

typedef struct B { uint8_t p[4096]; size_t n; } B;
static void put(B *b, const void *s, size_t n) { memcpy(b->p + b->n, s, n), b->n += n; }
static void u8(B *b, uint32_t v) { uint8_t x = (uint8_t)v; put(b, &x, 1); }
static void u16(B *b, uint32_t v) { u8(b, v), u8(b, v >> 8); }
static void u32(B *b, uint32_t v) { u16(b, v), u16(b, v >> 16); }
static void u64(B *b, uint64_t v) { u32(b, (uint32_t)v), u32(b, (uint32_t)(v >> 32)); }
static void str(B *b, const char *s) { u16(b, (uint32_t)strlen(s)), put(b, s, strlen(s)); }

static void ipc_head(B *b, uint64_t seq, uint32_t obj, uint32_t cmd, const char *name, const void *req, uint32_t rq,
                     const void *resp, uint32_t rs) {
    u64(b, seq), u64(b, seq * 1000);
    u32(b, obj), u32(b, 4), u32(b, cmd), u32(b, 0), u32(b, rq), u32(b, rs);
    str(b, name), str(b, "hhtest:echo");
    put(b, req, rq), put(b, resp, rs);
    u8(b, 0), u8(b, 0), u8(b, 0), u8(b, 0);
}
static void buf(B *b, char kind, int phase, const uint8_t *d, uint32_t n) {
    u8(b, (uint8_t)kind), u8(b, (uint32_t)phase), u16(b, 0);
    u64(b, 0x7100001000ull), u64(b, n), u64(b, hhrec_fnv(HHREC_FNV_SEED, d, n)), u32(b, n);
    put(b, d, n);
}

int synth_write(const char *path, int corrupt) {
    FILE *f = fopen(path, "wb");
    if (!f || hhrec_write_header(f)) return -1;
    const char meta[] = "port=synthetic\nrev=0\n";
    hhrec_write_record(f, HHREC_META, meta, sizeof meta - 1);
    B b = { { 0 }, 0 };
    ipc_head(&b, 1, 1, 0, "hhtest:echo", NULL, 0, NULL, 0);
    u8(&b, 0);                                  // no buffers
    u8(&b, 1), u32(&b, 2), str(&b, "IEcho");    // one new object
    hhrec_write_record(f, HHREC_IPC, b.p, (uint32_t)b.n);
    for (int k = 0; k < 3; k++) {
        b.n = 0;
        char req[8], resp[8];
        snprintf(req, sizeof req, "hello%d", k);
        for (int i = 0; i < 6; i++) resp[i] = req[5 - i];
        if (corrupt && k == 2) resp[0] ^= 1;
        uint8_t in[16], out[16];
        for (int i = 0; i < 16; i++) in[i] = (uint8_t)(i * 3 + k), out[i] = (uint8_t)(in[i] ^ 0xFF);
        ipc_head(&b, 2 + (uint64_t)k, 2, 1, "IEcho", req, 6, resp, 6);
        u8(&b, 2);
        buf(&b, 'a', 0, in, 16);
        buf(&b, 'b', 1, out, 16);
        u8(&b, 0);
        hhrec_write_record(f, HHREC_IPC, b.p, (uint32_t)b.n);
    }
    b.n = 0;
    float pcm[8] = { 0, 0.5f, 0, -0.5f, 0, 0, 0, 0 };
    u32(&b, 1), u64(&b, 0), u32(&b, 4), u32(&b, 2), u32(&b, 1), u64(&b, hhrec_fnv(HHREC_FNV_SEED, pcm, sizeof pcm));
    u32(&b, sizeof pcm), put(&b, pcm, sizeof pcm);
    hhrec_write_record(f, HHREC_PCM, b.p, (uint32_t)b.n);
    b.n = 0;
    uint8_t shm[32] = { 1, 2, 3 };
    str(&b, "hid"), u64(&b, 5), u64(&b, sizeof shm), u64(&b, hhrec_fnv(HHREC_FNV_SEED, shm, sizeof shm)), u32(&b, sizeof shm);
    put(&b, shm, sizeof shm);
    hhrec_write_record(f, HHREC_SHM, b.p, (uint32_t)b.n);
    return fclose(f) == 0 ? 0 : -1;
}

#ifdef SYNTH_MAIN
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: synth <out.hhrec> [corrupt]\n"); return 2; }
    return synth_write(argv[1], argc > 2) ? 1 : 0;
}
#endif
