// src/front/identity.c: the game's identity (CONTRACTS 6.3, SYSHOST_ABI 13): official title, publisher, display
// version and icon from the control data in the player's own dump, read at run time. Nothing derived from it is
// shipped or committed, and the log names the language and the icon size, never the title. SPDX-License-Identifier: MIT
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "internal.h"

// control data (control.nacp, 0x4000 bytes): 16 title entries of 0x300 bytes from 0 (name 0x200, publisher 0x100,
// UTF-8, NUL-padded), in the order of Ryujinx's TitleLanguage (MIT); DisplayVersion 0x10 bytes at 0x3060. The icon of
// entry i is icon_<name i>.dat next to it (a JPEG).
#define NACP_MIN 0x3070
static const char *const k_entry[16] = {
    "AmericanEnglish", "BritishEnglish", "Japanese", "French", "German", "LatinAmericanSpanish", "Spanish", "Italian",
    "Dutch", "CanadianFrench", "Portuguese", "Russian", "Korean", "TraditionalChinese", "SimplifiedChinese",
    "BrazilianPortuguese"};
// the Language row choice of each entry (menu.c k_lang: 1 ja 2 en-US 3 es 4 fr 5 de 6 it 7 nl 8 ru 9 ko 10 zh-CN
// 11 zh-TW); 0 = no row choice (Portuguese)
static const uint8_t k_entry_choice[16] = {2, 2, 1, 4, 5, 3, 3, 6, 7, 4, 0, 8, 9, 11, 10, 0};
static const char *const k_choice_code[12] = {"", "ja", "en-US", "es", "fr", "de", "it", "nl", "ru", "ko", "zh-CN", "zh-TW"};

// The entries to try for a Language row choice, best first (the region picks between the two English, Spanish
// and French entries: an American region prefers the American one). -1 ends a list.
static void prefer(uint32_t choice, int american, int out[3]) {
    out[0] = out[1] = out[2] = -1;
    switch (choice) {
    case 1: out[0] = 2; break;
    case 2: out[0] = american ? 0 : 1, out[1] = american ? 1 : 0; break;
    case 3: out[0] = american ? 5 : 6, out[1] = american ? 6 : 5; break;
    case 4: out[0] = american ? 9 : 3, out[1] = american ? 3 : 9; break;
    case 5: out[0] = 4; break;
    case 6: out[0] = 7; break;
    case 7: out[0] = 8; break;
    case 8: out[0] = 11; break;
    case 9: out[0] = 12; break;
    case 10: out[0] = 14; break;
    case 11: out[0] = 13; break;
    default: break;
    }
}

static void copy_text(char *dst, size_t cap, const unsigned char *src, size_t n) {   // NUL-padded field -> C string
    size_t k = 0;
    for (; k < n && k + 1 < cap && src[k]; k++) dst[k] = (char)(src[k] < 0x20 || src[k] == 0x7F ? ' ' : src[k]);
    dst[k] = 0;
}

static unsigned char *read_file(const char *path, size_t max, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char *b = NULL;
    struct stat st;
    if (fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && (size_t)st.st_size <= max &&
        (b = malloc((size_t)st.st_size)) && fread(b, 1, (size_t)st.st_size, f) == (size_t)st.st_size) {
        *n = (size_t)st.st_size;
    } else {
        free(b);
        b = NULL;
    }
    fclose(f);
    return b;
}

static int icon_of(const char *dir, int entry, char *out, size_t cap) {   // 1: <dir>/icon_<entry>.dat is a file
    struct stat st;
    int k = snprintf(out, cap, "%s/icon_%s.dat", dir, k_entry[entry]);
    if (k > 0 && (size_t)k < cap && stat(out, &st) == 0 && S_ISREG(st.st_mode)) return 1;
    out[0] = 0;
    return 0;
}

int syshost_game_identity_dir(SyshostInstance *inst, const char *control_dir, uint32_t language, SyshostGameIdentity *out) {
    if (!control_dir || !*control_dir || !out || out->size < sizeof(SyshostGameIdentity) || language > 11) return SYSHOST_E_INVALID;
    char path[1100];
    if ((size_t)snprintf(path, sizeof path, "%s/control.nacp", control_dir) >= sizeof path) return SYSHOST_E_INVALID;
    size_t n = 0;
    unsigned char *b = read_file(path, 0x10000, &n);
    if (!b) return SYSHOST_E_NOT_FOUND;
    if (n < NACP_MIN) { free(b); return SYSHOST_E_NOT_FOUND; }
    // the locales first (the instance's language may follow the game's own languages)
    int american = 1;
    if (inst) {
        SyshostGameLocales loc = {.size = sizeof loc};
        if (syshost_game_locales_nacp(b, n, &loc) == SYSHOST_OK) syshost_system_game(inst, &loc);
        if (!language) {
            SyshostSystem s = {.size = sizeof s};
            if (syshost_system(inst, &s) == SYSHOST_OK) {
                for (uint32_t k = 1; k < 12; k++) if (!strcmp(s.language, k_choice_code[k])) language = k;
                american = s.region == 1;   // (SetRegion 1 = USA)
            }
        }
    }
    int order[3];
    prefer(language ? language : 2, american, order);
    int pick = -1;
    for (int i = 0; i < 3 && pick < 0 && order[i] >= 0; i++) if (b[order[i] * 0x300]) pick = order[i];
    if (pick < 0 && b[0]) pick = 0;                                     // American English
    for (int i = 0; i < 16 && pick < 0; i++) if (b[i * 0x300]) pick = i; // the first entry with a title
    if (pick < 0) { free(b); return SYSHOST_E_NOT_FOUND; }
    SyshostGameIdentity o;
    memset(&o, 0, sizeof o);
    o.size = sizeof o;
    o.language = k_entry_choice[pick];
    o.source = "control data";
    copy_text(o.title, sizeof o.title, b + pick * 0x300, 0x200);
    copy_text(o.publisher, sizeof o.publisher, b + pick * 0x300 + 0x200, 0x100);
    copy_text(o.display_version, sizeof o.display_version, b + 0x3060, 0x10);
    // the icon: the picked entry's, else American English's, else the first present
    if (!icon_of(control_dir, pick, o.icon_path, sizeof o.icon_path) && !icon_of(control_dir, 0, o.icon_path, sizeof o.icon_path))
        for (int i = 1; i < 16 && !icon_of(control_dir, i, o.icon_path, sizeof o.icon_path); i++) {}
    free(b);
    memcpy(out, &o, sizeof o);
    return SYSHOST_OK;
}

