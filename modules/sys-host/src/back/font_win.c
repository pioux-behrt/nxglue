// src/back/font_win.c: Windows: the Fonts registry keys (per user, then per machine), TrueType entries only.
// SPDX-License-Identifier: MIT
//
// UNVERIFIED on a real Windows in M1 unless the test report says otherwise: compile-checked with clang
// --target=x86_64-pc-windows-msvc (tools/cross_check.sh). Self-contained: the Win32 calls are declared here, so the file
// needs no windows.h. The registry lists every installed font as  "<display name> (TrueType)" = "<file>", a bare file
// name under %WINDIR%\Fonts or a full path (fonts installed for one user). Files are opened with the wide API.
#if defined(_WIN32)
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "font_os.h"

#define W32 __declspec(dllimport) __stdcall
typedef void *handle_t;
extern int32_t W32 RegOpenKeyExW(void *key, const uint16_t *sub, uint32_t opt, uint32_t sam, void **out);
extern int32_t W32 RegEnumValueW(void *key, uint32_t idx, uint16_t *name, uint32_t *namelen, uint32_t *reserved, uint32_t *type,
                                 uint8_t *data, uint32_t *datalen);
extern int32_t W32 RegCloseKey(void *key);
extern uint32_t W32 GetWindowsDirectoryW(uint16_t *buf, uint32_t n);
extern int W32 WideCharToMultiByte(uint32_t cp, uint32_t flags, const uint16_t *w, int wn, char *m, int mn, const char *def, int *used);
extern int W32 MultiByteToWideChar(uint32_t cp, uint32_t flags, const char *m, int mn, uint16_t *w, int wn);
extern handle_t W32 CreateFileW(const uint16_t *name, uint32_t access, uint32_t share, void *sa, uint32_t disp, uint32_t flags, void *tmpl);
extern int W32 GetFileSizeEx(void *h, int64_t *size);
extern int W32 ReadFile(void *h, void *buf, uint32_t n, uint32_t *got, void *ov);
extern int W32 CloseHandle(void *h);

#define CP_UTF8_ 65001u
#define KEY_READ_ 0x20019u
#define FONT_MAX_BYTES (256ull << 20)

int syshost__back_font_os_read(const char *path, uint8_t **data, uint64_t *size) {
    uint16_t w[1024];
    if (MultiByteToWideChar(CP_UTF8_, 0, path, -1, w, 1024) <= 0) return -1;
    void *h = CreateFileW(w, 0x80000000u /* GENERIC_READ */, 1 /* FILE_SHARE_READ */, NULL, 3 /* OPEN_EXISTING */, 0x80 /* NORMAL */, NULL);
    if (h == (void *)(intptr_t)-1) return -1;
    int64_t n = 0;
    uint8_t *p = NULL;
    if (GetFileSizeEx(h, &n) && n > 0 && (uint64_t)n <= FONT_MAX_BYTES) {
        p = (uint8_t *)malloc((size_t)n + 16);
        uint32_t got = 0;
        if (p && (!ReadFile(h, p, (uint32_t)n, &got, NULL) || got != (uint32_t)n)) { free(p); p = NULL; }
        if (p) { memset(p + n, 0, 16); *data = p; *size = (uint64_t)n; }
    }
    CloseHandle(h);
    return p ? 0 : -1;
}

// ---- which registry entries are the regular face of a family we want
typedef struct { const char *prefix; } Family;
static const Family fam_any[] = {{"Yu Gothic"}, {"Segoe UI"}, {"Arial"}, {"Tahoma"}, {"Verdana"}, {"Calibri"}, {NULL}};
static const Family fam_ja[] = {{"Yu Gothic"}, {"Meiryo"}, {"MS Gothic"}, {NULL}};
static const Family fam_zh_cn[] = {{"Microsoft YaHei"}, {"SimSun"}, {"DengXian"}, {NULL}};
static const Family fam_zh_tw[] = {{"Microsoft JhengHei"}, {"PMingLiU"}, {"MingLiU"}, {NULL}};
static const Family fam_ko[] = {{"Malgun Gothic"}, {"Gulim"}, {"Batang"}, {NULL}};
static const Family fam_none[] = {{NULL}};
static int streq(const char *a, const char *b) { return strcmp(a, b) == 0; }
static const Family *families(const char *lang) {
    if (!lang || !lang[0]) return fam_any;
    if (streq(lang, "ja")) return fam_ja;
    if (streq(lang, "zh-cn")) return fam_zh_cn;
    if (streq(lang, "zh-tw")) return fam_zh_tw;
    if (streq(lang, "ko")) return fam_ko;
    return fam_none;
}
static int starts(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }
// 0 = not a regular face of fam; 2 = plain or Regular; 1 = Medium (usable, second best)
static int score(const char *name, const Family *fam) {
    size_t n = strlen(name);
    if (n < 10 || strcmp(name + n - 10, "(TrueType)") != 0) return 0;   // an "(OpenType)" entry is CFF or unknown
    if (!starts(name, fam->prefix)) return 0;
    const char *r = name + strlen(fam->prefix);
    while (*r == ' ') r++;
    if (*r == '(' || *r == '&') return 2;       // "Segoe UI (TrueType)", "Microsoft YaHei & Microsoft YaHei UI (TrueType)"
    if (starts(r, "Regular")) return 2;
    if (starts(r, "Medium")) return 1;
    return 0;                                    // Bold, Italic, Light, Black, Narrow, a different family ("Arial Black")
}

