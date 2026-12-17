// nxglue_rt_swkbd.h: the software keyboard's SDK rows (nn::swkbd) for every port, one copy instead of one per port.
// ShowKeyboard (a name entry) opens the library's on-screen keyboard (gfx-host CONTRACTS §1.36) on the calling game
// thread and answers with what the player typed; the InlineKeyboard rows (the network keyboard a game sets up as its
// world loads) are no-ops, as no applet exists. Header only, for ONE .c file of the port, after the port's own hle.h
// (the runtime names: Cpu, HLE_FUNC, LOG, ENV, kernel_block_begin, kernel_gate_reenter). Layer rt-binders.
//
// The port's file:
//   #include "hle.h"
//   #include "nxglue_rt_swkbd.h"
// and, once in the port, the keyboard call the rows make (core/binders/nxglue_text.h): NXGLUE_MENU_TEXT_DEFINE
// before including nxglue_menu.h, or NXGLUE_TEXT_ENTRY_DEFINE(inst, pump) in a port that feeds the menu itself.
// Optional, before the include:
//   #define NXRT_SWKBD_ENTRY(title, initial, min, max, flags, out, cap) my_entry(...)   // instead of nxglue_text_entry_plain
//   #define NXRT_SWKBD_BLOCK_BEGIN() / NXRT_SWKBD_BLOCK_END()   // the core given back while the player types (default
//                                                             // kernel_block_begin / kernel_gate_reenter)
//   #define NXRT_SWKBD_TEXT_ENV "<PORT>_KBD_AUTO"   // the port's own name for NXGLUE_DEBUG_SCRIPT=swkbd_text (read through ENV)
// Scripted runs: NXGLUE_DEBUG_SCRIPT=swkbd_text=<text> (or the port's NXRT_SWKBD_TEXT_ENV name) answers every ShowKeyboard with
// that text at once, no keyboard shown (gfx-host's NXGLUE_DEBUG_SCRIPT=text_auto types it through the keyboard instead).
//
// ShowKeyboard(nn::swkbd::String *out, const nn::swkbd::ShowKeyboardArg &arg) -> nn::Result. String = {ptr, size}.
// ShowKeyboardArg starts with the keyboard config (the layout of the applet's config, as Ryujinx (MIT) documents it,
// confirmed on two games by the offsets the ports probed): +0x0 mode (1 numeric, 2 ASCII), +0x24 header text (UTF-16,
// 65 units), +0x1a8 guide text (257 units), +0x3ac max length, +0x3b0 min length, +0x3b4 password mode, +0x3bd
// use UTF-8 (the answer's form: UTF-8, else UTF-16), +0x3c0 / +0x3c4 the initial text's offset / length (UTF-16 units)
// in the work buffer, whose pointer is at +0x4d0 (64-bit guests; AArch32: see its rows). The answer is written to out (NUL-terminated,
// cut to its size); a cancel answers the initial text, as the games expect (nn::Result success either way).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nxglue_debug.h"

// ---- the pure part (tests: core/rt/binders/tests/t_swkbd.c, with NXRT_SWKBD_CORE_ONLY)
#define NXRT_SWKBD_OFF_MODE     0x0
#define NXRT_SWKBD_OFF_HEADER   0x24
#define NXRT_SWKBD_OFF_GUIDE    0x1a8
#define NXRT_SWKBD_OFF_MAX      0x3ac
#define NXRT_SWKBD_OFF_MIN      0x3b0
#define NXRT_SWKBD_OFF_PASSWORD 0x3b4
#define NXRT_SWKBD_OFF_UTF8     0x3bd
#define NXRT_SWKBD_OFF_INIT_OFF 0x3c0
#define NXRT_SWKBD_OFF_INIT_LEN 0x3c4
#define NXRT_SWKBD_OFF_WORKBUF  0x4d0
#define NXRT_SWKBD_DEFAULT_MAX  64u
#define NXRT_SWKBD_MAX          255u     // (the keyboard's limit: gfxhost_text.h)
// the keyboard's flags (gfxhost_text.h GFXHOST_TEXT_*: the same numbers, this layer includes no gfx-host header)
#define NXRT_SWKBD_F_UPPER_FIRST 1u
#define NXRT_SWKBD_F_ASCII       2u
#define NXRT_SWKBD_F_DIGITS      4u
#define NXRT_SWKBD_F_SECRET      8u

