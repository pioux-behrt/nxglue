// SPDX-License-Identifier: MIT
// shader_asset_line (shader_prep.c): asset list lines (NXGLUE_DEBUG_TUNE=pipeline_prewarm=assets) as shader records
#include "../../src/nvn/shader_prep.c"
#include <assert.h>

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

int main(void) {
    char out[2400];
    bool pipe;
    uint64_t vs;
    ShaderRec r;
    // a sure state: a pipeline, the state fields as the record syntax has them
    assert(shader_asset_line("P bb42be32775fba9f 1f6c44531c44fab8 alRenderDepthOnly 0 c=3f,13,5,25 d=34 n=1 m=0 b=0 B= k=0 t=2 p=1\n",
                             out, sizeof out, NULL, 2, &pipe, &vs));
    assert(pipe && vs == 0xbb42be32775fba9full);
    assert(shader_rec_parse(out, &r));
    assert(r.kind == 'G' && r.fs == 0x1f6c44531c44fab8ull && r.flags == 2 && r.ncolor == 4 && r.color[0] == 0x3f &&
           r.color[3] == 0x25 && r.depth == 0x34 && r.samples == 1 && r.topo == 2 && r.poly_fill == 1 && !r.nattrib);
    // blend state and borrowed attributes
    assert(shader_asset_line("P 1 2 m 3 c=25 d=34 n=1 m=f b=1 B=0005060506010100 k=0 t=2 p=1", out, sizeof out,
                             " a=16,1022 s=8/0", 2, &pipe, &vs));
    assert(shader_rec_parse(out, &r));
    assert(pipe && r.nattrib == 2 && r.attrib[1] == 0x1022 && r.nstream == 1 && r.stream[0][0] == 8 && r.blend_on == 1 &&
           r.blend[0][1] == 0x05 && r.channel_mask == 0xf);
    // a state from a profile of another build: the program alone, the state a hint (its target kinds)
    assert(shader_asset_line("U 1 2 m 3 c=3f d=34 n=1 m=0 b=0 B= k=0 t=2 p=1", out, sizeof out, NULL, 2, &pipe, &vs));
    assert(!pipe && shader_rec_parse(out, &r) && r.ncolor == 1);
    // no state: the program alone, no targets
    assert(shader_asset_line("P 389b012d5a4a07a4 f313b8c6e52e9eb7 alPostEffectMask 0", out, sizeof out, NULL, 0, &pipe, &vs));
    assert(!pipe && shader_rec_parse(out, &r) && r.ncolor == 0 && r.vs == 0x389b012d5a4a07a4ull);
    // not asset lines
    assert(!shader_asset_line("G vs=1 fs=2 c=3f", out, sizeof out, NULL, 0, &pipe, &vs));
    assert(!shader_asset_line("P 1 2 m", out, sizeof out, NULL, 0, &pipe, &vs));
    assert(!shader_asset_line("# comment", out, sizeof out, NULL, 0, &pipe, &vs));
    assert(!shader_asset_line("P 0 2 m 0", out, sizeof out, NULL, 0, &pipe, &vs));  // (no hash)
    // the seen list's attributes by vertex shader
    char l1[] = "G vs=10 fs=2 f=2 a=16,1022 s=8/0 c=25 d=0 n=1 m=f b=0 B= k=0 t=2 p=1", l2[] = "G vs=5 fs=2 f=2 a=22 s=20/0 c=25";
    SeenVs t[2] = {{0x10, l1}, {0x5, l2}};
    qsort(t, 2, sizeof *t, seenvs_cmp);
    char ab[600];
    const char *a = seen_attr(t, 2, 0x10, ab, sizeof ab);
    assert(a && !strcmp(a, " a=16,1022 s=8/0"));
    assert(!seen_attr(t, 2, 0x11, ab, sizeof ab));
    puts("t_core_assetline: ok");
    return 0;
}
