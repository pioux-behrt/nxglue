// SPDX-License-Identifier: MIT
// The shipped shader variant list (shader_prep.c, docs/VARIANT-LISTS.md): the hash-only check the loader applies, and
// the background preparation it turns on (NXGLUE_DEBUG_TEST=shader_prep unset) only when a port ships a list file.
#include "../../src/nvn/shader_prep.c"
#include <assert.h>
#include "../../src/nvn/nxglue_debug.h"

// (the backend and the seen list: not used by these cases)
bool renderer_prepare_begin(void) { return false; }
bool renderer_prepare_ex(const ShaderRec *r, const ShaderBlob *v, const ShaderBlob *f, bool p) { (void)r, (void)v, (void)f, (void)p; return false; }
int renderer_prepare_pending(void) { return 0; }
void renderer_prepare_end(void) {}
uint64_t renderer_prepare_worker_ns(void) { return 0; }
uint8_t renderer_record_flags(void) { return 2; }
static const char *t_driver = "tag A";  // (the prepared state's driver key, set by the cases)
bool renderer_driver_key(char *out, size_t n) { if (!t_driver) return false; snprintf(out, n, "%s", t_driver); return true; }
uint64_t renderer_cache_bytes(void) { return 0; }
void renderer_prepare_save(void) {}
int renderer_prepare_builders(bool on, int want) { (void)on; return want > 0 ? want : 1; }
uint64_t renderer_present_count(void) { return 0; }
bool shader_seen_on(void) { return false; }
void shader_seen_note(const ShaderRec *r) { (void)r; }
bool shader_seen_shipped(const char *l) { (void)l; return false; }
char *shader_seen_read(uint64_t *g) { *g = 0; return NULL; }
void shader_seen_prep_done(uint64_t g, const char *k) { (void)g, (void)k; }
bool shader_code_has(uint64_t h) { (void)h; return false; }
uint8_t *shader_code_get(uint64_t h, ShaderBlob *b) { (void)h, (void)b; return NULL; }
void shader_code_release(void) {}

static bool ok(const char *l) { return shader_variant_line_ok(l, strlen(l)); }


// ---- the record text form both ways (shader_rec_format / shader_rec_parse): every field, every default, refusals
static void rec_same(const ShaderRec *a, const ShaderRec *b) {
    assert(a->kind == b->kind && a->vs == b->vs && a->fs == b->fs && a->flags == b->flags);
    assert(a->nattrib == b->nattrib && !memcmp(a->attrib, b->attrib, sizeof a->attrib));
    assert(a->nstream == b->nstream && !memcmp(a->stream, b->stream, sizeof a->stream));
    assert(a->ncolor == b->ncolor && !memcmp(a->color, b->color, sizeof a->color) && !memcmp(a->cview, b->cview, sizeof a->cview));
    assert(a->depth == b->depth && a->samples == b->samples && a->channel_mask == b->channel_mask);
    assert(a->blend_on == b->blend_on && !memcmp(a->blend, b->blend, sizeof a->blend));
    assert(a->a2c == b->a2c && a->topo == b->topo && a->poly_fill == b->poly_fill);
    assert(!memcmp(a->local, b->local, sizeof a->local));
}

