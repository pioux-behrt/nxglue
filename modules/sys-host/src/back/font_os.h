// src/back/font_os.h: shared by the OS font source files (font.c, font_posix.c, font_mac.c, font_win.c).
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_BACK_FONT_OS_H
#define SYSHOST_BACK_FONT_OS_H
#include "syshost_back.h"

// A font file we know by name, with the face of a collection to use (or the PostScript name that picks it)
typedef struct SyshostFontName {
    const char *file;                                          // base name, matched case-insensitively
    int32_t face;                                              // -1 = pick by ps
    const char *ps;                                            // PostScript name of the wanted face, or NULL
} SyshostFontName;
// NULL-terminated, best first. lang "" is the general sans list (a Japanese gothic first, then the common sans
// families, TrueType ones). Only TrueType (glyf) fonts are of use: the guests rasterise glyf outlines.
const SyshostFontName *syshost__back_font_names(const char *lang);
#define SYSHOST_FONT_MAX_NAMES 40

// The platform's query (font_posix.c or font_win.c): fills out[] with up to max candidates; returns the count.
int syshost__back_font_os_query(const SyshostBackFontOs *o, const char *lang, const char *extra_dir,
                                SyshostBackFontCandidate *out, int max);
int syshost__back_font_os_read(const char *path, uint8_t **data, uint64_t *size);
// macOS (font_mac.c): CoreText's candidates for a language; returns the count
int syshost__back_font_coretext(const SyshostBackFontOs *o, const char *lang, SyshostBackFontCandidate *out, int max);

#endif
