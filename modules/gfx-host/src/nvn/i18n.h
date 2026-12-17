// The UI string tables at run time (UI i18n M1 step 5, plan 1.1 and 3.2). Library-internal: no ABI.
// A text's key is its English source (strings/en.tsv), optionally "ctx|text" when one English text needs two translations.
// Lookup: the active language's table, then the key itself (English; a "ctx|" prefix dropped). The tables come from
// strings/*.tsv through tools/i18n_gen at build time ($(B)/gen/i18n_tables.c).
// The active language is one process-wide index read lock-free (the menu runs on the pad thread, the notices on the posting
// thread, the HUD on the render thread); a change bumps the epoch, so layout caches can tell.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { uint32_t hash, key, text; } GfxhostI18nEnt;                    // offsets into the blob
typedef struct { const char *code; const GfxhostI18nEnt *ents; int n; } GfxhostI18nLang;
extern const GfxhostI18nLang gfxhost__i18n_tables[];   // (code NULL ends it)
extern const int gfxhost__i18n_ntables;
extern const char *const gfxhost__i18n_blob;

// the text of `key` in the active language (never NULL; NULL key: "")
const char *gfxhost__tr(const char *key);
// the same in a given language code ("en", "de", ...; unknown: English)
const char *gfxhost__tr_in(const char *code, const char *key);

// Composed values (plan 3.2): the key is a format with numbered slots, %1$s (a UTF-8 string), %2$d (an integer), %3$.1f (a
// float, optional precision), %% a percent sign. The translation may order the slots freely. A slot with no argument prints
// nothing; an argument of the wrong type makes the whole text fall back to the English key (logged once). The output is cut
// on a codepoint boundary. Returns the length written.
typedef struct { char t; union { const char *s; long d; double f; }; } GfxhostArg;
#define TR_S(x) ((GfxhostArg){.t = 's', .s = (x)})
#define TR_D(x) ((GfxhostArg){.t = 'd', .d = (long)(x)})
#define TR_F(x) ((GfxhostArg){.t = 'f', .f = (double)(x)})
size_t gfxhost__trf(char *out, size_t n, const char *key, const GfxhostArg *a, int na);
size_t gfxhost__fmt(char *out, size_t n, const char *fmt, const GfxhostArg *a, int na);   // (the formatter alone; -1 cast: a type mismatch)

// the active language: a code of the tables or "en"; false (and no change) for an unknown one
bool gfxhost__i18n_set(const char *code);
const char *gfxhost__i18n_lang(void);
uint32_t gfxhost__i18n_epoch(void);   // (bumped by every change of language)
// The short form of `key` in the active language (UI i18n M1 step 8, plan 4.3): a line with flag s in strings/<lang>.tsv
// (key, its short text), for a value too wide for the menu's column; NULL when that language has none (no fallback to
// another language: the caller keeps the full text).
const char *gfxhost__tr_short(const char *key);
const char *gfxhost__tr_short_in(const char *code, const char *key);   // (the same in a given language)

// The Menu language row (UI i18n M1 step 7, plan 5): NXGLUE_MENU_LANGUAGE / [video] language, auto (default) or a code.
// The M1 languages, each with its name in itself (the menu shows these names, never translated); code NULL ends it.
typedef struct { const char *code, *name; } GfxhostI18nName;
extern const GfxhostI18nName gfxhost__i18n_names[];
const char *gfxhost__i18n_name(const char *code);   // the language's own name; unknown: the code itself
// The OS locale's language: LC_ALL, then LC_MESSAGES, then LANG (the first non-empty one, as sys-host reads it), its
// language part ("de" of de_DE.UTF-8) when it is one of the M1 codes; "en" otherwise (C, POSIX, zh_CN, garbage, none).
const char *gfxhost__i18n_detect_from(const char *lc_all, const char *lc_messages, const char *lang);
// The same on the OS locale the port side handed in (NXGLUE_DEBUG_FACT=os_locale, util/settings.c: the first non-empty of
// LC_ALL, LC_MESSAGES, LANG); the core never reads the environment (F5.4). Unset or empty: "en".
void gfxhost__i18n_set_os_locale(const char *v);   // (settings_video.c, at the first [video] list use)
const char *gfxhost__i18n_detect(void);
// The row's text applied: "auto" or empty -> the detected language, else that code. A code with no table yet stays
// English (logged once per change). Returns the active code. Live: the next frame shows it (the epoch is bumped).
const char *gfxhost__i18n_apply(const char *choice);
