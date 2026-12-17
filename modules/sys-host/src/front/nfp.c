// src/front/nfp.c: the amiibo / NFC reader (include/syshost_nfp.h, docs/NFP.md, CONTRACTS 4.6). SPDX-License-Identifier: MIT
//
// Services: nfp:user (IUserManager: cmd 0 CreateUserInterface -> IUser) and nfc:user (cmd 0 -> INfc). One virtual
// reader (device handle 0, npad No1). Both names answer 0 from syshost_service_open unless the port's profile value
// (syshost_nfp_setup enable) or nfp in its services list turns the reader on: off, the port keeps its own answers.
// Command ids, argument layouts, result codes and the device states follow Ryujinx's Services/Nfc/Nfp (MIT, Ryujinx
// Team and Contributors). The keyless tag reader (clear fields of a raw dump: UID, amiibo id, write counter; no
// decryption, no keys) follows ACNHRecomp's amiibo reader (MIT). New code; no file copied (THIRD_PARTY.md).
// Differences from both, on purpose: the UID skips the dump's check byte BCC0 (byte 3); application areas live in a
// sidecar file per tag, keyed by access id; SetApplicationArea is written at Flush (as on a console).
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#  define _DEFAULT_SOURCE 1
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "nxglue_envbool.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include "internal.h"
#include "syshost_nfp.h"
#include "syshost_services.h"

// results: module 115, description << 9
#define NFP_RC(d) ((uint32_t)(115u | ((uint32_t)(d) << 9)))
#define RC_DEVICE_NOT_FOUND    NFP_RC(64)
#define RC_WRONG_ARGUMENT      NFP_RC(65)
#define RC_WRONG_DEVICE_STATE  NFP_RC(73)
#define RC_TAG_NOT_FOUND       NFP_RC(97)
#define RC_NEED_CREATE         NFP_RC(128)   // no application area for this access id
#define RC_ALREADY_CREATED     NFP_RC(168)

#define NFP_HANDLE 0u          // the one device: player 1's controller (npad No1)
#define NFP_NPAD_ID 0u
#define NFP_MAX_EVENTS 8
#define NFP_MAX_AREAS 16
#define NFP_SIDECAR_MAGIC "HHNFPAP1"

typedef struct NfpArea { uint32_t id, size; uint8_t data[SYSHOST_AMIIBO_APP_AREA]; } NfpArea;

struct SyshostNfp {
    pthread_mutex_t lock;
    int setup, enable;                   // syshost_nfp_setup's profile value
    int no_reader;                       // this request: the reader is off, the library services on (4.6 version 2)
    int tap;                             // NXGLUE_AMIIBO_TAP: the tag leaves the reader at StopDetection
    char dir[1024];
    // the reader
    int placed;
    char name[SYSHOST_NFP_NAME_MAX];
    char path[1200];
    SyshostAmiibo tag;
    int64_t tag_mtime;
    // the game's session (IUser)
    int initialized;                     // Initialize .. Finalize
    uint32_t state;                      // SYSHOST_NFP_* (the device)
    int detecting;                       // StartDetection .. StopDetection
    int found_this_detection;
    uint32_t ev_activate[NFP_MAX_EVENTS], ev_deactivate[NFP_MAX_EVENTS], ev_avail[NFP_MAX_EVENTS];
    int nact, ndeact, navail;
    int activate_pending;                // found, not yet mounted: GetDeviceState signals again
    // application areas of the placed tag (the sidecar)
    NfpArea area[NFP_MAX_AREAS];
    int nareas, loaded;
    int open_area;                       // index into area, -1 none
    int dirty;
    int64_t area_mtime;
    uint32_t unknown_logged[8];          // (cmd ids logged once)
    int nunknown;
};

static void lock(struct SyshostNfp *n) { pthread_mutex_lock(&n->lock); }
static void unlock(struct SyshostNfp *n) { pthread_mutex_unlock(&n->lock); }

// ------------------------------------------------------------------ the instance's reader
static struct SyshostNfp *nfp_get(SyshostInstance *inst) {
    pthread_mutex_lock(&inst->obj_lock);
    if (!inst->nfp) {
        struct SyshostNfp *n = (struct SyshostNfp *)calloc(1, sizeof *n);
        if (n) {
            pthread_mutex_init(&n->lock, NULL);
            n->state = SYSHOST_NFP_UNAVAILABLE, n->open_area = -1, n->tap = 1;
            snprintf(n->dir, sizeof n->dir, "amiibo");
        }
        inst->nfp = n;
    }
    pthread_mutex_unlock(&inst->obj_lock);
    return inst->nfp;
}

static int nfp_enabled(SyshostInstance *inst, struct SyshostNfp *n) {
    // the port's value (syshost_nfp_setup enable), or nfp in the services list (CONTRACTS 4.17); no environment name
    return (n->setup && n->enable) || syshost__services_lists(inst, "nfp");
}

