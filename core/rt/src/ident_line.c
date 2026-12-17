// The run-ident line: one log line at the first boot that names what actually runs (owner 11-25, proposal
// multi/20261125-run-ident). It is read from the process itself, never from the port's word: the executable's and
// every mapped non-system library's resolved path and GNU build id, the "nxglue" ELF notes the libraries linked into
// the executable carry (one "<library>=<build id>" each), the port commit the link step wrote (the FDO package
// metadata note: {"nxglue_port":"<rev>"}), and the game code library's id. Bench and gate tools compare it with the
// arm they meant to run (a run without a matching line is UNVERIFIED).
// This file is the kernel-free part (NXGLUE_RT_ABI 7, CONTRACTS 14): a port without the core/rt kernel (an outside
// renderer's port) links only this object; src/ident.c is the kernel's wrapper. SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nxglue_ident.h"
#include "nxglue_rt.h"   // (NXGLUE_RT_VERSION_STRING only: this file uses no kernel state)

#if defined(__linux__)
#include <limits.h>
#include <link.h>
#include <unistd.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>   // (K32EnumProcessModules: kernel32 itself, no psapi.lib)
#endif

#define IDENT_CAP 4096
typedef struct { char b[IDENT_CAP]; size_t n; } Line;

static void put(Line *l, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(Line *l, const char *fmt, ...) {
    if (l->n >= sizeof l->b - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(l->b + l->n, sizeof l->b - l->n, fmt, ap);
    va_end(ap);
    if (w > 0) l->n += (size_t)w < sizeof l->b - l->n ? (size_t)w : sizeof l->b - l->n - 1;
}
// A value with no blanks (a path with a space keeps one token: %20).
static void put_word(Line *l, const char *s, size_t len) {
    for (size_t i = 0; i < len && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == ' ') put(l, "%%20");
        else if (c < 0x21 || c == 0x7f) put(l, "_");
        else put(l, "%c", c);
    }
}

#if defined(__linux__) || defined(_WIN32)
#define NOTE_GNU_BUILD_ID 3u
#define NOTE_FDO_PACKAGE 0xcafe1a7eu
#define NOTE_NXGLUE_ID 1u
// What the notes of one object say: its build id (hex), the port commit (the executable only), the library ids.
typedef struct { char bid[72]; char port[96]; Line *ids; } Scan;

static void copy_word(char *dst, size_t cap, const char *s, size_t len) {
    size_t o = 0;
    for (size_t i = 0; i < len && s[i] && o + 1 < cap; i++) dst[o++] = (s[i] > 0x20 && s[i] != 0x7f) ? s[i] : '_';
    dst[o] = 0;
}
static void note(Scan *sc, const char *name, uint32_t type, const unsigned char *desc, uint32_t dsz) {
    if (type == NOTE_GNU_BUILD_ID && !strcmp(name, "GNU")) {
        size_t o = 0;
        for (uint32_t i = 0; i < dsz && o + 3 <= sizeof sc->bid; i++) o += (size_t)snprintf(sc->bid + o, sizeof sc->bid - o, "%02x", desc[i]);
    } else if (type == NOTE_NXGLUE_ID && !strcmp(name, "nxglue") && dsz && sc->ids) {
        put(sc->ids, " ");
        put_word(sc->ids, (const char *)desc, dsz);
    } else if (type == NOTE_FDO_PACKAGE && !strcmp(name, "FDO") && dsz) {   // {"nxglue_port":"<rev>"} (tools/sdk/nxglue-sdk.mk)
        static const char key[] = "\"nxglue_port\":\"";
        char j[512];
        size_t n = dsz < sizeof j - 1 ? dsz : sizeof j - 1;
        memcpy(j, desc, n), j[n] = 0;
        const char *v = strstr(j, key);
        if (!v) return;
        v += sizeof key - 1;
        const char *q = strchr(v, '"');
        copy_word(sc->port, sizeof sc->port, v, q ? (size_t)(q - v) : strlen(v));
    }
}
// Every note in [p, end) (ELF note layout, entries aligned to al); stops at the first that does not parse.
static void walk_notes(Scan *sc, const unsigned char *p, const unsigned char *end, size_t al) {
    while (p + 12 <= end) {
        uint32_t nsz, dsz, type;
        memcpy(&nsz, p, 4), memcpy(&dsz, p + 4, 4), memcpy(&type, p + 8, 4);
        if (nsz > (size_t)(end - p) - 12) break;
        const unsigned char *name = p + 12, *desc = name + ((nsz + al - 1) & ~(al - 1));
        if (desc > end || dsz > (size_t)(end - desc) || (nsz && name[nsz - 1])) break;
        note(sc, nsz ? (const char *)name : "", type, desc, dsz);
        p = desc + ((dsz + al - 1) & ~(al - 1));
    }
}
#endif

#if defined(__linux__)
typedef struct { Line *l; bool exe_done; int nobj; } Walk;
// Every note of the object's PT_NOTE segments.
static void scan(const struct dl_phdr_info *info, Scan *sc) {
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_NOTE) continue;
        const unsigned char *p = (const unsigned char *)(info->dlpi_addr + ph->p_vaddr), *end = p + ph->p_memsz;
        walk_notes(sc, p, end, ph->p_align == 8 ? 8 : 4);
    }
}
static bool system_path(const char *p) {
    return !strncmp(p, "/usr/", 5) || !strncmp(p, "/lib/", 5) || !strncmp(p, "/lib64/", 7) || !strncmp(p, "/lib32/", 7);
}
static int each(struct dl_phdr_info *info, size_t size, void *u) {
    (void)size;
    Walk *w = u;
    const char *nm = info->dlpi_name;
    if (!w->exe_done) {   // (the first object is the executable)
        w->exe_done = true;
        Line ids = {.n = 0};
        Scan sc = {.ids = &ids};
        scan(info, &sc);
        char exe[PATH_MAX];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        exe[n > 0 ? n : 0] = 0;
        put(w->l, " port=%s%s exe=", sc.port[0] ? sc.port : "-", ids.b);
        put_word(w->l, n > 0 ? exe : "-", n > 0 ? (size_t)n : 1);
        put(w->l, " exe_bid=%s", sc.bid[0] ? sc.bid : "-");
        return 0;
    }
    if (!nm || !*nm || !strncmp(nm, "linux-vdso", 10) || !strncmp(nm, "linux-gate", 10)) return 0;
    char rp[PATH_MAX];
    const char *p = realpath(nm, rp) ? rp : nm;
    if (system_path(p) || ++w->nobj > 16) return 0;
    Scan sc = {.ids = NULL};
    scan(info, &sc);
    put(w->l, " lib=");
    put_word(w->l, p, strlen(p));
    put(w->l, "#%s", sc.bid[0] ? sc.bid : "-");
    return 0;
}

