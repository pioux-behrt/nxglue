// tools/sdkbind/tests/t_modef_tol.c: the mode-F comparator's per-row PCM tolerance (sdkdiff_rt.c sb_tol; the
// codec.opus family only, max 8 LSB per int16 sample, nothing else may differ). A fake row and
// a fake twin write the DecodeOpusInterleaved outputs (struct byte, consumed, sample count, PCM, result); the twin
// is skewed one way per case and sb_both must agree or not. SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "cpu.h"
typedef void (*NxrtSdkFn)(void);
typedef struct NxrtSdkSlot { NxrtSdkFn fn; const void *env; int32_t skip; uint32_t twin; } NxrtSdkSlot;
static NxrtSdkSlot nxglue_sdk_slots[2];
#define SB_PREFIX "T"
#include "../sb_jpegw.h"   // (sdkbind embeds it in front of sdkdiff_rt.c)
#include "../sdkdiff_rt.c"
static const SbRowRef *sb_row_find(const char *name) { (void)name; return 0; }
static void sb_fuzz_all(const Cpu *c) { (void)c; }   // (the generated fuzz-all of a dual build: none here)

#define NS 480
static _Alignas(64) uint8_t blk[0x2000];   // T at 0x100, consumed at 0x200, count at 0x300, PCM at 0x400
static void *g2h(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx, (void)n, (void)w; return (void *)(uintptr_t)a; }
static SbEnv env = {sizeof env, NULL, g2h, NULL, NULL};
static int16_t base[NS];
static struct { int at[4], d[4], nd, cnt, rc, st, all; } tw;   // the twin's skew

static void row(Cpu *c, const void *ev) {
    const SbEnv *e = ev;
    uint8_t *t = e->g2h(e->ctx, c->x[0], 1, 1);
    *t = 7;
    uint64_t cons = 100;
    memcpy(e->g2h(e->ctx, c->x[1], 8, 1), &cons, 8);
    int32_t n = NS;
    memcpy(e->g2h(e->ctx, c->x[2], 4, 1), &n, 4);
    memcpy(e->g2h(e->ctx, c->x[3], NS * 2, 1), base, NS * 2);
    c->x[0] = 0;
}
static void twin(Cpu *c) {
    *(uint8_t *)(uintptr_t)c->x[0] = (uint8_t)(7 + tw.st);
    uint64_t cons = 100;
    memcpy((void *)(uintptr_t)c->x[1], &cons, 8);
    int32_t n = NS + tw.cnt;
    memcpy((void *)(uintptr_t)c->x[2], &n, 4);
    int16_t s[NS];
    memcpy(s, base, sizeof s);
    for (int i = 0; tw.all && i < NS; i++) if (s[i] > -32000 && s[i] < 32000) s[i] = (int16_t)(s[i] + tw.all);   // (a uniform shift)
    for (int i = 0; i < tw.nd; i++) s[tw.at[i]] = (int16_t)(s[tw.at[i]] + tw.d[i]);
    memcpy((void *)(uintptr_t)c->x[3], s, sizeof s);
    c->x[0] = (uint32_t)tw.rc;
}
static int one(const char *name) {
    static Cpu c;
    memset(&c, 0, sizeof c);
    memset(blk, 0, sizeof blk);
    uintptr_t b = (uintptr_t)blk;
    c.x[0] = b + 0x100, c.x[1] = b + 0x200, c.x[2] = b + 0x300, c.x[3] = b + 0x400, c.x[4] = NS * 2, c.x[5] = b + 0x1800, c.x[6] = 16;
    sb_name[0] = name;
    return sb_both(0, 'i', &c, row, twin, 1);
}

static const char *ver = "libopus 1.5.2-fixed";
static const char *get_ver(void) { return ver; }
static int one_corrupt(const char *name, int mark) { sb_tc.corrupt = mark; int g = one(name); sb_tc.corrupt = 0; return g; }
static void stream(const char *key, const char *ref_unused) { (void)ref_unused; sb_tc.key = key; sb_tc.lsb = sb_lsb_for(key, NULL); sb_tc.max = 0; sb_tc.over = 0; }

