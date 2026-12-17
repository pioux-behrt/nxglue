// src/back/font.c: the OS font source's common part: the file names we look for, the embedded fallback font, the
// source object. SPDX-License-Identifier: MIT
//
// Moved in M1 from the graphics library's util/font.c (names kept, the lookup split: this side finds files, the front
// end decides what is a usable font). Nothing here reads a font.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "font_os.h"

// ---- names. Hiragino Sans W4 in UTF-8, as the macOS file is named
#define HIRAGINO_W4 "\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAE\xE3\x83\x8E\xE8\xA7\x92\xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF W4.ttc"
static const SyshostFontName names_any[] = {   // not Noto Sans CJK: CFF outlines
    {"YuGothR.ttc", 0, NULL}, {"YuGothM.ttc", 0, NULL}, {HIRAGINO_W4, 0, "HiraginoSans-W4"},
    {"DejaVuSans.ttf", 0, NULL}, {"LiberationSans-Regular.ttf", 0, NULL}, {"NotoSans-Regular.ttf", 0, NULL},
    {"Roboto-Regular.ttf", 0, NULL}, {"Arial.ttf", 0, "ArialMT"}, {"SegoeUI.ttf", 0, NULL}, {"Helvetica.ttc", 0, "Helvetica"},
    {"FreeSans.ttf", 0, NULL}, {"OpenSans-Regular.ttf", 0, NULL}, {"Ubuntu-R.ttf", 0, NULL}, {"Tahoma.ttf", 0, NULL},
    {"Verdana.ttf", 0, NULL}, {NULL, 0, NULL}};
static const SyshostFontName names_ja[] = {
    {"YuGothR.ttc", 0, NULL}, {"YuGothM.ttc", 0, NULL}, {HIRAGINO_W4, 0, "HiraginoSans-W4"}, {"meiryo.ttc", 0, NULL},
    {"msgothic.ttc", 0, NULL}, {"NotoSansJP-Regular.ttf", 0, NULL}, {NULL, 0, NULL}};
static const SyshostFontName names_zh_cn[] = {
    {"msyh.ttc", 0, NULL}, {"msyh.ttf", 0, NULL}, {"simsun.ttc", 0, NULL}, {"PingFang.ttc", -1, "PingFangSC-Regular"},
    {"NotoSansSC-Regular.ttf", 0, NULL}, {"wqy-microhei.ttc", 0, NULL}, {"wqy-zenhei.ttc", 0, NULL},
    {"DroidSansFallbackFull.ttf", 0, NULL}, {"DroidSansFallback.ttf", 0, NULL}, {NULL, 0, NULL}};
static const SyshostFontName names_zh_tw[] = {
    {"msjh.ttc", 0, NULL}, {"msjh.ttf", 0, NULL}, {"mingliu.ttc", 0, NULL}, {"PingFang.ttc", -1, "PingFangTC-Regular"},
    {"NotoSansTC-Regular.ttf", 0, NULL}, {"wqy-microhei.ttc", 0, NULL}, {"DroidSansFallbackFull.ttf", 0, NULL},
    {NULL, 0, NULL}};
static const SyshostFontName names_ko[] = {
    {"malgun.ttf", 0, NULL}, {"gulim.ttc", 0, NULL}, {"AppleSDGothicNeo.ttc", -1, "AppleSDGothicNeo-Regular"},
    {"NanumGothic.ttf", 0, NULL}, {"NotoSansKR-Regular.ttf", 0, NULL}, {NULL, 0, NULL}};
static const SyshostFontName names_none[] = {{NULL, 0, NULL}};

const SyshostFontName *syshost__back_font_names(const char *lang) {
    if (!lang || !lang[0]) return names_any;
    if (!strcmp(lang, "ja")) return names_ja;
    if (!strcmp(lang, "zh-cn")) return names_zh_cn;
    if (!strcmp(lang, "zh-tw")) return names_zh_tw;
    if (!strcmp(lang, "ko")) return names_ko;
    return names_none;
}

// ---- the embedded font (build/gen/font_bundled.c, made from third_party/fonts/MPLUS1p-Regular.ttf by tools/bin2c)
extern const unsigned char syshost_font_mplus1p[];
extern const unsigned long syshost_font_mplus1p_size;
const uint8_t *syshost__back_font_bundled(uint64_t *size) {
    if (size) *size = syshost_font_mplus1p_size;
    return syshost_font_mplus1p;
}

// the button-prompt bank (build/gen/font_buttons.c, from assets/buttons/syshost_buttons.ttf by tools/bin2c)
extern const unsigned char syshost_font_buttons[];
extern const unsigned long syshost_font_buttons_size;
const uint8_t *syshost__back_font_buttons(uint64_t *size) {
    if (size) *size = syshost_font_buttons_size;
    return syshost_font_buttons;
}

// ---- the OS source object
static int os_query(void *ctx, const char *lang, const char *extra_dir, SyshostBackFontCandidate *out, int max) {
    return syshost__back_font_os_query((const SyshostBackFontOs *)ctx, lang, extra_dir, out, max);
}
static int os_read(void *ctx, const char *path, uint8_t **data, uint64_t *size) {
    (void)ctx;
    return syshost__back_font_os_read(path, data, size);
}
void syshost__back_font_os_init(SyshostBackFontOs *o, const SyshostBackFontOsConfig *cfg) {
    memset(o, 0, sizeof *o);
    if (cfg) o->cfg = *cfg;
    o->src.ctx = o;
    o->src.query = os_query;
    o->src.read_file = os_read;
    o->src.bundled = syshost__back_font_bundled(&o->src.bundled_size);
    o->src.buttons = syshost__back_font_buttons(&o->src.buttons_size);
}
