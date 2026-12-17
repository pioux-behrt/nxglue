// gfx-host frame captures: writer, reader and blob store (capfmt.h, docs/CAPTURE.md).
// SPDX-License-Identifier: MIT
#include <stdlib.h>
#include <string.h>

#define XXH_INLINE_ALL
#include "../../third_party/xxhash/xxhash.h"
#include "capfmt.h"

// the record layouts are part of the format: a change is a new major version
_Static_assert(sizeof(CapRegion) == 40, "CapRegion");
_Static_assert(sizeof(CapMemw) == 32, "CapMemw");
_Static_assert(sizeof(CapCall) == 232, "CapCall");
_Static_assert(sizeof(CapRetv) == 32, "CapRetv");
_Static_assert(sizeof(CapGcal) == 88, "CapGcal");
_Static_assert(sizeof(CapPres) == 24 + 8 + 16 + 8 + 1024, "CapPres");

CapHash gfxhost__cap_hash128(const void *p, size_t n) {
    XXH128_hash_t h = XXH3_128bits(p, n);
    XXH128_canonical_t c;
    XXH128_canonicalFromHash(&c, h);
    CapHash o;
    memcpy(o.b, c.digest, 16);
    return o;
}
uint64_t gfxhost__cap_hash64(const void *p, size_t n) { return XXH3_64bits(p, n); }
void gfxhost__cap_hash_hex(const CapHash *h, char out[33]) {
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", h->b[i]);
}

// ---- a set / map keyed by CapHash (open addressing)
typedef struct { CapHash h; uint8_t used; uint8_t *p; uint64_t n; } BlobEnt;
struct CapBlobs { BlobEnt *e; uint64_t cap, n; };
static uint64_t hslot(const CapHash *h, uint64_t cap) { uint64_t v; memcpy(&v, h->b, 8); return v & (cap - 1); }
static BlobEnt *bfind(CapBlobs *b, const CapHash *h, bool add) {
    if (add && (b->n + 1) * 2 > b->cap) {
        uint64_t ncap = b->cap ? b->cap * 2 : 1024;
        BlobEnt *ne = calloc(ncap, sizeof *ne), *old = b->e;
        for (uint64_t i = 0; i < b->cap; i++)
            if (old[i].used) {
                uint64_t k = hslot(&old[i].h, ncap);
                while (ne[k].used) k = (k + 1) & (ncap - 1);
                ne[k] = old[i];
            }
        free(old);
        b->e = ne, b->cap = ncap;
    }
    if (!b->cap) return NULL;
    for (uint64_t k = hslot(h, b->cap);; k = (k + 1) & (b->cap - 1)) {
        if (!b->e[k].used) {
            if (!add) return NULL;
            b->e[k].used = 1, b->e[k].h = *h;
            b->n++;
            return &b->e[k];
        }
        if (!memcmp(b->e[k].h.b, h->b, 16)) return &b->e[k];
    }
}
CapBlobs *gfxhost__capb_new(void) { return calloc(1, sizeof(CapBlobs)); }
void gfxhost__capb_put(CapBlobs *b, const CapHash *h, const uint8_t *p, uint64_t n) {
    BlobEnt *e = bfind(b, h, true);
    if (e->p) return;
    e->p = malloc(n ? n : 1);
    memcpy(e->p, p, n);
    e->n = n;
}
const uint8_t *gfxhost__capb_get(const CapBlobs *b, const CapHash *h, uint64_t *n) {
    BlobEnt *e = bfind((CapBlobs *)b, h, false);
    if (!e || !e->p) return NULL;
    if (n) *n = e->n;
    return e->p;
}
void gfxhost__capb_free(CapBlobs *b) {
    if (!b) return;
    for (uint64_t i = 0; i < b->cap; i++) free(b->e[i].p);
    free(b->e);
    free(b);
}

// ---- writer
struct CapWriter { FILE *f; uint64_t bytes, blobs, hits; CapBlobs *seen; char *buf; bool err; };

