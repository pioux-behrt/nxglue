// src/front/svc_mii.c: mii:u, mii:e, one placeholder Mii (CONTRACTS 4.17 mii, version 5). SPDX-License-Identifier: MIT
// IDatabaseService over the library's records (mii_rec.h): the database source holds ONE placeholder Mii ("Player",
// a fixed create id), the default source the console's six default Miis, so a game that needs at least one Mii finds
// it and a game that builds one gets a valid record. Nothing is stored: adds, moves, deletes and imports succeed and
// change nothing. Command ids, argument layouts, source flags and result codes follow Ryujinx's Mii service (MIT) as
// the behaviour reference. Each command is counted; the counts are logged once per boot, at a reset or at destroy
// ([mii] line). Family "mii": served by "on" and auto too (shape sdk-rows-2 h, owner 12-07 gap-mii-default).
#include <stdio.h>
#include "mii_rec.h"
#include "svc.h"

#define MII_RC(d) (126u | (uint32_t)(d) << 9)
#define MII_INVALID_ARGUMENT MII_RC(1)
#define MII_BUFFER_TOO_SMALL MII_RC(2)
#define MII_NOT_UPDATED MII_RC(3)
#define MII_NOT_FOUND MII_RC(4)
#define MII_INVALID_CHARINFO MII_RC(100)
#define MII_INVALID_STOREDATA MII_RC(109)
#define MII_INVALID_COREDATA MII_RC(108)
#define SRC_DATABASE 1u   // SourceFlag bits (Source 0 database, 1 default)
#define SRC_DEFAULT 2u

static void count(SyshostInstance *inst, unsigned c, int root) {
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    unsigned first = 0;
    if (root) s->mii_root++;
    else if (c < 64) first = s->mii_db[c]++ == 0;
    else s->mii_db_other++;
    pthread_mutex_unlock(&s->lock);
    if (first) syshost__log(inst, SYSHOST_LOG_INFO, "[mii] IDatabaseService cmd %u (first call)", c);
    else if (!root && c >= 64) syshost__log(inst, SYSHOST_LOG_INFO, "[mii] IDatabaseService cmd %u (unknown: ok, zero output)", c);
}

// The records of a source flag, in the service's order (the database, then the defaults): kind 0 CharInfoElement,
// 1 CharInfo, 2 StoreDataElement, 3 StoreData. Returns the count written, or -1 when the buffer is too small.
static int fill(uint8_t *p, uint64_t size, uint32_t flag, int kind) {
    static const uint32_t esz[4] = {MII_CHARINFO_SIZE + 4, MII_CHARINFO_SIZE, MII_STOREDATA_SIZE + 4, MII_STOREDATA_SIZE};
    int n = 0;
    for (int w = MII_PLACEHOLDER; w < MII_DEFAULTS; w++) {
        if (w == MII_PLACEHOLDER ? !(flag & SRC_DATABASE) : !(flag & SRC_DEFAULT)) continue;
        if ((uint64_t)(n + 1) * esz[kind] > size) return -1;
        uint8_t *e = p + (size_t)n * esz[kind];
        memset(e, 0, esz[kind]);
        if (kind < 2) syshost__mii_charinfo(w, e);
        else syshost__mii_storedata(w, e);
        if (!(kind & 1)) {   // the element's source word
            uint32_t src = w == MII_PLACEHOLDER ? 0 : 1;
            memcpy(e + esz[kind] - 4, &src, 4);
        }
        n++;
    }
    return n;
}
static void get(SyshostInstance *inst, const SyshostReq *req, SyshostResp *resp, int kind) {
    const SyshostBuf *b = hh_out_buf(req, 0);
    uint8_t *p = b ? (uint8_t *)hh_buf(inst, b, 1) : NULL;
    int n = p ? fill(p, b->size, IN32(0), kind) : 0;
    if (n < 0) { resp->result = MII_BUFFER_TOO_SMALL; return; }
    hh_out32(resp, 0, (uint32_t)n);
}
static int is_placeholder(const uint8_t *id) { return !memcmp(id, syshost__mii_placeholder_id(), MII_CREATEID_SIZE); }

