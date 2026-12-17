// src/back/font_mac.c: macOS: CoreText's answer for a font by PostScript name, found with dlopen (no link dependency).
// SPDX-License-Identifier: MIT
//
// UNVERIFIED on a real Mac in M1: compile-checked only (tools/cross_check.sh). Self-contained on purpose: it declares
// the few CoreFoundation / CoreText calls itself so the file needs no framework headers.
#if defined(__APPLE__)
#include <stddef.h>
#include <stdint.h>
#include "font_os.h"

extern void *dlopen(const char *path, int mode);
extern void *dlsym(void *handle, const char *name);

typedef const void *Ref;
typedef struct {
    Ref (*StringCreate)(Ref alloc, const char *c, uint32_t enc);
    void (*Release)(Ref);
    int (*UrlPath)(Ref url, int resolve, uint8_t *buf, long max);
    int (*StringGet)(Ref s, char *buf, long max, uint32_t enc);
    Ref (*FontCreate)(Ref name, double size, const void *matrix);
    Ref (*FontPsName)(Ref font);
    Ref (*FontAttr)(Ref font, Ref attr);
    Ref attr_url;
} Ct;

static int load_ct(Ct *c) {
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", 2 /* RTLD_NOW */);
    void *ct = dlopen("/System/Library/Frameworks/CoreText.framework/CoreText", 2);
    if (!cf || !ct) return 0;
    *(void **)&c->StringCreate = dlsym(cf, "CFStringCreateWithCString");
    *(void **)&c->Release = dlsym(cf, "CFRelease");
    *(void **)&c->UrlPath = dlsym(cf, "CFURLGetFileSystemRepresentation");
    *(void **)&c->StringGet = dlsym(cf, "CFStringGetCString");
    *(void **)&c->FontCreate = dlsym(ct, "CTFontCreateWithName");
    *(void **)&c->FontPsName = dlsym(ct, "CTFontCopyPostScriptName");
    *(void **)&c->FontAttr = dlsym(ct, "CTFontCopyAttribute");
    Ref *url = (Ref *)dlsym(ct, "kCTFontURLAttribute");
    if (!c->StringCreate || !c->Release || !c->UrlPath || !c->StringGet || !c->FontCreate || !c->FontPsName || !c->FontAttr || !url) return 0;
    c->attr_url = *url;
    return 1;
}
static int same(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}
static size_t len(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

int syshost__back_font_coretext(const SyshostBackFontOs *o, const char *lang, SyshostBackFontCandidate *out, int max) {
    (void)o;
    Ct c;
    if (!load_ct(&c)) return 0;
    int n = 0;
    for (const SyshostFontName *nm = syshost__back_font_names(lang); nm->file && n < max; nm++) {
        if (!nm->ps) continue;
        Ref name = c.StringCreate(NULL, nm->ps, 0x08000100u /* UTF-8 */);
        if (!name) continue;
        Ref font = c.FontCreate(name, 12.0, NULL);   // an unknown name gives the default font: compare the PostScript name
        c.Release(name);
        if (!font) continue;
        char got[128];
        Ref psn = c.FontPsName(font);
        int ok = psn && c.StringGet(psn, got, sizeof got, 0x08000100u) && same(got, nm->ps);
        if (psn) c.Release(psn);
        Ref url = ok ? c.FontAttr(font, c.attr_url) : NULL;
        uint8_t path[1024];
        if (url && c.UrlPath(url, 1, path, sizeof path) && len((const char *)path) < sizeof out[n].path) {
            SyshostBackFontCandidate *k = &out[n++];
            for (size_t i = 0; i < sizeof *k; i++) ((char *)k)[i] = 0;
            k->source = SYSHOST_BACK_FONT_SRC_SYSTEM;
            k->face_index = -1;   // the face inside a collection is picked by PostScript name
            for (size_t i = 0; nm->ps[i] && i + 1 < sizeof k->ps_name; i++) k->ps_name[i] = nm->ps[i];
            for (size_t i = 0; path[i]; i++) k->path[i] = (char)path[i];
        }
        if (url) c.Release(url);
        c.Release(font);
    }
    return n;
}
#else
typedef int syshost_font_mac_empty_unit;
#endif
