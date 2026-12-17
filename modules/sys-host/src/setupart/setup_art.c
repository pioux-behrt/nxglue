// sys-host: the setup screen's own background loop (assets/setup/setup_bg.nxbg, packed by tools/art/mksetupbg.py
// from the final art; our procedural pixel art, CC BY 4.0, assets/setup/LICENSE-assets). Decoded once, on the
// first call, into RGBA8 frames that stay for the process (about 10.6 MB at 384x216 x 32) until
// syshost_setup_assets_free. Inflate: the vendored zlib (third_party/zlib, Z_PREFIX build).
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "zlib.h"
#include "syshost_setup.h"

extern const unsigned char syshost__setup_bg_data[];
extern const unsigned long syshost__setup_bg_data_size;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static SyshostSetupArt g_art;
static uint8_t *g_pix;                 // n_frames * w * h * 4
#define SETUP_ART_MAX_FRAMES 32u     // (tools/art/mksetupbg.py packs 1..32; gfx-host's screen takes up to 32)
static const uint8_t *g_frames[SETUP_ART_MAX_FRAMES];
static int g_state;                    // 0 not tried, 1 ok, -1 bad data

static uint32_t rd16(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static int32_t rds16(const unsigned char *p) { return (int32_t)(int16_t)rd16(p); }
static uint32_t rd32(const unsigned char *p) { return rd16(p) | rd16(p + 2) << 16; }

// (Z_SOLO build: no default allocator)
static voidpf zal(voidpf o, uInt n, uInt sz) { (void)o; return calloc(n, sz); }
static void zfr(voidpf o, voidpf p) { (void)o; free(p); }

static int decode(void) {
    const unsigned char *d = syshost__setup_bg_data;
    unsigned long n = syshost__setup_bg_data_size;
    if (n < 36 || memcmp(d, "NXBG1\0\0\0", 8)) return -1;
    uint32_t w = rd16(d + 8), h = rd16(d + 10), nf = rd16(d + 12), ms = rd16(d + 14);
    uint32_t raw = rd32(d + 28), zn = rd32(d + 32);
    if (!w || !h || !nf || nf > SETUP_ART_MAX_FRAMES || (uint64_t)raw != (uint64_t)w * h * 3 * nf || 36ull + zn > n) return -1;
    uint8_t *rgb = malloc(raw);
    g_pix = malloc((size_t)w * h * 4 * nf);
    if (!rgb || !g_pix) { free(rgb); free(g_pix); g_pix = NULL; return -1; }
    z_stream z;
    memset(&z, 0, sizeof z);
    z.zalloc = zal, z.zfree = zfr;
    int ok = inflateInit(&z) == Z_OK;
    if (ok) {
        z.next_in = (Bytef *)(uintptr_t)(d + 36), z.avail_in = zn;
        z.next_out = rgb, z.avail_out = raw;
        ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == raw;
        inflateEnd(&z);
    }
    if (!ok) { free(rgb); free(g_pix); g_pix = NULL; return -1; }
    size_t px = (size_t)w * h;
    for (uint32_t f = 0; f < nf; f++) {   // frame 0 as is, each next one XORed with the one before
        uint8_t *src = rgb + px * 3 * f, *dst = g_pix + px * 4 * f;
        const uint8_t *prev = f ? rgb + px * 3 * (f - 1) : NULL;
        if (prev) for (size_t i = 0; i < px * 3; i++) src[i] ^= prev[i];
        for (size_t i = 0; i < px; i++) dst[4 * i] = src[3 * i], dst[4 * i + 1] = src[3 * i + 1], dst[4 * i + 2] = src[3 * i + 2], dst[4 * i + 3] = 255;
        g_frames[f] = dst;
    }
    free(rgb);
    memset(&g_art, 0, sizeof g_art);
    g_art.size = sizeof g_art;
    g_art.w = w, g_art.h = h, g_art.n_frames = nf, g_art.frame_ms = ms;
    g_art.safe_x = rds16(d + 16), g_art.safe_y = rds16(d + 18), g_art.safe_w = rds16(d + 20), g_art.safe_h = rds16(d + 22);
    g_art.crop43_x0 = rds16(d + 24), g_art.crop43_x1 = rds16(d + 26);
    g_art.frames = g_frames;
    g_art.credit = SYSHOST_SETUP_ASSET_CREDIT;
    return 1;
}

SYSHOST_SETUP_API int syshost_setup_art(SyshostSetupArt *out) {
    if (!out || out->size < sizeof(SyshostSetupArt)) return SYSHOST_SETUP_E_INVALID;
    pthread_mutex_lock(&g_mu);
    if (!g_state) g_state = decode();
    int st = g_state;
    if (st > 0) { uint32_t sz = out->size; *out = g_art; out->size = sz; }
    pthread_mutex_unlock(&g_mu);
    return st > 0 ? SYSHOST_SETUP_OK : SYSHOST_SETUP_E_FAILED;
}

void syshost__setup_art_free(void);
void syshost__setup_art_free(void) {
    pthread_mutex_lock(&g_mu);
    free(g_pix);
    g_pix = NULL;
    memset(g_frames, 0, sizeof g_frames);
    g_state = 0;
    pthread_mutex_unlock(&g_mu);
}