int syshost__back_font_os_query(const SyshostBackFontOs *o, const char *lang, const char *extra_dir,
                                SyshostBackFontCandidate *out, int max) {
    (void)extra_dir;                             // (the port's fonts/ folder is not searched by name on Windows)
    if (o->cfg.flags & SYSHOST_BACK_FONT_OS_NO_SYSTEM_QUERY) return 0;
    static const uint16_t sub[] = {'S','o','f','t','w','a','r','e','\\','M','i','c','r','o','s','o','f','t','\\','W','i','n','d','o','w','s',' ',
                                   'N','T','\\','C','u','r','r','e','n','t','V','e','r','s','i','o','n','\\','F','o','n','t','s',0};
    const Family *fam = families(lang);
    int nfam = 0;
    while (fam[nfam].prefix) nfam++;
    int n = 0;
    uint16_t windir[260];
    uint32_t wl = GetWindowsDirectoryW(windir, 260);
    for (int hive = 0; hive < 2 && n < max; hive++) {   // 0: this user (installed for one user), 1: the machine
        void *key = NULL;
        if (RegOpenKeyExW((void *)(uintptr_t)(hive ? 0x80000002u : 0x80000001u), sub, 0, KEY_READ_, &key) != 0 || !key) continue;
        char best[8][1024];
        int bscore[8] = {0};
        for (uint32_t i = 0; i < 4096; i++) {
            uint16_t wn[256], wd[520];
            uint32_t nl = 256, dl = sizeof wd, type = 0;
            int32_t rc = RegEnumValueW(key, i, wn, &nl, NULL, &type, (uint8_t *)wd, &dl);
            if (rc == 259 /* ERROR_NO_MORE_ITEMS */) break;
            if (rc != 0 || type != 1 /* REG_SZ */) continue;
            char name[512], file[1024];
            if (WideCharToMultiByte(CP_UTF8_, 0, wn, -1, name, sizeof name, NULL, NULL) <= 0) continue;
            wd[dl / 2 < 519 ? dl / 2 : 519] = 0;
            if (WideCharToMultiByte(CP_UTF8_, 0, wd, -1, file, sizeof file - 1, NULL, NULL) <= 0) continue;
            for (int f = 0; f < nfam && f < 8; f++) {
                int sc = score(name, &fam[f]);
                if (sc <= bscore[f]) continue;
                int absolute = file[0] == '\\' || (file[0] && file[1] == ':');
                if (absolute) { if (strlen(file) >= sizeof best[f]) continue; strcpy(best[f], file); }
                else {
                    char dir[300];
                    if (!wl || wl > 259 || WideCharToMultiByte(CP_UTF8_, 0, windir, -1, dir, sizeof dir, NULL, NULL) <= 0) continue;
                    if (strlen(dir) + strlen(file) + 8 >= sizeof best[f]) continue;
                    strcpy(best[f], dir), strcat(best[f], "\\Fonts\\"), strcat(best[f], file);
                }
                bscore[f] = sc;
                break;   // a value belongs to the first family that claims it
            }
        }
        RegCloseKey(key);
        for (int f = 0; f < nfam && f < 8 && n < max; f++)
            if (bscore[f]) {
                memset(&out[n], 0, sizeof out[n]);
                out[n].source = hive ? SYSHOST_BACK_FONT_SRC_SYSTEM : SYSHOST_BACK_FONT_SRC_USER;
                out[n].face_index = 0;               // the regular face leads these collections (Yu Gothic, YaHei, JhengHei, ...)
                strcpy(out[n].path, best[f]);
                n++;
            }
    }
    return n;
}
#else
typedef int syshost_font_win_empty_unit;
#endif
