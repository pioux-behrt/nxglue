// gfx-host font lookup: a standalone platform helper (util/font.c). SPDX-License-Identifier: MIT
//
// MOVE NOTE: this header and util/font.c use only the C library (and dlopen / fontconfig at run time): no gfx-host
// type, header or call. They move as a plain file move into the shared system-services library (sys-host);
// then only the prefix may change.
#pragma once
#include <stdint.h>

#if defined(_WIN32)
#  define GFXHOST_FONT_API
#else
#  define GFXHOST_FONT_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

// Result codes (plain ints; 0 = success)
#define GFXHOST_FONT_OK         0
#define GFXHOST_FONT_E_INVALID  1   // NULL argument or a struct size below the version-1 size
#define GFXHOST_FONT_E_NOT_FOUND 2  // find: no source gave a font; read: no such file
#define GFXHOST_FONT_E_BAD_FONT 3   // read: the file is not a (TrueType) font
// The text of the last failure on this thread, "" before any
GFXHOST_FONT_API const char *gfxhost_font_last_error(void);

// ---- System font lookup (v0.2.1). Ports whose guest asks for the console's shared fonts (nn::pl) use this to find a
// TrueType font to hand it; the games rasterise the font themselves and need glyf (TrueType) outlines, not CFF.
// // gfxhost_font_find tries, in this order, and stops at the first usable file:
//   1. GFXHOST_FONT_SRC_ENV: the file the environment variable q->env_name names (any sfnt: TrueType, CFF, .ttc
//      face 0, .bfttf; the player asked for it, so there is no outline check, only `outlines` tells which it is);
//   2. GFXHOST_FONT_SRC_DUMP: <fonts_dir>/<name> for each of q->dump_names (the player's own console dump:
//      .bfttf is the console's obfuscated TTF and is decoded; a .ttf / .ttc of the same name also works);
//   3. GFXHOST_FONT_SRC_USER: a sans font from the user's font folders (Linux: ~/.local/share/fonts and ~/.fonts,
//      macOS: ~/Library/Fonts, Windows: %LOCALAPPDATA%\Microsoft\Windows\Fonts), found by file name (q->prefer or the
//      built-in list), TrueType outlines only;
//   4. GFXHOST_FONT_SRC_SYSTEM: the OS's own sans font, TrueType outlines only. Linux: fontconfig, loaded with
//      dlopen (no link dependency; pattern "sans-serif", the sorted fonts are walked and a CFF one is skipped), then
//      the usual distro paths (DejaVu, Liberation, Noto, Roboto, Arch/Debian/Fedora/Batocera/ROCKNIX layouts);
//      macOS and Windows: the OS font folders by file name (Arial, Helvetica, Segoe UI, Yu Gothic, ...);
//   5. GFXHOST_FONT_SRC_BUNDLED: q->bundled_path, the port's shipped fallback (M+ 1p Regular, SIL OFL 1.1).
// A font with CFF outlines or no 'cmap' is never taken from 3 or 4. Neither is a font that does not map kana and kanji
// (the lookup serves the Standard, Japanese font type): a Latin-only OS font such as DejaVu is skipped and the next
// candidate, finally the bundled M+ 1p, answers; fontconfig is asked with lang=ja first. A source that does not yield a font is skipped
// without an error: the result is GFXHOST_FONT_E_NOT_FOUND only when even the bundled file is missing (a broken install).
// Every rejected source gets one line on stderr, "[font] skip <path>: <reason>" (bad magic, bad size, decode failure,
// CFF, no cmap, no coverage, missing file); the port logs out->source and out->path of the winner.
#define GFXHOST_FONT_SRC_ENV      1u
#define GFXHOST_FONT_SRC_DUMP     2u
#define GFXHOST_FONT_SRC_USER     3u
#define GFXHOST_FONT_SRC_SYSTEM   4u
#define GFXHOST_FONT_SRC_BUNDLED  5u
#define GFXHOST_FONT_OUTLINES_TRUETYPE 1u   // glyf
#define GFXHOST_FONT_OUTLINES_CFF      2u   // CFF / CFF2 ('OTTO')
#define GFXHOST_FONT_OUTLINES_OTHER    0u   // not an sfnt we could read, or no outline table
// flags (unknown bits ignored)
#define GFXHOST_FONT_NO_SYSTEM_QUERY   (1u << 0)   // skip step 4 (and its fontconfig); a test seam
#define GFXHOST_FONT_NO_COVERAGE       (1u << 1)   // steps 3 and 4 also accept a font without kana + kanji (a test seam)
typedef struct GfxhostFontQuery {
    uint32_t size;
    uint32_t flags;                      // GFXHOST_FONT_*
    const char *env_name;                // an environment variable naming a font file (a tool's own); NULL = none
    const char *fonts_dir;               // the port's data-folder fonts folder; NULL = "fonts"
    const char *const *dump_names;       // NULL-terminated, tried in order; NULL = none
    const char *const *prefer;           // NULL-terminated file names (base names, case-insensitive) steps 3 and 4 look for
                                         // before the built-in list; NULL = built-in list only
    const char *bundled_path;            // step 5; NULL = none
    const char *fontconfig_lib;          // the library to dlopen; NULL = "libfontconfig.so.1" (a test passes a bad name)
} GfxhostFontQuery;
typedef struct GfxhostFont {
    uint32_t size;
    uint32_t source;                     // GFXHOST_FONT_SRC_*
    uint32_t outlines;                   // GFXHOST_FONT_OUTLINES_*
    uint32_t reserved0;
    void *data;                          // one sfnt (a .ttc is cut to face 0 / its index; .bfttf decoded), malloc'd,
                                         // len + 16 bytes allocated; free with gfxhost_font_free
    uint64_t len;
    char path[1024];                     // the file it came from, UTF-8
} GfxhostFont;
// out->size must be sizeof(GfxhostFont). GFXHOST_OK: out is filled. GFXHOST_FONT_E_INVALID: q or out NULL, a size too
// small. GFXHOST_FONT_E_NOT_FOUND: no source gave a font (step 5 missing or unreadable too); gfxhost_font_last_error says what was tried.
GFXHOST_FONT_API int gfxhost_font_find(const GfxhostFontQuery *q, GfxhostFont *out);
// Reads one file the way steps 1 and 2 do (decode .bfttf, cut .ttc face 0): the port's second font (button glyphs).
// require_truetype != 0 refuses a CFF font. GFXHOST_FONT_E_NOT_FOUND: no such file; GFXHOST_FONT_E_INVALID: not a font.
GFXHOST_FONT_API int gfxhost_font_read(const char *path, uint32_t require_truetype, GfxhostFont *out);
GFXHOST_FONT_API void gfxhost_font_free(GfxhostFont *f);   // frees data, zeroes the struct (keeps size)

#ifdef __cplusplus
}
#endif