static void database(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) {
    (void)st;
    unsigned c = req->cmd;
    uint8_t ci[MII_CHARINFO_SIZE], sd[MII_STOREDATA_SIZE], in[MII_CHARINFO_SIZE];
    count(inst, c, 0);
    switch (c) {
    case 0: case 1: case 20: hh_out8(resp, 0, 0); break;   // IsUpdated(flag), IsFullDatabase, IsBrokenDatabaseWithClearFlag
    case 2: {                                               // GetCount(flag)
        uint32_t f = IN32(0);
        hh_out32(resp, 0, (f & SRC_DATABASE ? 1u : 0u) + (f & SRC_DEFAULT ? MII_DEFAULTS : 0u));
        break;
    }
    case 3: get(inst, req, resp, 0); break;   // Get(flag) -> count, CharInfoElement[]
    case 4: get(inst, req, resp, 1); break;   // Get1(flag) -> count, CharInfo[]
    case 8: get(inst, req, resp, 2); break;   // Get2(flag) -> count, StoreDataElement[]
    case 9: get(inst, req, resp, 3); break;   // Get3(flag) -> count, StoreData[]
    case 5: {                                 // UpdateLatest(CharInfo old, flag) -> CharInfo
        memset(in, 0, sizeof in);
        if (req->data && req->data_size >= MII_CHARINFO_SIZE) memcpy(in, req->data, sizeof in);
        if (!(IN32(MII_CHARINFO_SIZE) & SRC_DATABASE)) { resp->result = MII_NOT_FOUND; break; }
        if (syshost__mii_charinfo_verify(in)) { resp->result = MII_INVALID_CHARINFO; break; }
        if (!is_placeholder(in)) { resp->result = MII_NOT_FOUND; break; }
        syshost__mii_charinfo(MII_PLACEHOLDER, ci);
        if (!memcmp(in, ci, sizeof ci)) { resp->result = MII_NOT_UPDATED; break; }
        hh_out(resp, 0, ci, sizeof ci);
        break;
    }
    case 10: {                                // UpdateLatest1(StoreData old, flag) -> StoreData
        uint8_t old[MII_STOREDATA_SIZE] = {0};
        if (req->data && req->data_size >= MII_STOREDATA_SIZE) memcpy(old, req->data, sizeof old);
        if (!(IN32(MII_STOREDATA_SIZE) & SRC_DATABASE)) { resp->result = MII_NOT_FOUND; break; }
        if (!syshost__mii_storedata_valid(old)) { resp->result = MII_INVALID_STOREDATA; break; }
        if (!is_placeholder(old + MII_COREDATA_SIZE)) { resp->result = MII_NOT_FOUND; break; }
        syshost__mii_storedata(MII_PLACEHOLDER, sd);
        if (!memcmp(old, sd, sizeof sd)) { resp->result = MII_NOT_UPDATED; break; }
        hh_out(resp, 0, sd, sizeof sd);
        break;
    }
    case 6: {                                 // BuildRandom(age, gender, race) -> CharInfo: the default of that gender
        uint32_t age = IN32(0), gender = IN32(4), race = IN32(8);
        if (age > 3 || gender > 2 || race > 3) { resp->result = MII_INVALID_ARGUMENT; break; }
        syshost__mii_charinfo(gender == 1 ? 3 : 0, ci);
        hh_out(resp, 0, ci, sizeof ci);
        break;
    }
    case 7: {                                 // BuildDefault(index) -> CharInfo
        uint32_t i = IN32(0);
        if (i >= MII_DEFAULTS) { resp->result = MII_INVALID_ARGUMENT; break; }
        syshost__mii_charinfo((int)i, ci);
        hh_out(resp, 0, ci, sizeof ci);
        break;
    }
    case 11: {                                // FindIndex(CreateId, bool special) -> s32 (-1: not found)
        uint8_t id[MII_CREATEID_SIZE] = {0};
        if (req->data && req->data_size >= MII_CREATEID_SIZE) memcpy(id, req->data, sizeof id);
        hh_out32(resp, 0, is_placeholder(id) ? 0u : 0xFFFFFFFFu);
        break;
    }
    case 21: {                                // GetIndex(CharInfo) -> s32
        memset(in, 0, sizeof in);
        if (req->data && req->data_size >= MII_CHARINFO_SIZE) memcpy(in, req->data, sizeof in);
        hh_out32(resp, 0, 0xFFFFFFFFu);
        if (syshost__mii_charinfo_verify(in)) resp->result = MII_INVALID_CHARINFO;
        else if (!is_placeholder(in)) resp->result = MII_NOT_FOUND;
        else hh_out32(resp, 0, 0);
        break;
    }
    case 23: syshost__mii_charinfo(MII_PLACEHOLDER, ci); hh_out(resp, 0, ci, sizeof ci); break;   // Convert(Ver3StoreData): the placeholder
    case 24: {                                // ConvertCoreDataToCharInfo(CoreData) -> CharInfo
        uint8_t core[MII_COREDATA_SIZE] = {0};
        if (req->data && req->data_size >= MII_COREDATA_SIZE) memcpy(core, req->data, sizeof core);
        if (!syshost__mii_coredata_valid(core)) { hh_size(resp, MII_CHARINFO_SIZE); resp->result = MII_INVALID_COREDATA; break; }
        uint8_t id[MII_CREATEID_SIZE];
        syshost__mii_charinfo(MII_PLACEHOLDER, ci);
        memcpy(id, ci, sizeof id);
        id[15] = 0x40;   // (a converted record: a fixed id of its own)
        syshost__mii_charinfo_from_core(core, id, ci);
        hh_out(resp, 0, ci, sizeof ci);
        break;
    }
    case 25: {                                // ConvertCharInfoToCoreData(CharInfo) -> CoreData
        uint8_t core[MII_COREDATA_SIZE];
        memset(in, 0, sizeof in);
        if (req->data && req->data_size >= MII_CHARINFO_SIZE) memcpy(in, req->data, sizeof in);
        syshost__mii_core_from_charinfo(in, core);
        hh_out(resp, 0, core, sizeof core);
        break;
    }
    case 19: {                                // Export -> buffer: nothing kept
        const SyshostBuf *b = hh_out_buf(req, 0);
        uint8_t *p = b ? (uint8_t *)hh_buf(inst, b, 1) : NULL;
        if (p) memset(p, 0, b->size);
        break;
    }
    default: hh_size(resp, 0x10); break;      // Move, AddOrReplace, Delete, DestroyFile, DeleteFile, Format, Import,
                                              // SetInterfaceVersion, Append, ...: ok, nothing changes
    }
}
static const HhIface k_database = {"mii:IDatabaseService", database, NULL};