typedef struct {
    uint32_t mode, max, min, flags;
    bool utf8;                 // the answer's form
    char title[48];            // header text, else guide text, else "Name" (printable ASCII, others '?')
    char initial[256];         // UTF-8
} NxrtSwkbdArg;

// UTF-16 units (n, stops at 0) to UTF-8 in out (cap bytes, NUL-terminated; a lone surrogate becomes U+FFFD; a code point
// that does not fit ends it). Returns the bytes written.
static inline size_t nxrt_swkbd_u16_to_u8(const uint16_t *s, size_t n, char *out, size_t cap) {
    size_t o = 0;
    if (!cap) return 0;
    for (size_t i = 0; i < n && s[i]; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00u);
        else if (c >= 0xD800 && c <= 0xDFFF) c = 0xFFFD;
        char e[4];
        size_t l = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (l == 1) e[0] = (char)c;
        else if (l == 2) e[0] = (char)(0xC0 | c >> 6), e[1] = (char)(0x80 | (c & 0x3F));
        else if (l == 3) e[0] = (char)(0xE0 | c >> 12), e[1] = (char)(0x80 | (c >> 6 & 0x3F)), e[2] = (char)(0x80 | (c & 0x3F));
        else e[0] = (char)(0xF0 | c >> 18), e[1] = (char)(0x80 | (c >> 12 & 0x3F)), e[2] = (char)(0x80 | (c >> 6 & 0x3F)), e[3] = (char)(0x80 | (c & 0x3F));
        if (o + l + 1 > cap) break;
        memcpy(out + o, e, l), o += l;
    }
    out[o] = 0;
    return o;
}
// UTF-8 (valid: the keyboard's answer) to UTF-16 units in out (cap units, 0-terminated; a code point that does not fit
// with the terminator ends it). Returns the units written.
static inline size_t nxrt_swkbd_u8_to_u16(const char *s, uint16_t *out, size_t cap) {
    size_t o = 0;
    if (!cap) return 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t c = *p;
        int l = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        if (l > 1) c &= 0x3Fu >> (l - 1);
        int k = 1;
        for (; k < l && (p[k] & 0xC0) == 0x80; k++) c = c << 6 | (p[k] & 0x3Fu);
        if (k < l) break;   // (cut short: ends)
        p += l;
        size_t need = c >= 0x10000 ? 2 : 1;
        if (o + need + 1 > cap) break;
        if (need == 2) out[o++] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10)), out[o++] = (uint16_t)(0xDC00 + ((c - 0x10000) & 0x3FF));
        else out[o++] = (uint16_t)c;
    }
    out[o] = 0;
    return o;
}
static inline uint32_t nxrt_swkbd__u32(const uint8_t *a, size_t off) { uint32_t v; memcpy(&v, a + off, 4); return v; }
// The arg block (at least 0x3c8 bytes) and its work buffer (NULL: no initial text) into what the keyboard needs.
static inline void nxrt_swkbd_parse(const uint8_t *arg, const uint8_t *workbuf, NxrtSwkbdArg *o) {
    memset(o, 0, sizeof *o);
    o->mode = nxrt_swkbd__u32(arg, NXRT_SWKBD_OFF_MODE);
    int32_t mx = (int32_t)nxrt_swkbd__u32(arg, NXRT_SWKBD_OFF_MAX), mn = (int32_t)nxrt_swkbd__u32(arg, NXRT_SWKBD_OFF_MIN);
    o->max = mx <= 0 ? NXRT_SWKBD_DEFAULT_MAX : (uint32_t)mx > NXRT_SWKBD_MAX ? NXRT_SWKBD_MAX : (uint32_t)mx;
    o->min = mn <= 0 ? 0 : (uint32_t)mn > o->max ? o->max : (uint32_t)mn;
    o->utf8 = arg[NXRT_SWKBD_OFF_UTF8] != 0;
    if (o->mode == 1) o->flags |= NXRT_SWKBD_F_DIGITS;
    if (o->mode == 2) o->flags |= NXRT_SWKBD_F_ASCII;
    if (nxrt_swkbd__u32(arg, NXRT_SWKBD_OFF_PASSWORD) == 1) o->flags |= NXRT_SWKBD_F_SECRET;
    uint16_t u[257];
    char t[160];
    memcpy(u, arg + NXRT_SWKBD_OFF_HEADER, 65 * 2), u[64] = 0;
    nxrt_swkbd_u16_to_u8(u, 65, t, sizeof t);
    if (!t[0]) memcpy(u, arg + NXRT_SWKBD_OFF_GUIDE, 257 * 2), u[256] = 0, nxrt_swkbd_u16_to_u8(u, 257, t, sizeof t);
    size_t j = 0;
    for (size_t i = 0; t[i] && j + 1 < sizeof o->title; i++) {
        unsigned char ch = (unsigned char)t[i];
        if (ch >= 0x80 && (ch & 0xC0) == 0x80) continue;   // (one '?' per code point outside ASCII)
        o->title[j++] = ch >= 32 && ch < 127 ? (char)ch : '?';
    }
    o->title[j] = 0;
    if (!o->title[0]) snprintf(o->title, sizeof o->title, "Name");
    uint32_t off = nxrt_swkbd__u32(arg, NXRT_SWKBD_OFF_INIT_OFF), n = nxrt_swkbd__u32(arg, NXRT_SWKBD_OFF_INIT_LEN);
    if (workbuf && n && n < 0x10000 && off < 0x100000) {
        uint16_t iu[256];
        size_t k = n < 255 ? n : 255;
        memcpy(iu, workbuf + off, k * 2), iu[k] = 0;
        nxrt_swkbd_u16_to_u8(iu, k, o->initial, sizeof o->initial);
    }
    if (o->mode == 0 && !o->initial[0]) o->flags |= NXRT_SWKBD_F_UPPER_FIRST;   // (a name: capital first)
}
// The answer into the game's String buffer (size bytes): UTF-8 or UTF-16, zero-filled, NUL-terminated, cut to fit.
static inline void nxrt_swkbd_answer(uint8_t *dst, size_t size, const char *utf8, bool as_utf8) {
    if (!dst || !size) return;
    memset(dst, 0, size);
    if (as_utf8) {
        size_t n = strlen(utf8);
        while (n + 1 > size && n) {   // (cut at a code point boundary)
            n--;
            while (n && ((unsigned char)utf8[n] & 0xC0) == 0x80) n--;
        }
        memcpy(dst, utf8, n);
    } else {
        uint16_t u[257];
        size_t cap = size / 2 < 257 ? size / 2 : 257, n = nxrt_swkbd_u8_to_u16(utf8, u, cap);
        memcpy(dst, u, n * 2);
    }
}

