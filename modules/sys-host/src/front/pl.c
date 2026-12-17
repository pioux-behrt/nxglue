// src/front/pl.c: the shared font (pl), M1. SPDX-License-Identifier: MIT
//
// syshost_pl_font hands the guest a plain TrueType sfnt for each shared-font type and never ends the game. The OS side
// (finding files) is the back end's; everything Switch-shaped is here: the type numbers, the console dump's file names
// and obfuscated .bfttf, the outline rules.
//
//   type  name                    OS language   override (file, any sfnt): NXGLUE_FONT=<slot>:<file>,... slot
//   0     Standard                ""            std (an entry without a slot is std)
//   1     Chinese simplified      zh-cn         cn
//   2     Chinese simplified ext. zh-cn         cn
//   3     Chinese traditional     zh-tw         tw
//   4     Korean                  ko            ko
//   5     NintendoExt (buttons)   -             ext, then (row button_prompts = console) the console
//                                                 dump's Ext font file, then sys-host's own button-prompt bank (r13)
//
// Order for Standard: environment file, console dump (NXGLUE_FONT_DIR, default "fonts"), user and OS fonts (back-end
// query for "ja", then the general one; TrueType with a cmap only, variable fonts refused, and the font must map kana +
// kanji: a Latin-only font such as DejaVu is skipped), the embedded M PLUS 1p. Typed OS fonts need their script too
// (Hanzi / Hangul), else the type falls back to Standard. Every rejected source gets one "[pl] skip <path>: <reason>" line,
// and every type the game asks for gets one "[pl] game requests shared font type N" line. A typed font tries its own
// override, then its console dump file, then the OS query for its language (Latin and '?' mapped too), then falls
// back to whatever Standard resolved to. NXGLUE_FONT_SOURCE
// narrows it: "bundled" = only the embedded font (same bytes on every machine), "system" = skip env and dump.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "internal.h"

#define PL_MAX_CAND 48

typedef struct {
    uint8_t *data;                       // malloc'd (len + 16)
    size_t len;
    uint32_t outlines;
    uint32_t source;
    char path[1024];
} Found;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

// ---- script coverage: does the font's cmap map these code points? (formats 4 and 12, Unicode subtables)
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int cmap_sub_has(const uint8_t *s, size_t n, uint32_t cp) {
    if (n < 4) return 0;
    uint32_t fmt = rd16(s);
    if (fmt == 12) {
        if (n < 16) return 0;
        uint32_t ng = rd32(s + 12);
        for (uint32_t i = 0; i < ng && 16 + 12 * (size_t)(i + 1) <= n; i++) {
            const uint8_t *g = s + 16 + 12 * (size_t)i;
            if (cp >= rd32(g) && cp <= rd32(g + 4)) return rd32(g + 8) + (cp - rd32(g)) != 0;
        }
        return 0;
    }
    if (fmt == 4) {
        if (n < 16 || cp > 0xFFFF) return 0;
        uint32_t sx2 = rd16(s + 6);
        size_t endo = 14, starto = 16 + sx2, deltao = 16 + 2 * (size_t)sx2, rangeo = 16 + 3 * (size_t)sx2;
        if (rangeo + sx2 > n) return 0;
        for (uint32_t i = 0; i < sx2 / 2; i++) {
            if (cp > rd16(s + endo + 2 * i)) continue;
            if (cp < rd16(s + starto + 2 * i)) return 0;
            uint32_t ro = rd16(s + rangeo + 2 * i), delta = rd16(s + deltao + 2 * i);
            if (ro == 0) return ((cp + delta) & 0xFFFF) != 0;
            size_t ga = rangeo + 2 * (size_t)i + ro + 2 * (size_t)(cp - rd16(s + starto + 2 * i));
            return ga + 2 <= n && rd16(s + ga) != 0;
        }
    }
    return 0;
}
// 1 if the font maps every code point of the 0-terminated list `cps`
static int sfnt_covers(const uint8_t *d, size_t len, const uint32_t *cps) {
    if (len < 12) return 0;
    uint32_t nt = rd16(d + 4);
    if (12 + 16 * (size_t)nt > len) return 0;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = d + 12 + 16 * (size_t)i;
        if (memcmp(e, "cmap", 4)) continue;
        size_t off = rd32(e + 8), n = rd32(e + 12);
        if (off > len || n > len - off || n < 4) return 0;
        const uint8_t *t = d + off;
        uint32_t nenc = rd16(t + 2);
        for (; *cps; cps++) {
            int found = 0;
            for (uint32_t k = 0; k < nenc && 4 + 8 * (size_t)(k + 1) <= n && !found; k++) {
                const uint8_t *r = t + 4 + 8 * (size_t)k;
                uint32_t plat = rd16(r), enc = rd16(r + 2), so = rd32(r + 4);
                if (!(plat == 0 || (plat == 3 && (enc == 1 || enc == 10))) || so >= n) continue;
                found = cmap_sub_has(t + so, n - so, *cps);
            }
            if (!found) return 0;
        }
        return 1;
    }
    return 0;
}
// .bfttf -> TTF in place. Real layout (VERIFIED on a console dump): bytes 0-3 magic and 4-7 size, both XORed byte-wise
// with the key 49 62 18 06; the magic then reads 0x7F9A0218 big-endian, the size is big-endian and equals the file
// length - 8; bytes 8.. are the sfnt, XORed with the same key repeated (key index = offset mod 4).
// Returns the new length, or 0 and *why = the reason.
static size_t bfttf_decode(uint8_t *d, size_t len, const char **why) {
    static const uint8_t KEY[4] = {0x49, 0x62, 0x18, 0x06};
    if (len < 20) { *why = "bad size (file too short)"; return 0; }
    uint8_t h[8];
    for (int i = 0; i < 8; i++) h[i] = d[i] ^ KEY[i & 3];
    if (h[0] != 0x7F || h[1] != 0x9A || h[2] != 0x02 || h[3] != 0x18) { *why = "bad magic (not a bfttf)"; return 0; }
    size_t size = (size_t)h[4] << 24 | (size_t)h[5] << 16 | (size_t)h[6] << 8 | h[7];
    if (size < 12 || size > len - 8) { *why = "bad size field"; return 0; }
    for (size_t i = 0; i < size; i++) d[i] = d[8 + i] ^ KEY[i & 3];
    return size;
}

