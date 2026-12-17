// src/front/svc.h: the library's Horizon services (include/syshost_services.h, CONTRACTS 4.17): the shared state, the
// interface objects and the request helpers. SPDX-License-Identifier: MIT
#ifndef SYSHOST_FRONT_SVC_H
#define SYSHOST_FRONT_SVC_H
#include <stdint.h>
#include <string.h>
#include "internal.h"
#include "syshost_services.h"

// Horizon results: module | description << 9
#define HH_RC(mod, desc) ((uint32_t)(mod) | ((uint32_t)(desc) << 9))

// An interface: one handler per Horizon interface (IApplicationProxy, IFile, ...); state is the object's own (or NULL).
typedef struct HhIface {
    const char *name;
    void (*fn)(SyshostInstance *inst, void *state, const SyshostReq *req, SyshostResp *resp);
    void (*release)(SyshostInstance *inst, void *state);   // the guest closed the object (NULL: nothing to free)
} HhIface;
typedef struct HhObj { const HhIface *iface; void *state; } HhObj;   // SyshostObject.p of a SYSHOST_OBJ_SVC object

#define HH_TIME_SHMEM 0x1000u
#define HH_HID_SHMEM 0x40000u
#define HH_AM_QUEUE 16

struct SyshostSvc {
    pthread_mutex_t lock;
    int setup;                           // syshost_services_setup called
    uint32_t mask;                       // after setup: the families that answer (svc_core.c F_*)
    char port_sel[128];                  // syshost_services_select: the port's services value ("" none)
    SyshostServicesConfig cfg;           // (display_version points at ver)
    char ver[16];
    char save_root[1024];                // NXGLUE_SAVE_DIR ("save", relative to the data root = the working directory)
    // am (svc_am.c): the message queue and its event (the guest's handle readable side)
    uint32_t msg_event, msg_readable;
    uint32_t msg[HH_AM_QUEUE];
    int nmsg, preselected_popped;
    // fsp-srv (svc_fs.c): the game's RomFS, once per boot
    struct SyshostRomfs *romfs;
    int romfs_tried;
    uint64_t rom_reads, rom_bytes;
    SyshostServicesConfig def;           // syshost_services_defaults: the hooks a NULL in cfg falls back to (v4)
    char gd_expected[256], gd_extract[256], gd_app[96];   // the game-data message's texts (cfg points here, v4)
    int64_t last_file;                   // the RomFS file of the last Read (-1 none): the romfs_file hook / LOG_FILES
    int log_files;                       // SYSHOST_LOG_FILES (read at setup)
    // hid (svc_hid.c)
    uint32_t hid_shmem;                  // the handle (0: not made this boot)
    uint8_t *hid_map;                    // host view once mapped
    uint32_t hold_type;                  // NpadJoyHoldType (0 vertical)
    // time (svc_time.c)
    uint32_t time_shmem;
    // mii (svc_mii.c): command counts of this boot
    uint32_t mii_db[64], mii_db_other, mii_root;
    // vsync (svc_core.c)
    uint32_t vsync_timer, vsync_event, vsync_readable;
    uint64_t vsync_count;
};

// svc_core.c
uint32_t syshost__svc_open(SyshostInstance *inst, const char *name);   // 0: not one of ours, or the services are off
int syshost__svc_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp);
void syshost__svc_release(SyshostInstance *inst, SyshostObject *o);
void syshost__svc_reset(SyshostInstance *inst);
void syshost__svc_destroy(SyshostInstance *inst);
void hh_return(SyshostInstance *inst, SyshostResp *resp, const HhIface *iface, void *state);   // a new object in the answer
uint32_t hh_event(SyshostInstance *inst);                // a fresh event's readable handle (0: none); nobody signals it
void hh_copy_handle(SyshostResp *resp, uint32_t h);
void hh_ok_log(SyshostInstance *inst, const char *iface, const SyshostReq *req, SyshostResp *resp);   // ok, 0x10 zero bytes
void *hh_buf(SyshostInstance *inst, const SyshostBuf *b, int write);   // host view of a buffer (write: os_write first)
const SyshostBuf *hh_out_buf(const SyshostReq *req, int i);          // the i-th B (else C) buffer, NULL if none
const SyshostBuf *hh_in_buf(const SyshostReq *req, int i);           // the i-th A (else X) buffer, NULL if none

// the interfaces of each file (svc_*.c): the service roots
extern const HhIface hh_acc_u0, hh_applet_oe, hh_apm, hh_lm, hh_fsp_srv, hh_hid, hh_hid_sys, hh_set, hh_set_sys, hh_time,
    hh_pctl, hh_aoc_u, hh_caps, hh_nim_eca, hh_btm_u, hh_mii_u, hh_mii_e;
void hh_am_reset(SyshostInstance *inst);
void hh_fs_reset(SyshostInstance *inst);
void hh_hid_reset(SyshostInstance *inst);
void hh_time_reset(SyshostInstance *inst);
void hh_mii_reset(SyshostInstance *inst);   // logs the boot's mii counts once, then clears them
// a message for the player (src/plat/common.c): stderr, then the port's show_fatal box (SyshostPlatConfig) if any
void syshost__plat_message(const char *title, const char *text);

// input words (little-endian guest data; short input reads as zero)
static inline uint64_t hh_in(const SyshostReq *req, uint32_t off, uint32_t n) {
    uint64_t v = 0;
    if (req->data && off < req->data_size) memcpy(&v, req->data + off, n <= req->data_size - off ? n : req->data_size - off);
    return v;
}
#define IN32(off) ((uint32_t)hh_in(req, (off), 4))
#define IN64(off) (hh_in(req, (off), 8))
static inline void hh_out(SyshostResp *resp, uint32_t off, const void *v, uint32_t n) {
    if (off + n > sizeof resp->data) return;
    if (resp->data_size < off) memset(resp->data + resp->data_size, 0, off - resp->data_size);
    memcpy(resp->data + off, v, n);
    if (resp->data_size < off + n) resp->data_size = off + n;
}
static inline void hh_out32(SyshostResp *resp, uint32_t off, uint32_t v) { hh_out(resp, off, &v, 4); }
static inline void hh_out64(SyshostResp *resp, uint32_t off, uint64_t v) { hh_out(resp, off, &v, 8); }
static inline void hh_out8(SyshostResp *resp, uint32_t off, uint8_t v) { hh_out(resp, off, &v, 1); }
static inline void hh_size(SyshostResp *resp, uint32_t n) {   // n zero bytes at least (as the ports' resp_size)
    if (n > sizeof resp->data) n = sizeof resp->data;
    if (resp->data_size < n) { memset(resp->data + resp->data_size, 0, n - resp->data_size); resp->data_size = n; }
}
#endif
