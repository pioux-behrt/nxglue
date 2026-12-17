// gfx-host: the driver quirk registry's matcher (quirks.h). Runs once per device pick; the rows are quirks.tsv.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "../quirks.h"

#include "../quirks_table.inc"

#define N_ROWS (sizeof g_quirks / sizeof g_quirks[0])
_Static_assert(N_ROWS <= 64, "quirks.tsv: more than 64 rows (widen the applied-row masks)");

uint32_t gfxhost__quirk_count(void) { return (uint32_t)N_ROWS; }
const GfxhostQuirkRow *gfxhost__quirk_at(uint32_t i) { return i < N_ROWS ? &g_quirks[i] : NULL; }
uint32_t gfxhost__quirk_table_sum(void) { return GFXHOST__QUIRK_TABLE_SUM; }
int gfxhost__quirk_find(const char *id) {
    for (uint32_t i = 0; i < N_ROWS; i++)
        if (!strcmp(g_quirks[i].id, id)) return (int)i;
    return -1;
}

void gfxhost__drv_version_decode(uint32_t vendor, uint32_t driver_id, uint32_t raw, uint16_t out[4]) {
    (void)vendor;
    memset(out, 0, 4 * sizeof out[0]);
    if (driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY) {
        out[0] = (uint16_t)(raw >> 22), out[1] = (uint16_t)((raw >> 14) & 0xffu);
        out[2] = (uint16_t)((raw >> 6) & 0xffu), out[3] = (uint16_t)(raw & 0x3fu);
    } else if (driver_id == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS) {
        out[0] = (uint16_t)(raw >> 14), out[1] = (uint16_t)(raw & 0x3fffu);
    } else {   // VK_MAKE_VERSION: Mesa (the release), Arm's libmali (g29p1 = 29.1.0), Qualcomm and the rest
        out[0] = (uint16_t)(raw >> 22), out[1] = (uint16_t)((raw >> 12) & 0x3ffu), out[2] = (uint16_t)(raw & 0xfffu);
    }
}

