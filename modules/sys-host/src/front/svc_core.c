// src/front/svc_core.c: the library's Horizon services (include/syshost_services.h, CONTRACTS 4.17): on / off, the
// name table, the interface objects, the request helpers and the vsync event. SPDX-License-Identifier: MIT
//
// Each service and each object it hands out (IApplicationProxy, IFile, ...) is one sys-host object of kind
// SYSHOST_OBJ_SVC whose HhObj names its interface. The interfaces live in svc_acc.c, svc_am.c, svc_fs.c, svc_hid.c,
// svc_time.c, svc_misc.c and svc_mii.c; command ids and layouts follow the public Switchbrew service pages and Ryujinx's
// Ryujinx.HLE/HOS/Services (MIT, Ryujinx Team and Contributors). New code; no file copied.
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include "svc.h"
#include "syshost_plat.h"
#include "../plat/plat_internal.h"

// The families of the services list (setting NXGLUE_DEBUG_TEST=services=acc,nfp, or the port's syshost_services_select): one
// bit each. "on" = every IPC family (F_ON; not nfp: the amiibo reader keeps its own switch, CONTRACTS 4.6). mii
// (version 5, shape sdk-rows-2 h): on and auto serve it too, with one placeholder Mii (svc_mii.c); off and a list
// without it do not.
enum { F_ACC, F_AM, F_FS, F_HID, F_SET, F_TIME, F_PCTL, F_AOC, F_CAPS, F_NIM, F_BTM, F_NFP, F_MII, F_COUNT };
static const char *const k_fam[F_COUNT] = {"acc", "am", "fs", "hid", "set", "time", "pctl", "aoc", "caps", "nim", "btm", "nfp", "mii"};
#define F_ON (((1u << F_NFP) - 1u) | 1u << F_MII)
#define F_IPC_ALL F_ON   // the IPC families (every family but nfp)

static const struct { const char *name; const HhIface *iface; unsigned fam; } k_names[] = {
    {"acc:u0", &hh_acc_u0, F_ACC},    {"appletOE", &hh_applet_oe, F_AM}, {"apm", &hh_apm, F_AM},
    {"lm", &hh_lm, F_AM},             {"fsp-srv", &hh_fsp_srv, F_FS},    {"hid", &hh_hid, F_HID},
    {"hid:sys", &hh_hid_sys, F_HID},  {"set", &hh_set, F_SET},           {"set:sys", &hh_set_sys, F_SET},
    {"time:u", &hh_time, F_TIME},     {"time:a", &hh_time, F_TIME},      {"time:s", &hh_time, F_TIME},
    {"pctl", &hh_pctl, F_PCTL},       {"pctl:s", &hh_pctl, F_PCTL},      {"pctl:a", &hh_pctl, F_PCTL},
    {"pctl:r", &hh_pctl, F_PCTL},     {"aoc:u", &hh_aoc_u, F_AOC},       {"caps:u", &hh_caps, F_CAPS},
    {"caps:su", &hh_caps, F_CAPS},    {"nim:eca", &hh_nim_eca, F_NIM},   {"btm:u", &hh_btm_u, F_BTM},
    {"mii:u", &hh_mii_u, F_MII},      {"mii:e", &hh_mii_e, F_MII},
};

static struct SyshostSvc *svc_of(SyshostInstance *inst) {   // (made once; lives until destroy)
    pthread_mutex_lock(&inst->obj_lock);
    if (!inst->svc) {
        struct SyshostSvc *s = (struct SyshostSvc *)calloc(1, sizeof *s);
        if (s) {
            pthread_mutex_init(&s->lock, NULL);
            const char *d = syshost__setting(inst, "NXGLUE_SAVE_DIR");
            snprintf(s->save_root, sizeof s->save_root, "%s", d && *d ? d : "save");
            snprintf(s->ver, sizeof s->ver, "1.0.0");
            s->cfg.display_version = s->ver;
            s->last_file = -1;
        }
        inst->svc = s;
    }
    pthread_mutex_unlock(&inst->obj_lock);
    return inst->svc;
}

// A services list ("acc,nfp"; ',' or ' ' between entries): a family name or one service name of the table selects
// that family. warn: log the entries that name nothing (once, at setup / select; the live lookups stay quiet).
static uint32_t parse_list(SyshostInstance *inst, const char *v, int warn) {
    uint32_t m = 0;
    while (*v) {
        size_t n = strcspn(v, ", ");
        if (n) {
            uint32_t hit = 0;
            for (unsigned f = 0; f < F_COUNT && !hit; f++)
                if (strlen(k_fam[f]) == n && !strncasecmp(v, k_fam[f], n)) hit = 1u << f;
            for (size_t i = 0; i < sizeof k_names / sizeof k_names[0] && !hit; i++)
                if (strlen(k_names[i].name) == n && !strncmp(v, k_names[i].name, n)) hit = 1u << k_names[i].fam;
            if (!hit && warn)
                syshost__log(inst, SYSHOST_LOG_WARN, "[services] services list: %.*s names no service family (acc am fs hid set time pctl aoc caps nim btm nfp mii), skipped", (int)n, v);
            m |= hit;
        }
        v += n;
        v += strspn(v, ", ");
    }
    return m;
}