#elif defined(_WIN32)
// A loaded PE image (plan W3): the build id is the CodeView record's signature in the debug directory (the link's
// --build-id writes it: "RSDS", 16 bytes, age, pdb name); exe_bid / lib=...# give those 16 bytes in file order, hex.
// The "nxglue" / FDO notes sit in the .note.* sections the libraries' objects carry (lld keeps them in the image; a
// name longer than 8 bytes shows only as "/<n>" in the loaded headers, so every such section is tried: the note
// walk stops at the first entry that does not parse, and only exact note names count).
static void scan_pe(const unsigned char *base, Scan *sc) {
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    const IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    const IMAGE_DEBUG_DIRECTORY *dbg = (const IMAGE_DEBUG_DIRECTORY *)(base + dd->VirtualAddress);
    for (size_t i = 0; dd->VirtualAddress && i < dd->Size / sizeof *dbg && !sc->bid[0]; i++) {
        if (dbg[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || !dbg[i].AddressOfRawData || dbg[i].SizeOfData < 24) continue;
        const unsigned char *cv = base + dbg[i].AddressOfRawData;
        if (memcmp(cv, "RSDS", 4)) continue;
        for (int k = 0; k < 16; k++) snprintf(sc->bid + 2 * k, sizeof sc->bid - 2 * (size_t)k, "%02x", cv[4 + k]);
    }
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (s->Name[0] != '/' && memcmp(s->Name, ".note", 5)) continue;
        const unsigned char *p = base + s->VirtualAddress;
        walk_notes(sc, p, p + s->Misc.VirtualSize, 4);
    }
}
// A module's path as UTF-8 (n: its length; 0 if none).
static size_t module_path(HMODULE m, char *out, size_t cap) {
    wchar_t w[4096];
    DWORD n = GetModuleFileNameW(m, w, sizeof w / sizeof w[0]);
    if (!n || n >= sizeof w / sizeof w[0]) return 0;
    int u = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, out, (int)cap - 1, NULL, NULL);
    if (u <= 0) return 0;
    out[u] = 0;
    return (size_t)u;
}
static void walk_pe(Line *l) {
    HMODULE exe = GetModuleHandleW(NULL);
    Line ids = {.n = 0};
    Scan sc = {.ids = &ids};
    scan_pe((const unsigned char *)exe, &sc);
    static char p[3 * 4096];
    size_t n = module_path(exe, p, sizeof p);
    put(l, " port=%s%s exe=", sc.port[0] ? sc.port : "-", ids.b);
    put_word(l, n ? p : "-", n ? n : 1);
    put(l, " exe_bid=%s", sc.bid[0] ? sc.bid : "-");
    // the other modules, without the OS's own (under the Windows folder); at most 16
    wchar_t win[MAX_PATH];
    UINT wl = GetSystemWindowsDirectoryW(win, MAX_PATH);
    if (wl && wl < MAX_PATH - 1 && win[wl - 1] != L'\\') win[wl++] = L'\\', win[wl] = 0;
    HMODULE mods[256];
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    int nobj = 0;
    for (DWORD i = 0; i < need / sizeof mods[0] && i < 256; i++) {
        if (mods[i] == exe) continue;
        wchar_t w[4096];
        DWORD k = GetModuleFileNameW(mods[i], w, sizeof w / sizeof w[0]);
        if (!k || (wl && wl < MAX_PATH && !_wcsnicmp(w, win, wl))) continue;
        if (++nobj > 16 || !(n = module_path(mods[i], p, sizeof p))) continue;
        Scan ls = {.ids = NULL};
        scan_pe((const unsigned char *)mods[i], &ls);
        put(l, " lib=");
        put_word(l, p, n);
        put(l, "#%s", ls.bid[0] ? ls.bid : "-");
    }
}
#endif