// ------------------------------------------------------------------ tag files
static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
// a token of exactly 2 * n hex digits (optional 0x) into out; returns the token's end or NULL
static const char *hex_token(const char *p, const char *end, uint8_t *out, size_t n) {
    if (end - p >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    const char *q = p;
    while (q < end && hexval((unsigned char)*q) >= 0) q++;
    if ((size_t)(q - p) != 2 * n || (q < end && !isspace((unsigned char)*q))) return NULL;
    for (size_t i = 0; i < n; i++) out[i] = (uint8_t)(hexval((unsigned char)p[2 * i]) << 4 | hexval((unsigned char)p[2 * i + 1]));
    return q;
}
static uint64_t fnv(const char *s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; s && *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}

int syshost_amiibo_parse(const void *bytes, size_t n, const char *name, SyshostAmiibo *out) {
    if (!bytes || !out || out->size < sizeof(SyshostAmiibo)) return SYSHOST_E_INVALID;
    const uint8_t *t = (const uint8_t *)bytes;
    SyshostAmiibo a;
    memset(&a, 0, sizeof a);
    a.size = sizeof a;
    // A raw NTAG215 dump: 532 bytes (pages 0..132), 540 (all 135 pages) or 572 (with the signature). The clear fields:
    // UID bytes 0-2 and 4-7 (byte 3 is the check byte 0x88 ^ b0 ^ b1 ^ b2), 0x10 the magic 0xA5, 0x11-0x12 the write
    // counter (big-endian), 0x54-0x5B the amiibo id. Everything else that matters to a game is encrypted: not read.
    if (n >= 0x214 && n <= 0x240 && t[0] == 0x04 && t[3] == (uint8_t)(0x88 ^ t[0] ^ t[1] ^ t[2]) && t[0x10] == 0xA5) {
        a.source = SYSHOST_AMIIBO_SRC_DUMP;
        memcpy(a.uid, t, 3), memcpy(a.uid + 3, t + 4, 4), a.uid_len = 7;
        a.write_counter = (uint32_t)t[0x11] << 8 | t[0x12];
        memcpy(a.id, t + 0x54, 8);
        if (!(a.id[0] | a.id[1] | a.id[2] | a.id[3] | a.id[4] | a.id[5] | a.id[6] | a.id[7])) return SYSHOST_E_INVALID;
        *out = a;
        return SYSHOST_OK;
    }
    // An .amiibo text file: '#' comments; the first token is the amiibo id (16 hex digits, optional 0x), an optional
    // second token the 7-byte UID (14 hex digits). No UID: one derived from the file name (stable, starts 0x04).
    if (n > 4096) return SYSHOST_E_INVALID;
    const char *p = (const char *)bytes, *end = p + n;
    int got = 0;
    while (p < end) {
        while (p < end && isspace((unsigned char)*p)) p++;
        if (p < end && *p == '#') { while (p < end && *p != '\n') p++; continue; }
        if (p >= end) break;
        const char *q = hex_token(p, end, got ? a.uid : a.id, got ? 7 : 8);
        if (!q) { if (!got) return SYSHOST_E_INVALID; break; }
        if (got) a.uid_len = 7;
        p = q, got++;
        if (got == 2) break;
    }
    if (!got) return SYSHOST_E_INVALID;
    if (!a.uid_len) {
        uint64_t h = fnv(name ? name : "");
        a.uid[0] = 0x04;
        for (int i = 1; i < 7; i++) a.uid[i] = (uint8_t)(h >> (8 * i));
        a.uid_len = 7;
    }
    a.source = SYSHOST_AMIIBO_SRC_ID;
    *out = a;
    return SYSHOST_OK;
}

static int read_file(const char *path, uint8_t **data, size_t *size, int64_t *mtime) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t *buf = (uint8_t *)malloc(8192);
    size_t got = buf ? fread(buf, 1, 8192, f) : 0;
    fclose(f);
    if (!buf) return -1;
    struct stat st;
    if (mtime) *mtime = stat(path, &st) == 0 ? (int64_t)st.st_mtime : 0;
    *data = buf, *size = got;
    return 0;
}
static int tag_name_ok(const char *name) {
    size_t l = strlen(name);
    if (!l || name[0] == '.') return 0;
    if (l > 4 && !strcasecmp(name + l - 4, ".bin")) return 1;
    if (l > 7 && !strcasecmp(name + l - 7, ".amiibo")) return 1;
    return 0;
}
static int cmp_names(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
// the folder's tag names, sorted (caller frees each and the array)
static int list_tags(const char *dir, char ***out) {
    *out = NULL;
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0, cap = 0;
    char **v = NULL;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!tag_name_ok(e->d_name) || strlen(e->d_name) >= SYSHOST_NFP_NAME_MAX) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            char **nv = (char **)realloc(v, (size_t)cap * sizeof *v);
            if (!nv) break;
            v = nv;
        }
        v[n++] = strdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(v, (size_t)n, sizeof *v, cmp_names);
    *out = v;
    return n;
}
static void free_tags(char **v, int n) { for (int i = 0; i < n; i++) free(v[i]); free(v); }