// The families that answer. The value: NXGLUE_DEBUG_TEST=services (environment, then the profile file's [hos] services), else
// the port's syshost_services_select value, else auto. auto (or empty) = every IPC family when the port called
// syshost_services_setup with port_services 0, else none; on / 1 = every IPC family; off / 0 = none; else a list.
static uint32_t decide(const SyshostInstance *inst, const struct SyshostSvc *s, int warn) {
    const char *v = syshost__setting(inst, "NXGLUE_DEBUG_TEST:services");
    const char *src = "NXGLUE_DEBUG_TEST:services";
    if ((!v || !*v) && s->port_sel[0]) v = s->port_sel, src = "the port's services value";
    if (v && (!strcasecmp(v, "on") || !strcmp(v, "1"))) return F_ON;
    if (v && (!strcasecmp(v, "off") || !strcmp(v, "0"))) return 0;
    if (v && *v && strcasecmp(v, "auto")) {
        uint32_t m = parse_list((SyshostInstance *)inst, v, warn);
        if (m || !warn) return m;
        syshost__log((SyshostInstance *)inst, SYSHOST_LOG_WARN, "[services] %s=%s: not auto / on / off or a services list, auto used", src, v);
    }
    return s->setup && s->cfg.port_services == 0 ? F_ON : 0;
}

static void list_text(uint32_t m, char *out, size_t size) {
    size_t o = 0;
    out[0] = 0;
    for (unsigned f = 0; f < F_COUNT; f++)
        if (m >> f & 1u) o += (size_t)snprintf(out + o, o < size ? size - o : 0, "%s%s", o ? "," : "", k_fam[f]);
}
static void log_state(SyshostInstance *inst, const char *why, uint32_t m) {
    char t[96];
    list_text(m, t, sizeof t);
    syshost__log(inst, SYSHOST_LOG_INFO, "[services] library services %s, families %s (%s)", m & F_IPC_ALL ? "on" : "off",
                 m ? t : "none", why);
}

// The current families (setup: fixed then; before setup: live, so a setting or select made later still counts).
static uint32_t mask_of(const SyshostInstance *inst) {
    static const struct SyshostSvc none;   // (no setup yet: auto = off)
    const struct SyshostSvc *s = inst->svc;
    if (s && s->setup) return s->mask;
    return decide(inst, s ? s : &none, 0);
}

int syshost__services_lists(const SyshostInstance *inst, const char *family) {
    if (!inst || !family) return 0;
    uint32_t m = mask_of(inst);
    for (unsigned f = 0; f < F_COUNT; f++)
        if (!strcmp(family, k_fam[f])) return (int)(m >> f & 1u);
    return 0;
}