CapWriter *gfxhost__capw_open(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return NULL;
    CapWriter *w = calloc(1, sizeof *w);
    w->f = f;
    w->buf = malloc(1 << 22);
    setvbuf(f, w->buf, _IOFBF, 1 << 22);
    w->seen = gfxhost__capb_new();
    uint8_t hdr[16];
    memcpy(hdr, CAP_MAGIC, 8);
    uint32_t v[2] = {CAP_VERSION_MAJOR, CAP_VERSION_MINOR};
    memcpy(hdr + 8, v, 8);
    w->err |= fwrite(hdr, 1, 16, f) != 16;
    w->bytes = 16;
    return w;
}
bool gfxhost__capw_chunk(CapWriter *w, uint32_t tag, const void *a, size_t na, const void *b, size_t nb) {
    struct { uint32_t tag, codec; uint64_t len; } h = {tag, CAP_CODEC_RAW, na + nb};
    static const uint8_t zero[8];
    size_t pad = (8 - (na + nb) % 8) % 8;
    w->err |= fwrite(&h, 1, 16, w->f) != 16;
    if (na) w->err |= fwrite(a, 1, na, w->f) != na;
    if (nb) w->err |= fwrite(b, 1, nb, w->f) != nb;
    if (pad) w->err |= fwrite(zero, 1, pad, w->f) != pad;
    w->bytes += 16 + na + nb + pad;
    return !w->err;
}
bool gfxhost__capw_blob(CapWriter *w, const void *p, size_t n, CapHash *out) {
    CapHash h = gfxhost__cap_hash128(p, n);
    if (out) *out = h;
    BlobEnt *e = bfind(w->seen, &h, true);
    if (e->n || e->p) { w->hits++; return true; }
    e->n = n ? n : 1;  // (marks it written; no copy kept)
    w->blobs++;
    return gfxhost__capw_chunk(w, CAP_BLOB, h.b, 16, p, n);
}
uint64_t gfxhost__capw_bytes(const CapWriter *w) { return w->bytes; }
uint64_t gfxhost__capw_blob_count(const CapWriter *w, uint64_t *hits) { if (hits) *hits = w->hits; return w->blobs; }
bool gfxhost__capw_close(CapWriter *w) {
    if (!w) return false;
    gfxhost__capw_chunk(w, CAP_END_, NULL, 0, NULL, 0);
    bool ok = !w->err && fflush(w->f) == 0;
    ok &= fclose(w->f) == 0;
    free(w->seen->e);  // (entries hold no copies)
    free(w->seen);
    free(w->buf);
    free(w);
    return ok;
}

// ---- reader
struct CapReader { FILE *f; uint32_t minor; uint8_t *buf; uint64_t cap; };

CapReader *gfxhost__capr_open(const char *path, char *err, size_t nerr) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, nerr, "cannot open %s", path); return NULL; }
    uint8_t hdr[16];
    uint32_t v[2];
    if (fread(hdr, 1, 16, f) != 16 || memcmp(hdr, CAP_MAGIC, 8)) {
        snprintf(err, nerr, "%s: not an gfx-host capture", path);
        fclose(f);
        return NULL;
    }
    memcpy(v, hdr + 8, 8);
    if (v[0] != CAP_VERSION_MAJOR) {
        snprintf(err, nerr, "%s: capture format %u.%u, this build reads %u.x", path, v[0], v[1], CAP_VERSION_MAJOR);
        fclose(f);
        return NULL;
    }
    CapReader *r = calloc(1, sizeof *r);
    r->f = f;
    r->minor = v[1];
    return r;
}
int gfxhost__capr_next(CapReader *r, CapChunk *c) {
    struct { uint32_t tag, codec; uint64_t len; } h;
    if (fread(&h, 1, 16, r->f) != 16) return -1;
    if (h.len > (1ull << 36)) return -1;
    uint64_t padded = (h.len + 7) & ~7ull;
    if (padded + 1 > r->cap) {
        free(r->buf);
        r->cap = padded + 1;
        r->buf = malloc(r->cap);
        if (!r->buf) return -1;
    }
    if (padded && fread(r->buf, 1, padded, r->f) != padded) return -1;
    r->buf[h.len] = 0;  // (text chunks end in a NUL)
    c->tag = h.tag, c->codec = h.codec, c->len = h.len, c->data = r->buf;
    if (h.codec != CAP_CODEC_RAW) return -1;
    return h.tag == CAP_END_ ? 0 : 1;
}
uint32_t gfxhost__capr_version_minor(const CapReader *r) { return r->minor; }
void gfxhost__capr_close(CapReader *r) {
    if (!r) return;
    fclose(r->f);
    free(r->buf);
    free(r);
}
