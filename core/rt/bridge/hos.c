// sys-host on core/rt: the host table on the kernel and the IPC provider (CONTRACTS 7). Replaces each port's
// hos/glue.c (the host table, the one instance) and the IPC adapter of hos/audio.c (requests copied field by field
// into SyshostReq and back; new objects come back as provider objects; the last close releases the object).
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nxglue_rt_bridge.h"
#include "syshost_sdk.h"
#include "syshost_plat.h"
#include "syshost_services.h"
#include "syshost_nfp.h"
#include "syshost_paths.h"
#include "guest/inputhost_sdk.h"   // (inputhost_guest_vibration: the default vibration hook)
#include "bridge_internal.h"

static SyshostInstance *g_inst;
static NxrtHosBridgeConfig g_cfg;
static SyshostHost g_host;
static AudiohostInstance *g_audio;   // (audio.c's, when the port made one: handed to sys-host)
void nxrt_bridge__set_audio(AudiohostInstance *a) { g_audio = a; }
static void (*g_audio_hook)(const char *object, uint32_t cmd);   // (audio.c's, when it made the output: no link to audio.o here)
void nxrt_bridge__set_audio_hook(void (*fn)(const char *object, uint32_t cmd)) { g_audio_hook = fn; }

// ---- kernel objects of this boot (sys-host knows them by id = slot + 1 + generation * ID_GEN). Signals come from
// sys-host's own timer threads at any time, a teardown included: the table lock is taken before the kernel's (never
// the reverse), and a signal on an id of a dead boot finds nothing.
// Reuse (fixed-limits census 11-27 #10): the slots fill in order, as before (ids 1, 2, ... of a boot are unchanged).
// Once all MAX_EVENTS are taken, a create first frees the slots whose readable handle the guest has closed (no guest
// handle names the event any more: nxrt__host_obj_named) and takes one of those; the slot's generation goes up, so a
// late signal on the old id finds nothing. Shared memory likewise. "[hos] bridge tables" lines name each reuse round.
#define MAX_EVENTS 1024
#define MAX_SHMEM 64
#define ID_GEN 2048u   // (> MAX_EVENTS: the slot is id % ID_GEN - 1)
static pthread_mutex_t ev_lock = PTHREAD_MUTEX_INITIALIZER;
static NxrtEvent *g_ev[MAX_EVENTS];
static uint32_t g_ev_rd[MAX_EVENTS], g_ev_wr[MAX_EVENTS], g_ev_gen[MAX_EVENTS];   // (the handles made with it, the slot's generation)
static uint32_t g_nev;            // slots used so far this boot (the high-water mark)
static uint32_t g_ev_free[MAX_EVENTS], g_nev_free;   // reclaimed slots
static uint64_t g_ev_reused, g_sh_reused;
typedef struct ShWrap { void (*on_map)(void *user, void *host, uint64_t size); void *user; NxrtShmem *s; uint32_t h; } ShWrap;
static ShWrap *g_sh[MAX_SHMEM];
static uint32_t g_nsh;
static NxrtEvent *ev_of(uint32_t id) {   // (ev_lock) NULL: no live event has this id
    uint32_t slot = id % ID_GEN;
    if (!slot || slot > g_nev) return NULL;
    slot--;
    return g_ev_gen[slot] == id / ID_GEN ? g_ev[slot] : NULL;
}
static void ev_reclaim(void) {   // (ev_lock) table full: free the events no guest handle names
    uint32_t n0 = g_nev_free;
    for (uint32_t i = 0; i < g_nev; i++)
        if (g_ev[i] && !nxrt__host_obj_named(g_ev[i], g_ev_rd[i])) {
            nxrt__host_handle_close_if(g_ev[i], g_ev_wr[i]);   // (the writable side, which the guest never had)
            nxrt_event_release(g_ev[i]);
            g_ev[i] = NULL, g_ev_gen[i]++;
            g_ev_free[g_nev_free++] = i;
        }
    static uint64_t rounds;   // (a full table with nothing to free scans at every create: logged at 1, 2, 4, ... such rounds)
    if (g_nev_free == n0) {
        rounds++;
        if (rounds & (rounds - 1)) return;
    }
    char t[160];
    snprintf(t, sizeof t, "[hos] bridge tables: event table full (%u): %u closed events freed, %llu reused so far\n", MAX_EVENTS,
             g_nev_free - n0, (unsigned long long)g_ev_reused);
    nxrt_host_log(t);
}


