// src/front/internal.h: the front end's private state (white-box tests include it). SPDX-License-Identifier: MIT
#ifndef SYSHOST_FRONT_INTERNAL_H
#define SYSHOST_FRONT_INTERNAL_H
#include <pthread.h>
#include <stdatomic.h>
#include "syshost.h"
#include "syshost_sdk.h"
#include "syshost_back.h"
#include "img_codec.h"          // (the game identity's icon: src/img/img_codec.c)
#include "audiohost.h"          // (the audio services: forwarded one way to audio-host, audio.c)

// Objects (IPC level): a sys-host object id names one of these. Kinds:
#define SYSHOST_OBJ_AUDIO      1   // an audio-host object: audren:u, audout:u, hwopus and their children (p = its audio-host id)
#define SYSHOST_OBJ_NFP_U      8   // nfp:user (nfp.c)
#define SYSHOST_OBJ_NFP        9   // nfp IUser
#define SYSHOST_OBJ_NFC_U      10  // nfc:user
#define SYSHOST_OBJ_NFC        11  // nfc IUser
#define SYSHOST_OBJ_CSRNG      12  // csrng (csrng.c)
#define SYSHOST_OBJ_IRS        13  // irs (irs.c)
#define SYSHOST_OBJ_PREPO      14  // prepo:u, prepo:a, prepo:a2 (prepo.c)
#define SYSHOST_OBJ_SVC        15  // the library services and their objects (svc_*.c, syshost_services.h; p = HhObj)
#define SYSHOST_MAX_OBJECTS 256
typedef struct SyshostObject { uint32_t id; int kind; void *p; } SyshostObject;
struct SyshostNfp;
struct SyshostIrs;
struct SyshostSvc;

struct SyshostInstance {
    SyshostHost host;                    // copied at create (the port's size, the rest zeroed)
    uint32_t guest_abi;
    char prefix[32];                     // the port's settings prefix, "" = none
    int strict;                          // NXGLUE_DEBUG_TEST=strict
    SyshostBack back;
    uint32_t next_object;
    struct { int done; int shared; int requested; uint64_t addr, size; } pl[6];   // pl.c: the guest copy per shared-font type
    struct {                             // pl.c: button prompts (r13)
        pthread_mutex_t lock;
        int have;                        // facts given (syshost_pl_buttons)
        SyshostButtonFacts facts;
        int ours;                        // the type-5 guest copy is the bank (its cmap may be rewritten)
        int dump_ext;                    // 0 not probed, 1 the console dump has the Ext font, 2 it has not
        char used[80];                   // the last selection logged ("xbox (auto, Xbox pad)")
    } btn;
    pthread_mutex_t obj_lock;            // services.c: the object table
    SyshostObject obj[SYSHOST_MAX_OBJECTS];
    struct {                             // audio.c: the audio-host instance the audio services forward to
        AudiohostInstance *inst;         // SyshostConfig.audio, or made here (owned)
        int owned;
        AudiohostHost host;              // (owned: the port's SyshostHost behind it)
    } audio;
    struct {                             // menu.c: the menu rows' values (CONTRACTS 6.1)
        pthread_mutex_t lock;
        int32_t v[SYSHOST_MENU_MAX_ROWS];
        uint32_t origin[SYSHOST_MENU_MAX_ROWS];
        char device[SYSHOST_MENU_TEXT_SIZE];   // audio_device ("" = the OS default)
        char user_name[SYSHOST_USER_NAME_MAX + 1];   // user_name (acc:u0's nickname; never "")
        char user_name_logged[SYSHOST_USER_NAME_MAX + 1];   // svc_acc.c: the nickname last logged
        SyshostGameLocales game;         // syshost_system_game: the game's own locales (has_game 0: none given)
        int has_game;
        uint64_t logged;                 // the last syshost_system outcome logged
    } menu;
    struct {                             // identity.c: syshost_system_game_identity (under menu.lock; kept across syshost_reset)
        int have;
        SyshostGameIdentity id;
        unsigned char *rgba;             // the decoded icon, w x h RGBA (malloc); NULL = none
        int w, h;
    } ident;
    struct SyshostNfp *nfp;              // nfp.c: the amiibo reader (made on first use, under obj_lock)
    struct SyshostIrs *irs;              // irs.c: the IR camera seam (made on first use, under obj_lock)
    struct SyshostSvc *svc;              // svc_core.c: the library services (syshost_services.h; made on first use)
    SyshostSync sync;                    // src/sdk/table.c: syshost_set_sync (S4a uses it; size 0 = none)
};