int syshost_system_game_identity(SyshostInstance *inst, const SyshostGameIdentity *id) {
    if (!inst || (id && id->size < sizeof(SyshostGameIdentity))) return SYSHOST_E_INVALID;
    unsigned char *rgba = NULL;
    int w = 0, h = 0;
    if (id && id->icon_path[0]) {
        size_t n = 0;
        unsigned char *j = read_file(id->icon_path, (size_t)8 << 20, &n);
        if (j) rgba = syshost__jpeg_decode(j, n, &w, &h);
        free(j);
        if (!rgba) syshost__log(inst, SYSHOST_LOG_WARN, "[syshost] game identity: the icon does not decode as a JPEG; no icon");
    }
    pthread_mutex_lock(&inst->menu.lock);
    free(inst->ident.rgba);
    inst->ident.rgba = rgba;
    inst->ident.w = rgba ? w : 0;
    inst->ident.h = rgba ? h : 0;
    inst->ident.have = id != NULL;
    if (id) memcpy(&inst->ident.id, id, sizeof inst->ident.id);
    else memset(&inst->ident.id, 0, sizeof inst->ident.id);
    pthread_mutex_unlock(&inst->menu.lock);
    if (id) syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] game identity: language %u, icon %dx%d (%s)", (unsigned)id->language, w, h,
                         id->source ? id->source : "?");
    else syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] game identity: none");
    return SYSHOST_OK;
}

static int stem_ok(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > 64 || s[0] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return 0;
    }
    return 1;
}

static int write_title(const char *tmp, const char *title) {
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    int ok = fputs(title, f) >= 0 && fputc('\n', f) != EOF;
    if (fclose(f) != 0) ok = 0;
    return ok;
}

int syshost_game_identity_export(SyshostInstance *inst, const char *out_dir, const char *stem) {
    if (!inst || !out_dir || !*out_dir || !stem_ok(stem)) return SYSHOST_E_INVALID;
    struct stat st;
    if (stat(out_dir, &st) != 0 || !S_ISDIR(st.st_mode)) return SYSHOST_E_INVALID;
    char title[sizeof inst->ident.id.title];
    unsigned char *rgba = NULL;
    int w = 0, h = 0;
    pthread_mutex_lock(&inst->menu.lock);
    int have = inst->ident.have;
    memcpy(title, inst->ident.id.title, sizeof title);
    if (have && inst->ident.rgba) {
        size_t sz = (size_t)inst->ident.w * (size_t)inst->ident.h * 4;
        if ((rgba = malloc(sz))) memcpy(rgba, inst->ident.rgba, sz), w = inst->ident.w, h = inst->ident.h;
    }
    pthread_mutex_unlock(&inst->menu.lock);
    if (!have) { free(rgba); return SYSHOST_E_NOT_FOUND; }
    char tmp[1200], dst[1200];
    int rc = SYSHOST_OK;
    if (rgba) {
        if ((size_t)snprintf(dst, sizeof dst, "%s/%s.png", out_dir, stem) >= sizeof dst ||
            (size_t)snprintf(tmp, sizeof tmp, "%s/.%s.png.part", out_dir, stem) >= sizeof tmp) rc = SYSHOST_E_INVALID;
        else if (!syshost__png_write(tmp, rgba, w, h) || rename(tmp, dst) != 0) { unlink(tmp); rc = SYSHOST_E_IO; }
    }
    free(rgba);
    if (rc == SYSHOST_OK) {
        if ((size_t)snprintf(dst, sizeof dst, "%s/%s.title", out_dir, stem) >= sizeof dst ||
            (size_t)snprintf(tmp, sizeof tmp, "%s/.%s.title.part", out_dir, stem) >= sizeof tmp) rc = SYSHOST_E_INVALID;
        else if (!write_title(tmp, title) || rename(tmp, dst) != 0) { unlink(tmp); rc = SYSHOST_E_IO; }
    }
    if (rc != SYSHOST_OK) syshost__log(inst, SYSHOST_LOG_WARN, "[syshost] game identity: export to %s failed (%s, errno %d)", out_dir,
                                       syshost_result_name(rc), errno);
    else syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] game identity: exported %s/%s.{%stitle}", out_dir, stem, w ? "png," : "");
    return rc;
}

void syshost__identity_destroy(SyshostInstance *inst) {
    free(inst->ident.rgba);
    inst->ident.rgba = NULL;
}