static void h_log(void *ctx, int level, const char *msg) {
    (void)ctx, (void)level;
    char t[1024];
    size_t n = strlen(msg);
    snprintf(t, sizeof t, "%s%s", msg, n && msg[n - 1] == '\n' ? "" : "\n");
    nxrt_host_log(t);
}
static void h_fatal(void *ctx, const char *msg) {
    (void)ctx;
    char t[1024];
    snprintf(t, sizeof t, "%s\n", msg);
    nxrt_host_fatal(t);
}
static void *h_alloc(void *ctx, uint64_t size, uint64_t align, uint64_t *ga) {   // guest-visible, given back by a reset
    (void)ctx;
    if (align < 16) align = 16;
    if (align & (align - 1)) return NULL;
    uint8_t *p = nxrt_hle_alloc(size + align - 16);
    if (!p) return NULL;
    uint64_t a = ((uint64_t)(uintptr_t)p + align - 1) & ~(align - 1);
    if (ga) *ga = a;
    return nxrt_g2h(a);
}
static void h_free(void *ctx, uint64_t ga) { (void)ctx, (void)ga; }
static void *h_g2h(void *ctx, uint64_t ga, uint64_t size, int write) { (void)ctx, (void)size, (void)write; return ga ? nxrt_g2h(ga) : NULL; }
// before sys-host (or an SDK row) writes guest pages: the platform layer's soft write tracking releases them (a no-op
// when it is off; hardware tracking takes the fault instead)
static void h_os_write(void *ctx, uint64_t ga, uint64_t size) { (void)ctx; syshost_plat_os_write(ga, size); }

static uint32_t h_event_create(void *ctx, uint32_t *readable) {
    (void)ctx;
    uint32_t w = 0, rd = 0;   // (both handles, as the ports made them: the guest's handle numbers stay as before)
    NxrtEvent *e = nxrt_event_create(&w, readable ? &rd : NULL);
    if (readable) *readable = rd;
    pthread_mutex_lock(&ev_lock);
    if (g_nev == MAX_EVENTS && !g_nev_free) ev_reclaim();
    uint32_t id = 0, slot = 0;
    if (g_nev < MAX_EVENTS) slot = g_nev++, id = slot + 1;
    else if (g_nev_free) slot = g_ev_free[--g_nev_free], id = slot + 1 + g_ev_gen[slot] * ID_GEN, g_ev_reused++;
    if (id) g_ev[slot] = e, g_ev_rd[slot] = rd, g_ev_wr[slot] = w;
    pthread_mutex_unlock(&ev_lock);
    if (!id) { nxrt_host_log("[hos] event table full: an event that is never signalled\n"); nxrt_event_release(e); }
    return id;
}
uint32_t nxrt_bridge__event_create(uint32_t *readable) { return h_event_create(NULL, readable); }
uint64_t nxrt_bridge__events_live(void) {
    pthread_mutex_lock(&ev_lock);
    uint64_t n = 0;
    for (uint32_t i = 0; i < g_nev; i++) n += g_ev[i] != NULL;
    pthread_mutex_unlock(&ev_lock);
    return n;
}
static void h_event_signal(void *ctx, uint32_t id) {
    (void)ctx;
    pthread_mutex_lock(&ev_lock);
    NxrtEvent *e = ev_of(id);
    if (e) nxrt_event_signal(e);
    pthread_mutex_unlock(&ev_lock);
}
void nxrt_bridge__event_signal(uint32_t id) { h_event_signal(NULL, id); }
static void h_event_clear(void *ctx, uint32_t id) {
    (void)ctx;
    pthread_mutex_lock(&ev_lock);
    NxrtEvent *e = ev_of(id);
    if (e) nxrt_event_clear(e);
    pthread_mutex_unlock(&ev_lock);
}
static void sh_on_map(void *user, uint64_t guest_addr, uint64_t size) {
    ShWrap *w = user;
    if (w->on_map) w->on_map(w->user, nxrt_g2h(guest_addr), size);
}
static uint32_t h_shmem_create(void *ctx, uint64_t size, void (*on_map)(void *, void *, uint64_t), void *user) {
    (void)ctx;
    ShWrap *w = calloc(1, sizeof *w);
    if (!w) return 0;
    w->on_map = on_map, w->user = user;
    uint32_t h = 0;
    pthread_mutex_lock(&ev_lock);
    if (g_nsh == MAX_SHMEM) {   // full: free the blocks no guest handle names (as the events)
        uint32_t k = 0;
        for (uint32_t i = 0; i < g_nsh; i++) {
            if (!nxrt__host_obj_named(g_sh[i]->s, g_sh[i]->h)) { nxrt_shmem_release(g_sh[i]->s); free(g_sh[i]); g_sh_reused++; }
            else g_sh[k++] = g_sh[i];
        }
        char t[128];
        snprintf(t, sizeof t, "[hos] bridge tables: shared memory table full (%u): %u closed blocks freed\n", MAX_SHMEM, g_nsh - k);
        nxrt_host_log(t);
        g_nsh = k;
    }
    if (g_nsh < MAX_SHMEM) {
        w->s = nxrt_shmem_create(size, sh_on_map, w, &h);
        w->h = h;
        g_sh[g_nsh++] = w;
    }
    pthread_mutex_unlock(&ev_lock);
    if (!w->s) { free(w); nxrt_host_log("[hos] shared memory table full\n"); }
    return h;
}
static int h_tmem_resolve(void *ctx, uint32_t handle, uint64_t *ga, uint64_t *size) {
    (void)ctx;
    return nxrt_tmem_resolve(handle, ga, size) ? SYSHOST_OK : SYSHOST_E_NOT_FOUND;
}
static void h_block_begin(void *ctx) { (void)ctx; nxrt_block_begin(); }
static void h_block_end(void *ctx) { (void)ctx; nxrt_block_end(); }
static void h_thread_name(void *ctx, const char *name) { (void)ctx; nxrt_host_thread_name(name); }