// does face `o` of a collection carry PostScript name `ps` (name id 6)?
static int face_has_ps(const uint8_t *f, size_t len, uint32_t o, const char *ps) {
    if ((size_t)o + 12 > len) return 0;
    uint32_t nt = be16(f + o + 4);
    if ((size_t)o + 12 + 16 * (size_t)nt > len) return 0;
    size_t psl = strlen(ps);
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = f + o + 12 + 16 * i;
        if (memcmp(e, "name", 4)) continue;
        uint32_t off = be32(e + 8), n = be32(e + 12);
        if ((size_t)off + n > len || n < 6) return 0;
        const uint8_t *t = f + off;
        uint32_t count = be16(t + 2), str = be16(t + 4);
        if (6 + 12 * (size_t)count > n) return 0;
        for (uint32_t r = 0; r < count; r++) {
            const uint8_t *rec = t + 6 + 12 * r;
            uint32_t plat = be16(rec), id = be16(rec + 6), sl = be16(rec + 8), so = be16(rec + 10);
            if (id != 6 || (size_t)str + so + sl > n) continue;
            const uint8_t *s = t + str + so;
            if (plat == 3 && sl == 2 * psl) {          // UTF-16BE
                size_t k = 0;
                while (k < psl && s[2 * k] == 0 && s[2 * k + 1] == (uint8_t)ps[k]) k++;
                if (k == psl) return 1;
            } else if (plat == 1 && sl == psl && !memcmp(s, ps, psl)) return 1;
        }
        return 0;
    }
    return 0;
}

// .ttc -> face `index` as its own sfnt (table data copied, offsets rewritten); malloc'd, NULL if bad
static uint8_t *ttc_face(const uint8_t *f, size_t len, uint32_t index, size_t *out_len) {
    if (len < 16 || memcmp(f, "ttcf", 4)) return NULL;
    uint32_t nfaces = be32(f + 8);
    if (index >= nfaces || 12 + 4 * (size_t)(index + 1) > len) return NULL;
    uint32_t o = be32(f + 12 + 4 * index);
    if ((size_t)o + 12 > len) return NULL;
    uint32_t nt = be16(f + o + 4);
    if ((size_t)o + 12 + 16 * (size_t)nt > len) return NULL;
    size_t total = 12 + 16 * (size_t)nt;
    for (uint32_t i = 0; i < nt; i++) {
        uint32_t n = be32(f + o + 12 + 16 * i + 12);
        if (n > len) return NULL;
        total += (n + 3) & ~3u;
    }
    uint8_t *out = (uint8_t *)calloc(1, total + 16);
    if (!out) return NULL;
    memcpy(out, f + o, 12);
    size_t pos = 12 + 16 * (size_t)nt;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = f + o + 12 + 16 * i;
        uint32_t off = be32(e + 8), n = be32(e + 12);
        if ((size_t)off + n > len) { free(out); return NULL; }
        memcpy(out + 12 + 16 * i, e, 8);  // tag, checksum
        put32(out + 12 + 16 * i + 8, (uint32_t)pos);
        put32(out + 12 + 16 * i + 12, n);
        memcpy(out + pos, f + off, n);
        pos += (n + 3) & ~3u;
    }
    *out_len = total;
    return out;
}

#define OUT_OTHER 0u
#define OUT_TRUETYPE 1u   // glyf
#define OUT_CFF 2u        // CFF / CFF2 ('OTTO')
// What a single sfnt holds: its outline kind, whether it has a cmap, whether it is a variable font (fvar).
static uint32_t sfnt_info(const uint8_t *d, size_t len, int *has_cmap, int *has_fvar) {
    *has_cmap = *has_fvar = 0;
    if (len < 12) return OUT_OTHER;
    uint32_t ver = be32(d);
    if (ver != 0x00010000u && ver != 0x74727565u /* 'true' */ && ver != 0x4F54544Fu /* 'OTTO' */) return OUT_OTHER;
    uint32_t nt = be16(d + 4);
    if (12 + 16 * (size_t)nt > len) return OUT_OTHER;
    int glyf = 0, cff = 0;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = d + 12 + 16 * i;
        if (!memcmp(e, "glyf", 4)) glyf = 1;
        else if (!memcmp(e, "CFF ", 4) || !memcmp(e, "CFF2", 4)) cff = 1;
        else if (!memcmp(e, "cmap", 4)) *has_cmap = 1;
        else if (!memcmp(e, "fvar", 4)) *has_fvar = 1;
    }
    return glyf ? OUT_TRUETYPE : cff ? OUT_CFF : OUT_OTHER;
}

