// gfx-host: the Microsoft C runtime calls the FidelityFX SDK v1.1.4 sources use outside their _WIN32 blocks (wcscpy_s,
// strcpy_s, wcstombs_s, _countof), for Linux builds; force-included into the SDK's objects only (Makefile FSR3_*). Plain
// truncating copies (the SDK's names are ASCII). Not part of the SDK. SPDX-License-Identifier: MIT
#pragma once
#ifdef __cplusplus
#include <bit>                          // (std::popcount: ffx_util.h)
#include <FidelityFX/host/ffx_util.h>   // (FFX_UNUSED: ffx_message.cpp gets it from windows.h-era includes)
#include <cmath>                        // (log2: ffx_vk.cpp)
#include <cstdio>
#include <codecvt>
#include <locale>
#include <string>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#define sprintf_s snprintf   // (same arguments: buffer, size, format, ...)
#ifndef _countof
#define _countof(a) (sizeof(a) / sizeof((a)[0]))
#endif
inline int wcscpy_s(wchar_t *d, size_t n, const wchar_t *s) {
    if (!d || !n) return 22;
    size_t i = 0;
    for (; s && s[i] && i + 1 < n; i++) d[i] = s[i];
    d[i] = 0;
    return 0;
}
template <size_t N> inline int wcscpy_s(wchar_t (&d)[N], const wchar_t *s) { return wcscpy_s(d, N, s); }
inline int strcpy_s(char *d, size_t n, const char *s) {
    if (!d || !n) return 22;
    size_t i = 0;
    for (; s && s[i] && i + 1 < n; i++) d[i] = s[i];
    d[i] = 0;
    return 0;
}
template <size_t N> inline int strcpy_s(char (&d)[N], const char *s) { return strcpy_s(d, N, s); }
inline int wcstombs_s(size_t *ret, char *d, size_t dn, const wchar_t *s, size_t count) {
    size_t i = 0;
    if (d && dn) {
        for (; s && s[i] && i + 1 < dn && i < count; i++) d[i] = s[i] < 128 ? (char)s[i] : '?';
        d[i] = 0;
    }
    if (ret) *ret = i + 1;
    return 0;
}
#endif
