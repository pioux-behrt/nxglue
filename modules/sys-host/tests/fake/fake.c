// tests/fake/fake.c: see fake.h. SPDX-License-Identifier: MIT
#include "fake.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void die(const char *what) {
    printf("    fake: %s\n", what);
    fflush(stdout);
    _exit(1);
}

// ---------------------------------------------------------------- FakeHost
static void f_log(void *ctx, int level, const char *msg) {
    FakeHost *f = (FakeHost *)ctx;
    (void)level;
    if (f->nlog < FAKE_LOG_LINES) snprintf(f->log[f->nlog++], sizeof f->log[0], "%s", msg);
}
static void f_fatal(void *ctx, const char *msg) {
    FakeHost *f = (FakeHost *)ctx;
    f->fatal_calls++;
    snprintf(f->fatal_msg, sizeof f->fatal_msg, "%s", msg ? msg : "");
    if (f->fatal_jmp) longjmp(*f->fatal_jmp, 1);
    printf("    fake host: fatal(\"%s\") called\n", f->fatal_msg);
    fflush(stdout);
    _exit(1);
}
void *fake_guest_alloc(FakeHost *f, uint64_t size, uint64_t *guest_addr) {
    uint64_t at = (f->arena_used + 0xFFF) & ~0xFFFull;
    if (at + size > f->arena_size) return NULL;
    f->arena_used = at + size;
    if (guest_addr) *guest_addr = f->arena_base + at;
    return f->arena + at;
}
static void *f_guest_alloc(void *ctx, uint64_t size, uint64_t align, uint64_t *guest_addr) {
    FakeHost *f = (FakeHost *)ctx;
    if (align > 0x1000) {   // (the bump allocator aligns to pages; larger: round up)
        f->arena_used = (f->arena_used + align - 1) & ~(align - 1);
    }
    return fake_guest_alloc(f, size, guest_addr);
}
static void f_guest_free(void *ctx, uint64_t guest_addr) { (void)guest_addr; ((FakeHost *)ctx)->guest_frees++; }
static void *f_g2h(void *ctx, uint64_t a, uint64_t size, int write) {
    FakeHost *f = (FakeHost *)ctx;
    (void)write;
    if (a < f->arena_base || a - f->arena_base > f->arena_size || size > f->arena_size - (a - f->arena_base)) return NULL;
    return f->arena + (a - f->arena_base);
}
static void f_os_write(void *ctx, uint64_t a, uint64_t size) {
    FakeHost *f = (FakeHost *)ctx;
    (void)a;
    f->os_writes++, f->os_write_bytes += size;
}
static void evlog(FakeHost *f, char op, uint32_t id) {
    if (f->nevlog < FAKE_EVLOG) f->evlog[f->nevlog].op = op, f->evlog[f->nevlog++].id = id;
}
static uint32_t f_event_create(void *ctx, uint32_t *readable) {
    FakeHost *f = (FakeHost *)ctx;
    if (f->nevents >= FAKE_MAX_EVENTS) return 0;
    uint32_t id = ++f->nevents;
    if (readable) *readable = 0x1000 + id;
    evlog(f, 'c', id);
    return id;
}
static void f_event_signal(void *ctx, uint32_t id) {
    FakeHost *f = (FakeHost *)ctx;
    if (!id || id > f->nevents) die("event_signal: unknown event");
    f->event_signaled[id] = 1, f->event_signals[id]++;
    evlog(f, 's', id);
}
static void f_event_clear(void *ctx, uint32_t id) {
    FakeHost *f = (FakeHost *)ctx;
    if (!id || id > f->nevents) die("event_clear: unknown event");
    f->event_signaled[id] = 0;
    evlog(f, 'x', id);
}
static uint32_t f_shmem_create(void *ctx, uint64_t size, void (*on_map)(void *, void *, uint64_t), void *user) {
    FakeHost *f = (FakeHost *)ctx;
    void *p = fake_guest_alloc(f, size, NULL);
    if (!p) return 0;
    if (on_map) on_map(user, p, size);
    return 0x2000 + (uint32_t)(f->arena_used >> 12);
}
static int f_tmem_resolve(void *ctx, uint32_t handle, uint64_t *addr, uint64_t *size) {
    FakeHost *f = (FakeHost *)ctx;
    for (int i = 0; i < f->ntmem; i++)
        if (f->tmem[i].handle == handle) { *addr = f->tmem[i].addr, *size = f->tmem[i].size; return 0; }
    return -1;
}
uint32_t fake_tmem_add(FakeHost *f, uint64_t size) {
    if (f->ntmem >= 8) die("too many transfer memories");
    uint64_t a;
    if (!fake_guest_alloc(f, size, &a)) die("arena full");
    uint32_t h = 0x3000 + (uint32_t)f->ntmem;
    f->tmem[f->ntmem].handle = h, f->tmem[f->ntmem].addr = a, f->tmem[f->ntmem++].size = size;
    return h;
}
static void f_block_begin(void *ctx) { ((FakeHost *)ctx)->blocks_begun++; }
static void f_block_end(void *ctx) { ((FakeHost *)ctx)->blocks_ended++; }
static void f_thread_name(void *ctx, const char *name) {
    FakeHost *f = (FakeHost *)ctx;
    snprintf(f->last_thread_name, sizeof f->last_thread_name, "%s", name);
}
static int f_ui_keyboard(void *ctx, const char *initial, int max_len, char *out, int cap) {
    FakeHost *f = (FakeHost *)ctx;
    (void)initial;
    if (!f->keyboard_answer) return -1;
    snprintf(out, (size_t)cap, "%.*s", max_len, f->keyboard_answer);
    return 0;
}
static void f_ui_notice(void *ctx, const char *title, const char *text) { (void)title, (void)text; ((FakeHost *)ctx)->notices++; }
static int f_pad_poll(void *ctx, int player, struct SyshostPad *out) {
    FakeHost *f = (FakeHost *)ctx;
    f->pad_polls++;
    if (player < 0 || player >= 8) return -1;
    memcpy(out, &f->pads[player], sizeof(FakePadState));   // (M6 replaces FakePadState with SyshostPad)
    return f->pads[player].connected ? 0 : -1;
}

