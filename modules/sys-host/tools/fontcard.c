// tools/fontcard.c: see fontcard.h. Sample text is ours (no game text). stb_truetype / stb_image_write: public domain
// (third_party/stb). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "fontcard.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

typedef struct { const char *id; const char *utf8; uint32_t r0, r1, r2, r3; int maxn; } SetDef;   // text, or up to two ranges

static const SetDef S_ASCII = {"ascii", NULL, 0x20, 0x7E, 0, 0, 0};
static const SetDef S_LATIN = {"latin", "ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏÑÒÓÔÕÖØÙÚÛÜÝßàáâãäåæçèéêëìíîïñòóôõöøùúûüýÿŒœ¡¿€£¥©®", 0, 0, 0, 0, 0};
static const SetDef S_HIRA = {"hiragana", NULL, 0x3041, 0x3093, 0, 0, 0};
static const SetDef S_KATA = {"katakana", NULL, 0x30A1, 0x30F6, 0, 0, 0};
// about 100 common kanji (JIS level 1 picks, chosen by us)
static const SetDef S_KANJI = {"kanji",
    "日一国会人年大十二本中長出三同時政事自行社見月分議後前民生連五発間対上部東者党地合市業内相方四定今回新場金員九入選立開手米力学問高代明実円関決子動京全目表戦経通外最言氏現理調体化田当八六約主題下首意法不来作性的要用制治度務強気小七成期公持野協取都和統以機平総加山思家話世受区領多県続進正安設保改数記院女初北午指権心界支第産結百派点教報済書府活原先共得解名交資予川向際査勝面委告軍文反元重近千考判認画海参売利組知案道信策集在件団別物側任引使求所次水半品昨論計死官増係感特情投示変打男基私各始島直両朝革価式確村提運終挙果西勢減台広容必応演電歳住争談能無再位置企真流格有疑口過局少放税検藤町常校料沢裁状工建語球営空職証土与急止送援供可役構木割聞身費付施切由説転食比難防補車優夫研収断井何南石足違消境神番規術護展態導鮮備宅害配副算視条幹独警宮究育席輸訪楽起万着乗店述残想線率病農州武声質念待試族象銀域助労例衛然早張映限親額監環験追審商葉義伝働形景落欧担好退準賞訴辺造英被株頭技低毎医復仕去姿味負閣韓渡失移差衆個門写評課末守若脳極種美岡影命含福蔵量望松非撃佐核観察整段横融型白深字答夜製票況音申様財港識注呼渉達",
    0, 0, 0, 0, 100};
static const SetDef S_HANGUL = {"hangul",
    "한글을사랑합니다안녕하세요감사같이있없는의에로서가나다라마바사아자차카타파하각국어대민문학교생활시간사람나라말씀좋은하늘바다", 0, 0, 0, 0, 0};
static const SetDef S_HANZI_SC = {"hanzi-sc",
    "们汉语这国说来个时会对学为门问间开关车书东马鸟鱼长电见听读写买卖钱银头万与发现实线经过还进动后总样乐爱气应边达义红绿药阳阴难欢迎请谢认识灯龙云风飞鸡", 0, 0, 0, 0, 0};
static const SetDef S_HANZI_TC = {"hanzi-tc",
    "們漢語這國說來個時會對學為門問間開關車書東馬鳥魚長電見聽讀寫買賣錢銀頭萬與發現實線經過還進動後總樣樂愛氣應邊達義紅綠藥陽陰難歡迎請謝認識燈龍雲風飛雞", 0, 0, 0, 0, 0};
static const SetDef S_PUNCT_JA = {"punct", "、。「」『』・ー〜…！？（）＋－＝％＊／ＡＢＣａｂｃ０１２３★☆♪○●◎□■△▽←↑→↓“”‘’–—•", 0, 0, 0, 0, 0};
static const SetDef S_PUNCT_CJK = {"punct", "、。，：；！？（）《》「」『』“”‘’—…·＋－％０１２３ＡＢＣａｂｃ", 0, 0, 0, 0, 0};
static const SetDef S_PUNCT_KO = {"punct", "、。，！？（）「」『』“”‘’—…·～＋－％０１２３ＡＢＣａｂｃ", 0, 0, 0, 0, 0};
// Nintendo button glyphs sit in the Private Use Area. Ranges from public homebrew notes, from memory (UNVERIFIED): which
// code points a given font really has is reported, never assumed.
static const SetDef S_PUA = {"button-pua", NULL, 0xE0A0, 0xE0AB, 0xE0E0, 0xE0F5, 0};

