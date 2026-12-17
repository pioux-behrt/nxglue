// gfx-host: the driver quirk registry (src/device/quirks.tsv, CONTRACTS §1.2 "Driver quirks", docs/QUIRKS.md).
// The rows are matched once at device pick; nothing here runs per draw. Pure: no Vulkan call (tests/core/t_core_quirks).
// SPDX-License-Identifier: MIT
#ifndef GFXHOST_QUIRKS_H
#define GFXHOST_QUIRKS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "quirks_fields.h"

#define GFXHOST__QUIRK_OS_ANY     0u
#define GFXHOST__QUIRK_OS_LINUX   1u
#define GFXHOST__QUIRK_OS_WINDOWS 2u
#if defined(_WIN32)
#define GFXHOST__QUIRK_OS_THIS GFXHOST__QUIRK_OS_WINDOWS
#elif defined(__linux__)
#define GFXHOST__QUIRK_OS_THIS GFXHOST__QUIRK_OS_LINUX
#else
#define GFXHOST__QUIRK_OS_THIS GFXHOST__QUIRK_OS_ANY
#endif

// One row of quirks.tsv (generated into quirks_table.inc).
typedef struct GfxhostQuirkRow {
    const char *id;
    uint32_t driver[4];     // VkDriverId values (n_driver 0: any)
    uint8_t n_driver;
    uint32_t vendor;        // PCI vendor id (0: any)
    uint8_t ver_kind;       // 0 any, 1 driverVersion (decoded per vendor), 2 apiVersion
    uint16_t lo[4], hi[4];  // lo inclusive, hi exclusive
    uint8_t has_lo, has_hi;
    const char *device;     // NULL (any) or terms joined with ',': name:<s> info:<s> pci:<pat>|<pat> integrated discrete mesa
    uint8_t os;             // GFXHOST__QUIRK_OS_*
    uint16_t field;         // GFXHOST__QF_*
    uint8_t value;
    const char *evidence, *retest, *probe;
} GfxhostQuirkRow;

// What a row is matched against (filled from VkPhysicalDeviceProperties2 by policy.c; tests fill it by hand).
typedef struct GfxhostQuirkKey {
    uint32_t vendor, device, driver_id, driver_version, api_version;
    const char *name, *driver_info;
    bool integrated, discrete;
    bool mesa;              // a Mesa driver (gfxhost__dev_is_mesa: driverInfo "Mesa ...", or a Mesa VkDriverId)
    uint8_t os;             // GFXHOST__QUIRK_OS_THIS for a real device
} GfxhostQuirkKey;

typedef struct GfxhostQuirkResult {
    uint8_t v[GFXHOST__QF_COUNT];      // the resolved field values
    uint64_t applied;                  // rows that matched or were forced on (bit = row index)
    uint64_t forced_on, forced_off;    // NXGLUE_DEBUG_FACT=quirks
    uint16_t ver[4];                   // the decoded driverVersion
    char unknown[64];                  // NXGLUE_DEBUG_FACT=quirks ids that name no row (comma-separated, cut at 63)
} GfxhostQuirkResult;

uint32_t gfxhost__quirk_count(void);
const GfxhostQuirkRow *gfxhost__quirk_at(uint32_t i);
int gfxhost__quirk_find(const char *id);   // row index or -1
uint32_t gfxhost__quirk_table_sum(void);   // cksum of the TSV rows (names the table in logs)
// driverVersion as up to four numbers, per vendor / driver encoding (docs/QUIRKS.md "Version encodings")
void gfxhost__drv_version_decode(uint32_t vendor, uint32_t driver_id, uint32_t raw, uint16_t out[4]);
bool gfxhost__quirk_row_matches(const GfxhostQuirkRow *r, const GfxhostQuirkKey *k);
// all rows in order (later overrides earlier per field), then the override spec "+id,-id,id" (NULL / "": none)
void gfxhost__quirks_resolve(const GfxhostQuirkKey *k, const char *override, GfxhostQuirkResult *out);
// the startup line's text (no prefix, no newline): "table <sum>: driver <id> <ver>; rows <ids>; forced on <ids>; ..."
int gfxhost__quirk_line(const GfxhostQuirkResult *r, uint32_t driver_id, char *buf, size_t n);
#endif
