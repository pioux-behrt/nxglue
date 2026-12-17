// NSO0 files: the header reader and LZ4, then segment placement shared with any later container (NxrtImage).
// SPDX-License-Identifier: MIT
#include "../kernel/internal.h"

// LZ4 block decompression, bounds-checked on both sides. Returns the bytes written (short on bad input).
static size_t lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    const uint8_t *s = src, *se = src + srclen;
    uint8_t *d = dst, *de = dst + dstlen;
    while (s < se) {
        uint8_t tok = *s++;
        size_t lit = tok >> 4;
        if (lit == 15) { uint8_t b; do { if (s >= se) return (size_t)(d - dst); b = *s++; lit += b; } while (b == 255); }
        if (lit > (size_t)(de - d) || lit > (size_t)(se - s)) break;
        memcpy(d, s, lit);
        d += lit; s += lit;
        if (se - s < 2) break;
        size_t off = (size_t)s[0] | ((size_t)s[1] << 8);
        s += 2;
        size_t ml = tok & 15;
        if (ml == 15) { uint8_t b; do { if (s >= se) return (size_t)(d - dst); b = *s++; ml += b; } while (b == 255); }
        ml += 4;
        if (!off || off > (size_t)(d - dst) || ml > (size_t)(de - d)) break;
        const uint8_t *m = d - off;
        while (ml--) *d++ = *m++;
    }
    return (size_t)(d - dst);
}

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *p = NULL;
    long n;
    if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) >= 0 && !fseek(f, 0, SEEK_SET) && (p = malloc((size_t)n + 1))) {
        if (fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = NULL; }
        else *len = (size_t)n;
    }
    fclose(f);
    return p;
}

NxrtErr nxrt_nso_open(const char *path, NxrtImage *img) {
    memset(img, 0, sizeof *img);
    size_t len = 0;
    uint8_t *raw = read_file(path, &len);
    if (!raw) return NXRT_E_IO;
    if (len < 0x100 || memcmp(raw, "NSO0", 4)) { free(raw); return NXRT_E_FORMAT; }
    uint32_t flags = rd32(raw + 0xC);
    for (int i = 0; i < 3; i++) {
        img->seg_file[i] = rd32(raw + 0x10 + i * 0x10);
        img->seg_mem[i] = rd32(raw + 0x14 + i * 0x10);
        img->seg_size[i] = rd32(raw + 0x18 + i * 0x10);
        img->seg_csize[i] = rd32(raw + 0x60 + i * 4);
        img->seg_lz4[i] = flags >> i & 1;
        uint64_t in_file = img->seg_lz4[i] ? img->seg_csize[i] : img->seg_size[i];
        if ((uint64_t)img->seg_file[i] + in_file > len) { free(raw); return NXRT_E_FORMAT; }
    }
    img->bss = rd32(raw + 0x3C);
    memcpy(img->build_id, raw + 0x40, sizeof img->build_id);
    img->raw = raw;
    img->len = len;
    return NXRT_OK;
}

// Segments into the guest window at `base`, then MOD0 and the dynamic table's address.
NxrtErr nxrt_image_place(const NxrtImage *img, const char *name, uint64_t base, NxrtModule *m) {
    uint64_t size = ((uint64_t)img->seg_mem[2] + img->seg_size[2] + img->bss + 0x3FFF) & ~0x3FFFull;
    for (int i = 0; i < 3; i++)
        if ((uint64_t)img->seg_mem[i] + img->seg_size[i] > size) return NXRT_E_FORMAT;
    if (base < LAY.guest_lo || base + size > LAY.guest_hi) return NXRT_E_FORMAT;
    if (nxrt_k.host.commit) nxrt_k.host.commit(nxrt_k.host.ctx, base, size);   // zero-filled, read / write
    for (int i = 0; i < 3; i++) {
        uint8_t *dst = (uint8_t *)nxrt_g2h(base) + img->seg_mem[i];
        if (img->seg_lz4[i]) {
            size_t got = lz4_decompress(img->raw + img->seg_file[i], img->seg_csize[i], dst, img->seg_size[i]);
            if (got != img->seg_size[i]) { LOG("[loader] %s: segment %d inflates to %zu of %u bytes\n", name, i, got, img->seg_size[i]); return NXRT_E_FORMAT; }
        } else memcpy(dst, img->raw + img->seg_file[i], img->seg_size[i]);
    }
    memset(m, 0, sizeof *m);
    m->size = sizeof *m;
    m->name = name;
    memcpy(m->build_id, img->build_id, sizeof m->build_id);
    m->base = base;
    m->bytes = size;
    m->text_off = img->seg_mem[0]; m->text_size = img->seg_size[0];
    m->ro_off = img->seg_mem[1];   m->ro_size = img->seg_size[1];
    m->data_off = img->seg_mem[2]; m->data_size = (uint64_t)img->seg_size[2] + img->bss;
    uint32_t mod0 = rd32(nxrt_g2h(base + 4));
    if ((uint64_t)mod0 + 8 > size || memcmp(nxrt_g2h(base + mod0), "MOD0", 4)) return NXRT_E_FORMAT;
    int32_t dyn = (int32_t)rd32(nxrt_g2h(base + mod0 + 4));
    int64_t dyn_off = (int64_t)mod0 + dyn;
    if (dyn_off < 0 || (uint64_t)dyn_off + 16 > size) return NXRT_E_FORMAT;
    m->dynamic = base + (uint64_t)dyn_off;
    return NXRT_OK;
}