int syshost_services_select(SyshostInstance *inst, const char *list) {
    if (!inst) return SYSHOST_E_INVALID;
    struct SyshostSvc *s = svc_of(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    if (list && strlen(list) >= sizeof s->port_sel) return SYSHOST_E_INVALID;
    pthread_mutex_lock(&s->lock);
    snprintf(s->port_sel, sizeof s->port_sel, "%s", list ? list : "");
    uint32_t m = decide(inst, s, 1);
    if (s->setup) s->mask = m;
    pthread_mutex_unlock(&s->lock);
    char why[160];
    snprintf(why, sizeof why, "port services value %s", list && *list ? list : "(none)");
    log_state(inst, why, m);
    return (m & F_IPC_ALL) ? 1 : 0;
}

int syshost_services_setup(SyshostInstance *inst, const SyshostServicesConfig *cfg) {
    if (!inst || !cfg || cfg->size < offsetof(SyshostServicesConfig, vibration) + sizeof cfg->vibration) return SYSHOST_E_INVALID;
    struct SyshostSvc *s = svc_of(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    pthread_mutex_lock(&s->lock);
    memset(&s->cfg, 0, sizeof s->cfg);
    memcpy(&s->cfg, cfg, cfg->size < sizeof s->cfg ? cfg->size : sizeof s->cfg);
    snprintf(s->ver, sizeof s->ver, "%s", cfg->display_version && *cfg->display_version ? cfg->display_version : "1.0.0");
    s->cfg.display_version = s->ver;
    // v4: the game-data message's texts (copied; a version-3 config reads them as NULL)
    snprintf(s->gd_expected, sizeof s->gd_expected, "%s", s->cfg.romfs_expected ? s->cfg.romfs_expected : "");
    snprintf(s->gd_extract, sizeof s->gd_extract, "%s", s->cfg.romfs_extract ? s->cfg.romfs_extract : "");
    snprintf(s->gd_app, sizeof s->gd_app, "%s", s->cfg.app_name ? s->cfg.app_name : "");
    s->cfg.romfs_expected = s->gd_expected, s->cfg.romfs_extract = s->gd_extract, s->cfg.app_name = s->gd_app;
    const char *lf = syshost__setting(inst, "SYSHOST_LOG_FILES");
    s->log_files = lf && *lf && strcmp(lf, "0") && strcasecmp(lf, "off") && strcasecmp(lf, "false");
    s->setup = 1;
    s->mask = decide(inst, s, 1);
    uint32_t m = s->mask;
    pthread_mutex_unlock(&s->lock);
    char why[200];
    snprintf(why, sizeof why, "port services %u, title %016llx, version %s, save %s, game-data floor %u files", cfg->port_services,
             (unsigned long long)cfg->title_id, s->ver, s->save_root, s->cfg.romfs_files_min);
    log_state(inst, why, m);
    return (m & F_IPC_ALL) ? 1 : 0;
}

int syshost_services_defaults(SyshostInstance *inst, const SyshostServicesConfig *d) {
    if (!inst || (d && d->size < offsetof(SyshostServicesConfig, vibration) + sizeof d->vibration)) return SYSHOST_E_INVALID;
    struct SyshostSvc *s = svc_of(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    pthread_mutex_lock(&s->lock);
    memset(&s->def, 0, sizeof s->def);
    if (d) {
        s->def.size = (uint32_t)sizeof s->def, s->def.ctx = d->ctx;
        s->def.romfs_open = d->romfs_open, s->def.quit = d->quit, s->def.vibration = d->vibration;
    }
    pthread_mutex_unlock(&s->lock);
    syshost__log(inst, SYSHOST_LOG_DEBUG, "[services] defaults: romfs_open %s, quit %s, vibration %s",
                 d && d->romfs_open ? "set" : "none", d && d->quit ? "set" : "none", d && d->vibration ? "set" : "none");
    return SYSHOST_OK;
}

int syshost_services_on(const SyshostInstance *inst) {
    return inst && (mask_of(inst) & F_IPC_ALL) ? 1 : 0;
}

uint32_t syshost__svc_open(SyshostInstance *inst, const char *name) {
    for (size_t i = 0; i < sizeof k_names / sizeof k_names[0]; i++) {
        if (strcmp(k_names[i].name, name)) continue;
        if (!(mask_of(inst) >> k_names[i].fam & 1u)) return 0;
        HhObj *ob = (HhObj *)calloc(1, sizeof *ob);
        if (!ob) return 0;
        ob->iface = k_names[i].iface;
        uint32_t id = syshost__object_new(inst, SYSHOST_OBJ_SVC, ob);
        if (!id) free(ob);
        return id;
    }
    return 0;
}

int syshost__svc_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp) {
    HhObj *ob = (HhObj *)o->p;
    if (!ob || !ob->iface) return SYSHOST_E_NOT_FOUND;
    resp->result = 0;
    ob->iface->fn(inst, ob->state, req, resp);
    return SYSHOST_OK;
}

void syshost__svc_release(SyshostInstance *inst, SyshostObject *o) {
    HhObj *ob = (HhObj *)o->p;
    if (!ob) return;
    if (ob->iface && ob->iface->release) ob->iface->release(inst, ob->state);
    free(ob);
}

void hh_return(SyshostInstance *inst, SyshostResp *resp, const HhIface *iface, void *state) {
    HhObj *ob = (HhObj *)calloc(1, sizeof *ob);
    uint32_t id = 0;
    if (ob) {
        ob->iface = iface, ob->state = state;
        id = resp->nobjects < 8 ? syshost__object_new(inst, SYSHOST_OBJ_SVC, ob) : 0;
    }
    if (!id) {
        if (iface->release) iface->release(inst, state);
        free(ob);
        syshost__log(inst, SYSHOST_LOG_ERROR, "[services] %s: no object (table full)", iface->name);
        resp->result = HH_RC(10, 1);   // (sf: out of resources)
        return;
    }
    resp->objects[resp->nobjects++] = id;
}

uint32_t hh_event(SyshostInstance *inst) {
    uint32_t r = 0;
    if (inst->host.event_create) inst->host.event_create(inst->host.ctx, &r);
    return r;
}

void hh_copy_handle(SyshostResp *resp, uint32_t h) {
    if (resp->ncopy < 8) resp->copy_handles[resp->ncopy++] = h;
}

void hh_ok_log(SyshostInstance *inst, const char *iface, const SyshostReq *req, SyshostResp *resp) {
    syshost__log(inst, SYSHOST_LOG_DEBUG, "[services] %s cmd %u (ok)", iface, req->cmd);
    hh_size(resp, 0x10);
}

void *hh_buf(SyshostInstance *inst, const SyshostBuf *b, int write) {
    if (!b || !b->addr || !b->size) return NULL;
    void *p = inst->host.g2h(inst->host.ctx, b->addr, b->size, write);
    if (p && write && inst->host.os_write) inst->host.os_write(inst->host.ctx, b->addr, b->size);
    return p;
}
const SyshostBuf *hh_out_buf(const SyshostReq *req, int i) {
    if (i < req->nb && i < 8 && req->b[i].size) return &req->b[i];
    if (i < req->nc && i < 8 && req->c[i].size) return &req->c[i];
    return NULL;
}
const SyshostBuf *hh_in_buf(const SyshostReq *req, int i) {
    if (i < req->na && i < 8 && req->a[i].size) return &req->a[i];
    if (i < req->nx && i < 8 && req->x[i].size) return &req->x[i];
    return NULL;
}

// ---- the vsync event: one timer for the instance (the back-end clock: a real thread, or the tests' fake clock)
#define VSYNC_NS 16666667ull
static void vsync_tick(void *user) {
    SyshostInstance *inst = (SyshostInstance *)user;
    struct SyshostSvc *s = inst->svc;
    pthread_mutex_lock(&s->lock);
    s->vsync_count++;
    uint32_t ev = s->vsync_event;
    pthread_mutex_unlock(&s->lock);
    if (ev && inst->host.event_signal) inst->host.event_signal(inst->host.ctx, ev);
}

int syshost_vsync_event(SyshostInstance *inst, uint32_t *readable) {
    if (!inst || !readable) return SYSHOST_E_INVALID;
    struct SyshostSvc *s = svc_of(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    if (!inst->host.event_create) return SYSHOST_E_NOT_FOUND;
    pthread_mutex_lock(&s->lock);
    if (!s->vsync_event) {
        uint32_t r = 0, id = inst->host.event_create(inst->host.ctx, &r);
        if (id) s->vsync_event = id, s->vsync_readable = r;
    }
    uint32_t r = s->vsync_readable, ev = s->vsync_event;
    int start = ev && !s->vsync_timer;
    pthread_mutex_unlock(&s->lock);
    if (!ev) return SYSHOST_E_NOT_FOUND;
    if (start && inst->back.clock && inst->back.clock->timer_start) {
        static const SyshostBackRealtimeHooks rt = {hh_plat_bench_vsync_mark, syshost_plat_now_ns, syshost_plat_sleep_until_ns};
        syshost__back_set_realtime_hooks(&rt);
        uint32_t t = inst->back.clock->timer_start(inst->back.clock->ctx, HH_VSYNC_TIMER_NAME, VSYNC_NS, vsync_tick, inst);
        pthread_mutex_lock(&s->lock);
        s->vsync_timer = t;
        pthread_mutex_unlock(&s->lock);
        syshost__log(inst, SYSHOST_LOG_INFO, "[vi] vsync event %u: 60 Hz timer %s", r, t ? "started" : "FAILED");
    }
    *readable = r;
    return SYSHOST_OK;
}

// reset (the guest's handles are gone; the timer keeps running, its event is made again on the next call)
void syshost__svc_reset(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    if (!s) return;
    hh_am_reset(inst);
    hh_fs_reset(inst);
    hh_hid_reset(inst);
    hh_time_reset(inst);
    hh_mii_reset(inst);
    pthread_mutex_lock(&s->lock);
    s->vsync_event = s->vsync_readable = 0;
    pthread_mutex_unlock(&s->lock);
}

void syshost__svc_destroy(SyshostInstance *inst) {
    struct SyshostSvc *s = inst->svc;
    if (!s) return;
    if (s->vsync_timer && inst->back.clock && inst->back.clock->timer_stop) inst->back.clock->timer_stop(inst->back.clock->ctx, s->vsync_timer);
    hh_fs_reset(inst);   // (the RomFS)
    hh_mii_reset(inst);  // (the boot's mii counts)
    pthread_mutex_destroy(&s->lock);
    free(s);
    inst->svc = NULL;
}