static int ends_with(const char *s, const char *suf) {
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && !strcasecmp(s + n - m, suf);
}

// Code points a font must map to stand in for a language ("needs script coverage"): kana + kanji for Standard (Japanese),
// simplified / traditional Chinese, Hangul. Standard also needs Latin letters and a digit: a CJK-only font such as
// DroidSansFallback has kana and kanji but no Latin, and the game crashes looking its Latin glyphs up (found in a port).
// The typed fonts need Latin and '?' too: the console's Chinese and Korean fonts map ASCII, and a game may ask every font
// it loaded for '?' (its missing-glyph stand-in) and use the answer unchecked (a port crashed on DroidSansFallbackFull,
// which maps no ASCII but the space, given as the zh-cn / zh-tw font).
static const uint32_t COVER_JA[] = {0x3042, 0x30A2, 0x795E, 0x65E5, 0x41, 0x61, 0x30, 0};   // a, A (kana), god, sun (kanji), A, a, 0
static const uint32_t COVER_CN[] = {0x4EEC, 0x6C49, 0x4E2D, 0x41, 0x61, 0x30, 0x3F, 0};   // simplified: 'men', 'han', 'zhong'; A a 0 ?
static const uint32_t COVER_TW[] = {0x5011, 0x6F22, 0x4E2D, 0x41, 0x61, 0x30, 0x3F, 0};   // traditional
static const uint32_t COVER_KO[] = {0xD55C, 0xAE00, 0xC774, 0x41, 0x61, 0x30, 0x3F, 0};   // Hangul

// One line per source that is rejected (reason included), so a broken dump or a Latin-only OS font is never silent.
static void skip_log(SyshostInstance *inst, const char *path, const char *why) {
    syshost__log(inst, SYSHOST_LOG_INFO, "[pl] skip %s: %s", path, why);
}

// Reads path through the back end into out (decoded, one sfnt). need_tt: accept only TrueType with a cmap and no fvar
// (the OS sources and the embedded font); otherwise any sfnt (the player's own file). cover (0-terminated code points,
// may be NULL): the font must map them all. 1 = usable; 0 = rejected, with a [pl] skip line (a missing file too).
static int load_path(SyshostInstance *inst, const SyshostBackFontSource *fs, const char *path, int32_t face, const char *ps, int need_tt,
                     const uint32_t *cover, uint32_t source, Found *out) {
    uint8_t *d = NULL;
    uint64_t n64 = 0;
    const char *why = NULL;
    if (fs->read_file(fs->ctx, path, &d, &n64) != 0 || !d) { skip_log(inst, path, "missing file"); return 0; }
    size_t len = (size_t)n64;
    if (ends_with(path, ".bfttf")) {
        len = bfttf_decode(d, len, &why);
        if (!len) { skip_log(inst, path, why ? why : "decode failure"); free(d); return 0; }
    } else if (len >= 16 && !memcmp(d, "ttcf", 4)) {
        uint32_t nfaces = be32(d + 8), pick = 0;
        if (face >= 0) pick = (uint32_t)face;
        else if (ps && ps[0]) {
            pick = nfaces;
            for (uint32_t i = 0; i < nfaces && i < 64 && 12 + 4 * (size_t)(i + 1) <= len; i++)
                if (face_has_ps(d, len, be32(d + 12 + 4 * i), ps)) { pick = i; break; }
        }
        size_t l2 = 0;
        uint8_t *f = ttc_face(d, len, pick, &l2);
        free(d);
        if (!f) { skip_log(inst, path, "decode failure (collection face)"); return 0; }
        d = f;
        len = l2;
    }
    int cmap, fvar;
    uint32_t ol = sfnt_info(d, len, &cmap, &fvar);
    if (ol == OUT_OTHER) why = "not an sfnt font (decode failure)";
    else if (need_tt && ol != OUT_TRUETYPE) why = "CFF outlines, TrueType needed";
    else if (need_tt && !cmap) why = "no cmap";
    else if (need_tt && fvar) why = "variable font";
    else if (cover && !sfnt_covers(d, len, cover)) why = "no coverage (Standard needs kana/kanji and Latin letters; Chinese / Korean need Hanzi / Hangul, Latin and '?')";
    else if (strlen(path) >= sizeof out->path) why = "path too long";
    if (why) {
        skip_log(inst, path, why);
        free(d);
        return 0;
    }
    out->data = d;
    out->len = len;
    out->outlines = ol;
    out->source = source;
    snprintf(out->path, sizeof out->path, "%s", path);
    return 1;
}