static void mii_root(SyshostInstance *inst, const char *name, const SyshostReq *req, SyshostResp *resp) {
    count(inst, 0, 1);
    if (req->cmd == 0) {   // GetDatabaseService(u32 type) -> IDatabaseService
        syshost__log(inst, SYSHOST_LOG_INFO, "[mii] %s GetDatabaseService(type %u): one placeholder Mii", name, IN32(0));
        hh_return(inst, resp, &k_database, NULL);
    } else {
        syshost__log(inst, SYSHOST_LOG_INFO, "[mii] %s cmd %u (unknown: ok)", name, req->cmd);
        hh_size(resp, 0x10);
    }
}
static void mii_u(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) { (void)st; mii_root(inst, "mii:u", req, resp); }
static void mii_e(SyshostInstance *inst, void *st, const SyshostReq *req, SyshostResp *resp) { (void)st; mii_root(inst, "mii:e", req, resp); }
const HhIface hh_mii_u = {"mii:u", mii_u, NULL};
const HhIface hh_mii_e = {"mii:e", mii_e, NULL};

// The counts of this boot, once (reset or destroy), then cleared.
void hh_mii_reset(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    char line[512];
    pthread_mutex_lock(&s->lock);
    int n = snprintf(line, sizeof line, "[mii] root GetDatabaseService x%u; IDatabaseService", s->mii_root);
    unsigned any = s->mii_root;
    for (unsigned i = 0; i < 64 && n < (int)sizeof line - 16; i++)
        if (s->mii_db[i]) n += snprintf(line + n, sizeof line - (size_t)n, " %u:x%u", i, s->mii_db[i]), any++;
    if (s->mii_db_other && n < (int)sizeof line - 16) snprintf(line + n, sizeof line - (size_t)n, " other:x%u", s->mii_db_other), any++;
    memset(s->mii_db, 0, sizeof s->mii_db);
    s->mii_db_other = s->mii_root = 0;
    pthread_mutex_unlock(&s->lock);
    if (any) syshost__log(inst, SYSHOST_LOG_INFO, "%s", line);
}