#ifndef NXRT_SWKBD_CORE_ONLY
// ---- the rows
#ifndef NXRT_SWKBD_ENTRY
uint32_t nxglue_text_entry_plain(const char *title, const char *initial, uint32_t min_chars, uint32_t max_chars, uint32_t flags,
                                 char *out, size_t cap);   // core/binders/nxglue_text.h
#define NXRT_SWKBD_ENTRY(title, initial, min, max, flags, out, cap) nxglue_text_entry_plain(title, initial, min, max, flags, out, cap)
#endif
#ifndef NXRT_SWKBD_BLOCK_BEGIN
#define NXRT_SWKBD_BLOCK_BEGIN() kernel_block_begin()
#define NXRT_SWKBD_BLOCK_END() kernel_gate_reenter()
#endif
// The keyboard itself, the same for both register files (host pointers): the arg block, its work buffer (NULL: no
// initial text) and the game's String buffer (dst, size bytes)
static void nxrt_swkbd__show_host(const uint8_t *arg, const uint8_t *wb, uint8_t *dst, size_t size) {
    NxrtSwkbdArg a;
    nxrt_swkbd_parse(arg, wb, &a);
    char text[256];
    const char *st = nxglue_getenv("NXGLUE_DEBUG_SCRIPT:swkbd_text");
#ifdef NXRT_SWKBD_TEXT_ENV
    if (!st) st = ENV(NXRT_SWKBD_TEXT_ENV);   // (the port's own name for it, e.g. "<PORT>_KBD_AUTO")
#endif
    uint32_t r;
    if (st) {
        snprintf(text, sizeof text, "%s", st);
        r = 1;   // (GFXHOST_TEXT_OK)
    } else {
        NXRT_SWKBD_BLOCK_BEGIN();   // (the core given back: the game's other threads run while the player types)
        r = NXRT_SWKBD_ENTRY(a.title, a.initial, a.min, a.max, a.flags, text, sizeof text);
        NXRT_SWKBD_BLOCK_END();
        if (r != 1) snprintf(text, sizeof text, "%s", a.initial);   // (cancelled or no keyboard: keep what was there)
    }
    LOG("[swkbd] ShowKeyboard \"%s\" (%u..%u, mode %u, %s): %s%s%s%s\n", a.title, a.min, a.max, a.mode, a.utf8 ? "UTF-8" : "UTF-16",
        st ? "scripted" : r == 1 ? "entered" : r == 2 ? "cancelled" : "no keyboard", (a.flags & NXRT_SWKBD_F_SECRET) ? "" : " \"",
        (a.flags & NXRT_SWKBD_F_SECRET) ? "" : text, (a.flags & NXRT_SWKBD_F_SECRET) ? "" : "\"");
    if (dst && size) nxrt_swkbd_answer(dst, size, text, a.utf8);
}
// InlineKeyboard: Initialize reports success, the requests to the applet do nothing, GetImage has no image, the window
// is 1280 x 720; its size queries answer a 1280 x 720 RGBA8 image that is never drawn (the texture the game makes for it
// stays valid). The callback setters, constructor, destructor and work buffer size run as the game has them.
static int nxrt_swkbd__inline_log;
#define NXRT_SWKBD_INLINE_NOTE(what) do { if (nxrt_swkbd__inline_log++ < 8) LOG("[swkbd] inline keyboard %s (no-op)\n", what); } while (0)
#define NXRT_SWKBD__I(x) "_ZN2nn5swkbd14InlineKeyboard" x
#define NXRT_SWKBD__SHOW "_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE"
#define NXRT_SWKBD__WSIZE "_ZNK2nn5swkbd14InlineKeyboard13GetWindowSizeEPiS2_"