static int type_sets(int type, const SetDef **out) {
    int n = 0;
    out[n++] = &S_ASCII;
    switch (type) {
    case 0: out[n++] = &S_LATIN; out[n++] = &S_HIRA; out[n++] = &S_KATA; out[n++] = &S_KANJI; out[n++] = &S_PUNCT_JA; break;
    case 1: case 2: out[n++] = &S_HANZI_SC; out[n++] = &S_PUNCT_CJK; break;
    case 3: out[n++] = &S_HANZI_TC; out[n++] = &S_PUNCT_CJK; break;
    case 4: out[n++] = &S_HANGUL; out[n++] = &S_PUNCT_KO; break;
    case 5: out[n++] = &S_PUA; break;
    default: break;
    }
    return n;
}

static uint32_t utf8_next(const unsigned char **p) {
    const unsigned char *s = *p;
    uint32_t c = *s++;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (extra) c &= (0x3Fu >> extra);
    while (extra-- > 0 && (*s & 0xC0) == 0x80) c = c << 6 | (*s++ & 0x3F);
    *p = s;
    return c;
}

static int set_cps(const SetDef *d, uint32_t *out, int max) {
    int n = 0;
    if (d->maxn && d->maxn < max) max = d->maxn;
    if (d->utf8) {
        for (const unsigned char *p = (const unsigned char *)d->utf8; *p && n < max;) {
            uint32_t c = utf8_next(&p);
            int dup = 0;
            for (int i = 0; i < n && !dup; i++) dup = out[i] == c;
            if (!dup) out[n++] = c;
        }
        return n;
    }
    for (uint32_t c = d->r0; c <= d->r1 && n < max; c++) out[n++] = c;
    for (uint32_t c = d->r2; d->r2 && c <= d->r3 && n < max; c++) out[n++] = c;
    return n;
}

int fc_set_codepoints(int type, int idx, uint32_t *out, int max, const char **id) {
    const SetDef *s[FC_MAXSETS];
    int n = type >= 0 && type <= 5 ? type_sets(type, s) : 0;
    if (idx < 0 || idx >= n) return 0;
    if (id) *id = s[idx]->id;
    return set_cps(s[idx], out, max);
}

const char *fc_level_name(int l) { return l == 0 ? "PASS" : l == 1 ? "WARN" : "FAIL"; }

