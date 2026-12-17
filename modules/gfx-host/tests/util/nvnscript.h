// tests/util/nvnscript.h: the scripted guest (CONTRACTS §8). Test-only, MIT, header-only like
// the other tests/util helpers. NVN entry points are called by name through gfxhost_proc, checked against
// tests/data/nvn_signatures.tsv (generated from our own code); objects and buffers come from an identity-mapped
// GFXHOST_MEM_HEAP region the test maps with nvs_heap_region (the stage-A core behind the C0 bridge addresses guest
// memory as host memory). No Nintendo header or data.
// SPDX-License-Identifier: MIT
#pragma once
#include "b2.h"
#include "mx.h"
#include <ctype.h>
#include <sys/mman.h>

#define NVS_MAX_ROWS 1024u
#define NVS_MAX_VARS 256u
#define NVS_MAX_HEAPS 4u
#define NVS_OBJ_MIN 512u // (the table's obj column is a lower bound for the core's own structs)

typedef struct NvsRow {
    char name[80];
    unsigned x, v, obj, indirect;
    char ret;   // 'x', 'v' or '-'
} NvsRow;
static NvsRow nvs__rows[NVS_MAX_ROWS];
static unsigned nvs__nrows;

static inline void nvs__load_table(void) {
    if (nvs__nrows) return;
    const char *dir = getenv("B2_DATA");
    char path[512], line[512];
    snprintf(path, sizeof path, "%s/nvn_signatures.tsv", dir && *dir ? dir : "tests/data");
    FILE *f = fopen(path, "r");
    CHECKF(f != NULL, "nvnscript: open %s: %s (set B2_DATA)", path, strerror(errno));
    while (fgets(line, sizeof line, f) && nvs__nrows < NVS_MAX_ROWS) {
        if (line[0] == '#' || strncmp(line, "name\t", 5) == 0) continue;
        char name[80], ptr[64], ret[8];
        unsigned x, v, obj, ind;
        if (sscanf(line, "%79s %u %u %63s %u %7s %u", name, &x, &v, ptr, &obj, ret, &ind) != 7) continue;
        NvsRow *r = &nvs__rows[nvs__nrows++];
        snprintf(r->name, sizeof r->name, "%s", name);
        r->x = x, r->v = v, r->obj = obj, r->indirect = ind, r->ret = ret[0];
    }
    fclose(f);
    CHECKF(nvs__nrows > 0, "nvnscript: %s has no rows", path);
}
static inline const NvsRow *nvs__row(const char *name) {
    nvs__load_table();
    for (unsigned i = 0; i < nvs__nrows; i++)
        if (strcmp(nvs__rows[i].name, name) == 0) return &nvs__rows[i];
    return NULL;
}