size_t nxrt_ident_format(char *buf, size_t cap, uint64_t title_id, const char *gamelib_id) {
    static Line l;   // (4 KB: not on the caller's stack)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    if (!buf || !cap) return 0;
    pthread_mutex_lock(&mu);
    l.n = 0;
    put(&l, "[run-ident] v1 rt=%s title=%016llx gamelib=", NXGLUE_RT_VERSION_STRING, (unsigned long long)title_id);
    put_word(&l, gamelib_id && *gamelib_id ? gamelib_id : "-", gamelib_id && *gamelib_id ? strlen(gamelib_id) : 1);
#if defined(__linux__)
    Walk w = {&l, false, 0};
    dl_iterate_phdr(each, &w);
#elif defined(_WIN32)
    walk_pe(&l);
#else
    put(&l, " port=- exe=- exe_bid=-");   // (macOS: the line names the ids the runtime knows)
#endif
    put(&l, "\n");
    if (l.n >= sizeof l.b - 1) l.b[sizeof l.b - 2] = '\n';
    size_t n = l.n < cap - 1 ? l.n : cap - 1;
    memcpy(buf, l.b, n), buf[n] = 0;
    if (n && buf[n - 1] != '\n') buf[n - 1] = '\n';   // (cut short: still one line)
    pthread_mutex_unlock(&mu);
    return n;
}

int nxrt_ident_line(uint64_t title_id, const char *gamelib_id, NxglueIdentLogFn log, void *ctx) {
    static atomic_flag done = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&done)) return 0;
    static char line[NXGLUE_IDENT_LINE_MAX];
    nxrt_ident_format(line, sizeof line, title_id, gamelib_id);
    if (log) log(ctx, line);
    else fputs(line, stderr);
    return 1;
}
