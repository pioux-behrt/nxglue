// src/sdk/util.c: nn::util rows (family "util", tier L0: functions of their arguments and the bytes they point at,
// no state). The behaviour of each row (results, which bytes are written, edge cases) was observed on the user's own
// executable and is checked against the lifted SDK code by the mode-F harness (tools/sdkbind, SDKDIFF): a row must be
// byte-equal to the lifted function on every input, quirks included. SPDX-License-Identifier: MIT
#include <string.h>
#include "sdk_internal.h"

// nn::util::ReferSymbol(void const*): keeps a symbol referenced; does nothing.
static void util_refer_symbol(const NxSdkEnv *env, uint64_t sym) { (void)env; (void)sym; }

// ---- UTF-8 / UTF-16 (nn::util::CharacterEncodingResult: 0 success, 1 insufficient length, 2 invalid format)
enum { CE_OK = 0, CE_INSUFFICIENT = 1, CE_INVALID = 2 };

// The sequence length a lead byte announces: 1 (00-7F), 0 (80-BF, a continuation), 2 (C0-DF), 3 (E0-EF), 4 (F0-F7);
// F8-FF announce 5-8 and are invalid like a continuation.
static uint32_t u8_len(uint8_t b) { return b < 0x80 ? 1 : b < 0xC0 ? 0 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : b < 0xF8 ? 4 : 5 + ((b >= 0xFC) + (b >= 0xFE) + (b == 0xFF)); }
static int u8_cont(uint8_t b) { return u8_len(b) == 0; }   // 80-BF (a NUL is not a continuation: invalid, not "short")

static int sdk_byte(const NxSdkEnv *env, uint64_t a, uint8_t *out) {
    const uint8_t *p = sdk_g2h(env, a, 1, 0);
    if (!p) return 0;
    *out = *p;
    return 1;
}

// Decodes one sequence at s (len = u8_len(s[0]) in 1..4, the bytes already read). 0 = invalid.
static int u8_decode(const uint8_t *s, uint32_t len, uint32_t *cp) {
    uint32_t c = s[0];
    if (len == 1) { *cp = c; return 1; }
    for (uint32_t i = 1; i < len; i++) if (!u8_cont(s[i])) return 0;
    if (len == 2) {
        if (!(c & 0x1E)) return 0;   // C0 / C1: overlong
        *cp = (c & 0x1F) << 6 | (s[1] & 0x3F);
        return 1;
    }
    if (len == 3) {
        c = (c & 0x0F) << 12 | (uint32_t)(s[1] & 0x3F) << 6 | (s[2] & 0x3F);
        if (!(c & 0xF800) || (c & 0xF800) == 0xD800) return 0;   // overlong, or a surrogate
        *cp = c;
        return 1;
    }
    c = (c & 0x07) << 18 | (uint32_t)(s[1] & 0x3F) << 12 | (uint32_t)(s[2] & 0x3F) << 6 | (s[3] & 0x3F);
    if ((c - 0x10000u) >> 20) return 0;   // outside 10000-10FFFF
    *cp = c;
    return 1;
}

// nn::util::ConvertCharacterUtf8ToUtf32(unsigned int *out, char const *in): one sequence; *out written on success
// only. A sequence cut short (a NUL or any non-continuation byte) is invalid (2); 1 is never returned.
static int32_t util_utf8_to_utf32(const NxSdkEnv *env, uint64_t out, uint64_t in) {
    uint8_t s[4];
    if (!sdk_byte(env, in, &s[0])) return CE_INVALID;
    uint32_t len = u8_len(s[0]), cp;
    if (len < 1 || len > 4) return CE_INVALID;
    for (uint32_t i = 1; i < len; i++) {   // (stops at the first bad byte: no read past it)
        if (!sdk_byte(env, in + i, &s[i])) return CE_INVALID;
        if (!u8_cont(s[i])) return CE_INVALID;
    }
    if (!u8_decode(s, len, &cp)) return CE_INVALID;
    uint32_t *o = sdk_g2h(env, out, 4, 1);
    if (!o) return CE_INVALID;
    memcpy(o, &cp, 4);
    sdk_os_write(env, out, 4);
    return CE_OK;
}

