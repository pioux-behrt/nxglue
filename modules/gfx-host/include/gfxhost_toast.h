// gfx-host: on-screen notices (toasts), CONTRACTS §1.23 (r46, HOST_ABI 17: new calls only). Short lines for the
// player drawn by the library over the window image, in a corner the port chooses (default bottom-left), with the HUD off too (the HUD's text box). The port,
// and through the port sys-host / input-host / net-host (a HostNoticeSink, host_notice.h), post them; the library
// queues, merges, rate-limits and draws. A native front-end (Android, iOS) can take the drawing over and read the
// visible list instead. Includable next to gfxhost.h (stage A) or gfxhost_next.h. Built into the stage-A core.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "host_notice.h"
#if defined(__GNUC__) && !defined(_WIN32)
#  define GFXHOST_SO_EXPORT __attribute__((visibility("default")))
#else
#  define GFXHOST_SO_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct GfxhostInstance;

// Post a notice. Any thread, any time (also before the instance or the window exists: the queue is the process's;
// inst may be NULL). Never blocks on the render thread and allocates nothing: the strings are copied (the text is
// looked up through the port's strings first, then "{0}" replaced by n->arg) before it returns. Returns
// HOSTNOTICE_OK, HOSTNOTICE_SUPPRESSED (a duplicate, ONCE already posted, the rate limit or a full queue; an ERROR is none of the
// first three: it merges into the same key's notice, counted: logged with
// NXGLUE_DEBUG_LOG=toast_log=1) or HOSTNOTICE_E_INVALID.
GFXHOST_SO_EXPORT uint32_t gfxhost_toast_post(struct GfxhostInstance *inst, const HostNotice *n);

// A sink that posts into this library's queue: hand it to the other libraries (their notice-sink setter) so they
// never link gfx-host. out->size must be at least sizeof(HostNoticeSink). Returns 0 or HOSTNOTICE_E_INVALID.
GFXHOST_SO_EXPORT uint32_t gfxhost_toast_sink(struct GfxhostInstance *inst, HostNoticeSink *out);

// The port's strings: lookup(ctx, key) returns the text for a key in the player's language (or NULL: the post's own
// text); it is asked for "<key>" and "<key>.detail". Called on the posting thread, outside the library's lock; the
// pointer it returns is read before the post returns. UTF-8; the overlay's font draws printable ASCII, other
// characters as '?' for now. Set it before the first post (a later call takes effect for later posts). NULL clears.
typedef const char *(*GfxhostToastLookup)(void *ctx, const char *key);
GFXHOST_SO_EXPORT uint32_t gfxhost_toast_strings(struct GfxhostInstance *inst, GfxhostToastLookup lookup, void *ctx);

// Who draws and where. Port-chosen (not a player setting): flags 0 (default) the library draws,
// bottom-left; GFXHOST_TOAST_TOP / GFXHOST_TOAST_RIGHT move the stack to another corner (top-left, bottom-right,
// top-right with both); GFXHOST_TOAST_EXTERNAL the front-end draws (the library draws nothing and keeps the queue and
// the timers; the front-end reads gfxhost_toast_view each frame, or when the sequence number changes). May be called
// at any time (the next frame draws in the new corner); the corner bits are ignored when EXTERNAL.
#define GFXHOST_TOAST_EXTERNAL 1u
#define GFXHOST_TOAST_TOP      2u
#define GFXHOST_TOAST_RIGHT    4u
GFXHOST_SO_EXPORT uint32_t gfxhost_toast_mode(struct GfxhostInstance *inst, uint32_t flags);

// Notices on screen now: at most GFXHOST_TOAST_OTHERS info / warn ones and GFXHOST_TOAST_ERRORS errors (each its own
// stack), GFXHOST_TOAST_VISIBLE in all. Listed oldest first, the errors after the others (the last one is drawn
// nearest the corner the stack is anchored to).
#define GFXHOST_TOAST_OTHERS  3u
#define GFXHOST_TOAST_ERRORS  5u
#define GFXHOST_TOAST_VISIBLE 8u
typedef struct GfxhostToastView {
    uint32_t size;               // sizeof(GfxhostToastView), set by the caller in out[0] (the stride)
    uint32_t severity;           // HOSTNOTICE_*
    uint32_t id;                 // the post's number (1, 2, ...): a new id is a new notice
    uint32_t remaining_ms;       // until it goes
    uint32_t count;              // posts merged into it (1: one; an error shows "(xN)" for N > 1)
    char key[48];
    char text[64];               // NUL-terminated, printable ASCII
    char detail[64];             // "" when none
} GfxhostToastView;
// The notices on screen (also advances the queue: expired ones go, waiting ones are shown). out may be NULL with
// cap 0 (only the sequence). *count gets how many are on screen (up to cap are written); *seq (may be NULL) a number
// that changes whenever the list or a text changes (the event a front-end polls). Any thread. Returns 0 or
// HOSTNOTICE_E_INVALID (count NULL, out NULL with cap > 0, out[0].size too small).
GFXHOST_SO_EXPORT uint32_t gfxhost_toast_view(struct GfxhostInstance *inst, GfxhostToastView *out, uint32_t cap, uint32_t *count, uint64_t *seq);

#ifdef __cplusplus
}
#endif