// ------------------------------------------------------------------ the sidecar (application areas)
static void sidecar_path(const struct SyshostNfp *n, char *out, size_t cap) { snprintf(out, cap, "%s.appdata", n->path); }
static void areas_load(struct SyshostNfp *n) {
    if (n->loaded) return;
    n->loaded = 1, n->nareas = 0, n->area_mtime = 0;
    char p[1300];
    sidecar_path(n, p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return;
    char magic[8];
    uint32_t count = 0;
    if (fread(magic, 1, 8, f) == 8 && !memcmp(magic, NFP_SIDECAR_MAGIC, 8) && fread(&count, 4, 1, f) == 1) {
        for (uint32_t i = 0; i < count && n->nareas < NFP_MAX_AREAS; i++) {
            NfpArea *a = &n->area[n->nareas];
            if (fread(&a->id, 4, 1, f) != 1 || fread(&a->size, 4, 1, f) != 1 || fread(a->data, 1, sizeof a->data, f) != sizeof a->data) break;
            if (a->size > SYSHOST_AMIIBO_APP_AREA) a->size = SYSHOST_AMIIBO_APP_AREA;
            n->nareas++;
        }
    }
    fclose(f);
    struct stat st;
    if (stat(p, &st) == 0) n->area_mtime = (int64_t)st.st_mtime;
}
static int areas_save(SyshostInstance *inst, struct SyshostNfp *n) {
    char p[1300], tmp[1320];
    sidecar_path(n, p, sizeof p);
    snprintf(tmp, sizeof tmp, "%s.tmp", p);
    FILE *f = fopen(tmp, "wb");
    int ok = f != NULL;
    if (f) {
        uint32_t count = (uint32_t)n->nareas;
        ok = fwrite(NFP_SIDECAR_MAGIC, 1, 8, f) == 8 && fwrite(&count, 4, 1, f) == 1;
        for (int i = 0; ok && i < n->nareas; i++)
            ok = fwrite(&n->area[i].id, 4, 1, f) == 1 && fwrite(&n->area[i].size, 4, 1, f) == 1 &&
                 fwrite(n->area[i].data, 1, sizeof n->area[i].data, f) == sizeof n->area[i].data;
        ok = (fclose(f) == 0) && ok;
    }
    if (ok) ok = rename(tmp, p) == 0;
    if (!ok) { remove(tmp); syshost__log(inst, SYSHOST_LOG_WARN, "[nfp] could not write %s", p); return -1; }
    n->dirty = 0, n->area_mtime = (int64_t)time(NULL);
    return 0;
}
static int area_find(const struct SyshostNfp *n, uint32_t id) {
    for (int i = 0; i < n->nareas; i++) if (n->area[i].id == id) return i;
    return -1;
}

// ------------------------------------------------------------------ events
static void signal_all(SyshostInstance *inst, const uint32_t *ev, int nev) {
    for (int i = 0; i < nev; i++) if (ev[i] && inst->host.event_signal) inst->host.event_signal(inst->host.ctx, ev[i]);
}
static uint32_t new_event(SyshostInstance *inst, uint32_t *list, int *count, uint32_t *readable) {
    *readable = 0;
    if (!inst->host.event_create) return 0;
    uint32_t id = inst->host.event_create(inst->host.ctx, readable);
    if (!id) return 0;
    if (*count < NFP_MAX_EVENTS) list[(*count)++] = id;
    else list[NFP_MAX_EVENTS - 1] = id;
    return id;
}
// the tag is found (a placed tag and a detection running): TagFound + activate
static void found(SyshostInstance *inst, struct SyshostNfp *n) {
    n->state = SYSHOST_NFP_TAG_FOUND, n->found_this_detection = 1, n->activate_pending = 1;
    syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] tag %s found (id %02x%02x%02x%02x%02x%02x%02x%02x)", n->name, n->tag.id[0],
                 n->tag.id[1], n->tag.id[2], n->tag.id[3], n->tag.id[4], n->tag.id[5], n->tag.id[6], n->tag.id[7]);
    signal_all(inst, n->ev_activate, n->nact);
}
static void lift(SyshostInstance *inst, struct SyshostNfp *n) {   // the tag leaves the reader
    int seen = n->state == SYSHOST_NFP_TAG_FOUND || n->state == SYSHOST_NFP_TAG_MOUNTED;
    n->placed = 0, n->name[0] = 0, n->path[0] = 0, n->loaded = 0, n->nareas = 0, n->open_area = -1, n->dirty = 0;
    n->activate_pending = 0;
    if (seen) { n->state = SYSHOST_NFP_TAG_REMOVED; signal_all(inst, n->ev_deactivate, n->ndeact); }
}