static void t_rec_roundtrip(void) {
    ShaderRec r = {0}, p;
    r.kind = 'G', r.vs = 0x0123456789abcdefull, r.fs = 0xfedcba9876543210ull, r.flags = SR_FLIP_Y | SR_FLIP_X;
    r.nattrib = 3, r.attrib[0] = 0x16, r.attrib[1] = 0x1022, r.attrib[2] = 0;
    r.nstream = 2, r.stream[0][0] = 0x20, r.stream[1][0] = 8, r.stream[1][1] = 1;
    r.ncolor = 3, r.color[0] = 0x25, r.color[1] = 0x3f, r.color[2] = 1, r.cview[1] = 0x25;
    r.depth = 0x34, r.channel_mask = 0xfff, r.blend_on = 0x5, r.a2c = 1, r.topo = 1, r.poly_fill = 3;
    for (int k = 0; k < 8; k++) r.blend[0][k] = (uint8_t)(k + 1), r.blend[2][k] = (uint8_t)(0xf0 + k);
    char t[2048], u[2048];
    static const uint32_t samples[] = {1, 2, 4, 8};
    for (size_t i = 0; i < sizeof samples / sizeof *samples; i++) {
        r.samples = samples[i];
        shader_rec_format(&r, t, sizeof t);
        assert(shader_rec_parse(t, &p));
        rec_same(&r, &p);
        shader_rec_format(&p, u, sizeof u);
        assert(!strcmp(t, u) && shader_variant_line_ok(t, strlen(t)));
    }
    assert(strstr(t, " n=8 ") && strstr(t, " B=0102030405060708,f0f1f2f3f4f5f6f7 "));
    ShaderRec c = {0};
    c.kind = 'C', c.vs = 0xabcull, c.local[0] = 8, c.local[1] = 4, c.local[2] = 2;
    shader_rec_format(&c, t, sizeof t);
    assert(shader_rec_parse(t, &p));
    rec_same(&c, &p);
    // a short buffer: the text is cut, never overrun
    char small[12];
    memset(small, 'x', sizeof small);
    shader_rec_format(&r, small, 10);
    assert(strlen(small) == 9 && small[10] == 'x' && small[11] == 'x');
}

static void t_rec_parse_defaults(void) {
    ShaderRec p;
    assert(shader_rec_parse("  \tG vs=1 fs=2", &p));  // (indent; every optional field absent)
    assert(p.kind == 'G' && p.vs == 1 && p.fs == 2 && p.nattrib == 0 && p.nstream == 0 && p.ncolor == 0);
    assert(p.samples == 1 && p.topo == 2 && p.poly_fill == 1 && p.blend_on == 0 && p.depth == 0);
    assert(shader_rec_parse("G fs=2 vs=1 n=0", &p) && p.vs == 1 && p.fs == 2 && p.samples == 1);  // (any order; 0 samples: 1)
    assert(shader_rec_parse("G vs=1 fs=2 xa=5 a=7", &p) && p.nattrib == 1 && p.attrib[0] == 7);  // ("xa=" is not "a=")
    assert(shader_rec_parse("G vs=1 fs=2 xa=5", &p) && p.nattrib == 0);
    assert(shader_rec_parse("C cs=a l=8,4,2\r", &p) && p.kind == 'C' && p.vs == 0xa);
    assert(p.local[0] == 8 && p.local[1] == 4 && p.local[2] == 2);
    assert(shader_rec_parse("G vs=1 fs=2 s=8/0,4/1 c=25:3f,1", &p) && p.nstream == 2 && p.stream[1][0] == 4);
    assert(p.stream[1][1] == 1 && p.ncolor == 2 && p.color[0] == 0x25 && p.cview[0] == 0x3f && p.color[1] == 1 && !p.cview[1]);
}

static void t_rec_parse_refusals(void) {
    static const char *const bad[] = {
        "", "X vs=1 fs=2", "g vs=1 fs=2", "G fs=2", "G vs=1", "G vs=0 fs=2", "G vs=1 fs=0",
        "G vs=1 fs=2 a=zz", "G vs=1 fs=2 a=1,zz", "G vs=1 fs=2 s=8", "G vs=1 fs=2 s=8/1,4",
        "G vs=1 fs=2 b=1 B=0102", "G vs=1 fs=2 b=3 B=0102030405060708",  // (fewer blend states than b= has bits)
        "C cs=1", "C l=1,1,1", "C cs=0 l=1,1,1", "C cs=1 l=64", "C cs=1 l=64,1", "C cs=1 l=x,1,1",
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        ShaderRec p;
        memset(&p, 0x5a, sizeof p);
        if (shader_rec_parse(bad[i], &p)) {
            fprintf(stderr, "t_core_variantlist: accepted \"%s\"\n", bad[i]);
            assert(0);
        }
    }
}

static void t_topo_class(void) {  // NVN draw modes -> point / line / triangle classes
    assert(shader_topo_class(0) == 0);
    assert(shader_topo_class(1) == 1 && shader_topo_class(3) == 1);
    for (uint32_t m = 2; m < 16; m++)
        if (m != 3) assert(shader_topo_class(m) == 2);
}