void fake_host_init(FakeHost *f, uint32_t guest_abi, uint64_t arena_size) {
    memset(f, 0, sizeof *f);
    f->guest_abi = guest_abi;
    f->arena_size = arena_size ? arena_size : (16u << 20);
    f->arena = (uint8_t *)calloc(1, (size_t)f->arena_size);
    if (!f->arena) die("arena calloc");
    f->arena_base = guest_abi == SYSHOST_GUEST_ILP32 ? 0x10000000ull : 0x7000000000ull;
    SyshostHost *h = &f->host;
    h->size = sizeof *h, h->abi = NXGLUE_ABI, h->ctx = f;
    h->log = f_log, h->fatal = f_fatal;
    h->guest_alloc = f_guest_alloc, h->guest_free = f_guest_free, h->g2h = f_g2h, h->os_write = f_os_write;
    h->event_create = f_event_create, h->event_signal = f_event_signal, h->event_clear = f_event_clear;
    h->shmem_create = f_shmem_create, h->tmem_resolve = f_tmem_resolve;
    h->block_begin = f_block_begin, h->block_end = f_block_end, h->thread_name = f_thread_name;
    h->ui_keyboard = f_ui_keyboard, h->ui_notice = f_ui_notice, h->pad_poll = f_pad_poll;
}
void fake_host_free(FakeHost *f) { free(f->arena), f->arena = NULL; }
int fake_host_log_has(const FakeHost *f, const char *s) {
    for (int i = 0; i < f->nlog; i++)
        if (strstr(f->log[i], s)) return 1;
    return 0;
}
uint64_t fake_g(const FakeHost *f, const void *p) { return f->arena_base + (uint64_t)((const uint8_t *)p - f->arena); }
void *fake_h(const FakeHost *f, uint64_t a) { return f_g2h((void *)f, a, 0, 0); }
SyshostInstance *fake_instance(FakeHost *f, const char *prefix) {
    SyshostConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg, cfg.abi = NXGLUE_ABI, cfg.host = &f->host, cfg.guest_abi = f->guest_abi;
    cfg.settings_prefix = prefix;
    SyshostInstance *inst = NULL;
    int rc = syshost_create(&cfg, &inst);
    if (rc != SYSHOST_OK || !inst) die("syshost_create failed");
    return inst;
}