// ---- the provider
static const char *child_name(const char *parent, uint32_t cmd) {   // (Horizon interface names, for logs and before_request)
    if (!strcmp(parent, "audren:u")) return cmd == 0 ? "IAudioRenderer" : "IAudioDevice";
    if (!strcmp(parent, "audout:u")) return "IAudioOut";
    if (!strcmp(parent, "hwopus")) return "IHardwareOpusDecoder";
    return "syshost-object";
}
static void copy_bufs(SyshostBuf *d, const NxrtIpcBuf *s, int n) {
    for (int i = 0; i < n && i < 8; i++) d[i].addr = s[i].addr, d[i].size = s[i].size;
}
static uint32_t p_open(void *ctx, const char *name) { (void)ctx; return g_inst ? syshost_service_open(g_inst, name) : 0; }
static void p_request(void *ctx, NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) {
    (void)ctx;
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = req->type, q.cmd = req->cmd, q.data = req->data, q.data_size = req->data_size, q.pid = req->pid;
    memcpy(q.copy_handles, req->copy_handles, sizeof q.copy_handles), q.ncopy = req->ncopy;
    memcpy(q.move_handles, req->move_handles, sizeof q.move_handles), q.nmove = req->nmove;
    copy_bufs(q.x, req->x, req->nx), q.nx = req->nx;
    copy_bufs(q.a, req->a, req->na), q.na = req->na;
    copy_bufs(q.b, req->b, req->nb), q.nb = req->nb;
    copy_bufs(q.c, req->c, req->nc), q.nc = req->nc;
    if (g_audio_hook) g_audio_hook(s->name, req->cmd);   // (audio.c: the bridge-made output's live menu values)
    if (g_cfg.before_request) g_cfg.before_request(g_cfg.ctx, g_inst, s->name, req->cmd);
    SyshostResp r;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    int rc = syshost_object_request(g_inst, s->object, &q, &r);
    if (rc != SYSHOST_OK) {
        char t[256];
        snprintf(t, sizeof t, "[hos] %s cmd %u: %s (answered ok)\n", s->name, req->cmd, syshost_result_name(rc));
        nxrt_host_log(t);
        return;
    }
    resp->result = r.result;
    if (r.data_size) {
        uint32_t n = r.data_size < sizeof resp->data ? r.data_size : (uint32_t)sizeof resp->data;
        memcpy(resp->data, r.data, n);
        nxrt_resp_size(resp, n);
    }
    for (int i = 0; i < r.ncopy && i < 8 && resp->ncopy < 8; i++) resp->copy_handles[resp->ncopy++] = r.copy_handles[i];
    for (int i = 0; i < r.nmove && i < 8 && resp->nmove < 8; i++) resp->move_handles[resp->nmove++] = r.move_handles[i];
    for (int i = 0; i < r.nobjects && i < 8; i++) nxrt_ipc_return_object(resp, nxrt_provider_object(s, r.objects[i], child_name(s->name, req->cmd)));
}
static void p_release(void *ctx, uint32_t object) { (void)ctx; if (g_inst) syshost_object_release(g_inst, object); }
static void p_reset(void *ctx) {   // (teardown: threads stopped, the port's reset hooks done, guest memory not wiped yet)
    (void)ctx;
    if (g_inst) syshost_reset(g_inst);
    pthread_mutex_lock(&ev_lock);
    uint32_t live = 0;
    for (uint32_t i = 0; i < g_nev; i++) if (g_ev[i]) nxrt_event_release(g_ev[i]), live++;
    for (uint32_t i = 0; i < g_nsh; i++) { nxrt_shmem_release(g_sh[i]->s); free(g_sh[i]); }
    if (g_ev_reused || g_sh_reused || g_nev > MAX_EVENTS / 2) {   // (a boot that came near the limits: its numbers)
        char t[200];
        snprintf(t, sizeof t, "[hos] bridge tables at reset: %u events live (%u of %u slots used), %llu reused; %u shared memory blocks, %llu reused\n",
                 live, g_nev, MAX_EVENTS, (unsigned long long)g_ev_reused, g_nsh, (unsigned long long)g_sh_reused);
        nxrt_host_log(t);
    }
    memset(g_ev, 0, sizeof g_ev), memset(g_ev_gen, 0, sizeof g_ev_gen);
    g_nev = g_nsh = g_nev_free = 0;
    g_ev_reused = g_sh_reused = 0;
    pthread_mutex_unlock(&ev_lock);
}