// nn::util::PickOutCharacterFromUtf8String(char *out, char const **str): zeroes out[0..3], copies the sequence at
// *str (1-4 bytes) into out and advances *str past it. A NUL is a 1-byte sequence (copied, *str advanced).
static int32_t util_pick_out_utf8(const NxSdkEnv *env, uint64_t out, uint64_t pstr) {
    uint8_t *o = sdk_g2h(env, out, 4, 1);
    uint8_t *pp = sdk_g2h(env, pstr, 8, 1);
    if (!o || !pp) return CE_INVALID;
    memset(o, 0, 4);
    sdk_os_write(env, out, 4);
    uint64_t p;
    memcpy(&p, pp, 8);
    uint8_t s[4];
    if (!sdk_byte(env, p, &s[0])) return CE_INVALID;
    uint32_t len = u8_len(s[0]), cp;
    if (len < 1 || len > 4) return CE_INVALID;
    for (uint32_t i = 1; i < len; i++) {
        if (!sdk_byte(env, p + i, &s[i])) return CE_INVALID;
        if (!u8_cont(s[i])) return CE_INVALID;
    }
    if (len > 2 && !u8_decode(s, len, &cp)) return CE_INVALID;
    if (len == 2 && !(s[0] & 0x1E)) return CE_INVALID;
    memcpy(o, s, len);
    p += len;
    memcpy(pp, &p, 8);
    sdk_os_write(env, pstr, 8);
    return CE_OK;
}

// nn::util::ConvertStringUtf8ToUtf16Native(char16_t *dst, int dst_len, char const *src, int src_len): converts
// exactly src_len bytes (NULs included; no terminator written) into at most dst_len units. Lengths are taken as
// signed 64-bit counts compared unsigned, as the SDK does (a negative length is "very large").
static int32_t util_utf8_to_utf16(const NxSdkEnv *env, uint64_t dst, int32_t dst_len, uint64_t src, int32_t src_len) {
    if (!src_len) return CE_OK;
    uint64_t rem = (uint64_t)(int64_t)src_len, room = (uint64_t)(int64_t)dst_len;
    uint8_t s[4];
    if (!sdk_byte(env, src, &s[0])) return CE_INVALID;
    if (rem < u8_len(s[0])) return CE_INVALID;
    for (;;) {
        uint32_t len = u8_len(s[0]), cp = 0;
        if (!room) return CE_INSUFFICIENT;
        if (len < 1 || len > 4) return CE_INVALID;
        for (uint32_t i = 1; i < len; i++) {
            if (!sdk_byte(env, src + i, &s[i])) return CE_INVALID;
            if (!u8_cont(s[i])) return CE_INVALID;
        }
        if (!u8_decode(s, len, &cp)) return CE_INVALID;
        if (cp >= 0x10000) {
            if (room == 1) return CE_INSUFFICIENT;
            uint16_t *o = sdk_g2h(env, dst, 4, 1);
            if (!o) return CE_INVALID;
            uint32_t v = cp - 0x10000;
            o[0] = (uint16_t)(0xD800 + (v >> 10));
            o[1] = (uint16_t)(0xDC00 | (v & 0x3FF));
            sdk_os_write(env, dst, 4);
            dst += 4, room -= 2;
        } else {
            uint16_t *o = sdk_g2h(env, dst, 2, 1);
            if (!o) return CE_INVALID;
            *o = (uint16_t)cp;
            sdk_os_write(env, dst, 2);
            dst += 2, room -= 1;
        }
        rem -= len, src += len;
        if (!rem) return CE_OK;
        if (!sdk_byte(env, src, &s[0])) return CE_INVALID;
        if (rem < u8_len(s[0])) return CE_INVALID;
    }
}

static int put_bytes(const NxSdkEnv *env, uint64_t dst, const uint8_t *b, uint32_t n) {
    uint8_t *o = sdk_g2h(env, dst, n, 1);
    if (!o) return 0;
    memcpy(o, b, n);
    sdk_os_write(env, dst, n);
    return 1;
}

