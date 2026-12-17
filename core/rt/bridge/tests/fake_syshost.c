// A fake sys-host (see fake_syshost.h). Services: "audren:u" and "audout:u". Commands on any object:
//   0: a new object; 1: an event (host.event_create) as a copy handle, its id in the data; 2: echo the data + one
//   move handle 0x77; 3: answer SYSHOST_E_UNIMPLEMENTED. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fake_syshost.h"
#include "syshost_services.h"
#include "syshost_nfp.h"
#include "syshost_plat.h"

FakeHos fake_hos;
struct SyshostInstance { int dummy; };
static struct SyshostInstance one;

static int32_t fake_sdk_add(const NxSdkEnv *env, uint64_t a, uint64_t b) { (void)env; return (int32_t)(a + b); }
static const NxSdkRow fake_sdk_rows[] = { NX_SDK_ROW("util", NX_SDK_L0, "_ZN4fake3addEii", "ii>i", fake_sdk_add) };
const NxSdkRow *syshost_sdk_table(uint32_t *count) { *count = 1; return fake_sdk_rows; }
SyshostSync fake_sync;
int fake_sync_sets;
int syshost_set_sync(SyshostInstance *inst, const SyshostSync *s) { (void)inst; if (s) fake_sync = *s; fake_sync_sets++; return SYSHOST_OK; }

const char *syshost_version_string(void) { return "sys-host fake"; }
const char *syshost_result_name(int r) { return r == SYSHOST_E_UNIMPLEMENTED ? "SYSHOST_E_UNIMPLEMENTED" : r ? "SYSHOST_E_?" : "SYSHOST_OK"; }
int syshost_create(const SyshostConfig *cfg, SyshostInstance **out) {
    if (!cfg || !out || !cfg->host || !NXGLUE_ABI_OK(cfg->abi)) return SYSHOST_E_ABI;
    if (!cfg->host->fatal || !cfg->host->guest_alloc || !cfg->host->g2h) return SYSHOST_E_INVALID;
    fake_hos.cfg = *cfg;
    fake_hos.host = *cfg->host;
    fake_hos.creates++;
    fake_hos.next_obj = 1;
    *out = &one;
    return SYSHOST_OK;
}
void syshost_plat_set_fault_note(bool (*note)(uint64_t fault_addr)) { fake_hos.fault_note = note; }
// (the bridge hands this to sys-host / audio-host as os_write: the platform layer is not linked in this test)
void syshost_plat_os_write(uint64_t addr, uint64_t size) { (void)addr, (void)size; }
int syshost_services_select(SyshostInstance *inst, const char *list) {
    (void)inst;
    snprintf(fake_hos.services, sizeof fake_hos.services, "%s", list ? list : "");
    fake_hos.selects++;
    return 1;
}
int syshost_nfp_setup(SyshostInstance *inst, const SyshostNfpConfig *cfg) {
    (void)inst;
    fake_hos.nfp_setups++, fake_hos.nfp_enable = (int)cfg->enable;
    return SYSHOST_OK;
}
void syshost_destroy(SyshostInstance *inst) { if (inst) fake_hos.destroys++; }
int syshost_reset(SyshostInstance *inst) {
    if (!inst) return SYSHOST_E_INVALID;
    fake_hos.resets++;
    __atomic_store_n(&fake_hos.nevents, 0, __ATOMIC_SEQ_CST);
    return SYSHOST_OK;
}
uint32_t syshost_service_open(SyshostInstance *inst, const char *name) {
    if (!inst || (strcmp(name, "audren:u") && strcmp(name, "audout:u"))) return 0;
    fake_hos.opens++;
    return fake_hos.next_obj++;
}
int syshost_object_request(SyshostInstance *inst, uint32_t object, const SyshostReq *req, SyshostResp *resp) {
    (void)object;
    if (!inst || !req || !resp || req->size != sizeof *req || resp->size != sizeof *resp) return SYSHOST_E_INVALID;
    fake_hos.requests++;
    fake_hos.last_req = *req;
    if (req->data && req->data_size <= sizeof fake_hos.last_data) {
        memcpy(fake_hos.last_data, req->data, req->data_size);
        fake_hos.last_req.data = fake_hos.last_data;
    }
    switch (req->cmd) {
    case 0: resp->objects[resp->nobjects++] = fake_hos.next_obj++; break;
    case 1: {
        uint32_t readable = 0, id = fake_hos.host.event_create(fake_hos.host.ctx, &readable);
        resp->copy_handles[resp->ncopy++] = readable;
        memcpy(resp->data, &id, 4);
        resp->data_size = 4;
        uint32_t n = __atomic_load_n(&fake_hos.nevents, __ATOMIC_SEQ_CST);
        if (n < 16) { fake_hos.events[n] = id; __atomic_store_n(&fake_hos.nevents, n + 1, __ATOMIC_SEQ_CST); }
        break;
    }
    case 2:
        memcpy(resp->data, req->data, req->data_size);
        resp->data_size = req->data_size;
        resp->move_handles[resp->nmove++] = 0x77;
        resp->result = 0x1A;
        break;
    default: return SYSHOST_E_UNIMPLEMENTED;
    }
    return SYSHOST_OK;
}
void syshost_object_release(SyshostInstance *inst, uint32_t object) { if (inst && object < 64) fake_hos.released[object]++; }

// syshost_services_defaults (services v4, proposal sys-host/20261206-fs-open-hook): nxrt_bridge_hos_init sets the
// default romfs_open / vibration hooks; the fake records them. The real hooks reach bridge/romfs.c and input-host,
// which this test does not link: inert stand-ins (t_bridge_romfs tests the real open).
#include "syshost_paths.h"
#include "syshost_romfs.h"
#include "syshost_gamedata.h"
#include "guest/inputhost_sdk.h"
SyshostServicesConfig fake_hos_defaults;
int syshost_services_defaults(SyshostInstance *inst, const SyshostServicesConfig *d) {
    if (!inst) return SYSHOST_E_INVALID;
    memset(&fake_hos_defaults, 0, sizeof fake_hos_defaults);
    if (d) fake_hos_defaults = *d;
    return SYSHOST_OK;
}
const char *syshost_paths_data_root(void) { return ""; }
void inputhost_guest_vibration(struct InputhostInstance *ih, uint32_t handle, float lo, float hi) { (void)ih, (void)handle, (void)lo, (void)hi; }
SyshostRomfs *syshost_romfs_open(const SyshostRomfsOpen *o, char *why, size_t n) { (void)o; if (why && n) snprintf(why, n, "fake"); return NULL; }
SyshostRomfs *syshost_gamedata_open(const SyshostGamedataOpen *o, char *why, size_t n) { (void)o; if (why && n) snprintf(why, n, "fake"); return NULL; }
int64_t syshost_romfs_find(const SyshostRomfs *r, const char *path) { (void)r, (void)path; return -1; }
int32_t syshost_romfs_file_layer(const SyshostRomfs *r, uint32_t i) { (void)r, (void)i; return -1; }
int syshost_romfs_file_replaced(const SyshostRomfs *r, uint32_t i) { (void)r, (void)i; return 0; }