// the embedded font is a plain buffer, not a file: the same checks without the read
static int load_bundled(const SyshostBackFontSource *fs, Found *out) {
    if (!fs->bundled || fs->bundled_size < 12 || fs->bundled_size > (256u << 20)) return 0;
    size_t len = (size_t)fs->bundled_size;
    int cmap, fvar;
    uint32_t ol = sfnt_info(fs->bundled, len, &cmap, &fvar);
    if (ol != OUT_TRUETYPE || !cmap || fvar) return 0;
    uint8_t *d = (uint8_t *)malloc(len + 16);
    if (!d) return 0;
    memcpy(d, fs->bundled, len);
    memset(d + len, 0, 16);
    out->data = d;
    out->len = len;
    out->outlines = ol;
    out->source = SYSHOST_BACK_FONT_SRC_BUNDLED;
    snprintf(out->path, sizeof out->path, "embedded M PLUS 1p Regular");
    return 1;
}

static const char *const std_dump[] = {"nintendo_udsg-r_std_003.bfttf", "nintendo_udsg-r_std_003.ttf", "nintendo_udsgr_std_003.ttf",
                                       "nintendo_udsgr_std_003.bfttf", NULL};
static const char *const ext_dump[] = {"nintendo_ext_003.bfttf", "nintendo_ext_003.ttf", NULL};
// the typed fonts of the console dump (same folder, the console file names)
static const char *const cn_dump[] = {"nintendo_udsg-r_org_zh-cn_003.bfttf", "nintendo_udsg-r_org_zh-cn_003.ttf", NULL};
static const char *const cnx_dump[] = {"nintendo_udsg-r_ext_zh-cn_003.bfttf", "nintendo_udsg-r_ext_zh-cn_003.ttf", NULL};
static const char *const tw_dump[] = {"nintendo_udjxh-db_zh-tw_003.bfttf", "nintendo_udjxh-db_zh-tw_003.ttf", NULL};
static const char *const ko_dump[] = {"nintendo_udsg-r_ko_003.bfttf", "nintendo_udsg-r_ko_003.ttf", NULL};

typedef struct { const char *lang; const char *const *dump; const uint32_t *cover; } TypeInfo;
static const TypeInfo types[6] = {
    {"ja", std_dump, COVER_JA},   // Standard: Japanese coverage required of OS fonts
    {"zh-cn", cn_dump, COVER_CN},    // Chinese simplified
    {"zh-cn", cnx_dump, COVER_CN},   // Chinese simplified, extension
    {"zh-tw", tw_dump, COVER_TW},    // Chinese traditional
    {"ko", ko_dump, COVER_KO},       // Korean
    {NULL, ext_dump, NULL},  // NintendoExt
};

// The file of `slot` in the player's font list "<slot>:<file>,..." (slots std, cn, tw, ko, ext; an entry without one of
// those slot words is std, so a bare file or a Windows "C:\..." path is the Standard font). The first entry of a slot wins.
static const char *const font_slots[] = {"std", "cn", "tw", "ko", "ext"};
static int font_list_file(const char *list, const char *slot, char *out, size_t n) {
    for (const char *e = list; e && *e;) {
        const char *end = strchr(e, ',');
        size_t len = end ? (size_t)(end - e) : strlen(e);
        const char *c = (const char *)memchr(e, ':', len), *s = "std", *f = e;
        for (size_t k = 0; c && k < sizeof font_slots / sizeof *font_slots; k++)
            if ((size_t)(c - e) == strlen(font_slots[k]) && !strncmp(e, font_slots[k], (size_t)(c - e))) s = font_slots[k], f = c + 1;
        size_t fl = (size_t)(e + len - f);
        if (!strcmp(s, slot) && fl && fl < n) {
            memcpy(out, f, fl), out[fl] = 0;
            return 1;
        }
        e = end ? end + 1 : NULL;
    }
    return 0;
}

// the override file of a type (any sfnt, no outline check: the player asked for it)
static int env_file(SyshostInstance *inst, const SyshostBackFontSource *fs, uint32_t type, Found *out) {
    static const char *const slot_of[6] = {"std", "cn", "cn", "tw", "ko", "ext"};
    char p[1024];
    return font_list_file(syshost__setting(inst, "NXGLUE_FONT"), slot_of[type < 6 ? type : 5], p, sizeof p) &&
           load_path(inst, fs, p, 0, NULL, 0, NULL, SYSHOST_BACK_FONT_SRC_ENV, out);
}

// The OS candidates of `lang`, in order, until one is a usable font that covers the type's script (`cover`). Duplicates
// (same path and face) are skipped.
static int try_os(SyshostInstance *inst, const SyshostBackFontSource *fs, const char *lang, const char *dir, const uint32_t *cover, Found *out) {
    if (!fs->query) return 0;
    SyshostBackFontCandidate *c = (SyshostBackFontCandidate *)calloc(PL_MAX_CAND, sizeof *c);
    if (!c) return 0;
    int n = fs->query(fs->ctx, lang, dir, c, PL_MAX_CAND), ok = 0;
    for (int i = 0; i < n && !ok; i++) {
        int dup = 0;
        for (int j = 0; j < i && !dup; j++) dup = c[j].face_index == c[i].face_index && !strcmp(c[j].path, c[i].path);
        c[i].path[sizeof c[i].path - 1] = 0;
        c[i].ps_name[sizeof c[i].ps_name - 1] = 0;
        if (!dup) ok = load_path(inst, fs, c[i].path, c[i].face_index, c[i].ps_name, 1, cover,
                                 c[i].source == SYSHOST_BACK_FONT_SRC_USER ? SYSHOST_BACK_FONT_SRC_USER : SYSHOST_BACK_FONT_SRC_SYSTEM, out);
    }
    free(c);
    return ok;
}

