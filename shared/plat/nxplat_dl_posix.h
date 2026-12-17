// shared/plat/nxplat_dl_posix.h: nxplat_dl.h on Linux, Android, macOS. SPDX-License-Identifier: MIT
#pragma once
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(RTLD_NOLOAD)
#define NXPLAT__NOLOAD RTLD_NOLOAD
#else
#define NXPLAT__NOLOAD 0
#endif
NXPLAT_FN void *nxplat_dl_open(const char *path, unsigned flags) {
    return dlopen(path, RTLD_NOW | (flags & NXPLAT_DL_LOCAL ? RTLD_LOCAL : 0) | (flags & NXPLAT_DL_NOLOAD ? NXPLAT__NOLOAD : 0));
}
NXPLAT_FN void *nxplat_dl_self(void) { return dlopen(NULL, RTLD_NOW); }
NXPLAT_FN void *nxplat_dl_sym(void *h, const char *name) { return dlsym(h ? h : RTLD_DEFAULT, name); }
NXPLAT_FN void nxplat_dl_close(void *h) { if (h) dlclose(h); }
NXPLAT_FN const char *nxplat_dl_error(void) { const char *e = dlerror(); return e ? e : "unknown error"; }
NXPLAT_FN int nxplat_dl_addr(const void *pc, NxplatDlInfo *i) {
    Dl_info di = {0};
    i->module = NULL, i->base = 0, i->sym = NULL, i->sym_addr = 0;
    if (!dladdr(pc, &di)) return -1;
    i->module = di.dli_fname, i->base = (uintptr_t)di.dli_fbase, i->sym = di.dli_sname, i->sym_addr = (uintptr_t)di.dli_saddr;
    return 0;
}
NXPLAT_FN void nxplat_dl_role_name(const char *role, int major, char *buf, size_t n) {
#if NXPLAT_ANDROID
    (void)major;
    snprintf(buf, n, "lib%s.so", role);
#elif NXPLAT_MACOS
    if (major < 0) snprintf(buf, n, "lib%s.dylib", role);
    else snprintf(buf, n, "lib%s.%d.dylib", role, major);
#else
    if (major < 0) snprintf(buf, n, "lib%s.so", role);
    else snprintf(buf, n, "lib%s.so.%d", role, major);
#endif
}
NXPLAT_FN int nxplat_dl_search_path(char *out, size_t n) {
    out[0] = 0;
#if NXPLAT_LINUX && defined(RTLD_DI_SERINFO)
    void *self = dlopen(NULL, RTLD_NOW);
    if (!self) return -1;
    Dl_serinfo sz;
    if (dlinfo(self, RTLD_DI_SERINFOSIZE, &sz) == 0 && sz.dls_size > 0 && sz.dls_size < 65536) {
        Dl_serinfo *si = malloc(sz.dls_size);
        if (si) {
            if (dlinfo(self, RTLD_DI_SERINFOSIZE, si) == 0 && dlinfo(self, RTLD_DI_SERINFO, si) == 0)
                for (unsigned k = 0; k < si->dls_cnt; k++) {
                    size_t l = 0;
                    while (out[l]) l++;
                    if (l + 2 >= n) break;
                    snprintf(out + l, n - l, "%s%s", l ? ":" : "", si->dls_serpath[k].dls_name);
                }
            free(si);
        }
    }
    dlclose(self);
    return 0;
#else
    (void)n;
    return NXPLAT_ENOTSUP;
#endif
}