// services.c: the object table
uint32_t syshost__object_new(SyshostInstance *inst, int kind, void *p);   // 0 = table full
// audio.c (the forwarder to audio-host)
int syshost__audio_init(SyshostInstance *inst, const SyshostConfig *cfg);    // create
void syshost__menu_init(SyshostInstance *inst);      // create (after audio: reverb follows the row); menu.c
void syshost__menu_destroy(SyshostInstance *inst);
void syshost__identity_destroy(SyshostInstance *inst);   // identity.c (destroy, before the menu)
uint32_t syshost__audio_open(SyshostInstance *inst, const char *name);   // audren:u, audout:u, hwopus; 0 = none
void syshost__audio_reset(SyshostInstance *inst);    // audio-host stops every renderer, audio out and decoder (reset)
void syshost__audio_destroy(SyshostInstance *inst);
int syshost__audio_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp);
void syshost__audio_release(SyshostInstance *inst, SyshostObject *o);   // the port closed the object
void syshost__audio_reverb(SyshostInstance *inst, int on);   // the menu's reverb row
void syshost__audio_test_set_back(SyshostInstance *inst);     // (test seam)

// csrng.c (random bytes; syshost__plat_random is src/plat/random.c)
int syshost__csrng_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp);
int syshost__plat_random(void *buf, size_t n);   // 1 = every byte from the OS CSPRNG

// nfp.c (the amiibo reader, include/syshost_nfp.h)
uint32_t syshost__nfp_open(SyshostInstance *inst, const char *name);   // nfp:user, nfc:user; 0 = reader off
int syshost__nfp_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp);
void syshost__nfp_reset(SyshostInstance *inst);
void syshost__nfp_destroy(SyshostInstance *inst);

// irs.c (the IR camera seam, include/syshost_irs.h)
uint32_t syshost__irs_open(SyshostInstance *inst, const char *name);   // irs; 0 = object off
int syshost__irs_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp);
// prepo.c (play reports: accepted and dropped)
int syshost__prepo_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp);
void syshost__irs_reset(SyshostInstance *inst);
void syshost__irs_destroy(SyshostInstance *inst);
// svc_core.c (the library services, syshost_services.h)
uint32_t syshost__svc_open(SyshostInstance *inst, const char *name);
int syshost__services_lists(const SyshostInstance *inst, const char *family);   // svc_core.c: 1 if the services value names that family ("nfp")
int syshost__svc_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp);
void syshost__svc_release(SyshostInstance *inst, SyshostObject *o);
void syshost__svc_reset(SyshostInstance *inst);
void syshost__svc_destroy(SyshostInstance *inst);

// pl.c
void syshost__pl_release(SyshostInstance *inst);   // give the guest copies back (destroy)
void syshost__pl_reset(SyshostInstance *inst);     // forget them (the guest heap was reset)
void syshost__pl_init(SyshostInstance *inst);      // create
void syshost__pl_destroy(SyshostInstance *inst);
void syshost__pl_buttons_refresh(SyshostInstance *inst);   // the button_prompts row changed: rewrite the guest copy
int syshost__pl_dump_has_ext(SyshostInstance *inst);       // 1: the console dump has the Ext (button) font

void syshost__log(SyshostInstance *inst, int level, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
// A setting by its SYSHOST_<X> name: SYSHOST_<X> wins, then <prefix>_<X>; NULL = unset (CONTRACTS section 6).
// Every name read must be a row of src/settings/settings.tsv (make settings-check).
const char *syshost__setting(const SyshostInstance *inst, const char *name);       // env, then profile [hos]
const char *syshost__setting_env(const SyshostInstance *inst, const char *name);   // env only (menu locks)
const char *syshost__profile_prefix(void);                                         // [port] prefix or NULL
const char *syshost__profile_get(const char *x);                                    // [hos] X (env suffix) or NULL
void syshost__profile_test_reload(void);                                           // tests: read the profile again
// The test seam: swap the back-end set of a live instance (fakes). Not for ports.
void syshost__test_set_back(SyshostInstance *inst, const SyshostBack *back);
#endif