// nn::util::ConvertStringUtf16NativeToUtf8(char *dst, int dst_len, char16_t const *src, int src_len): converts
// exactly src_len units into at most dst_len bytes, no terminator. A bad surrogate pair is invalid (2); as in the
// SDK, a high surrogate that is last, or not followed by a low one, first writes one lead byte (F0 | bits) at dst.
static int32_t util_utf16_to_utf8(const NxSdkEnv *env, uint64_t dst, int32_t dst_len, uint64_t src, int32_t src_len) {
    if (!src_len) return CE_OK;
    uint64_t rem = (uint64_t)(int64_t)src_len, room = (uint64_t)(int64_t)dst_len;
    for (;;) {
        const uint16_t *pu = sdk_g2h(env, src, 2, 0);
        if (!pu) return CE_INVALID;
        uint32_t u = *pu;
        uint8_t b[4];
        uint32_t n;
        if (u < 0x80) {
            if (!room) return CE_INSUFFICIENT;
            b[0] = (uint8_t)u, n = 1;
        } else if (!(u & 0xF800)) {
            if (room < 2) return CE_INSUFFICIENT;
            b[0] = (uint8_t)(0xC0 | (u >> 6 & 0x1F)), b[1] = (uint8_t)(0x80 | (u & 0x3F)), n = 2;
        } else if ((u >> 11) != 0x1B) {
            if (room < 3) return CE_INSUFFICIENT;
            b[0] = (uint8_t)(0xE0 | u >> 12), b[1] = (uint8_t)(0x80 | (u >> 6 & 0x3F)), b[2] = (uint8_t)(0x80 | (u & 0x3F)), n = 3;
        } else {   // a surrogate
            if (rem == 1) {
                if ((u & 0xFC00) != 0xD800) return CE_INVALID;
                b[0] = (uint8_t)(0xF0 | (((u << 10) + 0x210000u) >> 18));
                put_bytes(env, dst, b, 1);
                return CE_INVALID;
            }
            if (u & 0x400) return CE_INVALID;   // a low surrogate first
            const uint16_t *pl = sdk_g2h(env, src + 2, 2, 0);
            if (!pl) return CE_INVALID;
            uint32_t lo = *pl, cp = (u << 10) + lo + 0xFCA02400u;
            if ((lo & 0xFC00) != 0xDC00) {
                b[0] = (uint8_t)(0xF0 | cp >> 18);
                put_bytes(env, dst, b, 1);
                return CE_INVALID;
            }
            if (room < 4) return CE_INSUFFICIENT;
            b[0] = (uint8_t)(0xF0 | cp >> 18), b[1] = (uint8_t)(0x80 | (cp >> 12 & 0x3F));
            b[2] = (uint8_t)(0x80 | (cp >> 6 & 0x3F)), b[3] = (uint8_t)(0x80 | (cp & 0x3F)), n = 4;
            src += 2, rem--;
        }
        if (!put_bytes(env, dst, b, n)) return CE_INVALID;
        dst += n, room -= n;
        rem--, src += 2;
        if (!rem) return CE_OK;
    }
}

// ---- nn::util::BinaryFileHeader / RelocationTable: the common header and pointer relocation of the SDK's binary
// resource files (the file format fixes the layout: header flags u16 at +0x14, first block offset u16 at +0x16,
// relocation table offset u32 at +0x18; the table: its offset from the file start u32 at +4, section count s32 at
// +8, sections of 0x18 bytes from +0x10 {u64 base pointer, u32 position, u32 size, s32 first entry, s32 entries},
// then entries of 8 bytes {u32 position, u16 structs, u8 offsets per struct, u8 padding words}).
static void util_bfh_set_relocated(const NxSdkEnv *env, uint64_t self, int32_t on) {
    uint16_t *f = sdk_g2h(env, self + 0x14, 2, 1);
    if (!f) return;
    *f = (uint16_t)((*f & ~1u) | (on & 1));
    sdk_os_write(env, self + 0x14, 2);
}
static uint64_t util_bfh_first_block(const NxSdkEnv *env, uint64_t self) {
    const uint16_t *o = sdk_g2h(env, self + 0x16, 2, 0);
    return o && *o ? self + *o : 0;
}
static uint64_t util_bfh_reloc_table(const NxSdkEnv *env, uint64_t self) {
    const uint32_t *o = sdk_g2h(env, self + 0x18, 4, 0);
    return o && *o ? self + *o : 0;
}