// mode: 0 auto, 1 bundled only, 2 system (no env, no dump)
static int resolve(SyshostInstance *inst, uint32_t type, int mode, int typed_only, Found *out) {
    const SyshostBackFontSource *fs = inst->back.fonts;
    const TypeInfo *t = &types[type];
    const char *dir = syshost__setting(inst, "NXGLUE_FONT_DIR");
    if (!dir || !*dir) dir = "fonts";
    if (mode == 0) {
        if (env_file(inst, fs, type, out)) return 1;
        int missing = 0, names = 0;
        for (const char *const *nm = t->dump; nm && *nm; nm++) {
            char p[1100];
            uint8_t *probe = NULL;
            uint64_t pn = 0;
            names++;
            if (snprintf(p, sizeof p, "%s/%s", dir, *nm) >= (int)sizeof p) continue;
            if (fs->read_file(fs->ctx, p, &probe, &pn) != 0 || !probe) { missing++; continue; }   // absent: one summary line below
            free(probe);
            if (load_path(inst, fs, p, 0, NULL, 0, NULL, SYSHOST_BACK_FONT_SRC_DUMP, out)) return 1;
        }
        if (names && missing == names) skip_log(inst, dir, "no console dump file (missing file)");
    }
    // OS: the type's language first; for Standard, then the general sans query too, but only fonts that cover the script
    if (mode != 1 && t->lang && try_os(inst, fs, t->lang, type == 0 ? dir : NULL, t->cover, out)) return 1;
    if (mode != 1 && type == 0 && try_os(inst, fs, "", dir, t->cover, out)) return 1;
    if (typed_only) return 0;
    return load_bundled(fs, out);
}

static const char *source_name(uint32_t s) {
    switch (s) {
    case SYSHOST_BACK_FONT_SRC_ENV: return "environment";
    case SYSHOST_BACK_FONT_SRC_DUMP: return "console dump";
    case SYSHOST_BACK_FONT_SRC_USER: return "user fonts";
    case SYSHOST_BACK_FONT_SRC_SYSTEM: return "system font";
    case SYSHOST_BACK_FONT_SRC_BUNDLED: return "bundled M+ 1p";
    case SYSHOST_BACK_FONT_SRC_BUTTONS: return "sys-host button prompts";
    default: return "?";
    }
}

static int publish(SyshostInstance *inst, uint32_t type, Found *f) {
    uint64_t ga = 0;
    void *p = inst->host.guest_alloc(inst->host.ctx, (uint64_t)f->len + 16, 16, &ga);
    if (!p || !ga) { free(f->data); return SYSHOST_E_NO_MEMORY; }
    memcpy(p, f->data, f->len);
    memset((uint8_t *)p + f->len, 0, 16);
    inst->pl[type].addr = ga;
    inst->pl[type].size = f->len;
    syshost__log(inst, SYSHOST_LOG_INFO, "[pl] font source: %s: %s (%llu bytes, %s outlines) [type %u]", source_name(f->source), f->path,
                 (unsigned long long)f->len, f->outlines == OUT_TRUETYPE ? "TrueType" : "CFF", type);
    free(f->data);
    return SYSHOST_OK;
}

// ---- button prompts (r13, CONTRACTS 4.11): the bank font and its cmap rewrite
// The bank (assets/buttons/syshost_buttons.ttf, tools/art/mkbuttonfont.py) has a format-4 cmap with one segment per
// private-use code U+E000..E0FF, the glyph picked by idDelta, and a private 'NXBG' table (version 1, big-endian):
//   'NXBG' u16 version, families, host buttons, keys, controls; u32 idDelta offset from the cmap table's start
//   u16 gid[family][host button][style 2]; keys x (u16 usage, gid outline, gid filled); u16 none outline, none filled,
//   first hex ring; 256 x (u8 control or 0xFF, u8 style); u8 default host button per control.
// A selection rewrites the idDelta of the codes that name a control; nothing else in the file changes.
enum { BANK_NINTENDO = 0, BANK_XBOX, BANK_PLAYSTATION, BANK_POSITIONAL, BANK_KEYBOARD };   // NXBG family order, then keys
static const char *const k_bank_name[] = {"nintendo", "xbox", "playstation", "positional", "keyboard"};
enum { ROW_AUTO = 0, ROW_NINTENDO, ROW_XBOX, ROW_PLAYSTATION, ROW_KEYBOARD, ROW_POSITIONAL, ROW_CONSOLE };   // menu.c k_btn