// ---------------------------------------------------------------- FakeClock
static uint64_t c_mono(void *ctx) { return ((FakeClock *)ctx)->now_ns; }
static int64_t c_wall(void *ctx) { FakeClock *c = (FakeClock *)ctx; return c->wall_base_s + (int64_t)(c->now_ns / 1000000000ull); }
static void c_sleep_until(void *ctx, uint64_t deadline) {
    FakeClock *c = (FakeClock *)ctx;
    if (deadline > c->now_ns) fake_clock_advance(c, deadline - c->now_ns);
}
static uint32_t c_timer_start(void *ctx, const char *name, uint64_t period, void (*fn)(void *), void *user) {
    FakeClock *c = (FakeClock *)ctx;
    if (!period || !fn) return 0;
    for (int i = 0; i < FAKE_MAX_TIMERS; i++) {
        if (c->t[i].used) continue;
        memset(&c->t[i], 0, sizeof c->t[i]);
        c->t[i].used = 1, c->t[i].period = period, c->t[i].next = c->now_ns + period;
        c->t[i].fn = fn, c->t[i].user = user, c->t[i].seq = ++c->seq;
        snprintf(c->t[i].name, sizeof c->t[i].name, "%s", name ? name : "");
        return (uint32_t)i + 1;
    }
    return 0;
}
static void c_timer_stop(void *ctx, uint32_t id) {
    FakeClock *c = (FakeClock *)ctx;
    if (id && id <= FAKE_MAX_TIMERS) c->t[id - 1].used = 0;
}
void fake_clock_init(FakeClock *c, uint64_t start_ns, int64_t wall_base_s) {
    memset(c, 0, sizeof *c);
    c->now_ns = start_ns, c->wall_base_s = wall_base_s;
    c->clock.ctx = c, c->clock.monotonic_ns = c_mono, c->clock.wall_s = c_wall, c->clock.sleep_until = c_sleep_until;
    c->clock.timer_start = c_timer_start, c->clock.timer_stop = c_timer_stop;
}
void fake_clock_advance(FakeClock *c, uint64_t ns) {
    uint64_t end = c->now_ns + ns;
    for (;;) {
        int best = -1;
        for (int i = 0; i < FAKE_MAX_TIMERS; i++) {
            if (!c->t[i].used || c->t[i].next > end) continue;
            if (best < 0 || c->t[i].next < c->t[best].next || (c->t[i].next == c->t[best].next && c->t[i].seq < c->t[best].seq))
                best = i;
        }
        if (best < 0) break;
        c->now_ns = c->t[best].next;
        c->t[best].next += c->t[best].period;
        c->t[best].fires++;
        c->t[best].fn(c->t[best].user);   // (may stop or start timers)
    }
    c->now_ns = end;
}