// ------------------------------------------------------------------ public calls
int syshost_nfp_setup(SyshostInstance *inst, const SyshostNfpConfig *cfg) {
    if (!inst || !cfg || cfg->size < sizeof(SyshostNfpConfig)) return SYSHOST_E_INVALID;
    struct SyshostNfp *n = nfp_get(inst);
    if (!n) return SYSHOST_E_NO_MEMORY;
    lock(n);
    n->setup = 1, n->enable = cfg->enable ? 1 : 0;
    const char *dir = syshost__setting(inst, "NXGLUE_AMIIBO_DIR");
    if (!dir || !*dir) dir = cfg->dir && *cfg->dir ? cfg->dir : "amiibo";
    snprintf(n->dir, sizeof n->dir, "%s", dir);
    n->tap = nxglue_env_bool(syshost__setting(inst, "NXGLUE_AMIIBO_TAP"), 1);
    int on = nfp_enabled(inst, n);
    unlock(n);
    syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] reader %s (tag folder %s%s)", on ? "on" : "off", dir, n->tap ? ", tap" : "");
    const char *start = syshost__setting(inst, "NXGLUE_AMIIBO");
    if (on && start && *start) syshost_nfp_place(inst, start);
    return SYSHOST_OK;
}

int syshost_nfp_place(SyshostInstance *inst, const char *what) {
    if (!inst) return SYSHOST_E_INVALID;
    struct SyshostNfp *n = nfp_get(inst);
    if (!n) return SYSHOST_E_NO_MEMORY;
    if (!what || !*what) {
        lock(n);
        if (n->placed) syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] tag %s taken off", n->name);
        lift(inst, n);
        unlock(n);
        return SYSHOST_OK;
    }
    char path[1200];
    lock(n);
    if (strchr(what, '/') || strchr(what, '\\')) snprintf(path, sizeof path, "%s", what);
    else snprintf(path, sizeof path, "%s/%s", n->dir, what);
    unlock(n);
    uint8_t *data = NULL;
    size_t size = 0;
    int64_t mtime = 0;
    if (read_file(path, &data, &size, &mtime) != 0) {
        syshost__log(inst, SYSHOST_LOG_WARN, "[nfp] no tag file %s", path);
        return SYSHOST_E_NOT_FOUND;
    }
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    SyshostAmiibo a;
    a.size = sizeof a;
    int rc = syshost_amiibo_parse(data, size, base, &a);
    free(data);
    if (rc != SYSHOST_OK) { syshost__log(inst, SYSHOST_LOG_WARN, "[nfp] %s is not a tag dump or an .amiibo id file", path); return rc; }
    lock(n);
    if (n->placed) lift(inst, n);
    n->placed = 1, n->tag = a, n->tag_mtime = mtime;
    size_t bl = strlen(base);
    if (bl >= sizeof n->name) bl = sizeof n->name - 1;
    memcpy(n->name, base, bl), n->name[bl] = 0;
    snprintf(n->path, sizeof n->path, "%s", path);
    n->loaded = 0, n->open_area = -1, n->dirty = 0;
    syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] tag %s placed (%s)", n->name, a.source == SYSHOST_AMIIBO_SRC_DUMP ? "dump, clear fields" : "id file");
    if (n->initialized && n->detecting && (n->state == SYSHOST_NFP_SEARCHING || n->state == SYSHOST_NFP_TAG_REMOVED))
        found(inst, n);
    unlock(n);
    return SYSHOST_OK;
}

int syshost_nfp_list(SyshostInstance *inst, int k, char *name, uint32_t cap) {
    if (!inst || !name || !cap || k < 0) return SYSHOST_E_INVALID;
    struct SyshostNfp *n = nfp_get(inst);
    if (!n) return SYSHOST_E_NO_MEMORY;
    char dir[1024];
    lock(n), snprintf(dir, sizeof dir, "%s", n->dir), unlock(n);
    char **v;
    int c = list_tags(dir, &v), rc = SYSHOST_E_NOT_FOUND;
    if (k < c) snprintf(name, cap, "%s", v[k]), rc = SYSHOST_OK;
    free_tags(v, c);
    return rc;
}

int syshost_nfp_cycle(SyshostInstance *inst, char *placed, uint32_t cap) {
    if (!inst) return SYSHOST_E_INVALID;
    if (placed && cap) placed[0] = 0;
    struct SyshostNfp *n = nfp_get(inst);
    if (!n) return SYSHOST_E_NO_MEMORY;
    char dir[1024], cur[SYSHOST_NFP_NAME_MAX];
    lock(n);
    snprintf(dir, sizeof dir, "%s", n->dir);
    snprintf(cur, sizeof cur, "%s", n->placed ? n->name : "");
    unlock(n);
    char **v;
    int c = list_tags(dir, &v);
    if (!c) { free_tags(v, c); return SYSHOST_E_NOT_FOUND; }
    int next = 0;   // none placed: the first
    if (cur[0]) {
        next = c;   // after the last: none
        for (int i = 0; i < c; i++) if (strcmp(v[i], cur) > 0) { next = i; break; }
    }
    int rc = SYSHOST_OK;
    if (next < c) {
        rc = syshost_nfp_place(inst, v[next]);
        if (rc == SYSHOST_OK && placed && cap) snprintf(placed, cap, "%s", v[next]);
    } else syshost_nfp_place(inst, NULL);
    free_tags(v, c);
    return rc;
}