typedef struct {
    const uint8_t *nx;
    size_t nxlen;
    uint8_t *delta;                      // 256 idDelta values (+ the 0xFFFF segment), in place
    uint32_t nfam, nhost, nkeys, nctl;
    size_t o_gid, o_keys, o_misc, o_slots, o_def;
} Bank;
static const uint8_t *table_of(const uint8_t *d, size_t len, const char *tag, size_t *n) {
    if (len < 12) return NULL;
    uint32_t nt = rd16(d + 4);
    if (12 + 16 * (size_t)nt > len) return NULL;
    for (uint32_t i = 0; i < nt; i++) {
        const uint8_t *e = d + 12 + 16 * (size_t)i;
        if (memcmp(e, tag, 4)) continue;
        size_t off = rd32(e + 8), sz = rd32(e + 12);
        if (off > len || sz > len - off) return NULL;
        *n = sz;
        return d + off;
    }
    return NULL;
}
// 1 = a bank this code understands (font writable: `d` is the copy to rewrite)
static int bank_open(uint8_t *d, size_t len, Bank *b) {
    size_t nn = 0, cn = 0;
    const uint8_t *nx = table_of(d, len, "NXBG", &nn);
    uint8_t *cm = (uint8_t *)table_of(d, len, "cmap", &cn);
    if (!nx || !cm || nn < 18 || memcmp(nx, "NXBG", 4) || rd16(nx + 4) != 1) return 0;
    memset(b, 0, sizeof *b);
    b->nx = nx, b->nxlen = nn;
    b->nfam = rd16(nx + 6), b->nhost = rd16(nx + 8), b->nkeys = rd16(nx + 10), b->nctl = rd16(nx + 12);
    size_t da = rd32(nx + 14);
    if (b->nfam < 4 || b->nhost < SYSHOST_BTN_POS_COUNT || b->nctl > SYSHOST_BTN_CONTROLS) return 0;
    b->o_gid = 18, b->o_keys = b->o_gid + 4 * (size_t)b->nfam * b->nhost, b->o_misc = b->o_keys + 6 * (size_t)b->nkeys;
    b->o_slots = b->o_misc + 6, b->o_def = b->o_slots + 512;
    if (b->o_def + b->nctl > nn) return 0;
    // the cmap: format 4 at offset 12, 257 segments, segment i = code 0xE000 + i
    if (cn < 12 + 16 || rd16(cm + 12) != 4) return 0;
    const uint8_t *sub = cm + 12;
    uint32_t seg = rd16(sub + 6) / 2;
    if (seg != 257 || 16 + 8 * (size_t)seg > cn - 12 || da != 12 + 16 + 4 * (size_t)seg) return 0;
    for (uint32_t i = 0; i < 256; i++)
        if (rd16(sub + 14 + 2 * i) != 0xE000 + i || rd16(sub + 16 + 2 * seg + 2 * i) != 0xE000 + i) return 0;
    b->delta = cm + da;
    return 1;
}
static uint32_t bank_pad_gid(const Bank *b, uint32_t fam, int pos, uint32_t style) {
    if (pos < 0 || (uint32_t)pos >= b->nhost) return rd16(b->nx + b->o_misc + 2 * style);   // the "?" mark
    return rd16(b->nx + b->o_gid + 4 * ((size_t)fam * b->nhost + (uint32_t)pos) + 2 * style);
}
static uint32_t bank_key_gid(const Bank *b, int usage, uint32_t style) {
    for (uint32_t k = 0; usage > 0 && k < b->nkeys; k++) {
        const uint8_t *e = b->nx + b->o_keys + 6 * (size_t)k;
        if ((int)rd16(e) == usage) return rd16(e + 2 + 2 * style);
    }
    return rd16(b->nx + b->o_misc + 2 * style);
}
// set = BANK_*; facts NULL = the console's own positions (the NXBG default binding), no keys
static void bank_apply(Bank *b, uint32_t set, const SyshostButtonFacts *facts) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t ctl = b->nx[b->o_slots + 2 * i], style = b->nx[b->o_slots + 2 * i + 1] ? 1 : 0;
        if (ctl == 0xFF || ctl >= b->nctl) continue;   // a code we have not mapped keeps its hex ring
        uint32_t g;
        if (set == BANK_KEYBOARD) g = bank_key_gid(b, facts ? facts->key[ctl] : 0, style);
        else g = bank_pad_gid(b, set, facts ? facts->pad[ctl] : (int)b->nx[b->o_def + ctl], style);
        uint32_t d = (g - (0xE000 + i)) & 0xFFFF;
        b->delta[2 * i] = (uint8_t)(d >> 8), b->delta[2 * i + 1] = (uint8_t)d;
    }
}
// The set (BANK_*) for the row value and the facts; *why says what decided (for the log).
static uint32_t pick_set(int row, const SyshostButtonFacts *f, const char **why) {
    switch (row) {
    case ROW_NINTENDO: *why = "forced"; return BANK_NINTENDO;
    case ROW_XBOX: *why = "forced"; return BANK_XBOX;
    case ROW_PLAYSTATION: *why = "forced"; return BANK_PLAYSTATION;
    case ROW_KEYBOARD: *why = "forced"; return BANK_KEYBOARD;
    case ROW_POSITIONAL: *why = "forced"; return BANK_POSITIONAL;
    default: break;
    }
    if (!f || f->device == SYSHOST_BTN_DEV_NONE) { *why = "auto, no device facts"; return BANK_NINTENDO; }
    if (f->device == SYSHOST_BTN_DEV_KEYBOARD) { *why = "auto, keyboard"; return BANK_KEYBOARD; }
    switch (f->family) {
    case SYSHOST_BTN_FAM_NINTENDO: *why = "auto, Nintendo pad"; return BANK_NINTENDO;
    case SYSHOST_BTN_FAM_XBOX: *why = "auto, Xbox pad"; return BANK_XBOX;
    case SYSHOST_BTN_FAM_STEAM: *why = "auto, Steam pad"; return BANK_XBOX;
    case SYSHOST_BTN_FAM_PLAYSTATION: *why = "auto, PlayStation pad"; return BANK_PLAYSTATION;
    default: break;   // generic or built-in: positions, unless a device fact names the letters
    }
    switch (f->letters) {
    case SYSHOST_BTN_FAM_NINTENDO: *why = "auto, device fact: Nintendo letters"; return BANK_NINTENDO;
    case SYSHOST_BTN_FAM_XBOX: *why = "auto, device fact: Xbox letters"; return BANK_XBOX;
    case SYSHOST_BTN_FAM_PLAYSTATION: *why = "auto, device fact: PlayStation shapes"; return BANK_PLAYSTATION;
    default: break;
    }
    *why = f->family == SYSHOST_BTN_FAM_BUILTIN ? "auto, built-in pad" : "auto, unknown pad";
    return BANK_POSITIONAL;
}
static int row_value(SyshostInstance *inst) {
    int32_t v = 0;
    return syshost_menu_get(inst, "button_prompts", &v, NULL, 0, NULL) == SYSHOST_OK ? (int)v : ROW_AUTO;
}
// (btn.lock held) rewrite the bank's cmap in `d` for the current row value and facts; logs a new outcome once
static void buttons_apply(SyshostInstance *inst, uint8_t *d, size_t len) {
    Bank b;
    if (!bank_open(d, len, &b)) {
        syshost__log(inst, SYSHOST_LOG_WARN, "[pl] button prompts: the bank font has no usable NXBG / cmap; left as built");
        return;
    }
    const SyshostButtonFacts *f = inst->btn.have ? &inst->btn.facts : NULL;
    const char *why = "";
    uint32_t set = pick_set(row_value(inst), f, &why);
    bank_apply(&b, set, f);
    char used[sizeof inst->btn.used];
    snprintf(used, sizeof used, "%s (%s)", k_bank_name[set], why);
    if (strcmp(used, inst->btn.used)) {
        snprintf(inst->btn.used, sizeof inst->btn.used, "%s", used);
        syshost__log(inst, SYSHOST_LOG_INFO, "[pl] button prompts: %s, binding %s", used,
                     !f ? "the console's positions" : set == BANK_KEYBOARD ? "keyboard" : "pad");
    }
}
int syshost__pl_dump_has_ext(SyshostInstance *inst) {
    pthread_mutex_lock(&inst->btn.lock);
    int st = inst->btn.dump_ext;
    pthread_mutex_unlock(&inst->btn.lock);
    if (st) return st == 1;
    const SyshostBackFontSource *fs = inst->back.fonts;
    const char *dir = syshost__setting(inst, "NXGLUE_FONT_DIR");
    if (!dir || !*dir) dir = "fonts";
    int has = 0;
    for (const char *const *nm = ext_dump; fs && *nm && !has; nm++) {
        char p[1100];
        uint8_t *probe = NULL;
        uint64_t pn = 0;
        if (snprintf(p, sizeof p, "%s/%s", dir, *nm) >= (int)sizeof p) continue;
        if (fs->read_file(fs->ctx, p, &probe, &pn) == 0 && probe) has = pn >= 20, free(probe);
    }
    pthread_mutex_lock(&inst->btn.lock);
    inst->btn.dump_ext = has ? 1 : 2;
    pthread_mutex_unlock(&inst->btn.lock);
    return has;
}
// Type 5. E_NOT_FOUND = no font of ours (the caller falls back to Standard, as before r13).
static int ensure_buttons(SyshostInstance *inst, int mode) {
    const SyshostBackFontSource *fs = inst->back.fonts;
    Found f;
    memset(&f, 0, sizeof f);
    if (mode == 0 && env_file(inst, fs, 5, &f)) return publish(inst, 5, &f);   // the player's own file wins
    if (mode == 0 && row_value(inst) == ROW_CONSOLE) {
        if (resolve(inst, 5, 0, 1, &f) && f.source == SYSHOST_BACK_FONT_SRC_DUMP) return publish(inst, 5, &f);
        if (f.data) free(f.data), memset(&f, 0, sizeof f);
        syshost__log(inst, SYSHOST_LOG_INFO, "[pl] button prompts: Console font chosen, but the dump has no Ext font: ours (auto)");
    }
    if (!fs->buttons || fs->buttons_size < 12 || fs->buttons_size > (16u << 20)) return SYSHOST_E_NOT_FOUND;
    size_t len = (size_t)fs->buttons_size;
    uint8_t *d = (uint8_t *)malloc(len + 16);
    if (!d) return SYSHOST_E_NO_MEMORY;
    memcpy(d, fs->buttons, len);
    memset(d + len, 0, 16);
    pthread_mutex_lock(&inst->btn.lock);
    buttons_apply(inst, d, len);
    f.data = d, f.len = len, f.outlines = OUT_TRUETYPE, f.source = SYSHOST_BACK_FONT_SRC_BUTTONS;
    snprintf(f.path, sizeof f.path, "embedded syshost_buttons.ttf");
    int rc = publish(inst, 5, &f);
    inst->btn.ours = rc == SYSHOST_OK;
    pthread_mutex_unlock(&inst->btn.lock);
    return rc;
}
// a later change (facts or the row): rewrite the guest copy in place
void syshost__pl_buttons_refresh(SyshostInstance *inst) {
    pthread_mutex_lock(&inst->btn.lock);
    if (inst->btn.ours && inst->pl[5].addr && inst->host.g2h) {
        uint8_t *d = (uint8_t *)inst->host.g2h(inst->host.ctx, inst->pl[5].addr, inst->pl[5].size, 1);
        if (d) buttons_apply(inst, d, (size_t)inst->pl[5].size);
    }
    pthread_mutex_unlock(&inst->btn.lock);
}
int syshost_pl_buttons(SyshostInstance *inst, const SyshostButtonFacts *facts) {
    if (!inst || (facts && facts->size < sizeof(SyshostButtonFacts))) return SYSHOST_E_INVALID;
    pthread_mutex_lock(&inst->btn.lock);
    inst->btn.have = facts != NULL;
    if (facts) memcpy(&inst->btn.facts, facts, sizeof inst->btn.facts), inst->btn.facts.size = sizeof inst->btn.facts;
    pthread_mutex_unlock(&inst->btn.lock);
    syshost__pl_buttons_refresh(inst);
    return SYSHOST_OK;
}
void syshost__pl_init(SyshostInstance *inst) { pthread_mutex_init(&inst->btn.lock, NULL); }
void syshost__pl_destroy(SyshostInstance *inst) { pthread_mutex_destroy(&inst->btn.lock); }