static void t_want_set(void) {  // the stages a run wants: from list text, deduplicated, through table growth
    assert(!want_has(1) && want_left() == 0);
    want_from("# gfxhost-variants 1\nG vs=1 fs=2\nC cs=3 l=1,1,1\r\njunk\n\nG vs=0 fs=5\nG vs=1 fs=4");
    assert(want_has(1) && want_has(2) && want_has(3) && want_has(4) && !want_has(5) && !want_has(0));
    assert(want_n == 4);
    for (uint64_t h = 1; h <= 5000; h++) want_add(h * 0x10001ull);
    want_add(1), want_add(0x10001ull), want_add(0);  // (again, and 0: nothing)
    assert(want_cap >= 2 * want_n && (want_cap & (want_cap - 1)) == 0);
    size_t have = 0;
    for (uint64_t h = 1; h <= 5000; h++) have += want_has(h * 0x10001ull);
    assert(have == 5000 && want_has(2) && want_has(3) && want_has(4) && !want_has(7));
    assert(want_n == 4 + 5000);  // (the four list stages and the new ones; repeats are not counted)
    want_all = true;
    assert(want_has(7) && want_has(0));
    want_all = false;
    free(want_tab), want_tab = NULL, want_cap = want_n = 0;
}

static void t_hex16(void) {
    assert(vl_hex16("0123456789abcdef") && vl_hex16("0123456789abcdef x"));
    assert(!vl_hex16("0123456789ABCDEF") && !vl_hex16("0123456789abcdef0") && !vl_hex16("0123456789abcde"));
    assert(!vl_hex16("0123456789abcdeg") && !vl_hex16("0123456789abcdef\t"));
}

static void t_cache_tag(void) {  // the cache tag file: equal text only (a scratch folder)
    char dir[] = "/tmp/t_cachetag.XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    assert(!shader_cache_tag_ok("cache/tag.txt", "x"));
    char tag[256];
    shader_cache_tag(tag, sizeof tag, "gpu A");
    assert(strstr(tag, " | gpu A") && strstr(tag, " translator "));
    shader_cache_tag_write("cache/tag.txt", tag);
    assert(shader_cache_tag_ok("cache/tag.txt", tag));
    char other[256];
    shader_cache_tag(other, sizeof other, "gpu B");
    assert(!shader_cache_tag_ok("cache/tag.txt", other));
    assert(!shader_cache_tag_ok("cache/tag.txt", "") && access("cache/tag.txt.tmp", F_OK) != 0);
    remove("cache/tag.txt"), rmdir("cache");
    assert(chdir("/") == 0 && rmdir(dir) == 0);
}