#ifndef GUESTLIFTER_A32
// ---- 64-bit guests: HLE_FUNC rows, or (NXRT_SWKBD_ROWS_TABLE: the port entry, core/port nxglue_port_a64_sdk.h) plain
// functions in the table nxrt_swkbd__rows (lookup nxrt_swkbd__symbol), not HLE_FUNC entries, so a port's own swkbd.c
// (its HLE_FUNC rows) still wins and no name is bound twice
#define NXRT_SWKBD_PTR(a) (*(const uint64_t *)(uintptr_t)(a))
#define NXRT_SWKBD_PTRSZ 8
#ifdef NXRT_SWKBD_ROWS_TABLE
#pragma push_macro("HLE_FUNC")
#undef HLE_FUNC
#define HLE_FUNC(sym, fn) static void fn(Cpu *c)
#endif

HLE_FUNC("_ZN2nn5swkbd12ShowKeyboardEPNS0_6StringERKNS0_15ShowKeyboardArgE", nxrt_swkbd_show) {
    uint64_t out = c->x[0], arg = c->x[1];
    uint64_t ptr = out ? NXRT_SWKBD_PTR(out) : 0, size = out ? NXRT_SWKBD_PTR(out + NXRT_SWKBD_PTRSZ) : 0;
    if (!arg) { c->x[0] = 0; return; }
    const uint8_t *wb = (const uint8_t *)(uintptr_t)NXRT_SWKBD_PTR(arg + NXRT_SWKBD_OFF_WORKBUF);
    nxrt_swkbd__show_host((const uint8_t *)(uintptr_t)arg, wb, (uint8_t *)(uintptr_t)ptr, (size_t)size);
    c->x[0] = 0;
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard10InitializeEPv", nxrt_swkbd_inline_init) { NXRT_SWKBD_INLINE_NOTE("Initialize"); c->x[0] = 1; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard8FinalizeEv", nxrt_swkbd_inline_fini) { (void)c; NXRT_SWKBD_INLINE_NOTE("Finalize"); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard4CalcEv", nxrt_swkbd_inline_calc) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard6AppearERKNS0_9AppearArgE", nxrt_swkbd_inline_appear) { (void)c; NXRT_SWKBD_INLINE_NOTE("Appear"); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard9DisappearEv", nxrt_swkbd_inline_disappear) { (void)c; NXRT_SWKBD_INLINE_NOTE("Disappear"); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard12SetInputTextERKNS0_9InputTextE", nxrt_swkbd_inline_text) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard12SetCursorPosEi", nxrt_swkbd_inline_cursor) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard8GetImageEPvm", nxrt_swkbd_inline_image) { c->x[0] = 0; }
HLE_FUNC("_ZNK2nn5swkbd14InlineKeyboard13GetWindowSizeEPiS2_", nxrt_swkbd_inline_size) {
    if (c->x[1]) *(int32_t *)(uintptr_t)c->x[1] = 1280;
    if (c->x[2]) *(int32_t *)(uintptr_t)c->x[2] = 720;
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard25GetImageMemoryRequirementEPmS2_", nxrt_swkbd_inline_imgreq) {
    if (c->x[1]) *(uint64_t *)(uintptr_t)c->x[1] = 1280 * 720 * 4;
    if (c->x[2]) *(uint64_t *)(uintptr_t)c->x[2] = 0x1000;
}
#ifdef NXRT_SWKBD_ROWS_TABLE
#pragma pop_macro("HLE_FUNC")
typedef void (*NxrtSwkbdFn)(Cpu *);
#endif

