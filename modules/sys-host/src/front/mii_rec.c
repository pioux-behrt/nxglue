// src/front/mii_rec.c: the library's Mii records (mii_rec.h). SPDX-License-Identifier: MIT
// Reference: Ryujinx's Mii service (MIT; Ryujinx.Horizon Sdk/Mii: CharInfo, CoreData's element table, StoreData's
// CRC rules, DefaultMii's table entries 2-7 = the six defaults served over IPC, the Ver3 colour tables). Values only;
// the code is ours.
#include <string.h>
#include "mii_rec.h"

// CoreData's bit-packed elements, by element number: byte, first bit, width, min, max
static const struct { uint8_t byte, bit, width, min, max; } k_el[49] = {
    {0, 0, 8, 0, 131}, {1, 0, 7, 0, 127}, {1, 7, 1, 0, 1},   {2, 0, 7, 0, 127}, {2, 7, 1, 0, 1},   {3, 0, 7, 0, 99},
    {3, 7, 1, 0, 1},   {4, 0, 7, 0, 99},  {4, 7, 1, 0, 1},   {5, 0, 7, 0, 99},  {6, 0, 7, 0, 99},  {7, 0, 7, 0, 99},
    {8, 0, 7, 0, 99},  {9, 0, 6, 0, 59},  {9, 6, 2, 0, 3},   {10, 0, 6, 0, 35}, {10, 6, 2, 0, 3},  {11, 0, 5, 0, 18},
    {11, 5, 3, 0, 7},  {12, 0, 5, 0, 23}, {12, 5, 3, 0, 5},  {13, 0, 5, 0, 17}, {13, 5, 3, 0, 5},  {14, 0, 5, 0, 18},
    {14, 5, 3, 0, 6},  {15, 0, 5, 0, 18}, {15, 5, 3, 0, 6},  {16, 0, 5, 0, 16}, {16, 5, 3, 0, 7},  {17, 0, 5, 0, 20},
    {17, 5, 3, 0, 6},  {18, 0, 5, 0, 16}, {18, 5, 3, 0, 7},  {19, 0, 5, 0, 30}, {20, 0, 5, 0, 19}, {21, 0, 4, 0, 11},
    {21, 4, 4, 0, 11}, {22, 0, 4, 0, 9},  {22, 4, 4, 0, 11}, {23, 0, 4, 0, 11}, {23, 4, 4, 0, 12}, {24, 0, 4, 0, 8},
    {24, 4, 4, 0, 11}, {25, 0, 4, 0, 12}, {25, 4, 4, 3, 18}, {26, 0, 4, 0, 8},  {26, 4, 4, 0, 8},  {27, 0, 4, 0, 8},
    {27, 4, 4, 0, 8},
};
// CharInfo's 49 one-byte fields (offset 0x26 + i: font region, favourite colour, gender, height, build, type, region
// move, faceline x4, hair x3, eye x7, eyebrow x7, nose x3, mouth x5, beard x2, mustache x3, glass x4, mole x4) -> element
#define CI_FIELDS 0x26
static const uint8_t k_ci_el[49] = {16, 35, 8, 1, 3, 6, 14, 36, 37, 38, 39, 0, 5, 4, 13, 7, 32, 30, 28, 40, 17, 19, 9, 41, 26,
                                    42, 43, 44, 21, 45, 23, 15, 10, 46, 24, 25, 11, 22, 20, 47, 27, 34, 12, 18, 29, 2, 48, 31, 33};
#define CI_NICK 0x10
#define CORE_NICK 0x1c
#define NICK_CHARS 10