// ---------------------------------------------------------------- FakeVfs
static FakeVfsFile *vfs_find(FakeVfs *v, uint32_t root, const char *path) {
    FakeVfsFile *base = NULL;
    for (int i = 0; i < v->n; i++) {
        FakeVfsFile *e = &v->f[i];
        if (e->root != root || strcmp(e->path, path) != 0) continue;
        if (e->layer == FAKE_VFS_LAYER_MODS) return e;   // the overlay wins
        base = e;
    }
    return base;
}
static int is_dir_of(const char *dir, const char *path) {   // path lies under dir ("" = the root)
    size_t n = strlen(dir);
    if (!n) return 1;
    return strncmp(path, dir, n) == 0 && path[n] == '/';
}
static int v_stat(void *ctx, uint32_t root, const char *path, uint64_t *size, int *is_dir) {
    FakeVfs *v = (FakeVfs *)ctx;
    FakeVfsFile *e = vfs_find(v, root, path);
    if (e) { if (size) *size = e->size; if (is_dir) *is_dir = 0; return 0; }
    for (int i = 0; i < v->n; i++)
        if (v->f[i].root == root && is_dir_of(path, v->f[i].path)) { if (size) *size = 0; if (is_dir) *is_dir = 1; return 0; }
    return -1;
}
static int64_t v_read(void *ctx, uint32_t root, const char *path, uint64_t off, void *buf, uint64_t n) {
    FakeVfs *v = (FakeVfs *)ctx;
    FakeVfsFile *e = vfs_find(v, root, path);
    if (!e) return -1;
    v->reads++;
    if (off >= e->size) return 0;
    if (n > e->size - off) n = e->size - off;
    memcpy(buf, e->data + off, (size_t)n);
    return (int64_t)n;
}
static int v_write(void *ctx, uint32_t root, const char *path, const void *buf, uint64_t n) {
    FakeVfs *v = (FakeVfs *)ctx;
    if (root != SYSHOST_BACK_ROOT_SAVE) return -1;   // (the data root is read-only)
    fake_vfs_put(v, root, 0, path, buf, n);
    v->writes++;
    return 0;
}
static int v_remove(void *ctx, uint32_t root, const char *path) {
    FakeVfs *v = (FakeVfs *)ctx;
    if (root != SYSHOST_BACK_ROOT_SAVE) return -1;
    for (int i = 0; i < v->n; i++)
        if (v->f[i].root == root && strcmp(v->f[i].path, path) == 0) {
            free(v->f[i].data);
            v->f[i] = v->f[--v->n];
            return 0;
        }
    return -1;
}
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int v_list(void *ctx, uint32_t root, const char *dir, void (*fn)(void *, const char *, int), void *user) {
    FakeVfs *v = (FakeVfs *)ctx;
    char names[128][256];
    int isdir[128], n = 0;
    size_t dl = strlen(dir);
    for (int i = 0; i < v->n; i++) {
        if (v->f[i].root != root || !is_dir_of(dir, v->f[i].path)) continue;
        const char *rest = v->f[i].path + (dl ? dl + 1 : 0);
        const char *slash = strchr(rest, '/');
        size_t len = slash ? (size_t)(slash - rest) : strlen(rest);
        int dup = 0;
        for (int k = 0; k < n; k++)
            if (strlen(names[k]) == len && strncmp(names[k], rest, len) == 0) dup = 1;
        if (dup || n >= 128) continue;
        snprintf(names[n], sizeof names[n], "%.*s", (int)len, rest);
        isdir[n++] = slash != NULL;
    }
    if (!n && v_stat(ctx, root, dir, NULL, NULL) != 0 && dl) return -1;
    char *order[128];
    for (int i = 0; i < n; i++) order[i] = names[i];
    qsort(order, (size_t)n, sizeof order[0], cmp_str);
    for (int i = 0; i < n; i++) fn(user, order[i], isdir[(order[i] - names[0]) / (ptrdiff_t)sizeof names[0]]);
    return n;
}
void fake_vfs_init(FakeVfs *v) {
    memset(v, 0, sizeof *v);
    v->files.ctx = v, v->files.stat = v_stat, v->files.read = v_read, v->files.write = v_write;
    v->files.remove = v_remove, v->files.list = v_list;
}
void fake_vfs_free(FakeVfs *v) { for (int i = 0; i < v->n; i++) free(v->f[i].data); v->n = 0; }
void fake_vfs_put(FakeVfs *v, uint32_t root, int layer, const char *path, const void *data, uint64_t size) {
    FakeVfsFile *e = NULL;
    for (int i = 0; i < v->n; i++)
        if (v->f[i].root == root && v->f[i].layer == layer && strcmp(v->f[i].path, path) == 0) e = &v->f[i];
    if (!e) {
        if (v->n >= 128) die("fake vfs full");
        e = &v->f[v->n++];
        memset(e, 0, sizeof *e);
        e->root = root, e->layer = layer;
        snprintf(e->path, sizeof e->path, "%s", path);
    }
    free(e->data);
    e->data = (uint8_t *)malloc(size ? (size_t)size : 1);
    if (!e->data) die("fake vfs malloc");
    if (size) memcpy(e->data, data, (size_t)size);
    e->size = size;
}

