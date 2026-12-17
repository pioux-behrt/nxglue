// On-screen notices (src/nvn/toast.c, CONTRACTS §1.23): the queue, the merge, ONCE, the interval, the rate limit, a full
// queue, the strings, the text, the external mode and posts from many threads while the "render thread" try-locks.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "toast.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define MS 1000000ull

static uint32_t post(uint64_t t, uint32_t sev, uint32_t flags, const char *key, const char *text) {
    HostNotice n = {.size = sizeof n, .severity = sev, .flags = flags, .key = key, .text = text};
    return gfxhost__toast_post_at(&n, t);
}
static uint32_t nshown(uint64_t t, GfxhostToastView *v) {
    uint32_t c = 99;
    v[0].size = sizeof v[0];
    CHECK(gfxhost__toast_view_at(v, GFXHOST_TOAST_VISIBLE, &c, NULL, t) == 0);
    return c;
}
static const char *strings(void *ctx, const char *key) {
    (void)ctx;
    if (!strcmp(key, "input.pad")) return "Manette {0} connectee";
    if (!strcmp(key, "input.pad.detail")) return "Detail {0}";
    return NULL;
}
static void *poster(void *arg) {
    int id = (int)(intptr_t)arg;
    char key[32];
    int ok = 0;
    for (int i = 0; i < 2000; i++) {
        snprintf(key, sizeof key, "mt.%d.%d", id, i % 16);
        HostNotice n = {.size = sizeof n, .severity = HOSTNOTICE_ERROR, .key = key, .text = "x"};
        uint32_t r = gfxhost__toast_post_at(&n, 1000 * MS + (uint64_t)i * MS);
        if (r != HOSTNOTICE_OK && r != HOSTNOTICE_SUPPRESSED) return (void *)(intptr_t)-1;
        ok++;
    }
    return (void *)(intptr_t)ok;
}

