// SPDX-License-Identifier: MIT
// The shader index over gzip files and GLSLC program blobs (shader_prep.c idx_gunzip, idx_glslc): a gzip stream from
// gzip -9 (dynamic Huffman) and a hand-written stored block decode to their text; a synthetic GLSLC blob's two stages
// are found by their code hashes. No game data.
#include "../../src/nvn/shader_prep.c"
#include <assert.h>
#include "../../src/nvn/nxglue_debug.h"


bool renderer_prepare_begin(void) { return false; }
bool renderer_prepare_ex(const ShaderRec *r, const ShaderBlob *v, const ShaderBlob *f, bool p) { (void)r, (void)v, (void)f, (void)p; return false; }
int renderer_prepare_pending(void) { return 0; }
void renderer_prepare_end(void) {}
uint64_t renderer_prepare_worker_ns(void) { return 0; }
uint8_t renderer_record_flags(void) { return 2; }
bool renderer_driver_key(char *out, size_t n) { snprintf(out, n, "tag"); return true; }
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


static void w32(uint8_t *d, size_t o, uint32_t v) { memcpy(d + o, &v, 4); }
static const uint8_t gz[] = {31,139,8,0,0,0,0,0,2,3,157,150,73,82,3,65,12,4,239,188,162,159,48,106,169,55,126,195,98,192,96,60,96,48,219,235,9,56,79,77,70,204,189,43,20,85,74,169,117,216,31,119,201,46,211,251,195,46,189,158,247,55,79,233,250,52,127,30,211,221,252,149,134,141,244,120,126,126,121,75,243,199,238,244,255,228,112,245,243,157,110,231,251,139,195,159,46,47,235,106,171,235,58,95,214,229,102,235,186,88,214,181,41,214,117,69,248,107,101,93,87,151,117,29,202,181,101,153,131,187,46,170,25,164,57,150,117,225,208,61,155,68,44,211,4,66,193,139,13,170,40,128,113,7,139,230,42,82,200,212,4,50,150,161,135,38,152,105,196,140,9,104,114,165,138,2,155,50,200,163,0,167,21,74,117,40,33,205,189,32,167,18,57,217,212,228,83,69,65,78,27,224,49,11,114,172,64,170,89,144,227,1,125,204,130,28,39,114,178,34,7,43,10,114,6,122,20,228,4,166,42,200,233,212,71,23,228,24,145,227,106,231,16,171,46,200,161,225,112,87,196,65,168,174,192,161,5,224,91,87,142,75,112,64,39,184,49,218,170,222,149,69,208,169,133,67,31,71,8,108,130,176,9,129,77,167,207,49,178,202,6,60,134,58,110,232,251,15,245,85,209,185,17,91,207,155,168,106,141,83,69,1,14,222,111,138,27,58,24,67,128,83,232,66,45,2,156,66,224,20,83,23,7,85,204,170,27,224,177,8,112,130,82,45,2,156,142,103,241,86,112,138,0,103,16,170,165,169,113,36,143,93,1,64,169,10,114,104,254,235,134,141,243,11,255,28,138,4,76,13,0,0,};

int main(void) {
    // gzip -9 of 60 generated lines
    char txt[4096]; size_t tn = 0;
    for (int i = 1; i <= 60; i++) tn += (size_t)snprintf(txt + tn, sizeof txt - tn, "line %d: the quick brown fox %d jumps over the lazy dog\n", i, i * i * 7919 % 1000);
    size_t on = 0;
    uint8_t *o = idx_gunzip(gz, sizeof gz, &on);
    assert(o && on == tn && !memcmp(o, txt, tn));
    free(o);
    // damaged stream: refused, never read past the end
    for (size_t cut = 20; cut < sizeof gz - 8; cut += 37) { uint8_t t[sizeof gz]; memcpy(t, gz, sizeof gz); memcpy(t + cut, t + cut - 8, 8); o = idx_gunzip(t, sizeof gz, &on); free(o); }
    assert(!idx_gunzip(gz, 10, &on));
    // stored block + header name field
    uint8_t g[64] = {0x1f, 0x8b, 8, 8, 0, 0, 0, 0, 0, 3, 'a', 0, 1, 5, 0, 0xfa, 0xff, 'h', 'e', 'l', 'l', 'o', 0, 0, 0, 0, 5, 0, 0, 0};
    o = idx_gunzip(g, 30, &on);
    assert(o && on == 5 && !memcmp(o, "hello", 5));
    free(o);

    // a GLSLC blob: two stages, control (magic 0x98761234, constants +0x6FC / +0x700) then the code
    enum { CTL = 0x880, SZ = 0x2000 };
    uint8_t *b = calloc(1, SZ);
    memcpy(b, "\x91\x68\x86\x19\0\0\0\0", 8);
    uint64_t hs[2];
    size_t base[2] = {0x2d0, 0x2d0 + CTL + 0x200}, len[2] = {0x200, 0x300};
    for (int s = 0; s < 2; s++) {
        size_t p = 0x90 + 0x90 * (size_t)s;
        w32(b, p + 4, (uint32_t)base[s]), w32(b, p + 0x34, CTL), w32(b, p + 0x38, (uint32_t)len[s]);
        memcpy(b + base[s], "\x34\x12\x76\x98", 4);
        w32(b, base[s] + 0x700, (uint32_t)len[s] - 0x40), w32(b, base[s] + 0x6FC, 0x40);
        for (size_t i = 0; i < len[s]; i++) b[base[s] + CTL + i] = (uint8_t)(s * 5 + i * 11);
        hs[s] = shader_code_hash(b + base[s] + CTL, len[s]);
    }
    idx_free();
    off_reset();
    idx_copy_path = "x.gz";
    idx_copy_scan("x.gz", b, SZ);
    // (no wanted shaders: listed without code, still found)
    assert(idx_find(hs[0]) && idx_find(hs[1]));
    assert(idx_find(hs[0])->const_offset == len[0] - 0x40 && idx_find(hs[1])->const_size == 0x40);
    uint8_t *tr = malloc(SZ); memcpy(tr, b, SZ); w32(tr, 0x90 + 4, SZ);   // a stage whose control lies outside the blob: skipped
    off_reset();
    idx_glslc(tr, SZ, 0, 1);
    free(tr);
    free(b);
    puts("t_core_gzindex OK");
    return 0;
}
