// src/front/mii_rec.h: the library's Mii records (sys-host internal; CONTRACTS 4.17 mii, version 5). SPDX-License-Identifier: MIT
// One placeholder Mii (the database source: "Player", a fixed create id) and the console's six default Miis (the
// default source), as nn::mii CharInfo (0x58), CoreData (0x30, bit-packed) and StoreData (0x44: CoreData, create id,
// data CRC, device CRC). Layouts, value ranges, the default faces and the CRC rules follow Ryujinx's Mii service
// (MIT, Ryujinx.Horizon Sdk/Mii) as the reference; no other source.
#ifndef SYSHOST_MII_REC_H
#define SYSHOST_MII_REC_H
#include <stddef.h>
#include <stdint.h>

#define MII_CHARINFO_SIZE 0x58
#define MII_COREDATA_SIZE 0x30
#define MII_STOREDATA_SIZE 0x44
#define MII_CREATEID_SIZE 0x10
#define MII_DEFAULTS 6           // the default source (BuildDefault 0..5)
#define MII_PLACEHOLDER (-1)     // the database source's one Mii

void syshost__mii_charinfo(int which, uint8_t out[MII_CHARINFO_SIZE]);    // which: MII_PLACEHOLDER or 0..MII_DEFAULTS-1
void syshost__mii_storedata(int which, uint8_t out[MII_STOREDATA_SIZE]);
const uint8_t *syshost__mii_placeholder_id(void);                          // its create id (16 bytes)
uint32_t syshost__mii_charinfo_verify(const uint8_t ci[MII_CHARINFO_SIZE]);  // 0: valid, else the first failing rule's number
int syshost__mii_storedata_valid(const uint8_t sd[MII_STOREDATA_SIZE]);    // core data in range, data CRC and device CRC hold
int syshost__mii_coredata_valid(const uint8_t core[MII_COREDATA_SIZE]);
void syshost__mii_core_from_charinfo(const uint8_t ci[MII_CHARINFO_SIZE], uint8_t core[MII_COREDATA_SIZE]);
void syshost__mii_charinfo_from_core(const uint8_t core[MII_COREDATA_SIZE], const uint8_t id[MII_CREATEID_SIZE], uint8_t ci[MII_CHARINFO_SIZE]);
void syshost__mii_storedata_from_charinfo(const uint8_t ci[MII_CHARINFO_SIZE], uint8_t sd[MII_STOREDATA_SIZE]);   // + both CRCs
void syshost__mii_charinfo_from_storedata(const uint8_t sd[MII_STOREDATA_SIZE], uint8_t ci[MII_CHARINFO_SIZE]);
uint16_t syshost__mii_crc16(const uint8_t *p, size_t n, uint16_t crc);    // CRC-16/CCITT (0x1021, MSB first), no final swap
#endif