// The six default Miis: template values in the reference's DefaultMii field order (faceline type, faceline colour
// (ver3), wrinkle, make, hair type, hair colour (ver3), flip, eye type, eye colour (ver3), eye scale, aspect, rotate,
// x, y, eyebrow type, colour (ver3), scale, aspect, rotate, x, y, nose type, scale, y, mouth type, colour (ver3),
// scale, aspect, y, mustache type, beard type, beard colour (ver3), mustache scale, mustache y, glass type, colour
// (ver3), scale, y, mole type, scale, x, y, height, build, gender, favourite colour, region move, font region, type)
static const uint8_t k_def[MII_DEFAULTS][49] = {
    {0, 4, 0, 0, 68, 0, 0, 2, 0, 4, 3, 4, 2, 12, 6, 0, 4, 3, 6, 2, 10, 1, 4, 9, 23, 0, 4, 3, 13, 0, 0, 0, 4, 10, 0, 0, 4, 10, 0, 4, 2, 20, 64, 64, 0, 4, 0, 0, 0},
    {0, 0, 0, 0, 55, 6, 0, 2, 4, 4, 3, 4, 2, 12, 6, 6, 4, 3, 6, 2, 10, 1, 4, 9, 23, 0, 4, 3, 13, 0, 0, 0, 4, 10, 0, 0, 4, 10, 0, 4, 2, 20, 64, 64, 0, 5, 0, 0, 0},
    {0, 1, 0, 0, 33, 1, 0, 2, 0, 4, 3, 4, 2, 12, 6, 1, 4, 3, 6, 2, 10, 1, 4, 9, 23, 0, 4, 3, 13, 0, 0, 0, 4, 10, 0, 0, 4, 10, 0, 4, 2, 20, 64, 64, 0, 0, 0, 0, 0},
    {0, 2, 0, 0, 24, 0, 0, 4, 0, 4, 3, 3, 2, 12, 0, 0, 4, 3, 6, 2, 10, 1, 4, 9, 23, 0, 4, 3, 13, 0, 0, 0, 4, 10, 0, 0, 4, 10, 0, 4, 2, 20, 64, 64, 1, 2, 0, 0, 0},
    {0, 0, 0, 0, 14, 7, 0, 4, 5, 4, 3, 3, 2, 12, 0, 7, 4, 3, 6, 2, 10, 1, 4, 9, 23, 0, 4, 3, 13, 0, 0, 0, 4, 10, 0, 0, 4, 10, 0, 4, 2, 20, 64, 64, 1, 6, 0, 0, 0},
    {0, 0, 0, 0, 12, 1, 0, 4, 0, 4, 3, 3, 2, 12, 0, 1, 4, 3, 6, 2, 10, 1, 4, 9, 23, 0, 4, 3, 13, 0, 0, 0, 4, 10, 0, 0, 4, 10, 0, 4, 2, 20, 64, 64, 1, 7, 0, 0, 0},
};
// template field -> CharInfo field, and which ver3 colour table converts it (0: none)
static const uint8_t k_t_ci[49] = {7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
                                   32, 33, 34, 35, 38, 37, 36, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 3, 4, 2, 1, 6, 0, 5};
enum { C_NONE, C_FACE, C_HAIR, C_EYE, C_MOUTH, C_GLASS };
static uint8_t ver3(int t, uint8_t v) {
    static const uint8_t face[] = {0, 1, 2, 3, 4, 5}, hair[] = {8, 1, 2, 3, 4, 5, 6, 7}, eye[] = {8, 9, 10, 11, 12, 13},
                         mouth[] = {19, 20, 21, 22, 23}, glass[] = {8, 14, 15, 16, 17, 18, 0};
    switch (t) {
    case C_FACE: return v < sizeof face ? face[v] : 0;
    case C_HAIR: return v < sizeof hair ? hair[v] : 0;
    case C_EYE: return v < sizeof eye ? eye[v] : 0;
    case C_MOUTH: return v < sizeof mouth ? mouth[v] : 0;
    case C_GLASS: return v < sizeof glass ? glass[v] : 0;
    }
    return v;
}
static int t_colour(int t) {
    switch (t) {
    case 1: return C_FACE;
    case 5: case 15: case 31: return C_HAIR;
    case 8: return C_EYE;
    case 25: return C_MOUTH;
    case 35: return C_GLASS;
    }
    return C_NONE;
}