#else
// ---- AArch32 guests (ILP32: 4-byte pointers, size_t mangles as unsigned int 'j'): table mode only (the port entry,
// core/port nxglue_port_a32_sdk.h). String = {u32 ptr, u32 size}. The arg's config fields are the applet's config (no
// pointers before +0x3c8, the same offsets); where ShowKeyboardArg keeps its work-buffer pointer on ILP32 is not probed
// on a game yet, so the initial text is not read (a cancel answers an empty text).
#ifndef NXRT_SWKBD_ROWS_TABLE
#error "nxglue_rt_swkbd.h: AArch32 guests take the rows in table mode (NXRT_SWKBD_ROWS_TABLE, the port entry) only"
#endif
static void nxrt_swkbd_show(Cpu32 *c) {
    uint32_t out = c->r[0], arg = c->r[1], s[2] = {0, 0};
    if (out) memcpy(s, G2H(out), sizeof s);
    if (arg) nxrt_swkbd__show_host((const uint8_t *)G2H(arg), NULL, s[0] && s[1] ? (uint8_t *)G2H(s[0]) : NULL, s[1]);
    c->r[0] = 0;
}
static void nxrt_swkbd_inline_init(Cpu32 *c) { NXRT_SWKBD_INLINE_NOTE("Initialize"); c->r[0] = 1; }
static void nxrt_swkbd_inline_fini(Cpu32 *c) { (void)c; NXRT_SWKBD_INLINE_NOTE("Finalize"); }
static void nxrt_swkbd_inline_nop(Cpu32 *c) { (void)c; }
static void nxrt_swkbd_inline_appear(Cpu32 *c) { (void)c; NXRT_SWKBD_INLINE_NOTE("Appear"); }
static void nxrt_swkbd_inline_disappear(Cpu32 *c) { (void)c; NXRT_SWKBD_INLINE_NOTE("Disappear"); }
static void nxrt_swkbd_inline_image(Cpu32 *c) { c->r[0] = 0; }
static void nxrt_swkbd_inline_size(Cpu32 *c) {
    int32_t w = 1280, h = 720;
    if (c->r[1]) memcpy(G2H(c->r[1]), &w, 4);
    if (c->r[2]) memcpy(G2H(c->r[2]), &h, 4);
}
static void nxrt_swkbd_inline_imgreq(Cpu32 *c) {
    uint32_t size = 1280 * 720 * 4, align = 0x1000;
    if (c->r[1]) memcpy(G2H(c->r[1]), &size, 4);
    if (c->r[2]) memcpy(G2H(c->r[2]), &align, 4);
}
#define nxrt_swkbd_inline_calc nxrt_swkbd_inline_nop
#define nxrt_swkbd_inline_text nxrt_swkbd_inline_nop
#define nxrt_swkbd_inline_cursor nxrt_swkbd_inline_nop
typedef void (*NxrtSwkbdFn)(Cpu32 *);
#endif