static int ensure(SyshostInstance *inst, uint32_t type) {
    if (inst->pl[type].done) return inst->pl[type].addr ? SYSHOST_OK : SYSHOST_E_NOT_FOUND;
    inst->pl[type].done = 1;
    const char *m = syshost__setting(inst, "NXGLUE_FONT_SOURCE");
    int mode = m && !strcmp(m, "bundled") ? 1 : m && !strcmp(m, "system") ? 2 : 0;
    Found f;
    memset(&f, 0, sizeof f);
    if (!inst->back.fonts) goto none;
    if (type == 5) {
        int rc = ensure_buttons(inst, mode);
        if (rc != SYSHOST_E_NOT_FOUND) return rc;
    }
    if (resolve(inst, type, mode, type != 0, &f)) {
        if (type != 0 && ensure(inst, 0) == SYSHOST_OK && inst->pl[0].size == f.len) {   // the OS's answer for zh-cn is often the same file as Standard
            const void *std = inst->host.g2h(inst->host.ctx, inst->pl[0].addr, inst->pl[0].size, 0);
            if (std && !memcmp(std, f.data, f.len)) {
                free(f.data);
                inst->pl[type].addr = inst->pl[0].addr, inst->pl[type].size = inst->pl[0].size, inst->pl[type].shared = 1;
                syshost__log(inst, SYSHOST_LOG_INFO, "[pl] type %u: the same font as Standard", type);
                return SYSHOST_OK;
            }
        }
        return publish(inst, type, &f);
    }
    if (type != 0) {   // no font of its own: the Standard one (same guest copy)
        int rc = ensure(inst, 0);
        if (rc != SYSHOST_OK) return rc;
        inst->pl[type].addr = inst->pl[0].addr, inst->pl[type].size = inst->pl[0].size, inst->pl[type].shared = 1;
        syshost__log(inst, SYSHOST_LOG_INFO, "[pl] type %u: no font of its own, using the Standard one", type);
        return SYSHOST_OK;
    }
none:
    syshost__log(inst, SYSHOST_LOG_ERROR, "[pl] no usable font: no environment file, dump, user or OS TrueType font, and the embedded font is missing or invalid");
    return SYSHOST_E_NOT_FOUND;
}