int main(void) {
    GfxhostToastView v[GFXHOST_TOAST_VISIBLE];   // (8: 3 others + 5 errors)
    char out[TOAST_COLS + 1];

    // the text: {0}, UTF-8 to '?' a character, controls to spaces, at most TOAST_COLS
    gfxhost__toast_compose(out, "Pad {0} ok", "Xbox");
    CHECK(!strcmp(out, "Pad Xbox ok"));
    gfxhost__toast_compose(out, "caf\xc3\xa9\tx {0}", "\xe2\x82\xac" "1");
    CHECK(!strcmp(out, "caf? x ?1"));
    gfxhost__toast_compose(out, "0123456789012345678901234567890123456789012345678901234567890123456789", NULL);
    CHECK(strlen(out) == TOAST_COLS);
    gfxhost__toast_compose(out, NULL, NULL);
    CHECK(out[0] == 0);

    // invalid posts
    gfxhost__toast_reset();
    CHECK(gfxhost__toast_post_at(NULL, 0) == HOSTNOTICE_E_INVALID);
    CHECK(post(1, 0, 0, NULL, "x") == HOSTNOTICE_E_INVALID && post(1, 0, 0, "", "x") == HOSTNOTICE_E_INVALID);
    CHECK(post(1, 0, 0, "k", NULL) == HOSTNOTICE_E_INVALID);
    CHECK(post(1, 0, 0, "a.key.that.is.far.too.long.for.the.forty.seven.limit", "x") == HOSTNOTICE_E_INVALID);
    HostNotice shortn = {.size = 8, .key = "k", .text = "x"};
    CHECK(gfxhost__toast_post_at(&shortn, 1) == HOSTNOTICE_E_INVALID);
    uint32_t c;
    CHECK(gfxhost__toast_view_at(NULL, 0, NULL, NULL, 0) == HOSTNOTICE_E_INVALID);
    CHECK(gfxhost__toast_view_at(NULL, 1, &c, NULL, 0) == HOSTNOTICE_E_INVALID);
    GfxhostToastView small = {.size = 4};
    CHECK(gfxhost__toast_view_at(&small, 1, &c, NULL, 0) == HOSTNOTICE_E_INVALID);
    CHECK(gfxhost__toast_view_at(NULL, 0, &c, NULL, 0) == 0 && c == 0);

    // show, time from the first view, expire after the duration
    uint64_t t = 100 * MS, seq0 = 0, seq1 = 0;
    CHECK(post(t, HOSTNOTICE_INFO, 0, "a", "Alpha") == HOSTNOTICE_OK);
    CHECK(gfxhost__toast_live != 0);
    c = 0;
    CHECK(gfxhost__toast_view_at(NULL, 0, &c, &seq0, t) == 0 && c == 1);
    CHECK(nshown(t + 3999 * MS, v) == 1 && !strcmp(v[0].text, "Alpha") && v[0].remaining_ms == 1 && v[0].count == 1 && v[0].id == 1);
    // merge: the same key again restarts its time and counts
    CHECK(post(t + 3000 * MS, HOSTNOTICE_WARN, 0, "a", "Alpha 2") == HOSTNOTICE_OK);
    CHECK(gfxhost__toast_view_at(v, 1, &c, &seq1, t + 3000 * MS) == 0 && seq1 != seq0);
    CHECK(c == 1 && v[0].count == 2 && !strcmp(v[0].text, "Alpha 2") && v[0].severity == HOSTNOTICE_WARN && v[0].remaining_ms == 4000);
    CHECK(nshown(t + 6999 * MS, v) == 1 && nshown(t + 7000 * MS, v) == 0);
    // the interval: not again within 10 s of going away
    CHECK(post(t + 8000 * MS, 0, 0, "a", "Alpha") == HOSTNOTICE_SUPPRESSED);
    CHECK(post(t + 17000 * MS, 0, 0, "a", "Alpha") == HOSTNOTICE_OK);
    HostNotice iv = {.size = sizeof iv, .key = "b", .text = "B", .duration_ms = 100, .interval_ms = 50};
    CHECK(gfxhost__toast_post_at(&iv, t + 17000 * MS) == HOSTNOTICE_OK);
    CHECK(nshown(t + 17000 * MS, v) == 2 && nshown(t + 17100 * MS, v) == 1);   // b: 100 ms
    CHECK(gfxhost__toast_post_at(&iv, t + 17120 * MS) == HOSTNOTICE_SUPPRESSED && gfxhost__toast_post_at(&iv, t + 17150 * MS) == HOSTNOTICE_OK);

    // ONCE: once per session, also after it went
    gfxhost__toast_reset();
    CHECK(post(1 * MS, HOSTNOTICE_WARN, HOSTNOTICE_ONCE, "cpu", "CPU-limited") == HOSTNOTICE_OK);
    CHECK(post(2 * MS, HOSTNOTICE_WARN, HOSTNOTICE_ONCE, "cpu", "CPU-limited") == HOSTNOTICE_SUPPRESSED);
    CHECK(post(2 * MS, HOSTNOTICE_WARN, 0, "cpu", "CPU-limited") == HOSTNOTICE_SUPPRESSED);   // (the key is spent)
    nshown(2 * MS, v);
    CHECK(nshown(100000 * MS, v) == 0 && post(100000 * MS, HOSTNOTICE_WARN, HOSTNOTICE_ONCE, "cpu", "x") == HOSTNOTICE_SUPPRESSED);

    // stacking and the queue: 3 others and 5 errors on screen (each its own stack), the rest wait in order per stack; a
    // full queue drops the oldest lowest severity
    gfxhost__toast_reset();
    char k[16];
    CHECK(GFXHOST_TOAST_VISIBLE == GFXHOST_TOAST_OTHERS + GFXHOST_TOAST_ERRORS);
    for (int i = 0; i < 5; i++) { snprintf(k, sizeof k, "e%d", i); CHECK(post(1, HOSTNOTICE_ERROR, 0, k, k) == HOSTNOTICE_OK); }
    CHECK(nshown(1, v) == 5 && !strcmp(v[0].key, "e0") && !strcmp(v[4].key, "e4"));
    CHECK(post(1, HOSTNOTICE_ERROR, 0, "e5", "e5") == HOSTNOTICE_OK && nshown(1, v) == 5);          // the sixth error waits
    for (int i = 0; i < 3; i++) { snprintf(k, sizeof k, "i%d", i); CHECK(post(1, HOSTNOTICE_INFO, 0, k, k) == HOSTNOTICE_OK); }
    CHECK(nshown(1, v) == 8);                                                                       // a full error stack does not hold the others back
    CHECK(!strcmp(v[0].key, "i0") && !strcmp(v[2].key, "i2") && !strcmp(v[3].key, "e0") && !strcmp(v[7].key, "e4"));   // the errors last (nearest the corner)
    CHECK(post(1, HOSTNOTICE_INFO, 0, "i3", "i3") == HOSTNOTICE_OK && nshown(1, v) == 8);          // the fourth other waits
    CHECK(nshown(4001 * MS, v) == 2 && !strcmp(v[0].key, "i3") && !strcmp(v[1].key, "e5"));       // the five errors and three others went; i3 and e5 took their places (its time starts here)
    CHECK(nshown(8002 * MS, v) == 0);

    // errors: no ONCE, no interval, no rate limit; the same key merges and counts (xN); up to 5 unique at once
    gfxhost__toast_reset();
    CHECK(post(1, HOSTNOTICE_ERROR, HOSTNOTICE_ONCE, "disk", "Disk full") == HOSTNOTICE_OK);
    CHECK(post(2, HOSTNOTICE_ERROR, HOSTNOTICE_ONCE, "disk", "Disk full") == HOSTNOTICE_OK);       // (merged: not suppressed as a repeated ONCE)
    CHECK(post(3, HOSTNOTICE_ERROR, 0, "disk", "Disk full") == HOSTNOTICE_OK);
    CHECK(nshown(3, v) == 1 && v[0].count == 3 && v[0].severity == HOSTNOTICE_ERROR);
    ToastSnap es = {0};
    CHECK(gfxhost__toast_frame(4, &es) && es.n == 1 && !strcmp(es.t[0].text, "Disk full (x3)"));
    CHECK(nshown(4004 * MS, v) == 0);
    CHECK(post(4005 * MS, HOSTNOTICE_ERROR, 0, "disk", "Disk full") == HOSTNOTICE_OK && nshown(4005 * MS, v) == 1 && v[0].count == 1);   // (no interval for an error)
    CHECK(nshown(9006 * MS, v) == 0);
    CHECK(post(9007 * MS, HOSTNOTICE_WARN, 0, "disk", "Disk warning") == HOSTNOTICE_SUPPRESSED);      // (a warn keeps the interval after the error went)
    CHECK(post(20000 * MS, HOSTNOTICE_WARN, 0, "disk", "Disk warning") == HOSTNOTICE_OK);            // (the key was never ONCE as an error)
    CHECK(post(20001 * MS, HOSTNOTICE_ERROR, 0, "disk", "Disk full") == HOSTNOTICE_OK && nshown(20001 * MS, v) == 1 && v[0].severity == HOSTNOTICE_ERROR && v[0].count == 2);
    gfxhost__toast_reset();
    int eok = 0;
    for (int i = 0; i < 30; i++) snprintf(k, sizeof k, "x%d", i % 7), eok += post(5000 * MS, HOSTNOTICE_ERROR, 0, k, k) == HOSTNOTICE_OK;
    CHECK(eok == 30 && nshown(5000 * MS, v) == 5);   // (never rate limited; 7 unique keys: 5 up, 2 waiting; the repeats merged)
    // errors do not use the bucket: a burst of errors leaves the others' full burst
    int ok2 = 0;
    for (int i = 0; i < 10; i++) snprintf(k, sizeof k, "o%d", i), ok2 += post(5000 * MS, 0, 0, k, k) == HOSTNOTICE_OK;
    CHECK(ok2 == TOAST_BURST);
    // the queue: a full one drops the oldest lowest severity that is not above the new post's
    gfxhost__toast_reset();
    for (int i = 0; i < 8; i++) { snprintf(k, sizeof k, "f%d", i); CHECK(post(1, HOSTNOTICE_ERROR, 0, k, k) == HOSTNOTICE_OK); }   // 5 up, 3 waiting
    for (int i = 0; i < 6; i++) { snprintf(k, sizeof k, "q%d", i); CHECK(post(1, HOSTNOTICE_INFO, 0, k, k) == HOSTNOTICE_OK); }   // q0-q2 up (an other place is free), q3-q5 wait (the burst of 6)
    for (int i = 0; i < 10; i++) { snprintf(k, sizeof k, "g%d", i); CHECK(post(1, HOSTNOTICE_ERROR, 0, k, k) == HOSTNOTICE_OK); }   // 3 + 3 + 10 = 16 waiting
    for (int i = 10; i < 13; i++) { snprintf(k, sizeof k, "g%d", i); CHECK(post(1, HOSTNOTICE_ERROR, 0, k, k) == HOSTNOTICE_OK); }  // q3, q4, q5 (the oldest infos) give way
    CHECK(post(1, HOSTNOTICE_WARN, 0, "warn", "warn") == HOSTNOTICE_SUPPRESSED);                      // the queue holds only errors: nothing below them gets in
    CHECK(post(1, HOSTNOTICE_ERROR, 0, "g13", "g13") == HOSTNOTICE_OK);                              // an error: the oldest waiting error gives way
    CHECK(nshown(1, v) == 8 && !strcmp(v[0].key, "q0") && !strcmp(v[2].key, "q2") && !strcmp(v[3].key, "f0") && !strcmp(v[7].key, "f4"));
    CHECK(nshown(4001 * MS, v) == 5 && !strcmp(v[0].key, "f6") && !strcmp(v[4].key, "g2"));   // (f5 gave way to g13; the next five take the error places)

    // placement: the port's call (gfxhost_toast_mode), read by the render thread each frame; invalid bits refused
    gfxhost__toast_reset();
    ToastSnap ps = {0};
    CHECK(gfxhost__toast_frame(1, &ps) && ps.place == 0);                                             // bottom-left by default
    CHECK(gfxhost_toast_mode(NULL, GFXHOST_TOAST_TOP | GFXHOST_TOAST_RIGHT) == 0 && gfxhost__toast_frame(2, &ps) && ps.place == (GFXHOST_TOAST_TOP | GFXHOST_TOAST_RIGHT));
    CHECK(gfxhost_toast_mode(NULL, GFXHOST_TOAST_RIGHT) == 0 && gfxhost__toast_frame(3, &ps) && ps.place == GFXHOST_TOAST_RIGHT);
    CHECK(gfxhost_toast_mode(NULL, GFXHOST_TOAST_TOP) == 0 && gfxhost__toast_frame(4, &ps) && ps.place == GFXHOST_TOAST_TOP);
    CHECK(gfxhost_toast_mode(NULL, 8) == HOSTNOTICE_E_INVALID && gfxhost_toast_mode(NULL, 0x10 | GFXHOST_TOAST_TOP) == HOSTNOTICE_E_INVALID);
    CHECK(gfxhost__toast_frame(5, &ps) && ps.place == GFXHOST_TOAST_TOP);                             // (a refused call changes nothing)
    CHECK(gfxhost_toast_mode(NULL, 0) == 0 && gfxhost__toast_frame(6, &ps) && ps.place == 0);

    // the rate limit: 6 at once, then one per 5 s; errors are not limited
    gfxhost__toast_reset();
    int okc = 0;
    for (int i = 0; i < 10; i++) snprintf(k, sizeof k, "r%d", i), okc += post(1000 * MS, 0, 0, k, k) == HOSTNOTICE_OK;
    CHECK(okc == TOAST_BURST);
    CHECK(post(1000 * MS, HOSTNOTICE_ERROR, 0, "err", "e") == HOSTNOTICE_OK);
    CHECK(post(1001 * MS, 0, 0, "r20", "x") == HOSTNOTICE_SUPPRESSED && post(6100 * MS, 0, 0, "r21", "x") == HOSTNOTICE_OK);

    // the port's strings: text and detail by key, {0} in both; no string: the post's own text
    gfxhost__toast_reset();
    gfxhost_toast_strings(NULL, strings, NULL);
    HostNotice pn = {.size = sizeof pn, .key = "input.pad", .text = "Controller {0} connected", .arg = "2"};
    CHECK(gfxhost__toast_post_at(&pn, 1) == HOSTNOTICE_OK);
    CHECK(post(1, 0, 0, "other", "Other") == HOSTNOTICE_OK);
    CHECK(nshown(1, v) == 2 && !strcmp(v[0].text, "Manette 2 connectee") && !strcmp(v[0].detail, "Detail 2") && !strcmp(v[1].text, "Other"));
    CHECK(post(1, 0, 0, "nostr", NULL) == HOSTNOTICE_E_INVALID && post(1, 0, 0, "input.pad", NULL) == HOSTNOTICE_OK);

    // the render thread's copy, the box rows, the external mode
    gfxhost__toast_reset();
    ToastSnap snap = {0};
    HostNotice dn = {.size = sizeof dn, .severity = HOSTNOTICE_ERROR, .key = "save", .text = "Save failed", .detail = "Disk full"};
    CHECK(gfxhost__toast_post_at(&dn, 1) == HOSTNOTICE_OK && post(1, 0, 0, "save", "Save failed") == HOSTNOTICE_OK);
    CHECK(gfxhost__toast_frame(10, &snap) && snap.n == 1 && !strcmp(snap.t[0].text, "Save failed (x2)") && snap.t[0].sev == HOSTNOTICE_ERROR);
    char rows[2][TOAST_COLS + 12];
    int nc = 0;
    CHECK(gfxhost__toast_rows(&snap.t[0], rows, &nc) == 2 && nc == 18 && !strcmp(rows[0], " Save failed (x2) ") && !strcmp(rows[1], "   Disk full      "));
    ToastLine wide = {.sev = 0};
    memset(wide.text, 'x', TOAST_COLS), strcat(wide.text, " (x99)");
    memset(wide.detail, 'y', TOAST_COLS);
    CHECK(gfxhost__toast_rows(&wide, rows, &nc) == 2 && nc <= 64 && (int)strlen(rows[0]) == nc && (int)strlen(rows[1]) == nc);
    CHECK(gfxhost__toast_frame(4000 * MS + 10, &snap) && snap.n == 0 && gfxhost__toast_live == 0);  // (NXGLUE_DEBUG_SCRIPT=toast_test unset)
    CHECK(gfxhost_toast_mode(NULL, 8) == HOSTNOTICE_E_INVALID && gfxhost_toast_mode(NULL, GFXHOST_TOAST_EXTERNAL) == 0);
    CHECK(post(5000 * MS, 0, 0, "ext", "External") == HOSTNOTICE_OK);
    CHECK(gfxhost__toast_frame(5000 * MS, &snap) && snap.n == 0);
    CHECK(nshown(5001 * MS, v) == 1 && v[0].remaining_ms == 4000 && nshown(9001 * MS, v) == 0);   // (its time starts at the view)

    // the sink: what other libraries post through
    gfxhost__toast_reset();
    HostNoticeSink sk = {.size = sizeof sk};
    CHECK(gfxhost_toast_sink(NULL, &sk) == 0 && sk.post && sk.version == NXGLUE_ABI);
    HostNoticeSink bad = {.size = 4};
    CHECK(gfxhost_toast_sink(NULL, &bad) == HOSTNOTICE_E_INVALID);
    HostNotice sn = {.size = sizeof sn, .key = "hos.save", .text = "Saved"};
    CHECK(HOSTNOTICE_POST(&sk, &sn) == HOSTNOTICE_OK);
    HostNoticeSink *none = NULL;
    CHECK(HOSTNOTICE_POST(none, &sn) == HOSTNOTICE_SUPPRESSED);

    // many posting threads while the render side try-locks: every post is OK or SUPPRESSED, nothing breaks
    gfxhost__toast_reset();
    pthread_t th[4];
    for (int i = 0; i < 4; i++) pthread_create(&th[i], NULL, poster, (void *)(intptr_t)i);
    int tries = 0, got = 0;
    for (int i = 0; i < 20000; i++) { tries++; got += gfxhost__toast_frame(1000 * MS + (uint64_t)i * MS, &snap); CHECK(snap.n <= (int)GFXHOST_TOAST_VISIBLE); }
    for (int i = 0; i < 4; i++) { void *r; pthread_join(th[i], &r); CHECK((intptr_t)r == 2000); }
    CHECK(got > 0 && got <= tries);
    for (int r = 0; r < 6; r++) nshown(1000000 * MS + (uint64_t)r * 5000 * MS, v);
    CHECK(nshown(2000000 * MS, v) == 0);

    puts(fails ? "FAIL" : "PASS t_core_toast");
    return fails != 0;
}