// Create ids: a fixed id per record (the UUID variant bits 10 in byte 8, as a valid create id needs); the device
// (author) id the device CRC is keyed on: the library's own constant
static const uint8_t k_id_base[MII_CREATEID_SIZE] = {'n', 'x', 'g', 'l', 'u', 'e', 'M', 'i', 0x80, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t k_author[16] = {'n', 'x', 'g', 'l', 'u', 'e', 'M', 'i', 'i', 'A', 'u', 't', 'h', 'o', 'r', '1'};
static uint8_t g_placeholder_id[MII_CREATEID_SIZE];

static void make_id(int which, uint8_t id[MII_CREATEID_SIZE]) {
    memcpy(id, k_id_base, MII_CREATEID_SIZE);
    id[15] = which == MII_PLACEHOLDER ? 1 : (uint8_t)(0x10 + which);
}
const uint8_t *syshost__mii_placeholder_id(void) {
    make_id(MII_PLACEHOLDER, g_placeholder_id);
    return g_placeholder_id;
}

static void put_nick(uint8_t *p, const char *ascii) {   // UTF-16LE, at most NICK_CHARS
    for (int i = 0; i < NICK_CHARS && ascii[i]; i++) p[2 * i] = (uint8_t)ascii[i], p[2 * i + 1] = 0;
}

void syshost__mii_charinfo(int which, uint8_t out[MII_CHARINFO_SIZE]) {
    memset(out, 0, MII_CHARINFO_SIZE);
    int d = which == MII_PLACEHOLDER || which < 0 || which >= MII_DEFAULTS ? 0 : which;
    make_id(which == MII_PLACEHOLDER ? MII_PLACEHOLDER : d, out);
    put_nick(out + CI_NICK, which == MII_PLACEHOLDER ? "Player" : "no name");
    for (int t = 0; t < 49; t++) out[CI_FIELDS + k_t_ci[t]] = ver3(t_colour(t), k_def[d][t]);
}

uint16_t syshost__mii_crc16(const uint8_t *p, size_t n, uint16_t crc) {
    uint32_t c = crc;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint32_t)p[i] << 8;
        for (int j = 0; j < 8; j++) {
            c <<= 1;
            if (c & 0x10000u) c = (c ^ 0x1021u) & 0xFFFFu;
        }
    }
    return (uint16_t)c;
}
static void put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

static void el_set(uint8_t *core, int e, int v) {
    unsigned mask = (1u << k_el[e].width) - 1u;
    core[k_el[e].byte] = (uint8_t)((core[k_el[e].byte] & ~(mask << k_el[e].bit)) | ((((unsigned)(v - k_el[e].min)) & mask) << k_el[e].bit));
}
static int el_get(const uint8_t *core, int e) {
    unsigned mask = (1u << k_el[e].width) - 1u;
    return (int)((core[k_el[e].byte] >> k_el[e].bit) & mask) + k_el[e].min;
}