// ---- heap regions: identity-mapped (guest address == host address), committed read-write, 2 MB aligned. The
// script never calls gfxhost_guest_commit: the test's mapping is the backing (a GFXHOST_RESERVE_PORT region).
typedef struct NvsHeap { uint32_t id; uint64_t base, len; void *map; size_t map_len; } NvsHeap;
static NvsHeap nvs__heaps[NVS_MAX_HEAPS];
static unsigned nvs__nheaps;
static inline void nvs_heap_region(GfxhostGuestRegion *r, uint32_t id, uint64_t len) {
    const uint64_t mb2 = 2ull << 20;
    len = (len + mb2 - 1) & ~(mb2 - 1);
    CHECK(nvs__nheaps < NVS_MAX_HEAPS);
    size_t ml = (size_t)(len + mb2);
    void *m = mmap(NULL, ml, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECKF(m != MAP_FAILED, "nvnscript: mmap %llu bytes: %s", (unsigned long long)ml, strerror(errno));
    uint64_t base = ((uint64_t)(uintptr_t)m + mb2 - 1) & ~(mb2 - 1);
    nvs__heaps[nvs__nheaps++] = (NvsHeap){ id, base, len, m, ml };
    memset(r, 0, sizeof *r);
    r->size = (uint32_t)sizeof *r;
    r->id = id;
    r->kind = GFXHOST_MEM_HEAP;
    r->guest_base = base;
    r->reserved_len = len;
    r->host_base = (void *)(uintptr_t)base;
    r->page = 4096;
    r->reserve_kind = GFXHOST_RESERVE_PORT;
}

// ---- the script
typedef struct NvsScript {
    GfxhostInstance *inst;
    uint64_t base, end, top;
    char names[NVS_MAX_VARS][32];
    uint64_t vals[NVS_MAX_VARS];
    unsigned nvars;
    char err[256];
    uint64_t gctx[32];   // a guest context of its own (GfxhostArgs.guest_ctx)
} NvsScript;

static inline NvsScript *nvs_open(GfxhostInstance *inst, uint32_t heap_region_id) {
    NvsHeap *h = NULL;
    for (unsigned i = 0; i < nvs__nheaps; i++)
        if (nvs__heaps[i].id == heap_region_id) h = &nvs__heaps[i];
    CHECKF(h != NULL, "nvnscript: no heap region %u (map it with nvs_heap_region)", heap_region_id);
    NvsScript *s = calloc(1, sizeof *s);
    CHECK(s != NULL);
    s->inst = inst;
    // (the first 64 KB and the last page stay unused: a game's heap allocator keeps its header at the base, and
    // the core probes write tracking on the last page)
    s->base = h->base, s->end = h->base + h->len - 4096, s->top = h->base + 0x10000;
    return s;
}
static inline void nvs_close(NvsScript *s) { free(s); }
static inline const char *nvs_error(const NvsScript *s) { return s->err; }

static inline uint64_t nvs_alloc(NvsScript *s, uint64_t bytes, uint64_t align) {
    if (!align) align = 16;
    uint64_t a = (s->top + align - 1) & ~(align - 1);
    CHECKF(a + bytes <= s->end, "nvnscript: out of heap (%llu bytes)", (unsigned long long)bytes);
    s->top = a + bytes;
    memset((void *)(uintptr_t)a, 0, (size_t)bytes);
    return a;
}

// an object's size: the biggest obj of any call on the type (nvn<Type><Upper>...), rounded up to 64, at least
// NVS_OBJ_MIN. type is NVN<type> with a lowercase first letter (NVNdeviceBuilder): 0 when no call names it.
static inline uint64_t nvs_obj_size(const char *type) {
    nvs__load_table();
    if (strncmp(type, "NVN", 3) != 0 || !type[3]) return 0;
    char pre[80];
    snprintf(pre, sizeof pre, "nvn%c%s", toupper((unsigned char)type[3]), type + 4);
    size_t n = strlen(pre);
    unsigned best = 0, found = 0;
    for (unsigned i = 0; i < nvs__nrows; i++) {
        const NvsRow *r = &nvs__rows[i];
        if (strncmp(r->name, pre, n) != 0 || !isupper((unsigned char)r->name[n])) continue;
        found = 1;
        if (r->obj > best) best = r->obj;
    }
    if (!found) return 0;
    uint64_t sz = ((uint64_t)best + 63) & ~63ull;
    return sz < NVS_OBJ_MIN ? NVS_OBJ_MIN : sz;
}

static inline uint64_t nvs_call(NvsScript *s, const char *nvn_name, const uint64_t *x, uint32_t nx, const float *v,
                                uint32_t nv) {
    const NvsRow *row = nvs__row(nvn_name);
    CHECKF(row != NULL, "nvnscript: %s is not in nvn_signatures.tsv", nvn_name);
    CHECKF(row->indirect || (nx >= row->x && nv >= row->v), "nvnscript: %s reads x0..x%u and %u float registers; "
           "given %u and %u", nvn_name, row->x ? row->x - 1 : 0, row->v, nx, nv);
    CHECKF(nx <= 31 && nv <= 8, "nvnscript: %s: too many arguments", nvn_name);
    GfxhostProc p = gfxhost_proc(s->inst, nvn_name);
    CHECKF(p != NULL, "nvnscript: gfxhost_proc(%s): %s", nvn_name, b2_err_text(s->inst));
    uint64_t X[31];
    uint8_t V[32 * 16];
    memset(X, 0, sizeof X), memset(V, 0, sizeof V);
    for (uint32_t i = 0; i < nx; i++) X[i] = x[i];
    for (uint32_t i = 0; i < nv; i++) memcpy(V + 16 * i, &v[i], sizeof v[i]);
    GfxhostArgs a;
    memset(&a, 0, sizeof a);
    a.size = (uint32_t)sizeof a, a.x = X, a.v = V, a.guest_ctx = s->gctx, a.inst = s->inst;
    p(&a);
    if (row->ret == 'v') {
        uint32_t bits;
        memcpy(&bits, V, sizeof bits);
        return bits;
    }
    return X[0];
}

// An entry point the port looked up earlier, called with x (the script's guest context). After loss gfxhost_proc
// itself answers NULL (it doesn't survive loss), so a test calls what it resolved before.
static inline uint64_t nvs_call_proc(NvsScript *s, GfxhostProc p, const uint64_t *x, uint32_t nx) {
    uint64_t X[31];
    uint8_t V[32 * 16];
    memset(X, 0, sizeof X), memset(V, 0, sizeof V);
    for (uint32_t i = 0; i < nx && i < 31; i++) X[i] = x[i];
    GfxhostArgs a;
    memset(&a, 0, sizeof a);
    a.size = (uint32_t)sizeof a, a.x = X, a.v = V, a.guest_ctx = s->gctx, a.inst = s->inst;
    p(&a);
    return X[0];
}

static inline uint64_t nvs_var(NvsScript *s, const char *name) {
    if (name[0] == '$') name++;
    for (unsigned i = 0; i < s->nvars; i++)
        if (strcmp(s->names[i], name) == 0) return s->vals[i];
    CHECKF(0, "nvnscript: no variable $%s", name);
    return 0;
}
static inline int nvs__bind(NvsScript *s, const char *name, uint64_t v) {
    if (name[0] == '$') name++;
    for (unsigned i = 0; i < s->nvars; i++)
        if (strcmp(s->names[i], name) == 0) return s->vals[i] = v, 0;
    if (s->nvars == NVS_MAX_VARS || strlen(name) >= sizeof s->names[0]) return -1;
    snprintf(s->names[s->nvars], sizeof s->names[0], "%s", name);
    s->vals[s->nvars++] = v;
    return 0;
}

// ---- the shader blobs the `shader` statement knows (mx.h words; the synthetic capture test's shaders)
static inline uint32_t nvs__shader(const char *id, uint8_t *out) {
    if (strcmp(id, "emit-vs-passthrough") == 0) {   // a0 -> position, a1 -> generic 0 (synth.c)
        uint64_t i[] = { mx_ald(0, 0x80, 4), mx_ald(4, 0x90, 4), mx_ast(0, 0x70, 4), mx_ast(4, 0x80, 4), mx_exit() };
        return mx_stage_blob(out, MX_VERTEX, i, 5, 0);
    }
    if (strcmp(id, "emit-fs-texture0") == 0) {   // samples texture slot 0 at generic 0's xy (synth.c)
        uint64_t i[] = { mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_texs_2d(0, 2, 4, 5, 8), mx_exit() };
        return mx_stage_blob(out, MX_FRAGMENT, i, 4, 0xF);
    }
    if (strcmp(id, "emit-vs-fullscreen") == 0) return mx_vs_fullscreen(out);   // §8's: one triangle, vertex index only
    return 0;
}

// ---- the script format (CONTRACTS §8)
#define NVS__FAIL(...) do { snprintf(s->err, sizeof s->err, __VA_ARGS__); return GFXHOST_E_INVALID; } while (0)

// a value: $var, $var+<off>, an integer (decimal or 0x hex); float tokens (<f>f) are told apart by the caller
static inline int nvs__value(NvsScript *s, const char *t, uint64_t *out) {
    char *end;
    if (t[0] == '$') {
        char name[40];
        const char *plus = strchr(t, '+');
        size_t n = plus ? (size_t)(plus - t - 1) : strlen(t + 1);
        if (n == 0 || n >= sizeof name) return -1;
        memcpy(name, t + 1, n), name[n] = 0;
        unsigned i;
        for (i = 0; i < s->nvars; i++)
            if (strcmp(s->names[i], name) == 0) break;
        if (i == s->nvars) return -1;
        uint64_t off = 0;
        if (plus) {
            off = strtoull(plus + 1, &end, 0);
            if (*end) return -1;
        }
        *out = s->vals[i] + off;
        return 0;
    }
    if (t[0] == '-') {
        long long v = strtoll(t, &end, 0);
        if (*end) return -1;
        *out = (uint64_t)v;
        return 0;
    }
    *out = strtoull(t, &end, 0);
    return *end ? -1 : 0;
}
static inline int nvs__is_float(const char *t) {
    size_t n = strlen(t);
    return n >= 2 && t[n - 1] == 'f' && t[0] != '$' && strncmp(t, "0x", 2) != 0;
}

// call <name> <args...>: returns 0 and *ret, or -1 (err set)
static inline int nvs__do_call(NvsScript *s, char **tok, int nt, uint64_t *ret) {
    if (nt < 1) return snprintf(s->err, sizeof s->err, "call: no entry point"), -1;
    uint64_t x[31];
    float v[8];
    uint32_t nx = 0, nv = 0;
    for (int i = 1; i < nt; i++) {
        if (nvs__is_float(tok[i])) {
            if (nv == 8) return snprintf(s->err, sizeof s->err, "call %.100s: more than 8 float arguments", tok[0]), -1;
            v[nv++] = strtof(tok[i], NULL);
        } else {
            if (nx == 31) return snprintf(s->err, sizeof s->err, "call %.100s: more than 31 arguments", tok[0]), -1;
            if (nvs__value(s, tok[i], &x[nx++])) return snprintf(s->err, sizeof s->err, "call %.100s: bad argument %.100s", tok[0], tok[i]), -1;
        }
    }
    if (!nvs__row(tok[0])) return snprintf(s->err, sizeof s->err, "call: %.100s is not in nvn_signatures.tsv", tok[0]), -1;
    *ret = nvs_call(s, tok[0], x, nx, v, nv);
    return 0;
}

// expect's left side: call ..., $var[+off], u32|u64|f32 $var+off (a guest memory read), stats.<field>
static inline int nvs__expr(NvsScript *s, char **tok, int nt, uint64_t *out) {
    if (nt >= 1 && strcmp(tok[0], "call") == 0) return nvs__do_call(s, tok + 1, nt - 1, out);
    if (nt == 2 && (!strcmp(tok[0], "u32") || !strcmp(tok[0], "u64") || !strcmp(tok[0], "f32"))) {
        uint64_t a;
        if (nvs__value(s, tok[1], &a)) return snprintf(s->err, sizeof s->err, "expect: bad address %.100s", tok[1]), -1;
        if (tok[0][1] == '6') memcpy(out, (void *)(uintptr_t)a, 8);
        else { uint32_t w; memcpy(&w, (void *)(uintptr_t)a, 4); *out = w; }
        return 0;
    }
    if (nt == 1 && strncmp(tok[0], "stats.", 6) == 0) {
        GfxhostFrameRecord fr;
        memset(&fr, 0, sizeof fr);
        fr.size = (uint32_t)sizeof fr;
        if (gfxhost_stats(s->inst, 0, &fr) != GFXHOST_OK)
            return snprintf(s->err, sizeof s->err, "expect %.100s: no frame record (%.100s)", tok[0], b2_err_text(s->inst)), -1;
        if (strcmp(tok[0] + 6, "draws") == 0) return *out = fr.draws, 0;
        if (strcmp(tok[0] + 6, "serial") == 0) return *out = fr.serial, 0;
        return snprintf(s->err, sizeof s->err, "expect: unknown field %.100s", tok[0]), -1;
    }
    if (nt == 1) {
        if (nvs__value(s, tok[0], out)) return snprintf(s->err, sizeof s->err, "expect: bad value %.100s", tok[0]), -1;
        return 0;
    }
    return snprintf(s->err, sizeof s->err, "expect: can't read the left side"), -1;
}

static inline GfxhostResult nvs__line(NvsScript *s, char *line) {
    char *hash = strchr(line, '#');
    if (hash) *hash = 0;
    char *tok[48];
    int nt = 0;
    for (char *t = strtok(line, " \t\r"); t; t = strtok(NULL, " \t\r")) {
        if (nt == 48) NVS__FAIL("too many tokens");
        tok[nt++] = t;
    }
    if (!nt) return GFXHOST_OK;
    const char *bind = NULL;
    if (nt >= 3 && tok[0][0] == '$' && strcmp(tok[1], "=") == 0) bind = tok[0], memmove(tok, tok + 2, (size_t)(nt -= 2) * sizeof *tok);
    uint64_t val = 0;
    const char *op = tok[0];
    if (!strcmp(op, "alloc")) {
        uint64_t n, al = 16;
        if ((nt != 2 && nt != 4) || nvs__value(s, tok[1], &n) || (nt == 4 && (strcmp(tok[2], "align") || nvs__value(s, tok[3], &al))))
            NVS__FAIL("alloc <bytes> [align <n>]");
        if (!al || (al & (al - 1))) NVS__FAIL("alloc: align %llu is not a power of two", (unsigned long long)al);
        val = nvs_alloc(s, n, al);
    } else if (!strcmp(op, "obj")) {
        uint64_t n = nt == 2 ? nvs_obj_size(tok[1]) : 0;
        if (!n) NVS__FAIL("obj: no call in the table names type %.100s", nt == 2 ? tok[1] : "(none)");
        val = nvs_alloc(s, n, 64);
    } else if (!strcmp(op, "call")) {
        if (nvs__do_call(s, tok + 1, nt - 1, &val)) return GFXHOST_E_INVALID;
    } else if (!strcmp(op, "write")) {
        uint64_t a, w;
        if (nt != 4 || nvs__value(s, tok[1], &a)) NVS__FAIL("write $var+<off> u32|u64|f32 <value>");
        if (!strcmp(tok[2], "f32")) {
            float f = strtof(tok[3], NULL);
            memcpy((void *)(uintptr_t)a, &f, 4);
        } else if (!strcmp(tok[2], "u32") || !strcmp(tok[2], "u64")) {
            if (nvs__value(s, tok[3], &w)) NVS__FAIL("write: bad value %.100s", tok[3]);
            if (tok[2][1] == '6') memcpy((void *)(uintptr_t)a, &w, 8);
            else { uint32_t u = (uint32_t)w; memcpy((void *)(uintptr_t)a, &u, 4); }
        } else NVS__FAIL("write: unknown width %.100s", tok[2]);
    } else if (!strcmp(op, "upload")) {
        uint64_t a, n;
        if (nt != 4 || nvs__value(s, tok[1], &a) || nvs__value(s, tok[3], &n)) NVS__FAIL("upload $var+<off> <spec> <bytes>");
        if (b2_gen(tok[2], (uint8_t *)(uintptr_t)a, (size_t)n) != (size_t)n) NVS__FAIL("upload: bad spec %.100s", tok[2]);
    } else if (!strcmp(op, "shader")) {
        uint64_t a;
        if (nt != 3 || nvs__value(s, tok[1], &a)) NVS__FAIL("shader $var <id>");
        val = nvs__shader(tok[2], (uint8_t *)(uintptr_t)a);
        if (!val) NVS__FAIL("shader: unknown id %.100s", tok[2]);
    } else if (!strcmp(op, "expect")) {
        int eq = -1;
        for (int i = 1; i < nt; i++)
            if (!strcmp(tok[i], "==")) eq = i;
        uint64_t want;
        if (eq < 2 || eq != nt - 2 || nvs__value(s, tok[nt - 1], &want)) NVS__FAIL("expect <expr> == <value>");
        if (nvs__expr(s, tok + 1, eq - 1, &val)) return GFXHOST_E_INVALID;
        if (val != want) NVS__FAIL("expect failed: %llu (%#llx), want %llu (%#llx)", (unsigned long long)val,
                                   (unsigned long long)val, (unsigned long long)want, (unsigned long long)want);
    } else if (!strcmp(op, "frames")) {
        uint64_t n;
        if (nt != 2 || nvs__value(s, tok[1], &n)) NVS__FAIL("frames <n>");
        val = gfxhost_test_run_frames(s->inst, (uint32_t)n);
    } else if (!strcmp(op, "jobs")) {
        val = gfxhost_run_jobs(s->inst, 0);
    } else NVS__FAIL("unknown statement %.100s", op);
    if (bind && nvs__bind(s, bind, val)) NVS__FAIL("too many variables, or the name %.100s is too long", bind);
    return GFXHOST_OK;
}

// Runs the script; GFXHOST_E_INVALID at the first bad or failing line (nvs_error says which, "line <n>: ...").
static inline GfxhostResult nvs_run(NvsScript *s, const char *text, uint64_t len) {
    s->err[0] = 0;
    uint64_t i = 0;
    unsigned ln = 0;
    while (i < len) {
        uint64_t j = i;
        while (j < len && text[j] != '\n') j++;
        char line[1024];
        ln++;
        if (j - i >= sizeof line) {
            snprintf(s->err, sizeof s->err, "line %u: longer than %u bytes", ln, (unsigned)sizeof line - 1);
            return GFXHOST_E_INVALID;
        }
        memcpy(line, text + i, (size_t)(j - i)), line[j - i] = 0;
        if (nvs__line(s, line) != GFXHOST_OK) {
            char e[sizeof s->err];
            snprintf(e, sizeof e, "%.100s", s->err);
            snprintf(s->err, sizeof s->err, "line %u: %.200s", ln, e);
            return GFXHOST_E_INVALID;
        }
        i = j + 1;
    }
    return GFXHOST_OK;
}
#undef NVS__FAIL

// ---- frames (C2): a device, a queue and a one-texture window ($dev, $q, $tex, $win), and one recorded present.
// Used by the frame tests (t_script, t_setters, t_gameid, t_events). A test runs the setup once, then
// nvs_present_one per present; the frames run with `frames <n>` (gfxhost_test_run_frames, MANUAL_RENDER).
static const char nvs_present_setup[] =
    "$devb = obj NVNdeviceBuilder\ncall nvnDeviceBuilderSetDefaults $devb\ncall nvnDeviceBuilderSetFlags $devb 0\n"
    "$dev = obj NVNdevice\nexpect call nvnDeviceInitialize $dev $devb == 1\n"
    "$qb = obj NVNqueueBuilder\ncall nvnQueueBuilderSetDevice $qb $dev\ncall nvnQueueBuilderSetDefaults $qb\n"
    "$q = obj NVNqueue\nexpect call nvnQueueInitialize $q $qb == 1\n"
    "$poolmem = alloc 0x40000 align 0x1000\n$pb = obj NVNmemoryPoolBuilder\ncall nvnMemoryPoolBuilderSetDevice $pb $dev\n"
    "call nvnMemoryPoolBuilderSetDefaults $pb\ncall nvnMemoryPoolBuilderSetStorage $pb $poolmem 0x40000\n"
    "$pool = obj NVNmemoryPool\nexpect call nvnMemoryPoolInitialize $pool $pb == 1\n"
    "$tb = obj NVNtextureBuilder\ncall nvnTextureBuilderSetDevice $tb $dev\ncall nvnTextureBuilderSetDefaults $tb\n"
    "call nvnTextureBuilderSetSize2D $tb 64 64\ncall nvnTextureBuilderSetFormat $tb 0x25\n"
    "call nvnTextureBuilderSetStorage $tb $pool 0\n$tex = obj NVNtexture\nexpect call nvnTextureInitialize $tex $tb == 1\n"
    "$texs = alloc 8\nwrite $texs+0 u64 $tex\n"
    "$wb = obj NVNwindowBuilder\ncall nvnWindowBuilderSetDevice $wb $dev\ncall nvnWindowBuilderSetDefaults $wb\n"
    "call nvnWindowBuilderSetTextures $wb 1 $texs\n$win = obj NVNwindow\nexpect call nvnWindowInitialize $win $wb == 1\n"
    "$idx = alloc 8\n";
static const char nvs_present_one[] = "call nvnWindowAcquireTexture $win 0 $idx\ncall nvnQueuePresentTexture $q $win 0\n";
// The scripted guest for a frame test: an instance under B2_SYNC (SYNC_WORKERS + MANUAL_RENDER) with a 16 MB heap
// region, the core attached and the setup run. NULL (the test skipped as M1b) without the C0 bridge. In two halves
// for a test that adds to the config or the host (present_record) in between: nvs_frames_init, then nvs_frames_start.
static inline void nvs_frames_init(B2Env *e, GfxhostGuestRegion *heap) {
    b2_env_init(e, B2_SYNC);
    nvs_heap_region(heap, 1, 16ull << 20);
    e->cfg.regions = heap;
    e->cfg.region_count = 1;
}
static inline NvsScript *nvs_frames_start(B2Env *e) {
    GfxhostInstance *inst = b2_create(e);
    if (gfxhost_proc(inst, "nvnDeviceInitialize") == NULL)
        M1B_TEST("no NVN entry points: the stage-A core links LASRecomp until M1b (a library without the C0 bridge)");
    NvsScript *s = nvs_open(inst, 1);
    GfxhostResult r = nvs_run(s, nvs_present_setup, sizeof nvs_present_setup - 1);
    CHECKF(r == GFXHOST_OK, "nvnscript: the frame setup failed: %s", nvs_error(s));
    return s;
}
static inline NvsScript *nvs_frames_env(B2Env *e, GfxhostGuestRegion *heap) {
    nvs_frames_init(e, heap);
    return nvs_frames_start(e);
}
// ---- device loss from a real submit (C4): a clear of the window texture submitted, then QueueFinish (the
// submit's work runs and goes to the queue there, under MANUAL_RENDER). nvs_lost_after_n runs the frame setup in a
// forked process (the core is a process singleton) and returns the queue submits the library reached before
// nvs_submit_one, the after_n at which GFXHOST_FAULT_DEVICE_LOST fires at that script's submit; the test is skipped
// (M1b) without the C0 bridge.
static const char nvs_submit_one[] =
    "$lcb = obj NVNcommandBuffer\nexpect call nvnCommandBufferInitialize $lcb $dev == 1\n"
    "call nvnCommandBufferAddCommandMemory $lcb $pool 0x20000 0x10000\ncall nvnCommandBufferBeginRecording $lcb\n"
    "$lrt = alloc 8\nwrite $lrt+0 u64 $tex\ncall nvnCommandBufferSetRenderTargets $lcb 1 $lrt 0 0 0\n"
    "$lcolor = alloc 16 align 16\nwrite $lcolor+0 f32 1.0\ncall nvnCommandBufferClearColor $lcb 0 $lcolor 0xF\n"
    "$lh = call nvnCommandBufferEndRecording $lcb\n$lhs = alloc 8\nwrite $lhs+0 u64 $lh\n"
    "call nvnQueueSubmitCommands $q 1 $lhs\ncall nvnQueueFinish $q\n";
static inline uint64_t nvs_lost_after_n(void) {
    int fd[2];
    CHECK(pipe(fd) == 0);
    fflush(stdout), fflush(stderr);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(fd[0]);
        th__marker_fd = -1;   // (not this test's verdict: the parent reads the exit status)
        B2Env e;
        static GfxhostGuestRegion heap;
        NvsScript *s = nvs_frames_env(&e, &heap);
        uint64_t n[2] = { 0, 0 }, fired = 0;
        CHECK_RES(gfxhost_test_fault_counts(e.inst, GFXHOST_FAULT_DEVICE_LOST, &n[0], &fired), GFXHOST_OK);
        CHECK(nvs_run(s, nvs_submit_one, sizeof nvs_submit_one - 1) == GFXHOST_OK);
        CHECK_RES(gfxhost_test_fault_counts(e.inst, GFXHOST_FAULT_DEVICE_LOST, &n[1], &fired), GFXHOST_OK);
        CHECK(write(fd[1], n, sizeof n) == (ssize_t)sizeof n);
        b2_rmrf(e.root);
        _exit(0);
    }
    close(fd[1]);
    uint64_t n[2] = { 0, 0 };
    ssize_t got = read(fd[0], n, sizeof n);
    close(fd[0]);
    int st = 0;
    CHECK(waitpid(pid, &st, 0) == pid);
    if (WIFEXITED(st) && WEXITSTATUS(st) == TH_EXIT_SKIP)
        M1B_TEST("no NVN entry points: the stage-A core links LASRecomp until M1b (a library without the C0 bridge)");
    CHECKF(WIFEXITED(st) && WEXITSTATUS(st) == 0 && got == (ssize_t)sizeof n, "the submit probe failed (status %#x)", st);
    CHECKF(n[1] > n[0], "nvs_submit_one reached no queue submit (%llu before, %llu after)", (unsigned long long)n[0],
           (unsigned long long)n[1]);
    return n[0];
}

static inline void nvs_present(NvsScript *s, uint32_t n) {   // n recorded presents
    for (uint32_t i = 0; i < n; i++) {
        GfxhostResult r = nvs_run(s, nvs_present_one, sizeof nvs_present_one - 1);
        CHECKF(r == GFXHOST_OK, "nvnscript: a present failed: %s", nvs_error(s));
    }
}
