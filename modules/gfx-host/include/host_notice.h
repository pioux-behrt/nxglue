/* host_notice.h: the shared on-screen notice (toast) contract, version 1 (prefix HostNotice / HOSTNOTICE_).
 *
 * A library (sys-host, input-host, net-host) or the port posts a short notice for the player: "Controller 2
 * connected", "Save failed: disk full", "CPU-limited: frame rate lowered to 30". The library that draws the overlay
 * (gfx-host: gfxhost_toast.h) owns the queue, the rate limits and the drawing; everything else only sees a sink: a
 * context and one post callback, which the port hands to each library at start (each library's own setter). No
 * library links another. Contract text: gfx-host docs/CONTRACTS.md section 1.23.
 *
 * Vendored: the canonical copy is gfx-host include/host_notice.h. Every other library carries the same bytes,
 * recorded in its tools/vendored.sha256 and checked by `make vendor-check`. Libraries never include each other.
 *
 * Rules kept by this file (as settings_desc.h's):
 *  - types, constants and macros only: nothing to link; no includes beyond <stdint.h> and <stddef.h>;
 *  - structs hold fixed-width integers, pointers and char arrays only, so LP64, ILP32 and LLP64 lay them out alike
 *    up to the pointer size;
 *  - an include guard keyed on the major version, not #pragma once;
 *  - a minor step only appends fields (read by `size`) or adds severity / flag values; anything else is version 2.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef HOST_NOTICE_H_V1
#define HOST_NOTICE_H_V1

#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   /* HostNoticeSink.version: NXGLUE_ABI, the one library version (S2L F2) */

#ifdef __cplusplus
extern "C" {
#endif


/* severity: the box colour, and which notice gives way when the queue is full (the lower one) */
#define HOSTNOTICE_INFO  0u   /* neutral: a controller connected, shader-cache warm-up */
#define HOSTNOTICE_WARN  1u   /* the player may want to act: CPU-limited, a rebuild needed */
#define HOSTNOTICE_ERROR 2u   /* something failed: a save could not be written */

/* flags */
#define HOSTNOTICE_ONCE  1u   /* at most once per session for this key (the first post wins; later ones are dropped) */

/* What a post returns (the sink's post and gfxhost_toast_post) */
#define HOSTNOTICE_OK         0u      /* queued or shown (or merged into the same key's notice on screen) */
#define HOSTNOTICE_SUPPRESSED 1u      /* not an error: a duplicate, ONCE already shown, rate limit, queue full */
#define HOSTNOTICE_E_INVALID  0x100u  /* NULL / short struct, no key, no text and no string for the key */

typedef struct HostNotice {
    uint32_t size;          /* sizeof(HostNotice) */
    uint32_t severity;      /* HOSTNOTICE_INFO / _WARN / _ERROR (a larger value counts as ERROR) */
    uint32_t flags;         /* HOSTNOTICE_ONCE */
    uint32_t duration_ms;   /* time on screen, counted from the first frame it is drawn; 0: 4000 */
    uint32_t interval_ms;   /* the same key is not shown again until this long after it went away; 0: 10000 */
    uint32_t reserved;      /* 0 */
    const char *key;        /* required: the kind, lower_snake words joined by '.', e.g. "input.pad_connected",
                               at most 47 bytes. Dedupe, rate limit and the port's string lookup go by it. */
    const char *text;       /* the line in English (the fallback when the port has no string for `key`); NULL: the
                               port's string is required. At most 56 characters are shown. */
    const char *detail;     /* an optional second line; NULL: the port's string for "<key>.detail", if any */
    const char *arg;        /* optional: replaces each "{0}" in the text and the detail (a pad name, a count) */
} HostNotice;

/* A sink: what a library keeps to post notices. The post callback may be called from any thread, never blocks
 * for long (the drawing side never waits for it either), allocates nothing, copies everything it needs before it
 * returns, and returns one of the HOSTNOTICE_ results above. A library with no sink posts nothing. */
typedef struct HostNoticeSink {
    uint32_t size;          /* sizeof(HostNoticeSink) */
    uint32_t version;       /* NXGLUE_ABI */
    void *ctx;
    uint32_t (*post)(void *ctx, const HostNotice *n);
} HostNoticeSink;

/* Post through a sink that may be absent: HOSTNOTICE_SUPPRESSED when there is none */
#define HOSTNOTICE_POST(sink, n) \
    ((sink) && (sink)->size >= sizeof(HostNoticeSink) && (sink)->post ? (sink)->post((sink)->ctx, (n)) : HOSTNOTICE_SUPPRESSED)

#ifdef __cplusplus
}
#endif
#endif /* HOST_NOTICE_H_V1 */