static void reloc(const NxSdkEnv *env, uint64_t self, int undo) {
    const uint8_t *h = sdk_g2h(env, self, 0x10, 0);
    if (!h) return;
    uint32_t pos;
    int32_t nsec;
    memcpy(&pos, h + 4, 4), memcpy(&nsec, h + 8, 4);
    uint64_t file = self - pos, entries = self + 0x10 + (uint64_t)(int64_t)nsec * 0x18;
    for (int64_t i = 0; i < nsec; i++) {
        uint64_t sa = self + 0x10 + (uint64_t)i * 0x18;
        uint8_t *sec = sdk_g2h(env, sa, 0x18, undo);
        if (!sec) return;
        uint64_t ptr, delta = file;
        uint32_t spos;
        int32_t first, count;
        memcpy(&ptr, sec, 8), memcpy(&spos, sec + 8, 4), memcpy(&first, sec + 0x10, 4), memcpy(&count, sec + 0x14, 4);
        if (ptr) delta = ptr - spos;
        if (undo) { memset(sec, 0, 8); sdk_os_write(env, sa, 8); }
        if (count < 1) continue;
        int64_t end = (int32_t)((uint32_t)count + (uint32_t)first);
        for (int64_t e = first; e < end; e++) {
            const uint8_t *en = sdk_g2h(env, entries + (uint64_t)e * 8, 8, 0);
            if (!en) return;
            uint32_t epos;
            uint16_t structs;
            memcpy(&epos, en, 4), memcpy(&structs, en + 4, 2);
            uint32_t offs = en[6], pad = en[7];
            if (!structs || !offs) continue;
            uint64_t p = file + epos;
            for (uint32_t s = 0; s < structs; s++, p += ((uint64_t)offs + pad) * 8) {
                uint64_t *w = sdk_g2h(env, p, (uint64_t)offs * 8, 1);
                if (!w) return;
                for (uint32_t k = 0; k < offs; k++) {
                    uint64_t v;
                    memcpy(&v, &w[k], 8);
                    v = v ? (undo ? v - delta : v + delta) : 0;
                    memcpy(&w[k], &v, 8);
                }
                sdk_os_write(env, p, (uint64_t)offs * 8);
            }
        }
    }
    uint16_t *f = sdk_g2h(env, file + 0x14, 2, 1);
    if (!f) return;
    *f = undo ? (uint16_t)(*f & 0xFFFE) : (uint16_t)(*f | 1);
    sdk_os_write(env, file + 0x14, 2);
}
static void util_rlt_relocate(const NxSdkEnv *env, uint64_t self) { reloc(env, self, 0); }
static void util_rlt_unrelocate(const NxSdkEnv *env, uint64_t self) { reloc(env, self, 1); }

static const NxSdkRow rows[] = {
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util11ReferSymbolEPKv", "p", util_refer_symbol),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc", "pp>i", util_utf8_to_utf32),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util30PickOutCharacterFromUtf8StringEPcPPKc", "pp>i", util_pick_out_utf8),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util30ConvertStringUtf8ToUtf16NativeEPtiPKci", "pipi>i", util_utf8_to_utf16),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util30ConvertStringUtf16NativeToUtf8EPciPKti", "pipi>i", util_utf16_to_utf8),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util16BinaryFileHeader12SetRelocatedEb", "ti", util_bfh_set_relocated),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util16BinaryFileHeader13GetFirstBlockEv", "t>p", util_bfh_first_block),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util16BinaryFileHeader18GetRelocationTableEv", "t>p", util_bfh_reloc_table),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util15RelocationTable8RelocateEv", "t", util_rlt_relocate),
    SYSHOST_SDK_FN("util", NX_SDK_L0, "_ZN2nn4util15RelocationTable10UnrelocateEv", "t", util_rlt_unrelocate),
};
const NxSdkRow *syshost__sdk_util_rows(uint32_t *count) { *count = sizeof rows / sizeof rows[0]; return rows; }