// ---- the SDK rows (sys-host CONTRACTS 4.9, core/rt CONTRACTS 9): sys-host's tables, converted once per process to
// core/rt's row (name hash first); the functions see guest memory through the bridge's host table.
static NxSdkEnv g_sdk_env;
static void sdk_add(const NxSdkRow *r, uint32_t n) {
    if (!n) return;
    NxrtSdkRow *v = calloc(n, sizeof *v);   // (kept for the process: core/rt keeps the pointer)
    if (!v) return;
    for (uint32_t i = 0; i < n; i++)
        v[i] = (NxrtSdkRow){nxrt_sdk_hash(r[i].mangled), r[i].mangled, r[i].family, r[i].tier, r[i].flags, r[i].sig, (NxrtSdkFn)r[i].fn};
    if (nxrt_sdk_register(v, n, &g_sdk_env) != NXRT_OK) nxrt_host_log("[hos] sys-host: the SDK rows could not be registered\n");
}
static void sdk_register(SyshostInstance *inst) {
    static int done;
    g_sdk_env = (NxSdkEnv){sizeof g_sdk_env, g_host.ctx, g_host.g2h, g_host.os_write, inst};
    if (done) return;   // (a second init after a shutdown: the rows are registered; the env is refreshed)
    done = 1;
    uint32_t n = 0;
    const NxSdkRow *r = syshost_sdk_table(&n);
    sdk_add(r, n);
}

SyshostInstance *nxrt_bridge_hos(void) { return g_inst; }
const SyshostHost *nxrt_bridge_sys_host(void) { return &g_host; }

