// tests/unit/t_mii.c: the library's Mii records (src/front/mii_rec.h, CONTRACTS 4.17 mii version 5): the placeholder
// and the six defaults are valid CharInfo / StoreData (ranges, create id, nickname, data CRC and device CRC), the
// CharInfo -> StoreData -> CharInfo and CoreData round trips are exact, and a changed byte breaks the CRCs.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "../th.h"
#include "mii_rec.h"

static void t_placeholder_valid(void) {
    uint8_t ci[MII_CHARINFO_SIZE], sd[MII_STOREDATA_SIZE];
    syshost__mii_charinfo(MII_PLACEHOLDER, ci);
    CHECK_EQ(syshost__mii_charinfo_verify(ci), 0);
    CHECK(!memcmp(ci, syshost__mii_placeholder_id(), MII_CREATEID_SIZE));
    CHECK_EQ(ci[8] & 0xC0, 0x80);   // a valid create id: the variant bits
    static const uint8_t name[] = {'P', 0, 'l', 0, 'a', 0, 'y', 0, 'e', 0, 'r', 0, 0, 0};
    CHECK(!memcmp(ci + 0x10, name, sizeof name));
    syshost__mii_storedata(MII_PLACEHOLDER, sd);
    CHECK(syshost__mii_storedata_valid(sd));
    CHECK_EQ(syshost__mii_crc16(sd, 0x42, 0), 0);   // the data CRC's residue
    CHECK(!memcmp(sd + MII_COREDATA_SIZE, ci, MII_CREATEID_SIZE));
}

static void t_defaults_valid(void) {
    uint8_t ci[MII_CHARINFO_SIZE], sd[MII_STOREDATA_SIZE], id0[MII_CREATEID_SIZE];
    for (int i = 0; i < MII_DEFAULTS; i++) {
        syshost__mii_charinfo(i, ci);
        CHECKF(syshost__mii_charinfo_verify(ci) == 0, "default %d: rule %u", i, syshost__mii_charinfo_verify(ci));
        syshost__mii_storedata(i, sd);
        CHECK(syshost__mii_storedata_valid(sd));
        if (!i) memcpy(id0, ci, sizeof id0);
        else CHECK(memcmp(id0, ci, sizeof id0) != 0);   // one id per record
        CHECK(memcmp(ci, syshost__mii_placeholder_id(), MII_CREATEID_SIZE) != 0);
    }
    syshost__mii_charinfo(3, ci);
    CHECK_EQ(ci[0x28], 1);   // (the fourth default is the first female one: BuildRandom's female answer)
    syshost__mii_charinfo(0, ci);
    CHECK_EQ(ci[0x28], 0);
}

static void t_round_trip(void) {
    uint8_t ci[MII_CHARINFO_SIZE], back[MII_CHARINFO_SIZE], sd[MII_STOREDATA_SIZE], core[MII_COREDATA_SIZE];
    for (int w = MII_PLACEHOLDER; w < MII_DEFAULTS; w++) {
        syshost__mii_charinfo(w, ci);
        syshost__mii_storedata_from_charinfo(ci, sd);
        syshost__mii_charinfo_from_storedata(sd, back);
        CHECK(!memcmp(ci, back, sizeof ci));
        syshost__mii_core_from_charinfo(ci, core);
        CHECK(syshost__mii_coredata_valid(core));
        CHECK(!memcmp(core, sd, sizeof core));
        syshost__mii_charinfo_from_core(core, ci, back);
        CHECK(!memcmp(ci, back, sizeof ci));
    }
    // every field at its range ends survives the packing (eyebrow y has min 3)
    syshost__mii_charinfo(MII_PLACEHOLDER, ci);
    ci[0x31] = 131, ci[0x29] = 127, ci[0x41] = 3, ci[0x56] = 30, ci[0x53] = 1;
    CHECK_EQ(syshost__mii_charinfo_verify(ci), 0);
    syshost__mii_storedata_from_charinfo(ci, sd);
    CHECK(syshost__mii_storedata_valid(sd));
    syshost__mii_charinfo_from_storedata(sd, back);
    CHECK(!memcmp(ci, back, sizeof ci));
}

static void t_invalid(void) {
    uint8_t ci[MII_CHARINFO_SIZE], sd[MII_STOREDATA_SIZE];
    syshost__mii_charinfo(MII_PLACEHOLDER, ci);
    ci[0x31] = 132;   // hair type past its maximum
    CHECK(syshost__mii_charinfo_verify(ci) != 0);
    syshost__mii_charinfo(MII_PLACEHOLDER, ci);
    ci[0x41] = 2;     // eyebrow y below its minimum
    CHECK(syshost__mii_charinfo_verify(ci) != 0);
    syshost__mii_charinfo(MII_PLACEHOLDER, ci);
    ci[8] = 0x40;     // create id without the variant bits
    CHECK_EQ(syshost__mii_charinfo_verify(ci), 50);
    syshost__mii_charinfo(MII_PLACEHOLDER, ci);
    memset(ci + 0x10, 0, 22);   // empty nickname
    CHECK_EQ(syshost__mii_charinfo_verify(ci), 51);
    syshost__mii_storedata(MII_PLACEHOLDER, sd);
    sd[0x05] ^= 1;    // one changed bit: both CRCs fail
    CHECK(!syshost__mii_storedata_valid(sd));
    syshost__mii_storedata(MII_PLACEHOLDER, sd);
    sd[0x43] ^= 1;    // device CRC alone
    CHECK(!syshost__mii_storedata_valid(sd));
    CHECK_EQ(syshost__mii_crc16(sd, 0x42, 0), 0);   // (the data CRC still holds)
    // the CRC itself: CRC-16/CCITT with init 0 (XMODEM) of "123456789" is 0x31C3
    CHECK_EQ(syshost__mii_crc16((const uint8_t *)"123456789", 9, 0), 0x31C3);
}

static const th_case cases[] = {
    TH_CASE(t_placeholder_valid, "CONTRACTS 4.17 mii (version 5)"),
    TH_CASE(t_defaults_valid, "CONTRACTS 4.17 mii (version 5)"),
    TH_CASE(t_round_trip, "CONTRACTS 4.17 mii (version 5)"),
    TH_CASE(t_invalid, "CONTRACTS 4.17 mii (version 5)"),
};
TH_MAIN(cases)
