// src/front/instance.c: versions, create / destroy, settings, logging. SPDX-License-Identifier: MIT
#include "nxglue_envbool.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"
#include "nxglue_debug.h"
#define NXGLUE_PROFILE_IMPL
#include "nxglue_profile.h"   // the port profile, nxglue.profile section [hos] (framework CONTRACTS 3.1)
#ifdef SYSHOST_REC_TAP
#include "../../tools/rec/hhrec_tap.h"
#endif

#ifndef SYSHOST_GIT_REV
#define SYSHOST_GIT_REV "unknown"
#endif
#define SYSHOST_STR_(x) #x
#define SYSHOST_STR(x) SYSHOST_STR_(x)

const char *syshost_version_string(void) {
    return "sys-host " SYSHOST_STR(SYSHOST_VERSION_MAJOR) "." SYSHOST_STR(SYSHOST_VERSION_MINOR) "."
           SYSHOST_STR(SYSHOST_VERSION_PATCH) " abi " SYSHOST_STR(NXGLUE_ABI) " (" SYSHOST_GIT_REV ")";
}

// The build id as an ELF note: core/rt names it in the run-ident line, read from the running process.
#if defined(__ELF__)
#include <stdint.h>
#define SYSHOST__ID_NOTE "sys-host=" SYSHOST_STR(SYSHOST_VERSION_MAJOR) "." SYSHOST_STR(SYSHOST_VERSION_MINOR) "." SYSHOST_STR(SYSHOST_VERSION_PATCH) "+g" SYSHOST_GIT_REV
__attribute__((section(".note.nxglue"), used, aligned(4))) static const struct {
    uint32_t namesz, descsz, type; char name[8]; char desc[(sizeof SYSHOST__ID_NOTE + 3) & ~3u];
} syshost__id_note = {7, sizeof SYSHOST__ID_NOTE, 1, "nxglue", SYSHOST__ID_NOTE};
#endif

const char *syshost_result_name(int r) {
    switch (r) {
    case SYSHOST_OK: return "SYSHOST_OK";
    case SYSHOST_E_INVALID: return "SYSHOST_E_INVALID";
    case SYSHOST_E_ABI: return "SYSHOST_E_ABI";
    case SYSHOST_E_NO_MEMORY: return "SYSHOST_E_NO_MEMORY";
    case SYSHOST_E_UNIMPLEMENTED: return "SYSHOST_E_UNIMPLEMENTED";
    case SYSHOST_E_NOT_FOUND: return "SYSHOST_E_NOT_FOUND";
    case SYSHOST_E_LOCKED: return "SYSHOST_E_LOCKED";
    case SYSHOST_E_LIMIT: return "SYSHOST_E_LIMIT";
    case SYSHOST_E_IO: return "SYSHOST_E_IO";
    default: return "?";
    }
}

void syshost__log(SyshostInstance *inst, int level, const char *fmt, ...) {
    if (!inst || !inst->host.log) return;
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    inst->host.log(inst->host.ctx, level, msg);
}

// The port's environment prefix: the instance's (SyshostConfig.settings_prefix), else the profile's [port] prefix.
static const char *prefix_of(const SyshostInstance *inst) {
    if (inst && inst->prefix[0]) return inst->prefix;
    nxglue_profile_set_tag("[syshost]");
    return nxglue_profile_prefix();
}

// The environment only: the port alias <prefix>_<X>, then SYSHOST_<X> (an env value locks a menu row); an NXGLUE_<X>
// name (a player setting, one env prefix) is read as it is, with no port alias.
const char *syshost__setting_env(const SyshostInstance *inst, const char *name) {
    if (nxglue_debug_is_key(name)) return nxglue_debug_key(name);   // (developer lists: no port alias)
    const char *pfx = prefix_of(inst);
    if (pfx && strncmp(name, "SYSHOST_", 8) == 0) {   // the port's own name wins when both are set
        char alias[128];
        snprintf(alias, sizeof alias, "%s_%s", pfx, name + 8);
        const char *a = getenv(alias);
        if (a) return a;
    }
    return getenv(name);
}

// A value: the environment (above), then the port profile's [hos] <X> (env > player > profile >
// library default; the player's menu rows are menu.c's).
const char *syshost__setting(const SyshostInstance *inst, const char *name) {
    const char *v = syshost__setting_env(inst, name);
    if (v) return v;
    if (nxglue_debug_is_key(name)) return NULL;   // (a developer list id: never a profile value)
    nxglue_profile_set_tag("[syshost]");
    const char *p = nxglue_profile_get_env("hos", "SYSHOST_", name);
    return p ? p : nxglue_profile_get_env("hos", "NXGLUE_", name);
}

const char *syshost__profile_prefix(void) { nxglue_profile_set_tag("[syshost]"); return nxglue_profile_prefix(); }
const char *syshost__profile_get(const char *x) { nxglue_profile_set_tag("[syshost]"); return nxglue_profile_get("hos", x); }
void syshost__profile_test_reload(void) { nxglue_profile__test_reload(); }
int syshost_profile_use(const char *path) {
    nxglue_profile_set_tag("[syshost]");
    int rc = nxglue_profile_use(path);
    return rc == 0 ? SYSHOST_OK : rc == -1 ? SYSHOST_E_LOCKED : SYSHOST_E_INVALID;
}