// The library services' default hooks (syshost_services_defaults, proposal sys-host/20261206-fs-open-hook): a port that
// sets no romfs_open / vibration hook still boots and rumbles. The game folder's RomFS with core/rt's mods (the data
// root; sys-host picks the base source: NXGLUE_GAMEDATA, gamedata.src, romfs/), and input-host's vibration router
// (the instance input-host's guest host names; none: dropped).
static SyshostRomfs *def_romfs_open(void *ctx, char *why, size_t why_size) {
    (void)ctx;
    char note[512] = "";
    SyshostRomfs *r = nxrt_bridge_gamedata_open(syshost_paths_data_root(), g_cfg.settings_prefix, 0, note, sizeof note, why, why_size);
    if (note[0]) {
        char t[600];
        snprintf(t, sizeof t, "[fs] %s\n", note);
        nxrt_host_log(t);
    }
    return r;
}
static void def_vibration(void *ctx, uint32_t handle, float lo, float hi) {
    (void)ctx;
    inputhost_guest_vibration(NULL, handle, lo, hi);
}

const char *nxrt_bridge__settings_prefix(void) { return g_inst ? g_cfg.settings_prefix : NULL; }

NxrtErr nxrt_bridge_hos_init(const NxrtHosBridgeConfig *cfg) {
    if (g_inst) return NXRT_E_STATE;
    if (!cfg || cfg->size < offsetof(NxrtHosBridgeConfig, ctx) || !NXGLUE_ABI_OK(cfg->abi)) return NXRT_E_ARG;
    if (!nxrt_game()) return NXRT_E_STATE;   // (after nxrt_init)
    memset(&g_cfg, 0, sizeof g_cfg);
    memcpy(&g_cfg, cfg, cfg->size < sizeof g_cfg ? cfg->size : sizeof g_cfg);
    memset(&g_host, 0, sizeof g_host);
    g_host.size = sizeof g_host, g_host.abi = NXGLUE_ABI;
    g_host.log = h_log, g_host.fatal = h_fatal, g_host.guest_alloc = h_alloc, g_host.guest_free = h_free, g_host.g2h = h_g2h;
    g_host.os_write = h_os_write;
    g_host.event_create = h_event_create, g_host.event_signal = h_event_signal, g_host.event_clear = h_event_clear;
    g_host.shmem_create = h_shmem_create, g_host.tmem_resolve = h_tmem_resolve;
    g_host.block_begin = h_block_begin, g_host.block_end = h_block_end, g_host.thread_name = h_thread_name;
    SyshostConfig hc;
    memset(&hc, 0, sizeof hc);
    hc.size = sizeof hc, hc.abi = NXGLUE_ABI, hc.host = &g_host, hc.guest_abi = g_cfg.guest_abi;
    hc.settings_prefix = g_cfg.settings_prefix;
    hc.audio = g_audio;   // (NULL: sys-host makes its own, silent)
    SyshostInstance *inst = NULL;
    int rc = syshost_create(&hc, &inst);
    if (rc != SYSHOST_OK) {
        char t[128];
        snprintf(t, sizeof t, "[hos] sys-host: create failed (%s)\n", syshost_result_name(rc));
        nxrt_host_log(t);
        return NXRT_E_STATE;
    }
    g_inst = inst;
    // ABI 5: the port's profile values (sys-host's settings win over both)
    if (g_cfg.services && *g_cfg.services) syshost_services_select(inst, g_cfg.services);
    SyshostServicesConfig def;
    memset(&def, 0, sizeof def);
    def.size = sizeof def, def.romfs_open = def_romfs_open, def.vibration = def_vibration;
    syshost_services_defaults(inst, &def);
    if (g_cfg.nfp) {
        SyshostNfpConfig nc = {sizeof nc, 1, NULL};
        syshost_nfp_setup(inst, &nc);
    }
    // sys-host's crash handler names a fault in a fiber's guard page ("[fiber] host stack overflow") before its report
    syshost_plat_set_fault_note(nxrt_fiber_fault_note);
    SyshostSync sync;
    nxrt_bridge_sync(&sync);
    syshost_set_sync(inst, &sync);   // (the nn::os rows wait in this kernel)
    sdk_register(inst);
    static const NxrtProvider prov = {sizeof(NxrtProvider), NXGLUE_ABI, NULL, "sys-host", p_open, p_request, p_release, p_reset};
    NxrtErr e = nxrt_ipc_add_provider(&prov);
    if (e) { syshost_destroy(inst); g_inst = NULL; }
    return e;
}

void nxrt_bridge_hos_shutdown(void) {
    p_reset(NULL);
    syshost_plat_set_fault_note(NULL);
    syshost_destroy(g_inst);
    g_inst = NULL;
}