#ifdef NXRT_SWKBD_ROWS_TABLE
#ifdef GUESTLIFTER_A32
#define NXRT_SWKBD__SZ "j"   // (size_t)
#else
#define NXRT_SWKBD__SZ "m"
#endif
static const struct { const char *name; NxrtSwkbdFn fn; } nxrt_swkbd__rows[] = {
    {NXRT_SWKBD__SHOW, nxrt_swkbd_show},
    {NXRT_SWKBD__I("10InitializeEPv"), nxrt_swkbd_inline_init},
    {NXRT_SWKBD__I("8FinalizeEv"), nxrt_swkbd_inline_fini},
    {NXRT_SWKBD__I("4CalcEv"), nxrt_swkbd_inline_calc},
    {NXRT_SWKBD__I("6AppearERKNS0_9AppearArgE"), nxrt_swkbd_inline_appear},
    {NXRT_SWKBD__I("9DisappearEv"), nxrt_swkbd_inline_disappear},
    {NXRT_SWKBD__I("12SetInputTextERKNS0_9InputTextE"), nxrt_swkbd_inline_text},
    {NXRT_SWKBD__I("12SetCursorPosEi"), nxrt_swkbd_inline_cursor},
    {NXRT_SWKBD__I("8GetImageEPv" NXRT_SWKBD__SZ), nxrt_swkbd_inline_image},
    {NXRT_SWKBD__WSIZE, nxrt_swkbd_inline_size},
    {NXRT_SWKBD__I("25GetImageMemoryRequirementEP" NXRT_SWKBD__SZ "S2_"), nxrt_swkbd_inline_imgreq},
};
static NxrtSwkbdFn nxrt_swkbd__symbol(const char *name) {
    for (size_t i = 0; i < sizeof nxrt_swkbd__rows / sizeof nxrt_swkbd__rows[0]; i++)
        if (!strcmp(nxrt_swkbd__rows[i].name, name)) return nxrt_swkbd__rows[i].fn;
    return NULL;
}
#undef NXRT_SWKBD__SZ
#endif
#undef NXRT_SWKBD__I
#endif
