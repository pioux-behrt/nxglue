#!/bin/sh
# tests/test_dispatch_ic.sh: the per-site indirect-branch cache (cpu.h GL_IC_CALL / GL_IC_TAIL, cpu32_state.h GL_IC32_*;
# rt/dispatch_impl.h and rt/a32/dispatch32_impl.h, the parts between the "---- inline cache" markers, compiled alone
# with a stand-in resolver and dispatcher). Checks, for A64 and A32, BLR and BR form:
#   hit / miss  the first call of a target resolves (miss), the next ones do not (hit), each call reaches the function
#               of c->pc; a new target refills the site; a target with no entry takes rt_dispatch (rt_ic_none) and
#               leaves the site's entry alone
#   cap         a site that alternates between targets stops refilling after 15 refills and still calls the right one
#   invalidate  after ic_invalidate (a module map change) a site holding an old entry misses and reaches the new code
#   threads     4 threads on one shared site, 3 targets, 400k calls each: every call reaches the function of its pc
#               (an entry is one pointer: no torn {pc, fn})
# SPDX-License-Identifier: MIT
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
CC=${CC:-$(command -v clang || echo cc)}  # (cpu.h is clang C: generated code builds with clang)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
sec() {  # sec FILE NAME OUT
    sed -n "/^\/\/ ---- $2 (begin/,/^\/\/ ---- $2 (end)/p" "$1" > "$3"
    [ -s "$3" ] || { echo "test_dispatch_ic: FAIL (no '$2' section in $1)"; exit 1; }
}
sec "$here/include/guestlifter/rt/dispatch_impl.h" "inline cache" "$t/ic64.inc"
sec "$here/include/guestlifter/rt/a32/dispatch32_impl.h" "inline cache32" "$t/ic32.inc"
cat > "$t/t.c" <<'C'
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "cpu.h"
#include "cpu32_state.h"

static int bad;
#define CHECK(x, ...) do { if (!(x)) { if (bad++ < 20) { printf("  FAIL %s:%d: ", W, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

// ---- A64
static int n_disp, n_res, hits[4];
static __thread int wrong;
void rt_dispatch(Cpu *c) { (void)c; n_disp++; }
static bool g_ic_on = true;
#define FN64(i) static void f64_##i(Cpu *c) { if (c->pc != 0x7000001000ull + 0x40 * i) wrong++; __atomic_fetch_add(&hits[i], 1, __ATOMIC_RELAXED); }
FN64(0) FN64(1) FN64(2) FN64(3)
static GlIcEnt ents_a[3], ents_b[3];
static GlIcEnt *live = ents_a;
static const GlIcEnt *ic_resolve(uint64_t pc) {
    __atomic_fetch_add(&n_res, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 3; i++) if (live[i].pc == pc) return &live[i];
    return NULL;
}
#include "ic64.inc"
static const GlIcEnt *site_blr_w, *site_br_w;  // (a copy of each site's word, for the cap check)
static void site_blr(Cpu *c) { GL_IC_CALL(c); }
static void site_br(Cpu *c) { GL_IC_TAIL(c) }
static void site_shared(Cpu *c) { GL_IC_CALL(c); }
static uint64_t pc64(int i) { return 0x7000001000ull + 0x40 * i; }
static void *thr64(void *a) {
    Cpu *c = calloc(1, sizeof *c);
    unsigned s = (unsigned)(uintptr_t)a * 2654435761u;
    for (int k = 0; k < 400000; k++) { s = s * 1103515245u + 12345u; c->pc = pc64((s >> 16) % 3); site_shared(c); }
    int w = wrong;
    free(c);
    return (void *)(intptr_t)w;
}

// ---- A32
static int n_disp32, n_res32, hits32[4];
static __thread int wrong32;
void rt32_dispatch(Cpu32 *c) { (void)c; n_disp32++; }
static bool ic32_on = true;
#define FN32(i) static void f32_##i(Cpu32 *c) { if (c->pc != 0x100000u + 0x20 * i) wrong32++; __atomic_fetch_add(&hits32[i], 1, __ATOMIC_RELAXED); }
FN32(0) FN32(1) FN32(2) FN32(3)
static GlIcEnt32 ents32_a[3], ents32_b[3];
static GlIcEnt32 *live32 = ents32_a;
static const GlIcEnt32 *ic32_resolve(uint32_t pc) {
    __atomic_fetch_add(&n_res32, 1, __ATOMIC_RELAXED);
    for (int i = 0; i < 3; i++) if (live32[i].pc == pc) return &live32[i];
    return NULL;
}
#include "ic32.inc"
static void site32_blx(Cpu32 *c) { GL_IC32_CALL(c); }
static void site32_bx(Cpu32 *c) { GL_IC32_TAIL(c) }
static void site32_shared(Cpu32 *c) { GL_IC32_CALL(c); }
static uint32_t pc32(int i) { return 0x100000u + 0x20 * i; }
static void *thr32(void *a) {
    Cpu32 *c = calloc(1, sizeof *c);
    unsigned s = (unsigned)(uintptr_t)a * 2654435761u;
    for (int k = 0; k < 400000; k++) { s = s * 1103515245u + 12345u; c->pc = pc32((s >> 16) % 3); site32_shared(c); }
    int w = wrong32;
    free(c);
    return (void *)(intptr_t)w;
}