// ---- canvas
typedef struct { int w, h; unsigned char *px; } Canvas;
static void blend(Canvas *c, int x, int y, const unsigned char col[3], int a) {
    if (!c || x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    unsigned char *p = c->px + ((size_t)y * c->w + x) * 3;
    for (int i = 0; i < 3; i++) p[i] = (unsigned char)((p[i] * (255 - a) + col[i] * a) / 255);
}
static const unsigned char BLACK[3] = {20, 20, 20}, RED[3] = {220, 20, 20}, GREY[3] = {110, 110, 110}, GREEN[3] = {20, 130, 40}, AMBER[3] = {190, 120, 0};
static void rect(Canvas *c, int x0, int y0, int x1, int y1, const unsigned char col[3], int thick) {
    for (int t = 0; t < thick; t++)
        for (int x = x0; x <= x1; x++) blend(c, x, y0 + t, col, 255), blend(c, x, y1 - t, col, 255);
    for (int t = 0; t < thick; t++)
        for (int y = y0; y <= y1; y++) blend(c, x0 + t, y, col, 255), blend(c, x1 - t, y, col, 255);
}

// draw glyph `gi` with its origin at (x, base); returns nothing, advance is the caller's business
static void draw_glyph(Canvas *c, const stbtt_fontinfo *f, int gi, float sc, int x, int base, const unsigned char col[3]) {
    int x0, y0, x1, y1;
    stbtt_GetGlyphBitmapBox(f, gi, sc, sc, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return;
    unsigned char *bm = (unsigned char *)calloc((size_t)w, (size_t)h);
    if (!bm) return;
    stbtt_MakeGlyphBitmap(f, bm, w, h, w, sc, sc, gi);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) if (bm[j * w + i]) blend(c, x + x0 + i, base + y0 + j, col, bm[j * w + i]);
    free(bm);
}

// single-line ASCII text, no wrapping; glyphs the font lacks are skipped
static void text(Canvas *c, const stbtt_fontinfo *f, float px, int x, int base, const char *s, const unsigned char col[3]) {
    float sc = stbtt_ScaleForMappingEmToPixels(f, px), fx = (float)x;
    for (; *s; s++) {
        int gi = stbtt_FindGlyphIndex(f, (unsigned char)*s), adv = 0, lsb = 0;
        if (gi) draw_glyph(c, f, gi, sc, (int)fx, base, col);
        stbtt_GetGlyphHMetrics(f, gi, &adv, &lsb);
        fx += adv * sc;
    }
}

enum { CARD_W = 1280, PAD = 24, BODY_PX = 30 };

typedef struct { FcSetStat st; uint32_t cp[FC_MAXCP]; int n; } SetData;

static void tally(const stbtt_fontinfo *f, int upem, int asc, int desc, SetData *d) {
    FcSetStat *s = &d->st;
    s->req = d->n;
    for (int i = 0; i < d->n; i++) {
        int gi = stbtt_FindGlyphIndex(f, (int)d->cp[i]);
        if (!gi) { s->missing++; continue; }
        s->present++;
        int adv = 0, lsb = 0, x0, y0, x1, y1;
        stbtt_GetGlyphHMetrics(f, gi, &adv, &lsb);
        if (adv <= 0) s->zero_adv++;
        if (stbtt_GetGlyphBox(f, gi, &x0, &y0, &x1, &y1)) {
            if (x1 > adv + upem / 8 || x0 < -upem / 8) s->overlap++;
            if (y1 > asc || y0 < desc) s->clipped++;
        }
    }
}

static int pct_ok(const FcSetStat *s, int pct) { return s->present * 100 >= s->req * pct; }

static void judge(int type, int shared, FcResult *r) {
    const SetDef *defs[FC_MAXSETS];
    type_sets(type, defs);
    char why[320] = "";
    int lvl = 0;
#define NOTE(l, ...) do { char t_[160]; snprintf(t_, sizeof t_, __VA_ARGS__); if (strlen(why) + strlen(t_) + 3 < sizeof why) { if (*why) strcat(why, "; "); strcat(why, t_); } if ((l) > lvl) lvl = (l); } while (0)
    int zero = 0, over = 0, clip = 0, pres = 0;
    for (int i = 0; i < r->nsets; i++) {
        const FcSetStat *s = &r->set[i];
        if (!strcmp(s->id, "button-pua")) continue;   // button art may overhang by design
        zero += s->zero_adv, over += s->overlap, clip += s->clipped, pres += s->present;
    }
    if (r->asc <= r->desc) NOTE(2, "ascent %d <= descent %d", r->asc, r->desc);
    if (zero) NOTE(2, "%d zero-advance glyphs", zero);
    if (pres && over * 10 > pres) NOTE(2, "%d of %d glyphs overlap their advance", over, pres);
    // (WARN, never FAIL: the real console font itself has 17% of its glyphs outside its hhea band; the game does not clip by hhea)
    if (clip) NOTE(1, "%d of %d glyphs poke out of the hhea ascent/descent band (rows could clip)", clip, pres);
    for (int i = 0; i < r->nsets; i++) {
        const FcSetStat *s = &r->set[i];
        int need = 0;   // percent of the set that must be present
        if (!strcmp(s->id, "ascii") && type != 5) need = 100;
        else if (!strcmp(s->id, "hiragana") || !strcmp(s->id, "katakana") || !strcmp(s->id, "kanji") || !strcmp(s->id, "hanzi-sc") ||
                 !strcmp(s->id, "hanzi-tc") || !strcmp(s->id, "hangul")) need = 95;
        if (need && !pct_ok(s, need)) {
            // Latin in a Chinese / Korean font: text in that language mixes digits and Latin letters, so boxes show there, but the script is the point
            if (!strcmp(s->id, "ascii") && type >= 1 && type <= 4) NOTE(1, "ascii %d/%d present (digits and Latin letters would show boxes)", s->present, s->req);
            else NOTE(2, "%s %d/%d present (need %d%%)", s->id, s->present, s->req, need);
        }
        if (!strcmp(s->id, "latin") && !pct_ok(s, 90)) NOTE(1, "latin %d/%d present", s->present, s->req);
        if (!strcmp(s->id, "button-pua")) {
            if (shared) NOTE(1, "no buttons font of its own (Standard shared), %d/%d button code points", s->present, s->req);
            else if (s->present < 10) NOTE(2, "button-pua %d/%d present (need 10)", s->present, s->req);
        }
    }
#undef NOTE
    r->level = lvl;
    snprintf(r->verdict, sizeof r->verdict, "%s%s%s", fc_level_name(lvl), *why ? ": " : "", why);
}

int fc_card(const uint8_t *font, size_t len, int type, int shared, const char *hdr1, const char *hdr2, const uint8_t *hdrfont,
            size_t hdrlen, const char *png, FcResult *r) {
    memset(r, 0, sizeof *r);
    r->level = 2;
    if (type < 0 || type > 5 || !font || len < 16) { snprintf(r->verdict, sizeof r->verdict, "FAIL: no font bytes"); return -1; }
    stbtt_fontinfo f, hf;
    int off = stbtt_GetFontOffsetForIndex(font, 0);
    if (off < 0 || !stbtt_InitFont(&f, font, off)) { snprintf(r->verdict, sizeof r->verdict, "FAIL: not a usable sfnt (stb_truetype refused it)"); return -1; }
    r->loaded = 1;
    const stbtt_fontinfo *hfp = &f;
    if (hdrfont && hdrlen > 16) {
        int ho = stbtt_GetFontOffsetForIndex(hdrfont, 0);
        if (ho >= 0 && stbtt_InitFont(&hf, hdrfont, ho)) hfp = &hf;
    }
    stbtt_GetFontVMetrics(&f, &r->asc, &r->desc, &r->gap);
    {   // upem from head (unitsPerEm at +18): the scale of "1 em" in font units
        float sc1 = stbtt_ScaleForMappingEmToPixels(&f, 1000.0f);
        r->upem = sc1 > 0 ? (int)(1000.0f / sc1 + 0.5f) : 1000;
    }
    const SetDef *defs[FC_MAXSETS];
    int n = type_sets(type, defs);
    SetData *sd = (SetData *)calloc((size_t)n, sizeof *sd);
    if (!sd) return -1;
    r->nsets = n;
    for (int i = 0; i < n; i++) {
        sd[i].st.id = defs[i]->id;
        sd[i].n = set_cps(defs[i], sd[i].cp, FC_MAXCP);
        tally(&f, r->upem, r->asc, r->desc, &sd[i]);
        r->set[i] = sd[i].st;
    }
    judge(type, shared, r);
    if (!png) { free(sd); return 0; }

    // layout: two passes (count rows, then draw)
    float sc = stbtt_ScaleForMappingEmToPixels(&f, BODY_PX);
    int pitch = (int)ceilf((r->asc - r->desc + r->gap) * sc);
    if (pitch < BODY_PX) pitch = BODY_PX;   // (a font that reports a tiny line height still gets readable rows)
    Canvas c = {CARD_W, 0, NULL};
    for (int pass = 0; pass < 2; pass++) {
        int y = PAD;
        if (pass) { c.px = (unsigned char *)malloc((size_t)c.w * c.h * 3); if (!c.px) { free(sd); return -1; } memset(c.px, 255, (size_t)c.w * c.h * 3); }
        Canvas *cv = pass ? &c : NULL;
        y += 22; text(cv, hfp, 22, PAD, y, hdr1, BLACK);
        y += 22; text(cv, hfp, 16, PAD, y, hdr2, GREY);
        y += 24;
        {
            char line[400];
            snprintf(line, sizeof line, "asc %d desc %d gap %d upem %d  line pitch %d px at %d px", r->asc, r->desc, r->gap, r->upem, pitch, BODY_PX);
            text(cv, hfp, 14, PAD, y, line, GREY);
            y += 22;
            text(cv, hfp, 18, PAD, y, r->verdict, r->level == 0 ? GREEN : r->level == 1 ? AMBER : RED);
            y += 16;
        }
        for (int i = 0; i < n; i++) {
            char lab[120];
            const FcSetStat *s = &sd[i].st;
            snprintf(lab, sizeof lab, "%s: requested %d present %d missing %d  (zero-adv %d, overlap %d, clipped %d)", s->id, s->req, s->present, s->missing,
                     s->zero_adv, s->overlap, s->clipped);
            y += 22; text(cv, hfp, 14, PAD, y, lab, GREY);
            y += 6;
            int x = PAD, base = y + (int)(r->asc * sc) + 1;
            y += pitch;
            for (int k = 0; k < sd[i].n; k++) {
                int gi = stbtt_FindGlyphIndex(&f, (int)sd[i].cp[k]), adv = 0, lsb = 0;
                float aw;
                if (gi) { stbtt_GetGlyphHMetrics(&f, gi, &adv, &lsb); aw = adv * sc; }
                else aw = BODY_PX * 0.9f;
                if (x + (int)aw > CARD_W - PAD && x > PAD) { x = PAD; base += pitch; y += pitch; }
                if (gi) draw_glyph(cv, &f, gi, sc, x, base, BLACK);
                else {
                    if (cv) rect(cv, x + 2, base - (int)(BODY_PX * 0.75f), x + (int)aw - 4, base, RED, 2);
                    if (pass) r->red_boxes++;
                }
                x += (int)aw + (gi ? 0 : 0);
            }
            y += 4;
        }
        y += PAD;
        if (!pass) c.h = y;
    }
    free(sd);
    int ok = stbi_write_png(png, c.w, c.h, 3, c.px, c.w * 3);
    free(c.px);
    return ok ? 0 : -1;
}
