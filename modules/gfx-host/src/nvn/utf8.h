// UTF-8 for the UI text path (UI i18n M1 step 2, proposals/gfx-host/20261122-ui-i18n.md): widths, fits and wraps count
// codepoints, never bytes, and never cut inside a sequence. Header only (static inline), library-internal.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// The next codepoint of a UTF-8 string, *p moved past it; 0 at the end (*p stays on the NUL). A byte that does not start
// a valid sequence (a stray continuation byte, a truncated or overlong sequence, a surrogate, past U+10FFFF) gives
// U+FFFD and moves one byte, so the bytes after it are read again (nothing is read past a NUL).
static inline uint32_t gfxhost__utf8_next(const char **p) {
    const unsigned char *s = (const unsigned char *)*p;
    uint32_t c = s[0], min;
    int n;
    if (c < 0x80) { if (c) (*p)++; return c; }
    if ((c & 0xE0) == 0xC0) n = 1, c &= 0x1F, min = 0x80;
    else if ((c & 0xF0) == 0xE0) n = 2, c &= 0x0F, min = 0x800;
    else if ((c & 0xF8) == 0xF0) n = 3, c &= 0x07, min = 0x10000;
    else { (*p)++; return 0xFFFD; }
    for (int i = 1; i <= n; i++) {
        if ((s[i] & 0xC0) != 0x80) { (*p)++; return 0xFFFD; }
        c = c << 6 | (s[i] & 0x3Fu);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) { (*p)++; return 0xFFFD; }
    *p += n + 1;
    return c;
}
// The number of codepoints in s (an invalid byte counts as one, as it draws as one '?')
static inline int gfxhost__utf8_len(const char *s) {
    int n = 0;
    if (s) while (gfxhost__utf8_next(&s)) n++;
    return n;
}
// The byte length of s's first `cps` codepoints (all of s when it has fewer): a printf precision that cuts no sequence
static inline int gfxhost__utf8_prefix(const char *s, int cps) {
    const char *p = s;
    if (!s) return 0;
    while (cps-- > 0 && gfxhost__utf8_next(&p)) {}
    return (int)(p - s);
}
// A printf field width for s that pads it to `w` codepoints (its bytes beyond its codepoints added), for "%-*s"
static inline int gfxhost__utf8_pad(const char *s, int w) {
    int b = gfxhost__utf8_prefix(s, w);
    const char *p = s;
    int c = 0;
    while (p && p - s < b && gfxhost__utf8_next(&p)) c++;
    return w + (b - c);
}
