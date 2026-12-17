// shared/plat/nxplat_dl_win.h: nxplat_dl.h on Windows. SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <stdio.h>
#include <psapi.h>
NXPLAT_FN void *nxplat_dl_open(const char *path, unsigned flags) {
    wchar_t w[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, MAX_PATH)) return NULL;
    if (flags & NXPLAT_DL_NOLOAD) return GetModuleHandleW(w);
    // (a full path: its own folder first for the DLLs it needs, then the default dirs; a bare name: the normal search)
    bool full = (w[0] && w[1] == L':') || w[0] == L'\\' || w[0] == L'/';
    return full ? LoadLibraryExW(w, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) : LoadLibraryW(w);
}
NXPLAT_FN void *nxplat_dl_self(void) { return GetModuleHandleW(NULL); }
// (h NULL: the executable, then every loaded module: Windows has no global symbol scope)
NXPLAT_FN void *nxplat_dl_sym(void *h, const char *name) {
    if (h) return (void *)(uintptr_t)GetProcAddress((HMODULE)h, name);
    HMODULE mods[512];
    DWORD need = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return NULL;
    for (DWORD k = 0; k < need / sizeof mods[0] && k < 512; k++) {
        FARPROC f = GetProcAddress(mods[k], name);
        if (f) return (void *)(uintptr_t)f;
    }
    return NULL;
}
NXPLAT_FN void nxplat_dl_close(void *h) { if (h && h != GetModuleHandleW(NULL)) FreeLibrary((HMODULE)h); }
NXPLAT_FN const char *nxplat_dl_error(void) {
    static __thread char b[64];
    snprintf(b, sizeof b, "Windows error %lu", GetLastError());
    return b;
}
NXPLAT_FN int nxplat_dl_addr(const void *pc, NxplatDlInfo *i) {
    static __thread char name[MAX_PATH];
    HMODULE m;
    i->module = NULL, i->base = 0, i->sym = NULL, i->sym_addr = 0;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)pc, &m))
        return -1;
    if (GetModuleFileNameA(m, name, sizeof name)) i->module = name;
    i->base = (uintptr_t)m;
    return 0;
}
NXPLAT_FN void nxplat_dl_role_name(const char *role, int major, char *buf, size_t n) {
    if (major < 0) snprintf(buf, n, "%s.dll", role);
    else snprintf(buf, n, "%s-%d.dll", role, major);
}
NXPLAT_FN int nxplat_dl_search_path(char *out, size_t n) { (void)n; out[0] = 0; return NXPLAT_ENOTSUP; }