int syshost_nfp_status(SyshostInstance *inst, SyshostNfpStatus *out) {
    if (!inst || !out || out->size < sizeof(SyshostNfpStatus)) return SYSHOST_E_INVALID;
    struct SyshostNfp *n = nfp_get(inst);
    if (!n) return SYSHOST_E_NO_MEMORY;
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    lock(n);
    out->enabled = (uint32_t)nfp_enabled(inst, n);
    out->state = n->initialized ? n->state : SYSHOST_NFP_UNAVAILABLE;
    out->placed = (uint32_t)n->placed;
    if (n->placed) snprintf(out->name, sizeof out->name, "%s", n->name), out->tag = n->tag;
    unlock(n);
    return SYSHOST_OK;
}

// ------------------------------------------------------------------ IPC
uint32_t syshost__nfp_open(SyshostInstance *inst, const char *name) {
    struct SyshostNfp *n = nfp_get(inst);
    if (!n) return 0;
    lock(n);
    int on = nfp_enabled(inst, n);
    unlock(n);
    if (!on && !syshost_services_on(inst)) {   // (the port answers nfp itself: its own service files)
        syshost__log(inst, SYSHOST_LOG_DEBUG, "[nfp] %s: reader off, library services off", name);
        return 0;
    }
    if (!on) syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] %s: reader off: answered as a console with no reader", name);
    return syshost__object_new(inst, !strcmp(name, "nfp:user") ? SYSHOST_OBJ_NFP_U : SYSHOST_OBJ_NFC_U, NULL);
}

static uint32_t rd32(const SyshostReq *req, uint32_t off) {
    uint32_t v = 0;
    if (req->data && req->data_size >= off + 4) memcpy(&v, req->data + off, 4);
    return v;
}
static void put(SyshostResp *resp, const void *p, uint32_t n) {
    if (resp->data_size + n > sizeof resp->data) return;
    memcpy(resp->data + resp->data_size, p, n);
    resp->data_size += n;
}
static void put32(SyshostResp *resp, uint32_t v) { put(resp, &v, 4); }
static void resp_copy(SyshostResp *resp, uint32_t h) { if (resp->ncopy < 8) resp->copy_handles[resp->ncopy++] = h; }
static const SyshostBuf *out_buf(const SyshostReq *req, int prefer_b) {   // the game's output buffer (C or B)
    if (prefer_b && req->nb > 0) return &req->b[0];
    if (req->nc > 0) return &req->c[0];
    if (req->nb > 0) return &req->b[0];
    return NULL;
}
static const SyshostBuf *in_buf(const SyshostReq *req) {
    if (req->na > 0) return &req->a[0];
    if (req->nx > 0) return &req->x[0];
    return NULL;
}
// write len bytes (zero-filled up to the struct size sz) into the guest buffer; 0 = the buffer is missing or short
static int guest_put(SyshostInstance *inst, const SyshostBuf *b, const void *src, uint32_t sz) {
    if (!b || !b->addr || b->size < sz) return 0;
    if (inst->host.os_write) inst->host.os_write(inst->host.ctx, b->addr, sz);
    void *h = inst->host.g2h(inst->host.ctx, b->addr, sz, 1);
    if (!h) return 0;
    memcpy(h, src, sz);
    return 1;
}
static uint32_t guest_get(SyshostInstance *inst, const SyshostBuf *b, void *dst, uint32_t cap) {
    if (!b || !b->addr || !b->size) return 0;
    uint32_t n = b->size < cap ? (uint32_t)b->size : cap;
    const void *h = inst->host.g2h(inst->host.ctx, b->addr, n, 0);
    if (!h) return 0;
    memcpy(dst, h, n);
    return n;
}
static void date_of(int64_t t, uint8_t *out4) {   // u16 year, u8 month, u8 day (UTC)
    time_t tt = (time_t)(t ? t : 946684800);      // (no date: 2000-01-01)
    struct tm tm;
    gmtime_r(&tt, &tm);
    uint16_t y = (uint16_t)(tm.tm_year + 1900);
    memcpy(out4, &y, 2), out4[2] = (uint8_t)(tm.tm_mon + 1), out4[3] = (uint8_t)tm.tm_mday;
}

static void unknown(SyshostInstance *inst, struct SyshostNfp *n, const char *who, uint32_t cmd) {
    for (int i = 0; i < n->nunknown; i++) if (n->unknown_logged[i] == cmd) goto strict;
    if (n->nunknown < 8) n->unknown_logged[n->nunknown++] = cmd;
    syshost__log(inst, SYSHOST_LOG_WARN, "[nfp] %s cmd %u: unknown (answered success)", who, cmd);
strict:
    if (inst->strict) {
        char m[96];
        snprintf(m, sizeof m, "[nfp] %s cmd %u: unknown (NXGLUE_DEBUG_TEST=strict)", who, cmd);
        unlock(n);
        inst->host.fatal(inst->host.ctx, m);
        lock(n);
    }
}