static const char *W = "";
int main(void) {
    (void)site_blr_w; (void)site_br_w;
    GuestFn f64[] = {f64_0, f64_1, f64_2, f64_3};
    GuestFn32 f32[] = {f32_0, f32_1, f32_2, f32_3};
    for (int i = 0; i < 3; i++) {
        ents_a[i] = (GlIcEnt){pc64(i), f64[i]}, ents_b[i] = (GlIcEnt){pc64(i), f64[i]};
        ents32_a[i] = (GlIcEnt32){pc32(i), f32[i]}, ents32_b[i] = (GlIcEnt32){pc32(i), f32[i]};
    }
    Cpu *c = calloc(1, sizeof *c);
    Cpu32 *c3 = calloc(1, sizeof *c3);
    for (int form = 0; form < 2; form++) {
        void (*site)(Cpu *) = form ? site_br : site_blr;
        void (*site3)(Cpu32 *) = form ? site32_bx : site32_blx;
        W = form ? "BR/BX" : "BLR/BLX";
        live = ents_a, live32 = ents32_a;
        // hit / miss
        n_res = n_disp = n_res32 = n_disp32 = 0;
        for (int i = 0; i < 4; i++) hits[i] = hits32[i] = 0;
        c->pc = pc64(0); site(c); site(c); site(c);
        c3->pc = pc32(0); site3(c3); site3(c3); site3(c3);
        CHECK(n_res == 1 && hits[0] == 3, "a64 first target: %d resolves (want 1), %d calls (want 3)", n_res, hits[0]);
        CHECK(n_res32 == 1 && hits32[0] == 3, "a32 first target: %d resolves (want 1), %d calls (want 3)", n_res32, hits32[0]);
        c->pc = pc64(1); site(c); site(c);
        c3->pc = pc32(1); site3(c3); site3(c3);
        CHECK(n_res == 2 && hits[1] == 2, "a64 second target: %d resolves (want 2), %d calls", n_res, hits[1]);
        CHECK(n_res32 == 2 && hits32[1] == 2, "a32 second target: %d resolves (want 2), %d calls", n_res32, hits32[1]);
        c->pc = 0x7000009990ull; site(c);  // (no entry: rt_dispatch)
        c3->pc = 0x109990u; site3(c3);
        CHECK(n_disp == 1 && n_res == 3, "a64 unknown target: %d rt_dispatch (want 1)", n_disp);
        CHECK(n_disp32 == 1 && n_res32 == 3, "a32 unknown target: %d rt32_dispatch (want 1)", n_disp32);
        c->pc = pc64(1); site(c);
        c3->pc = pc32(1); site3(c3);
        CHECK(n_res == 3 && hits[1] == 3, "a64: the unknown target replaced the site's entry (%d resolves)", n_res);
        CHECK(n_res32 == 3 && hits32[1] == 3, "a32: the unknown target replaced the site's entry (%d resolves)", n_res32);
        CHECK(!wrong && !wrong32, "a wrong function ran (%d / %d)", wrong, wrong32);
        // cap: alternate 0 / 1 / 2; resolves keep happening (each miss), refills stop at 15, every call right
        for (int k = 0; k < 300; k++) {
            c->pc = pc64(k % 3); site(c);
            c3->pc = pc32(k % 3); site3(c3);
        }
        CHECK(!wrong && !wrong32, "megamorphic: a wrong function ran (%d / %d)", wrong, wrong32);
        CHECK(hits[0] + hits[1] + hits[2] == 3 + 3 + 300, "a64 megamorphic: %d calls", hits[0] + hits[1] + hits[2]);
        // invalidate: the old entries become misses, the new set is reached
        n_res = n_res32 = 0;
        ic_invalidate(ents_a, 3), live = ents_b;
        ic32_invalidate(ents32_a, 3), live32 = ents32_b;
        int h2 = hits[2], h2b = hits32[2];
        c->pc = pc64(2); site(c); site(c);
        c3->pc = pc32(2); site3(c3); site3(c3);
        CHECK(hits[2] == h2 + 2 && n_res >= 1, "a64 after invalidate: %d calls (want 2), %d resolves", hits[2] - h2, n_res);
        CHECK(hits32[2] == h2b + 2 && n_res32 >= 1, "a32 after invalidate: %d calls (want 2), %d resolves", hits32[2] - h2b, n_res32);
        CHECK(ents_a[0].pc == ~0ull && ents_a[0].fn == rt_dispatch, "a64 invalidated entry is {~0, rt_dispatch}");
        CHECK(ents32_a[0].pc == ~0ull && ents32_a[0].fn == rt32_dispatch, "a32 invalidated entry is {~0, rt32_dispatch}");
        for (int i = 0; i < 3; i++) ents_a[i] = ents_b[i], ents32_a[i] = ents32_b[i];
    }
    // the cap itself: a fresh site that alternates two targets; the word's count ends at 15 and stays
    {
        static const GlIcEnt *w = &rt_ic_none;
        live = ents_a;
        for (int k = 0; k < 100; k++) { c->pc = pc64(k & 1); const GlIcEnt *e = rt_ic_miss(c, &w); e->fn(c); }
        W = "cap";
        CHECK(((uintptr_t)w & 15) == 15, "a64 refill count %u (want 15)", (unsigned)((uintptr_t)w & 15));
        static const GlIcEnt32 *w3 = &rt32_ic_none;
        live32 = ents32_a;
        for (int k = 0; k < 100; k++) { c3->pc = pc32(k & 1); const GlIcEnt32 *e = rt32_ic_miss(c3, &w3); e->fn(c3); }
        CHECK(((uintptr_t)w3 & 15) == 15, "a32 refill count %u (want 15)", (unsigned)((uintptr_t)w3 & 15));
        g_ic_on = false;  // (DISPATCH_IC=0: everything back to rt_dispatch, the site unchanged)
        n_disp = 0;
        static const GlIcEnt *w0 = &rt_ic_none;
        c->pc = pc64(0); rt_ic_miss(c, &w0)->fn(c);
        CHECK(n_disp == 1 && w0 == &rt_ic_none, "a64 DISPATCH_IC=0: %d rt_dispatch, site changed %d", n_disp, w0 != &rt_ic_none);
        g_ic_on = true;
        CHECK(!wrong && !wrong32, "cap: a wrong function ran");
    }
    // threads: one shared site per arch
    W = "threads";
    live = ents_a, live32 = ents32_a;
    pthread_t th[8];
    for (intptr_t i = 0; i < 4; i++) pthread_create(&th[i], NULL, thr64, (void *)(i + 1));
    for (intptr_t i = 0; i < 4; i++) pthread_create(&th[4 + i], NULL, thr32, (void *)(i + 1));
    int tw = 0;
    for (int i = 0; i < 8; i++) { void *r; pthread_join(th[i], &r); tw += (int)(intptr_t)r; }
    CHECK(tw == 0, "%d calls reached a wrong function", tw);
    free(c), free(c3);
    if (bad) { printf("test_dispatch_ic: FAIL (%d)\n", bad); return 1; }
    printf("test_dispatch_ic: PASS (a64 + a32, BLR/BR: hit, miss, no entry, cap 15, invalidate, 4+4 threads x 400k calls)\n");
    return 0;
}
C
"$CC" -std=gnu11 -O2 -Wall -Werror -Wno-unused-function -pthread -I"$here/include/guestlifter" -I"$here/include/guestlifter/a32" -I"$t" \
    -o "$t/t" "$t/t.c" || { echo "test_dispatch_ic: FAIL (does not compile)"; exit 1; }
"$t/t" || exit 1
# aarch64 leg (weak memory order: the threads part matters there): clang cross-compile, run under qemu-user; SKIP without
if command -v qemu-aarch64 > /dev/null && command -v aarch64-linux-gnu-gcc > /dev/null && [ -d /usr/aarch64-linux-gnu ] &&
   "$CC" --target=aarch64-linux-gnu -std=gnu11 -O2 -Wall -Werror -Wno-unused-function -I"$here/include/guestlifter" \
       -I"$here/include/guestlifter/a32" -I"$t" -c -o "$t/t64.o" "$t/t.c" 2> /dev/null &&
   aarch64-linux-gnu-gcc -pthread -o "$t/t64" "$t/t64.o" 2> /dev/null; then
    printf 'aarch64 (qemu): '; qemu-aarch64 -L /usr/aarch64-linux-gnu "$t/t64" || exit 1
else
    echo "test_dispatch_ic: aarch64 leg SKIP (no clang aarch64 target / aarch64-linux-gnu-gcc / qemu-aarch64)"
fi
# the replay harness (tests/replay) compiles rt/dispatch_impl.h sections as well: its anchors must stay and build
CC="$CC" sh "$here/tests/replay/build.sh" --check || exit 1
