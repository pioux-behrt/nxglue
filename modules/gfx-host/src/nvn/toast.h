// On-screen notices (toasts, gfxhost_toast.h, CONTRACTS §1.23): the pure part. The queue, the merge / dedupe / rate
// rules, the string lookup and the text, the log lines and the NXGLUE_DEBUG_SCRIPT=toast_test demo. No Vulkan: vulkan/hud.c draws
// the snapshot gfxhost__toast_frame hands it, and tests/core/t_core_toast.c drives the rest with made-up times.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "gfxhost_toast.h"

#define TOAST_COLS 56            // characters shown of a text or a detail line (the box adds a blank column each side)
#define TOAST_PENDING 16         // waiting for a place on screen (5 errors + 3 others on screen, so 16 wait: 8 + 8)
#define TOAST_SEEN 64            // keys remembered for ONCE and the interval (the oldest plain one is forgotten first)
#define TOAST_KEY 48
#define TOAST_DURATION_MS 4000u
#define TOAST_INTERVAL_MS 10000u
#define TOAST_BURST 6            // the rate limit: a bucket of 6 posts, one more every 5 s (ERROR is not limited, nor once-per-session, nor held back by the interval: it merges by key and counts)
#define TOAST_REFILL_NS 5000000000ull

// What the render thread draws (its own copy: nothing in it is shared)
typedef struct {
    uint32_t sev, count, id;
    char text[TOAST_COLS + 8];   // (+ " (x9)")
    char detail[TOAST_COLS + 1];
} ToastLine;
typedef struct {
    int n;                       // 0..GFXHOST_TOAST_VISIBLE, oldest first, the errors after the others
    uint32_t place;              // GFXHOST_TOAST_TOP / _RIGHT of the mode (read every frame)
    uint64_t seq;
    ToastLine t[GFXHOST_TOAST_VISIBLE];
} ToastSnap;

// Non-zero while anything is queued or on screen (or the first present has not looked yet): device.c's one branch per
// present, `if (gfxhost__toast_live) gfxhost__toast_draw(cb)`. Read relaxed; written under the lock.
extern int gfxhost__toast_live;

// The calls with the time given (the public ones read gfxhost__now_ns)
uint32_t gfxhost__toast_post_at(const HostNotice *n, uint64_t now_ns);
uint32_t gfxhost__toast_view_at(GfxhostToastView *out, uint32_t cap, uint32_t *count, uint64_t *seq, uint64_t now_ns);
// The render thread, once a present while gfxhost__toast_live: runs the NXGLUE_DEBUG_SCRIPT=toast_test demo at its frame, advances
// the queue (expired ones go, waiting ones come, a new one's time starts now) and copies what is on screen into *snap.
// Never waits: when a poster holds the lock it returns false and *snap is left as it was (the last frame's). External
// mode (gfxhost_toast_mode): returns true with snap->n = 0 (the front-end draws).
bool gfxhost__toast_frame(uint64_t now_ns, ToastSnap *snap);
// The rows of one notice as the box draws them (" text " and " detail "), each padded to the box's width; returns the
// row count (1 or 2) and *ncols the width (at most TOAST_COLS + 10)
int gfxhost__toast_rows(const ToastLine *l, char rows[2][TOAST_COLS + 12], int *ncols);
// Back to the start (tests)
void gfxhost__toast_reset(void);
// "{0}" -> arg, UTF-8 -> printable ASCII ('?' a character), at most TOAST_COLS characters (tests)
void gfxhost__toast_compose(char *out, const char *tmpl, const char *arg);