// the device checks shared by the per-device commands: E = result or 0
static uint32_t dev_check(const struct SyshostNfp *n, const SyshostReq *req) {
    if (n->no_reader) return RC_DEVICE_NOT_FOUND;
    if (!n->initialized) return RC_DEVICE_NOT_FOUND;
    if (rd32(req, 0) != NFP_HANDLE) return RC_DEVICE_NOT_FOUND;
    return 0;
}
static uint32_t need_state(const struct SyshostNfp *n, int mounted_only) {
    if (n->state == SYSHOST_NFP_TAG_REMOVED) return RC_TAG_NOT_FOUND;
    if (n->state == SYSHOST_NFP_TAG_MOUNTED) return 0;
    if (!mounted_only && n->state == SYSHOST_NFP_TAG_FOUND) return 0;
    return RC_WRONG_DEVICE_STATE;
}

static void iuser(SyshostInstance *inst, struct SyshostNfp *n, const SyshostReq *req, SyshostResp *resp) {
    uint32_t rc = 0, cmd = req->cmd;
    // reader off (version 2): Initialize ok, no device listed, every device call "device not found", events never signalled
    n->no_reader = !nfp_enabled(inst, n);
    switch (cmd) {
    case 0:   // Initialize(u64 aruid, u64 mcu version, buffer<a> mcu data)
        n->initialized = 1, n->state = SYSHOST_NFP_INITIALIZED, n->found_this_detection = 0, n->activate_pending = 0;
        if (n->no_reader) syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] Initialize: no reader (the amiibo reader is off)");
        else syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] Initialize: one reader (npad No1)%s", n->placed ? ", a tag is placed" : "");
        break;
    case 1:   // Finalize
        if (n->dirty && n->placed) areas_save(inst, n);
        n->initialized = 0, n->state = SYSHOST_NFP_UNAVAILABLE, n->open_area = -1, n->detecting = 0;
        break;
    case 2: { // ListDevices(buffer<c> handles) -> u32 count
        const SyshostBuf *b = out_buf(req, 0);
        if (!b) { rc = RC_WRONG_ARGUMENT; break; }
        if (!n->initialized) { rc = RC_DEVICE_NOT_FOUND; break; }
        if (n->no_reader) { put32(resp, 0); break; }   // (no device: nothing written to the buffer)
        uint64_t h = NFP_HANDLE;
        if (!guest_put(inst, b, &h, 8)) { rc = RC_WRONG_ARGUMENT; break; }
        put32(resp, 1);
        break;
    }
    case 3:   // StartDetection(handle)
        if ((rc = dev_check(n, req))) break;
        n->state = SYSHOST_NFP_SEARCHING, n->found_this_detection = 0, n->detecting = 1;
        if (n->placed) found(inst, n);
        break;
    case 4:   // StopDetection(handle)
        if ((rc = dev_check(n, req))) break;
        if (n->dirty && n->placed) areas_save(inst, n);
        if (n->tap && n->placed && n->found_this_detection) {
            syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] tag %s taken off (tap: one read per placement)", n->name);
            lift(inst, n);
        }
        n->state = SYSHOST_NFP_INITIALIZED, n->found_this_detection = 0, n->activate_pending = 0, n->detecting = 0;
        break;
    case 5: { // Mount(handle, u32 model type, u32 target)
        if ((rc = dev_check(n, req))) break;
        uint32_t type = rd32(req, 8), target = rd32(req, 12);
        if (type != 0 || !(target & 3)) { rc = RC_WRONG_ARGUMENT; break; }
        if (n->state == SYSHOST_NFP_TAG_REMOVED) rc = RC_TAG_NOT_FOUND;
        else if (n->state == SYSHOST_NFP_TAG_FOUND) n->state = SYSHOST_NFP_TAG_MOUNTED, n->activate_pending = 0;
        else rc = RC_WRONG_DEVICE_STATE;
        break;
    }
    case 6:   // Unmount(handle)
        if ((rc = dev_check(n, req))) break;
        if (n->state == SYSHOST_NFP_TAG_REMOVED) rc = RC_TAG_NOT_FOUND;
        else if (n->state == SYSHOST_NFP_TAG_MOUNTED) n->state = SYSHOST_NFP_TAG_FOUND, n->open_area = -1, n->dirty = 0;
        else rc = RC_WRONG_DEVICE_STATE;
        break;
    case 7: { // OpenApplicationArea(handle, u32 access id)
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        areas_load(n);
        int i = area_find(n, rd32(req, 8));
        if (i < 0) rc = RC_NEED_CREATE;
        else n->open_area = i;
        break;
    }
    case 8: { // GetApplicationArea(handle, buffer<b> out) -> u32 size
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        if (n->open_area < 0) { rc = RC_NEED_CREATE; break; }
        const SyshostBuf *b = out_buf(req, 1);
        if (!b) { rc = RC_WRONG_ARGUMENT; break; }
        const NfpArea *a = &n->area[n->open_area];
        uint32_t sz = (uint32_t)(b->size < a->size ? b->size : a->size);
        if (!guest_put(inst, b, a->data, sz)) { rc = RC_WRONG_ARGUMENT; break; }
        put32(resp, sz);
        break;
    }
    case 9: { // SetApplicationArea(handle, buffer<a> data): kept until Flush
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        if (n->open_area < 0) { rc = RC_NEED_CREATE; break; }
        const SyshostBuf *b = in_buf(req);
        if (!b || b->size > SYSHOST_AMIIBO_APP_AREA) { rc = RC_WRONG_ARGUMENT; break; }
        NfpArea *a = &n->area[n->open_area];
        memset(a->data, 0, sizeof a->data);
        a->size = guest_get(inst, b, a->data, sizeof a->data);
        n->dirty = 1;
        break;
    }
    case 10:  // Flush(handle)
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        if (n->dirty) areas_save(inst, n);
        break;
    case 11:  // Restore(handle): the tag is the file; nothing to restore
        if ((rc = dev_check(n, req))) break;
        break;
    case 12:  // CreateApplicationArea(handle, u32 access id, buffer<a> data)
    case 24: {// RecreateApplicationArea(handle, u32 access id, buffer<a> data)
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        const SyshostBuf *b = in_buf(req);
        if (!b || b->size > SYSHOST_AMIIBO_APP_AREA) { rc = RC_WRONG_ARGUMENT; break; }
        areas_load(n);
        uint32_t id = rd32(req, 8);
        int i = area_find(n, id);
        if (i >= 0 && cmd == 12) { rc = RC_ALREADY_CREATED; break; }
        if (i < 0) {
            if (n->nareas >= NFP_MAX_AREAS) { rc = RC_WRONG_ARGUMENT; break; }
            i = n->nareas++;
        }
        NfpArea *a = &n->area[i];
        memset(a, 0, sizeof *a);
        a->id = id, a->size = guest_get(inst, b, a->data, sizeof a->data);
        n->open_area = i;
        areas_save(inst, n);   // (create writes the tag at once)
        syshost__log(inst, SYSHOST_LOG_INFO, "[nfp] application area %08x %s for %s", id, cmd == 12 ? "created" : "recreated", n->name);
        break;
    }
    case 13: {// GetTagInfo(handle, buffer<c> 0x58)
        const SyshostBuf *b = out_buf(req, 0);
        if (!b) { rc = RC_WRONG_ARGUMENT; break; }
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 0))) break;
        uint8_t t[0x58];
        memset(t, 0, sizeof t);
        memcpy(t, n->tag.uid, n->tag.uid_len), t[0x0A] = (uint8_t)n->tag.uid_len;
        uint32_t protocol = 1, type = 2;   // NFC-A, type 2 tag (NTAG215)
        memcpy(t + 0x20, &protocol, 4), memcpy(t + 0x24, &type, 4);
        if (!guest_put(inst, b, t, sizeof t)) rc = RC_WRONG_ARGUMENT;
        break;
    }
    case 14:  // GetRegisterInfo(handle, buffer<c> 0x100)
    case 102: {
        const SyshostBuf *b = out_buf(req, 0);
        if (!b) { rc = RC_WRONG_ARGUMENT; break; }
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        // Keyless: the owner's Mii and nickname are encrypted on the tag. A zero Mii and the file name as nickname.
        uint8_t r[0x100];
        memset(r, 0, sizeof r);
        date_of(n->tag_mtime, r + 0x58);
        char nick[41];
        size_t nl = strlen(n->name);
        if (nl > 40) nl = 40;
        memcpy(nick, n->name, nl), nick[nl] = 0;
        char *dot = strrchr(nick, '.');
        if (dot) *dot = 0;
        size_t l = strlen(nick);
        while (l && ((uint8_t)nick[l - 1] & 0xC0) == 0x80) nick[--l] = 0;   // (no cut UTF-8 sequence)
        if (l && (uint8_t)nick[l - 1] >= 0xC0) nick[--l] = 0;
        memcpy(r + 0x5C, nick, l);
        if (!guest_put(inst, b, r, sizeof r)) rc = RC_WRONG_ARGUMENT;
        break;
    }
    case 15: {// GetCommonInfo(handle, buffer<c> 0x40)
        const SyshostBuf *b = out_buf(req, 0);
        if (!b) { rc = RC_WRONG_ARGUMENT; break; }
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        areas_load(n);
        uint8_t c[0x40];
        memset(c, 0, sizeof c);
        date_of(n->area_mtime ? n->area_mtime : n->tag_mtime, c);
        uint16_t wc = (uint16_t)n->tag.write_counter, ver = 1;
        uint32_t asz = SYSHOST_AMIIBO_APP_AREA;
        memcpy(c + 4, &wc, 2), memcpy(c + 6, &ver, 2), memcpy(c + 8, &asz, 4);
        if (!guest_put(inst, b, c, sizeof c)) rc = RC_WRONG_ARGUMENT;
        break;
    }
    case 16: {// GetModelInfo(handle, buffer<c> 0x40)
        const SyshostBuf *b = out_buf(req, 0);
        if (!b) { rc = RC_WRONG_ARGUMENT; break; }
        if ((rc = dev_check(n, req)) || (rc = need_state(n, 1))) break;
        // u16 character id (the tag's byte order), u8 variant, u8 series, u16 model number (little-endian), u8 type
        const uint8_t *id = n->tag.id;
        uint8_t m[0x40];
        memset(m, 0, sizeof m);
        m[0] = id[0], m[1] = id[1], m[2] = id[2], m[3] = id[6];
        m[4] = id[5], m[5] = id[4], m[6] = id[3];
        if (!guest_put(inst, b, m, sizeof m)) rc = RC_WRONG_ARGUMENT;
        break;
    }
    case 17:  // AttachActivateEvent(handle) -> copy handle
    case 18: {// AttachDeactivateEvent(handle) -> copy handle
        if (n->no_reader || rd32(req, 0) != NFP_HANDLE || !n->initialized) { rc = RC_DEVICE_NOT_FOUND; break; }
        uint32_t readable = 0;
        uint32_t id = cmd == 17 ? new_event(inst, n->ev_activate, &n->nact, &readable)
                                : new_event(inst, n->ev_deactivate, &n->ndeact, &readable);
        if (!id) { rc = RC_DEVICE_NOT_FOUND; break; }
        resp_copy(resp, readable);
        if (cmd == 17 && n->activate_pending && inst->host.event_signal) inst->host.event_signal(inst->host.ctx, id);
        break;
    }
    case 19:  // GetState -> u32
        put32(resp, n->initialized ? 1u : 0u);
        break;
    case 20:  // GetDeviceState(handle) -> u32
        if (n->no_reader || !n->initialized || rd32(req, 0) != NFP_HANDLE) { put32(resp, SYSHOST_NFP_UNAVAILABLE); break; }
        put32(resp, n->state);
        if (n->state == SYSHOST_NFP_TAG_FOUND && n->activate_pending) signal_all(inst, n->ev_activate, n->nact);
        break;
    case 21:  // GetNpadId(handle) -> u32
        if ((rc = dev_check(n, req))) break;
        put32(resp, NFP_NPAD_ID);
        break;
    case 22:  // GetApplicationAreaSize -> u32
        put32(resp, SYSHOST_AMIIBO_APP_AREA);
        break;
    case 23: {// AttachAvailabilityChangeEvent -> copy handle (the reader never goes away: never signalled)
        uint32_t readable = 0;
        if (new_event(inst, n->ev_avail, &n->navail, &readable)) resp_copy(resp, readable);
        break;
    }
    default:
        unknown(inst, n, "IUser", cmd);
        break;
    }
    resp->result = rc;
}