void syshost__mii_core_from_charinfo(const uint8_t ci[MII_CHARINFO_SIZE], uint8_t core[MII_COREDATA_SIZE]) {
    memset(core, 0, MII_COREDATA_SIZE);
    for (int i = 0; i < 49; i++) el_set(core, k_ci_el[i], ci[CI_FIELDS + i]);
    memcpy(core + CORE_NICK, ci + CI_NICK, 2 * NICK_CHARS);
}
void syshost__mii_charinfo_from_core(const uint8_t core[MII_COREDATA_SIZE], const uint8_t id[MII_CREATEID_SIZE], uint8_t ci[MII_CHARINFO_SIZE]) {
    memset(ci, 0, MII_CHARINFO_SIZE);
    memcpy(ci, id, MII_CREATEID_SIZE);
    memcpy(ci + CI_NICK, core + CORE_NICK, 2 * NICK_CHARS);   // (the 11th character stays 0: the terminator)
    for (int i = 0; i < 49; i++) ci[CI_FIELDS + i] = (uint8_t)el_get(core, k_ci_el[i]);
}
void syshost__mii_storedata_from_charinfo(const uint8_t ci[MII_CHARINFO_SIZE], uint8_t sd[MII_STOREDATA_SIZE]) {
    memset(sd, 0, MII_STOREDATA_SIZE);
    syshost__mii_core_from_charinfo(ci, sd);
    memcpy(sd + MII_COREDATA_SIZE, ci, MII_CREATEID_SIZE);
    put_be16(sd + 0x40, syshost__mii_crc16(sd, 0x40, 0));                                       // data CRC
    put_be16(sd + 0x42, syshost__mii_crc16(sd, 0x42, syshost__mii_crc16(k_author, sizeof k_author, 0)));  // device CRC
}
void syshost__mii_charinfo_from_storedata(const uint8_t sd[MII_STOREDATA_SIZE], uint8_t ci[MII_CHARINFO_SIZE]) {
    syshost__mii_charinfo_from_core(sd, sd + MII_COREDATA_SIZE, ci);
}
void syshost__mii_storedata(int which, uint8_t out[MII_STOREDATA_SIZE]) {
    uint8_t ci[MII_CHARINFO_SIZE];
    syshost__mii_charinfo(which, ci);
    syshost__mii_storedata_from_charinfo(ci, out);
}

// a nickname: UTF-16LE, not empty, no unpaired surrogate (n characters, the rest zero)
static int nick_ok(const uint8_t *p, int n) {
    int len = 0;
    while (len < n && (p[2 * len] | p[2 * len + 1])) len++;
    if (!len) return 0;
    for (int i = 0; i < len; i++) {
        unsigned u = p[2 * i] | (unsigned)p[2 * i + 1] << 8;
        if (u >= 0xD800 && u < 0xDC00) {
            unsigned v = i + 1 < len ? (p[2 * i + 2] | (unsigned)p[2 * i + 3] << 8) : 0;
            if (v < 0xDC00 || v >= 0xE000) return 0;
            i++;
        } else if (u >= 0xDC00 && u < 0xE000) return 0;
    }
    return 1;
}
static int id_ok(const uint8_t *id) {
    int any = 0;
    for (int i = 0; i < MII_CREATEID_SIZE; i++) any |= id[i];
    return any && (id[8] & 0xC0) == 0x80;
}
uint32_t syshost__mii_charinfo_verify(const uint8_t ci[MII_CHARINFO_SIZE]) {
    if (!id_ok(ci)) return 50;
    if (!nick_ok(ci + CI_NICK, NICK_CHARS + 1) || ci[CI_NICK + 2 * NICK_CHARS] || ci[CI_NICK + 2 * NICK_CHARS + 1]) return 51;
    for (int i = 0; i < 49; i++) {
        int e = k_ci_el[i], v = ci[CI_FIELDS + i];
        if (v < k_el[e].min || v > k_el[e].max) return (uint32_t)(i + 1);
    }
    return 0;
}
int syshost__mii_coredata_valid(const uint8_t core[MII_COREDATA_SIZE]) {
    if (!nick_ok(core + CORE_NICK, NICK_CHARS)) return 0;
    for (int e = 0; e < 49; e++) {
        int v = el_get(core, e);
        if (v < k_el[e].min || v > k_el[e].max) return 0;
    }
    return 1;
}
int syshost__mii_storedata_valid(const uint8_t sd[MII_STOREDATA_SIZE]) {
    return syshost__mii_coredata_valid(sd) && syshost__mii_crc16(sd, 0x42, 0) == 0 &&
           syshost__mii_crc16(sd, MII_STOREDATA_SIZE, syshost__mii_crc16(k_author, sizeof k_author, 0)) == 0;
}