static int vcmp(const uint16_t a[4], const uint16_t b[4]) {
    for (int i = 0; i < 4; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

// "19xx": four hex nibbles, x = any; the id's bits above them must be 0
static bool pci_pat(const char *p, size_t n, uint32_t id) {
    if (n != 4 || (id >> 16)) return false;
    for (size_t i = 0; i < 4; i++) {
        uint32_t nib = (id >> (4 * (3 - i))) & 0xfu;
        char c = p[i];
        if (c == 'x') continue;
        uint32_t want = c >= '0' && c <= '9' ? (uint32_t)(c - '0') : c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a' + 10) : 99u;
        if (want != nib) return false;
    }
    return true;
}
static bool has_sub(const char *hay, const char *s, size_t n) {
    if (!hay) return false;
    for (const char *h = hay; *h; h++)
        if (!strncmp(h, s, n)) return true;
    return n == 0;
}
static bool term_holds(const char *t, size_t n, const GfxhostQuirkKey *k) {
    if (n == 10 && !strncmp(t, "integrated", 10)) return k->integrated;
    if (n == 8 && !strncmp(t, "discrete", 8)) return k->discrete;
    if (n == 4 && !strncmp(t, "mesa", 4)) return k->mesa;
    if (n == 4 && !strncmp(t, "mesa", 4)) return k->mesa;
    if (n > 5 && !strncmp(t, "name:", 5)) return has_sub(k->name, t + 5, n - 5);
    if (n > 5 && !strncmp(t, "info:", 5)) return has_sub(k->driver_info, t + 5, n - 5);
    if (n > 4 && !strncmp(t, "pci:", 4)) {
        const char *p = t + 4, *end = t + n;
        while (p < end) {
            const char *bar = memchr(p, '|', (size_t)(end - p));
            size_t m = bar ? (size_t)(bar - p) : (size_t)(end - p);
            if (pci_pat(p, m, k->device)) return true;
            p += m + 1;
        }
        return false;
    }
    return false;   // (an unknown term never matches; tools/gen_quirks.sh check refuses it first)
}

bool gfxhost__quirk_row_matches(const GfxhostQuirkRow *r, const GfxhostQuirkKey *k) {
    if (r->n_driver) {
        bool any = false;
        for (uint8_t i = 0; i < r->n_driver && i < 4; i++) any |= r->driver[i] == k->driver_id;
        if (!any) return false;
    }
    if (r->vendor && r->vendor != k->vendor) return false;
    if (r->os && r->os != k->os) return false;
    if (r->ver_kind) {
        uint16_t v[4] = {0};
        if (r->ver_kind == 2)
            v[0] = (uint16_t)VK_API_VERSION_MAJOR(k->api_version), v[1] = (uint16_t)VK_API_VERSION_MINOR(k->api_version),
            v[2] = (uint16_t)VK_API_VERSION_PATCH(k->api_version);
        else gfxhost__drv_version_decode(k->vendor, k->driver_id, k->driver_version, v);
        if (r->has_lo && vcmp(v, r->lo) < 0) return false;
        if (r->has_hi && vcmp(v, r->hi) >= 0) return false;
    }
    if (r->device) {
        const char *t = r->device;
        while (*t) {
            const char *c = strchr(t, ',');
            size_t n = c ? (size_t)(c - t) : strlen(t);
            if (!term_holds(t, n, k)) return false;
            t += n + (c ? 1 : 0);
        }
    }
    return true;
}

static void add_unknown(GfxhostQuirkResult *out, const char *id, size_t n) {
    size_t have = strlen(out->unknown), room = sizeof out->unknown - 1 - have;
    if (have && room) out->unknown[have++] = ',', room--;
    if (n > room) n = room;
    memcpy(out->unknown + have, id, n);
    out->unknown[have + n] = 0;
}

void gfxhost__quirks_resolve(const GfxhostQuirkKey *k, const char *override, GfxhostQuirkResult *out) {
    memset(out, 0, sizeof *out);
    gfxhost__drv_version_decode(k->vendor, k->driver_id, k->driver_version, out->ver);
    for (const char *p = override; p && *p;) {   // "+id,-id,id": whitespace around ids ignored
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        bool off = *p == '-';
        if (*p == '+' || *p == '-') p++;
        const char *s = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') p++;
        size_t n = (size_t)(p - s);
        if (!n) continue;
        int idx = -1;
        for (uint32_t i = 0; i < N_ROWS; i++)
            if (strlen(g_quirks[i].id) == n && !strncmp(g_quirks[i].id, s, n)) { idx = (int)i; break; }
        if (idx < 0) { add_unknown(out, s, n); continue; }
        uint64_t bit = 1ull << idx;
        if (off) out->forced_off |= bit, out->forced_on &= ~bit;
        else out->forced_on |= bit, out->forced_off &= ~bit;
    }
    for (uint32_t i = 0; i < N_ROWS; i++) {
        const GfxhostQuirkRow *r = &g_quirks[i];
        uint64_t bit = 1ull << i;
        if (out->forced_off & bit) continue;
        if (!(out->forced_on & bit) && !gfxhost__quirk_row_matches(r, k)) continue;
        out->v[r->field] = r->value;
        out->applied |= bit;
    }
}

static int list_ids(char *buf, size_t n, uint64_t mask) {
    int w = 0;
    for (uint32_t i = 0; i < N_ROWS; i++)
        if (mask & (1ull << i)) {
            int m = snprintf(buf + (w < (int)n ? w : (int)n), (size_t)w < n ? n - (size_t)w : 0, "%s%s", w ? " " : "", g_quirks[i].id);
            if (m > 0) w += m;
        }
    if (!w && n) snprintf(buf, n, "none"), w = 4;
    return w;
}

int gfxhost__quirk_line(const GfxhostQuirkResult *r, uint32_t driver_id, char *buf, size_t n) {
    char rows[1024], on[256], off[256];
    list_ids(rows, sizeof rows, r->applied);
    list_ids(on, sizeof on, r->forced_on);
    list_ids(off, sizeof off, r->forced_off);
    char ver[32];
    if (r->ver[3]) snprintf(ver, sizeof ver, "%u.%u.%u.%u", r->ver[0], r->ver[1], r->ver[2], r->ver[3]);
    else snprintf(ver, sizeof ver, "%u.%u.%u", r->ver[0], r->ver[1], r->ver[2]);
    return snprintf(buf, n, "table %08x: driver id %u version %s; rows %s%s%s%s%s%s%s", gfxhost__quirk_table_sum(), driver_id,
                    ver, rows, r->forced_on ? "; forced on " : "", r->forced_on ? on : "", r->forced_off ? "; forced off " : "",
                    r->forced_off ? off : "", r->unknown[0] ? "; unknown ids " : "", r->unknown);
}