int main(void) {
    t_rec_roundtrip(), t_rec_parse_defaults(), t_rec_parse_refusals(), t_topo_class(), t_want_set(), t_hex16(), t_cache_tag();
    // a record in its own text form (what NXGLUE_DEBUG_TEST=record_keys writes) round-trips: accepted
    ShaderRec r = {0};
    r.kind = 'G', r.vs = 0xbb42be32775fba9full, r.fs = 0x1f6c44531c44fab8ull, r.flags = 2, r.nattrib = 2;
    r.attrib[0] = 0x16, r.attrib[1] = 0x1022, r.nstream = 1, r.stream[0][0] = 8, r.ncolor = 2, r.color[0] = 0x25;
    r.color[1] = 0x3f, r.cview[1] = 0x25, r.depth = 0x34, r.samples = 1, r.channel_mask = 0xff, r.blend_on = 1;
    r.blend[0][1] = 5, r.blend[0][2] = 6, r.topo = 2, r.poly_fill = 1;
    char g[2048], c[256];
    shader_rec_format(&r, g, sizeof g);
    assert(ok(g));
    ShaderRec rc = {0};
    rc.kind = 'C', rc.vs = 0x0123456789abcdefull, rc.local[0] = 64, rc.local[1] = 1, rc.local[2] = 1;
    shader_rec_format(&rc, c, sizeof c);
    assert(!strcmp(c, "C cs=0123456789abcdef l=64,1,1") && ok(c));
    // anything else is refused: free text, a name, extra fields, upper case, a zero hash, code bytes
    char bad[2200];
    snprintf(bad, sizeof bad, "%s name=alRenderDepthOnly", g);
    assert(!ok(bad));
    snprintf(bad, sizeof bad, "%s ", g);
    assert(!ok(bad));
    assert(!ok("C cs=0123456789ABCDEF l=64,1,1"));
    assert(!ok("C cs=0000000000000000 l=64,1,1"));
    assert(!ok("C cs=123 l=64,1,1"));
    assert(!ok("X 0123456789abcdef"));
    assert(!ok("# a free comment that could hold a name"));
    assert(!ok("# title MarioStage"));  // (upper case: no names in header values either)
    assert(ok("# title 0100abcd12345000") && ok("# lib 0.2.3-dev.709+gcdbcdd768322") && ok("# records 3745") && ok(""));
    // whole lists: the first line is the format's version; a list of another version is not used
    char list[4096];
    snprintf(list, sizeof list, "# gfxhost-variants 1\n# title 0100abcd12345000\n\n%s\n%s\r\n", g, c);
    int line = -1;
    assert(shader_variant_list_check(list, &line) == 2 && line == 0);
    snprintf(list, sizeof list, "# gfxhost-variants 2\n%s\n", g);
    assert(shader_variant_list_check(list, &line) == -1 && line == 1);
    snprintf(list, sizeof list, "%s\n", g);  // (no header)
    assert(shader_variant_list_check(list, &line) == -1 && line == 1);
    snprintf(list, sizeof list, "# gfxhost-variants 1\n%s\nvoid main() {}\n", g);
    assert(shader_variant_list_check(list, &line) == -1 && line == 3);
    assert(shader_variant_list_check("", &line) == -1);
    // no list file next to this test binary and NXGLUE_DEBUG_TEST=shader_prep unset: the background preparation is on for
    // every port (owner 12-11); it works only when the prepared state says so (below)
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:shader_prep", NULL);
    assert(!shader_prep_shipped_file() && prep_level() == 2 && shader_prep_background());
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:shader_prep", "0");
    assert(prep_level() == 0 && !shader_prep_background());
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:shader_prep", NULL);
    // the prepared state (cache/pipelines_prepared.txt), in a scratch folder
    char dir[] = "/tmp/t_prepstate.XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    int resume = -1;
    assert(prep_state_needed(&resume) == 0 && resume == 0);  // (no list: nothing to prepare)
    mkdir("cache", 0755);
    FILE *f = fopen("cache/shader_seen.txt", "wb");
    assert(f && fputs("G x\n", f) >= 0 && fclose(f) == 0);
    assert(prep_state_needed(&resume) == 1 && resume == 0);  // (a list, never prepared)
    PrepState s;
    assert(prep_state_now(&s) && !strcmp(s.tag, "tag A") && s.list == 0);
    s.done = 5, s.total = 9, s.complete = 0;
    prep_state_write(&s);
    assert(prep_state_needed(&resume) == 1 && resume == 5);  // (unfinished, same driver: goes on)
    s.done = 9, s.complete = 1;
    prep_state_write(&s);
    assert(prep_state_needed(&resume) == 0);                 // (complete for this driver)
    t_driver = "tag B";
    assert(prep_state_needed(&resume) == 1 && resume == 0);  // (a new driver or GPU: again, from the start)
    t_driver = NULL;
    assert(prep_state_needed(&resume) == -1);                // (no device yet)
    t_driver = "tag A";
    s.list = 0x1234;
    prep_state_write(&s);
    assert(prep_state_needed(&resume) == 1 && resume == 0);  // (another shipped list)
    f = fopen("cache/pipelines_prepared.txt", "wb");
    assert(f && fputs("junk\n", f) >= 0 && fclose(f) == 0);
    assert(prep_state_needed(&resume) == 1 && resume == 0);  // (not a state file)
    remove("cache/pipelines_prepared.txt"), remove("cache/shader_seen.txt"), rmdir("cache");
    assert(chdir("/") == 0 && rmdir(dir) == 0);
    printf("t_core_variantlist: ok\n");
    return 0;
}