static void infc(SyshostInstance *inst, struct SyshostNfp *n, const SyshostReq *req, SyshostResp *resp) {
    switch (req->cmd) {
    case 0: case 400: break;              // Initialize
    case 1: case 401: break;              // Finalize
    case 2: case 402: put32(resp, 1); break;   // GetState: initialized
    case 3: case 403: { uint8_t on = 1; put(resp, &on, 1); break; }   // IsNfcEnabled
    default: unknown(inst, n, "INfc", req->cmd); break;
    }
    resp->result = 0;
}

int syshost__nfp_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp) {
    struct SyshostNfp *n = nfp_get(inst);
    if (!n) return SYSHOST_E_NO_MEMORY;
    lock(n);
    switch (o->kind) {
    case SYSHOST_OBJ_NFP_U:
    case SYSHOST_OBJ_NFC_U:
        if (req->cmd == 0) {   // CreateUserInterface -> object
            uint32_t id = syshost__object_new(inst, o->kind == SYSHOST_OBJ_NFP_U ? SYSHOST_OBJ_NFP : SYSHOST_OBJ_NFC, NULL);
            if (id && resp->nobjects < 8) resp->objects[resp->nobjects++] = id;
            resp->result = 0;
        } else unknown(inst, n, o->kind == SYSHOST_OBJ_NFP_U ? "nfp:user" : "nfc:user", req->cmd);
        break;
    case SYSHOST_OBJ_NFP: iuser(inst, n, req, resp); break;
    case SYSHOST_OBJ_NFC: infc(inst, n, req, resp); break;
    }
    unlock(n);
    return SYSHOST_OK;
}

void syshost__nfp_reset(SyshostInstance *inst) {   // the guest restarted: its session and events are gone, the tag stays
    struct SyshostNfp *n = inst->nfp;
    if (!n) return;
    lock(n);
    if (n->dirty && n->placed) areas_save(inst, n);
    n->initialized = 0, n->state = SYSHOST_NFP_UNAVAILABLE, n->open_area = -1, n->activate_pending = 0;
    n->nact = n->ndeact = n->navail = 0, n->found_this_detection = 0, n->detecting = 0;
    unlock(n);
}
void syshost__nfp_destroy(SyshostInstance *inst) {
    syshost__nfp_reset(inst);
    if (!inst->nfp) return;
    pthread_mutex_destroy(&inst->nfp->lock);
    free(inst->nfp);
    inst->nfp = NULL;
}