int main(void) {
    const char *dec = sb_tol[0].row, *other = "_ZN2zz4pure3addEii";
    int fails = 0;
    for (int i = 0; i < NS; i++) base[i] = (int16_t)(i * 97 - 20000);
    base[10] = 255, base[11] = -1, base[12] = 32766, base[13] = -32767;   // (carries across the byte boundary, edges)
    nxglue_sdk_slots[0].env = &env;
    sb_dec_version = get_ver;
    const char *ovf = "t_modef_overrides.tsv";   // (cwd: the test script's scratch dir)
    FILE *of = fopen(ovf, "w");
    if (!of) return 2;
    fputs("# key\tversion\tmax LSB\tref\nStreamA\tlibopus 1.5.2\t21\t#171\nStreamB\tlibopus 1.1.2\t30\t#171\n", of);
    fclose(of);
    if (sb_ov_load(ovf) || sb_nov != 2) printf("FAIL override file load (%zu rows)\n", sb_nov), fails++;
    remove(ovf);
#define CASE(desc, want, nm, ...) do { memset(&tw, 0, sizeof tw); __VA_ARGS__; int got = one(nm); \
        printf("%s %s (got %d, want %d)\n", got == (want) ? "ok  " : "FAIL", desc, got, want); fails += got != (want); } while (0)
    CASE("identical outputs agree", 0, dec, (void)0);
    CASE("1-LSB diffs (+1/-1, byte carries, edges) pass", 0, dec,
         tw.nd = 4, tw.at[0] = 10, tw.d[0] = 1, tw.at[1] = 11, tw.d[1] = 1, tw.at[2] = 12, tw.d[2] = 1, tw.at[3] = 13, tw.d[3] = -1);
    CASE("a 10-LSB diff passes (default limit)", 0, dec, tw.nd = 2, tw.at[0] = 3, tw.d[0] = 10, tw.at[1] = 200, tw.d[1] = -10);
    unsigned long samp = sb_tol_samples;
    CASE("an 11-LSB diff fails", 1, dec, tw.nd = 2, tw.at[0] = 3, tw.d[0] = 1, tw.at[1] = 200, tw.d[1] = 11);
    CASE("a 1-LSB diff plus a different sample count fails", 1, dec, tw.nd = 1, tw.at[0] = 3, tw.d[0] = 1, tw.cnt = -1);
    CASE("a different return code fails", 1, dec, tw.rc = 0x1234);
    CASE("a 1-LSB diff in the decoder struct fails", 1, dec, tw.st = 1);
    CASE("saturation flip (+32767 vs -32768) fails", 1, dec, base[20] = 32767, tw.nd = 1, tw.at[0] = 20, tw.d[0] = 1);
    base[20] = (int16_t)(20 * 97 - 20000);
    CASE("the same 1-LSB diff on a row of another family fails (codec.opus only)", 1, other, tw.nd = 1, tw.at[0] = 3, tw.d[0] = 1);
    if (samp != 6) printf("FAIL tolerated samples counted: %lu, want 6\n", samp), fails++;
    // per-stream overrides
    stream("StreamA", NULL);
    CASE("override (21 LSB, same version): a 21-LSB diff passes", 0, dec, tw.nd = 1, tw.at[0] = 5, tw.d[0] = 21);
    CASE("override (21 LSB): a 22-LSB diff fails", 1, dec, tw.nd = 1, tw.at[0] = 5, tw.d[0] = 22);
    stream("StreamB", NULL);   // override is for libopus 1.1.2, the decoder is 1.5.2: void, default 10
    CASE("override for another decoder version is void: a 11-LSB diff fails", 1, dec, tw.nd = 1, tw.at[0] = 5, tw.d[0] = 11);
    CASE("override void: a 10-LSB diff still passes (default)", 0, dec, tw.nd = 1, tw.at[0] = 5, tw.d[0] = 10);
    stream("StreamC", NULL);   // no override
    CASE("no override for the stream: 11 fails", 1, dec, tw.nd = 1, tw.at[0] = 5, tw.d[0] = 11);
    ver = "libopus 1.6.0";     // the decoder changes: the override of StreamA is void too
    stream("StreamA", NULL);
    CASE("decoder version changed: StreamA override void, 21 fails", 1, dec, tw.nd = 1, tw.at[0] = 5, tw.d[0] = 21);
    ver = "libopus 1.5.2-fixed";
    // corrupt packets: result + sample count only
    {
        memset(&tw, 0, sizeof tw); tw.nd = 1, tw.at[0] = 5, tw.d[0] = 30000, tw.st = 1;
        int g = one_corrupt(dec, 1);
        printf("%s corrupt marked: wild PCM + struct ignored (got %d, want 0)\n", g == 0 ? "ok  " : "FAIL", g); fails += g != 0;
        memset(&tw, 0, sizeof tw); tw.cnt = -3;
        g = one_corrupt(dec, 1);
        printf("%s corrupt marked: a different sample count fails (got %d, want 1)\n", g == 1 ? "ok  " : "FAIL", g); fails += g != 1;
        memset(&tw, 0, sizeof tw); tw.rc = 7;
        g = one_corrupt(dec, 1);
        printf("%s corrupt marked: a different return code fails (got %d, want 1)\n", g == 1 ? "ok  " : "FAIL", g); fails += g != 1;
    }
    if (sb_corrupt_calls < 2) printf("FAIL corrupt calls counted: %lu\n", sb_corrupt_calls), fails++;
    // global guards: the totals so far are clean; a uniform 3-LSB shift over the whole buffer trips both guards
    sb_tc.key = NULL;
    stream("StreamC", NULL);
    sb_g_n = sb_g_sum = sb_g_over1 = 0;   // (a clean run first: identical output and a few 1-LSB diffs)
    for (int rep = 0; rep < 20; rep++) {
        memset(&tw, 0, sizeof tw); tw.nd = rep & 1, tw.at[0] = rep, tw.d[0] = 1;
        if (one(dec)) { printf("FAIL clean run\n"); fails++; }
    }
    if (sb_guard_eval()) printf("FAIL guards trip before the shift (n %lu sum %llu over1 %lu)\n", sb_g_n, sb_g_sum, sb_g_over1), fails++;
    else printf("ok   guards hold on the cases so far (n %lu, mean %.4f)\n", sb_g_n, (double)sb_g_sum / (double)sb_g_n);
    sb_g_n = sb_g_sum = sb_g_over1 = 0;
    for (int rep = 0; rep < 50; rep++) {
        memset(&tw, 0, sizeof tw); tw.all = 3;
        int g = one(dec);
        if (g) { printf("FAIL a uniform 3-LSB shift passes the per-sample limit (got %d)\n", g); fails++; break; }
    }
    if (!sb_guard_eval()) printf("FAIL guards did not trip on a uniform 3-LSB shift (n %lu sum %llu over1 %lu)\n", sb_g_n, sb_g_sum, sb_g_over1), fails++;
    else printf("ok   guards trip on a uniform 3-LSB shift (n %lu, mean %.4f, over1 %lu)\n", sb_g_n, (double)sb_g_sum / (double)sb_g_n, sb_g_over1);
    sb_tol_line();
    return fails != 0;
}