// ---------------------------------------------------------------- FakeFonts
static int ff_query(void *ctx, const char *lang, const char *extra_dir, SyshostBackFontCandidate *out, int max) {
    FakeFonts *f = (FakeFonts *)ctx;
    (void)extra_dir;
    f->queries++;
    if (!lang) lang = "";
    int n = 0;
    for (int i = 0; i < f->ncand && n < max; i++)
        if (strcmp(f->cand[i].lang, lang) == 0) out[n++] = f->cand[i].c;   // the exact tag ("" = the general list)
    return n;
}
static int ff_read(void *ctx, const char *path, uint8_t **data, uint64_t *size) {
    FakeFonts *f = (FakeFonts *)ctx;
    f->reads++;
    for (int i = 0; i < f->nfile; i++)
        if (strcmp(f->file[i].path, path) == 0) {
            *data = (uint8_t *)malloc((size_t)f->file[i].size + 1);
            if (!*data) return -1;
            memcpy(*data, f->file[i].data, (size_t)f->file[i].size);
            *size = f->file[i].size;
            return 0;
        }
    return -1;
}
void fake_fonts_init(FakeFonts *f) {
    memset(f, 0, sizeof *f);
    f->src.ctx = f, f->src.query = ff_query, f->src.read_file = ff_read;
    f->src.bundled = syshost__back_font_bundled(&f->src.bundled_size);   // the real embedded font, as in a real instance
    f->src.buttons = syshost__back_font_buttons(&f->src.buttons_size);   // and the real button bank
}
void fake_fonts_set_bundled(FakeFonts *f, const void *data, uint64_t size) { f->src.bundled = (const uint8_t *)data, f->src.bundled_size = size; }
void fake_fonts_free(FakeFonts *f) { for (int i = 0; i < f->nfile; i++) free(f->file[i].data); f->nfile = 0; }
void fake_fonts_add_file(FakeFonts *f, const char *path, const void *data, uint64_t size) {
    if (f->nfile >= 16) die("fake fonts: too many files");
    FakeFontFile *e = &f->file[f->nfile++];
    snprintf(e->path, sizeof e->path, "%s", path);
    e->data = (uint8_t *)malloc((size_t)size + 1);
    if (!e->data) die("fake fonts malloc");
    memcpy(e->data, data, (size_t)size);
    e->size = size;
}
void fake_fonts_add_system(FakeFonts *f, const char *lang, const char *path, int face) {
    if (f->ncand >= 16) die("fake fonts: too many candidates");
    snprintf(f->cand[f->ncand].lang, sizeof f->cand[0].lang, "%s", lang);
    SyshostBackFontCandidate *c = &f->cand[f->ncand++].c;
    memset(c, 0, sizeof *c);
    c->source = SYSHOST_BACK_FONT_SRC_SYSTEM, c->face_index = face;
    snprintf(c->path, sizeof c->path, "%s", path);
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
static void be16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
// The "cmap" table is a real format-12 cmap that maps ASCII, kana, CJK ideographs and Hangul (so a fake font passes the
// script-coverage rule); the other tables are 4 filler bytes. fake_font_strip_cjk() turns a fake into a Latin-only font.
#define FAKE_CMAP_LEN 88u
static uint32_t fake_tab_len(const char *tag) { return memcmp(tag, "cmap", 4) ? 4u : FAKE_CMAP_LEN; }
void fake_font_fill_cmap(uint8_t *t) {
    be16(t, 0), be16(t + 2, 1);                    // version, one encoding record
    be16(t + 4, 3), be16(t + 6, 10), be32(t + 8, 12);   // Windows, UCS-4: subtable at 12
    uint8_t *s = t + 12;
    be16(s, 12), be32(s + 4, 76), be32(s + 12, 5);
    static const uint32_t r[5][2] = {{0x20, 0x7E}, {0x3041, 0x30FF}, {0x4E00, 0x9FFF}, {0xAC00, 0xD7A3}, {0xFF00, 0xFFEF}};
    for (int i = 0; i < 5; i++) {
        be32(s + 16 + 12 * i, r[i][0]), be32(s + 20 + 12 * i, r[i][1]), be32(s + 24 + 12 * i, 1 + (uint32_t)i * 0x10000);
    }
}
uint8_t *fake_font_sfnt(uint32_t version, const char *const *tags, int faces, uint64_t *len) {
    int nt = 0;
    uint32_t body = 0;
    while (tags && tags[nt]) body += fake_tab_len(tags[nt++]);
    uint32_t face_len = 12 + 16 * (uint32_t)nt + body;
    if (faces < 1) faces = 1;
    uint32_t head = faces > 1 ? 12 + 4 * (uint32_t)faces : 0;
    uint64_t total = head + (uint64_t)face_len * (uint64_t)faces;
    uint8_t *p = (uint8_t *)calloc(1, (size_t)total);
    if (!p) die("sfnt calloc");
    if (faces > 1) {
        memcpy(p, "ttcf", 4);
        be32(p + 4, 0x00010000);
        be32(p + 8, (uint32_t)faces);
        for (int i = 0; i < faces; i++) be32(p + 12 + 4 * i, head + face_len * (uint32_t)i);
    }
    for (int fc = 0; fc < faces; fc++) {
        uint8_t *s = p + head + face_len * (uint32_t)fc;
        uint32_t base = head + face_len * (uint32_t)fc;
        uint32_t pos = base + 12 + 16 * (uint32_t)nt;
        be32(s, version);
        be16(s + 4, (uint32_t)nt);
        for (int i = 0; i < nt; i++) {
            uint8_t *d = s + 12 + 16 * i;
            uint32_t tl = fake_tab_len(tags[i]);
            memcpy(d, tags[i], 4);
            be32(d + 8, pos);   // (offsets are from the file start)
            be32(d + 12, tl);
            if (tl == FAKE_CMAP_LEN) fake_font_fill_cmap(p + pos);
            pos += tl;
        }
    }
    *len = total;
    return p;
}
// turns every cmap of a fake sfnt / ttc into ASCII-only (no kana, kanji or Hangul)
void fake_font_strip_cjk(uint8_t *p, uint64_t len) {
    for (uint64_t i = 0; i + FAKE_CMAP_LEN <= len; i++)
        if (!memcmp(p + i, "cmap", 4) && i >= 12) {   // a table-directory entry: tag, checksum, offset, length
            uint32_t off = (uint32_t)p[i + 8] << 24 | (uint32_t)p[i + 9] << 16 | (uint32_t)p[i + 10] << 8 | p[i + 11];
            if (off + FAKE_CMAP_LEN <= len) { for (int g = 1; g < 5; g++) be32(p + off + 12 + 16 + 12 * g, 1), be32(p + off + 12 + 20 + 12 * g, 0); }
        }
}

// turns every cmap of a fake sfnt / ttc into CJK-only (the ASCII range emptied: kana and kanji stay, no Latin, no digits)
void fake_font_strip_latin(uint8_t *p, uint64_t len) {
    for (uint64_t i = 0; i + FAKE_CMAP_LEN <= len; i++)
        if (!memcmp(p + i, "cmap", 4) && i >= 12) {
            uint32_t off = (uint32_t)p[i + 8] << 24 | (uint32_t)p[i + 9] << 16 | (uint32_t)p[i + 10] << 8 | p[i + 11];
            if (off + FAKE_CMAP_LEN <= len) be32(p + off + 12 + 16, 1), be32(p + off + 12 + 20, 0);
        }
}

void fake_back(SyshostBack *out, FakeClock *c, SyshostBackSink *sink, FakeVfs *v, FakeFonts *fonts) {
    syshost__back_default(out);
    if (c) out->clock = &c->clock;
    if (sink) out->sink = sink;
    if (v) out->files = &v->files;
    if (fonts) out->fonts = &fonts->src;
}