// The version-1 sizes (CONTRACTS 1.2): a smaller size is SYSHOST_E_INVALID.
#define SYSHOST_HOST_V1_SIZE (offsetof(SyshostHost, pad_poll) + sizeof(void *))
#define SYSHOST_CONFIG_V1_SIZE (offsetof(SyshostConfig, settings_prefix) + sizeof(const char *))

int syshost_create(const SyshostConfig *cfg, SyshostInstance **out) {
    if (out) *out = NULL;
    if (!cfg || !out || cfg->size < SYSHOST_CONFIG_V1_SIZE) return SYSHOST_E_INVALID;
    if (!NXGLUE_ABI_OK(cfg->abi)) return SYSHOST_E_ABI;   // (the one library version, S2L F2)
    const SyshostHost *h = cfg->host;
    if (!h || h->size < SYSHOST_HOST_V1_SIZE) return SYSHOST_E_INVALID;
    if (!NXGLUE_ABI_OK(h->abi)) return SYSHOST_E_ABI;
    if (!h->fatal || !h->guest_alloc || !h->g2h) return SYSHOST_E_INVALID;
    if (cfg->guest_abi != SYSHOST_GUEST_LP64 && cfg->guest_abi != SYSHOST_GUEST_ILP32) return SYSHOST_E_INVALID;
    if (cfg->flags) return SYSHOST_E_INVALID;
    if (cfg->settings_prefix && strlen(cfg->settings_prefix) >= sizeof((SyshostInstance *)0)->prefix) return SYSHOST_E_INVALID;
    SyshostInstance *inst = (SyshostInstance *)calloc(1, sizeof *inst);
    if (!inst) return SYSHOST_E_NO_MEMORY;
    memcpy(&inst->host, h, sizeof inst->host);   // (a larger port struct: the known head only)
#ifdef SYSHOST_REC_TAP
    syshost__tap_create(&inst->host);
#endif
    inst->guest_abi = cfg->guest_abi;
    if (cfg->settings_prefix) snprintf(inst->prefix, sizeof inst->prefix, "%s", cfg->settings_prefix);
    // the port prefix overlay: the profile's [port] prefix when the port gave none in code (a code value wins; a
    // different profile value is reported below)
    const char *ppfx = syshost__profile_prefix();
    if (ppfx && !cfg->settings_prefix && strlen(ppfx) < sizeof inst->prefix) snprintf(inst->prefix, sizeof inst->prefix, "%s", ppfx);
    const char *strict = syshost__setting(inst, "NXGLUE_DEBUG_TEST:strict");
    inst->strict = nxglue_env_bool(strict, 0);
    syshost__back_default(&inst->back);
    inst->next_object = 1;
    pthread_mutex_init(&inst->obj_lock, NULL);
    syshost__pl_init(inst);
    if (syshost__audio_init(inst, cfg) != SYSHOST_OK) {
        pthread_mutex_destroy(&inst->obj_lock);
        syshost__pl_destroy(inst);
        free(inst);
        return SYSHOST_E_NO_MEMORY;
    }
    syshost__menu_init(inst);
    syshost__log(inst, SYSHOST_LOG_INFO, "[syshost] %s, guest %s%s", syshost_version_string(),
                 inst->guest_abi == SYSHOST_GUEST_ILP32 ? "ILP32" : "LP64", inst->strict ? ", strict" : "");
    if (ppfx && cfg->settings_prefix && strcmp(ppfx, cfg->settings_prefix) != 0)
        syshost__log(inst, SYSHOST_LOG_WARN, "[syshost] profile prefix %s ignored: the port gave %s", ppfx, cfg->settings_prefix);
    *out = inst;
    return SYSHOST_OK;
}

void syshost_destroy(SyshostInstance *inst) {
    if (!inst) return;
    syshost__audio_destroy(inst);   // (audio-host's renderers, audio outs and decoders first: they read guest memory)
    syshost__pl_release(inst);
    syshost__nfp_destroy(inst);
    syshost__svc_destroy(inst);   // (its vsync timer first)
    syshost__irs_destroy(inst);
    syshost__identity_destroy(inst);
    syshost__menu_destroy(inst);
    syshost__pl_destroy(inst);
    pthread_mutex_destroy(&inst->obj_lock);
    free(inst);
}

int syshost_reset(SyshostInstance *inst) {
    if (!inst) return SYSHOST_E_INVALID;
    syshost__audio_reset(inst);   // (before the guest memory goes: audio-host's renderers read it)
    syshost__pl_reset(inst);
    syshost__nfp_reset(inst);
    syshost__svc_reset(inst);
    syshost__irs_reset(inst);
    return SYSHOST_OK;
}

void syshost__test_set_back(SyshostInstance *inst, const SyshostBack *back) {
    inst->back = *back;
    syshost__audio_test_set_back(inst);
}
