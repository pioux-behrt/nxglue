// sys-host: the setup screen's music loop (assets/setup/setup_loop.ogg: our own procedural music, CC BY 4.0,
// assets/setup/LICENSE-assets; 64 s, 48 kHz stereo, made to loop sample-exactly from its first to its last frame).
// Decoded once, on the first call (any thread: the binder calls it from a worker), into 16-bit PCM that stays
// until syshost_setup_assets_free. The decoder is stb_vorbis (third_party/stb/stb_vorbis.c, public domain or MIT,
// unmodified), compiled inside this file with every one of its functions given internal linkage, so no stb_vorbis
// symbol leaves libsyshost (a port may carry its own copy). This file builds with warnings off for that reason
// (Makefile); its own code is the few lines at the end.
// SPDX-License-Identifier: MIT
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__) || defined(__GLIBC__) || defined(__APPLE__)
#include <alloca.h>
#endif
#include "syshost_setup.h"

#define STB_VORBIS_NO_STDIO 1
#define STB_VORBIS_NO_PUSHDATA_API 1
#define extern static   // (the decoder's API declarations: internal linkage; system headers are included above)
#include "../../third_party/stb/stb_vorbis.c"
#undef extern

extern const unsigned char syshost__setup_music_data[];
extern const unsigned long syshost__setup_music_data_size;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static SyshostSetupMusic g_mus;
static short *g_pcm;
static int g_state;   // 0 not tried, 1 ok, -1 bad data

SYSHOST_SETUP_API int syshost_setup_music(SyshostSetupMusic *out) {
    if (!out || out->size < sizeof(SyshostSetupMusic)) return SYSHOST_SETUP_E_INVALID;
    pthread_mutex_lock(&g_mu);
    if (!g_state) {
        int ch = 0, rate = 0;
        int n = stb_vorbis_decode_memory(syshost__setup_music_data, (int)syshost__setup_music_data_size, &ch, &rate, &g_pcm);
        if (n > 0 && ch >= 1 && ch <= 2 && rate > 0) {
            memset(&g_mus, 0, sizeof g_mus);
            g_mus.size = sizeof g_mus;
            g_mus.rate = (uint32_t)rate, g_mus.channels = (uint32_t)ch, g_mus.frames = (uint64_t)n;
            g_mus.pcm = g_pcm;
            g_mus.credit = SYSHOST_SETUP_ASSET_CREDIT;
            g_state = 1;
        } else {
            free(g_pcm);
            g_pcm = NULL;
            g_state = -1;
        }
    }
    int st = g_state;
    if (st > 0) { uint32_t sz = out->size; *out = g_mus; out->size = sz; }
    pthread_mutex_unlock(&g_mu);
    return st > 0 ? SYSHOST_SETUP_OK : SYSHOST_SETUP_E_FAILED;
}

void syshost__setup_art_free(void);
SYSHOST_SETUP_API void syshost_setup_assets_free(void) {
    pthread_mutex_lock(&g_mu);
    free(g_pcm);
    g_pcm = NULL;
    g_state = 0;
    pthread_mutex_unlock(&g_mu);
    syshost__setup_art_free();
}