int syshost_pl_font(SyshostInstance *inst, uint32_t type, uint64_t *guest_addr, uint64_t *size) {
    if (!inst || !guest_addr || !size || type > 5) return SYSHOST_E_INVALID;
    if (!inst->pl[type].requested) {   // every type the game asks for, once (a typed request may resolve Standard first)
        inst->pl[type].requested = 1;
        syshost__log(inst, SYSHOST_LOG_INFO, "[pl] game requests shared font type %u (%s)", type,
                     type == 0 ? "Standard" : type == 1 ? "Chinese simplified" : type == 2 ? "Chinese simplified ext." : type == 3 ? "Chinese traditional" : type == 4 ? "Korean" : "NintendoExt");
    }
    int rc = ensure(inst, type);
    if (rc != SYSHOST_OK) return rc;
    *guest_addr = inst->pl[type].addr;
    *size = inst->pl[type].size;
    return SYSHOST_OK;
}

// instance teardown: give the guest copies back (a typed slot that shares Standard's copy frees nothing)
void syshost__pl_release(SyshostInstance *inst) {
    for (int i = 0; i < 6; i++)
        if (inst->pl[i].addr && !inst->pl[i].shared && inst->host.guest_free) inst->host.guest_free(inst->host.ctx, inst->pl[i].addr);
    memset(inst->pl, 0, sizeof inst->pl);
    inst->btn.ours = 0;
}
// reset: the guest heap is gone, so the copies are too; the next request looks the font up again
void syshost__pl_reset(SyshostInstance *inst) {
    pthread_mutex_lock(&inst->btn.lock);
    memset(inst->pl, 0, sizeof inst->pl);
    inst->btn.ours = 0;
    pthread_mutex_unlock(&inst->btn.lock);
}
