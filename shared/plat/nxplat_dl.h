// shared/plat/nxplat_dl.h: shared libraries (nxplat.h). SPDX-License-Identifier: MIT
#pragma once
#include "nxplat.h"
#if defined(__linux__) && !defined(_GNU_SOURCE)
#error "nxplat_dl.h: define _GNU_SOURCE before the file's first include"
#endif
enum { NXPLAT_DL_LOCAL = 1, NXPLAT_DL_NOLOAD = 2 };  // nxplat_dl_open flags (symbols global unless LOCAL; NOLOAD: only if loaded)
typedef struct {
    const char *module;     // the module's file path (NULL: unknown)
    uintptr_t base;         // where it is loaded
    const char *sym;        // the nearest exported symbol at or below the address (NULL: none)
    uintptr_t sym_addr;
} NxplatDlInfo;
NXPLAT_FN void *nxplat_dl_open(const char *path, unsigned flags);    // NULL on failure (nxplat_dl_error says why)
NXPLAT_FN void *nxplat_dl_self(void);                                // the executable itself
NXPLAT_FN void *nxplat_dl_sym(void *h, const char *name);            // h NULL: the process's global scope
NXPLAT_FN void nxplat_dl_close(void *h);
NXPLAT_FN const char *nxplat_dl_error(void);
NXPLAT_FN int nxplat_dl_addr(const void *pc, NxplatDlInfo *i);       // 0 found
// a library's file name by its role and major version: ("avcodec", 61) -> libavcodec.so.61 / avcodec-61.dll /
// libavcodec.so (Android packs one unversioned copy) / libavcodec.61.dylib. major < 0: unversioned.
NXPLAT_FN void nxplat_dl_role_name(const char *role, int major, char *buf, size_t n);
// the process's library search path, ':'-joined (glibc dlinfo); NXPLAT_ENOTSUP elsewhere
NXPLAT_FN int nxplat_dl_search_path(char *out, size_t n);
#if NXPLAT_WIN
#include "nxplat_dl_win.h"
#else
#include "nxplat_dl_posix.h"
#endif
