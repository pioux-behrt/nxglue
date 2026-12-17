"""(gfx-host) Sampler objects copied by value (objects.c, [sampler-inline] block). No GPU is needed.

Games copy NVNsampler objects by value and finalize one copy while others live on (one game sampler cache).
Extracts the sampler-inline block, compiles it with stubs and checks: a byte copy compares equal to a fresh sampler of
the same state after the object it came from is finalized; different state compares unequal; the backend handle never
takes part; finalize only clears word 0. (v021 A32 r2: the inline state is the packed builder state,
NvnSamplerBState, 40 bytes after word 0, so it also fits an ILP32 guest's smaller objects; it has no backend handle.) With ASan (when the compiler has it), any read of freed memory fails the test.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
ob = (root / "src/nvn/objects.c").read_text()
nh = (root / "src/nvn/nvn.h").read_text()
blk = ob[ob.index("// [sampler-inline begin]"):ob.index("// [sampler-inline end]")]
t0 = nh.index("typedef struct {\n    uint32_t min_filter, mag_filter")
desc = nh[t0:nh.index("} NvnSamplerDesc;", t0) + len("} NvnSamplerDesc;")]
b0 = ob.index("typedef struct {\n    uint8_t min_filter, mag_filter")
desc += "\n" + ob[b0:ob.index("} NvnSamplerBState;", b0) + len("} NvnSamplerBState;")]

harness = r"""
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint64_t x[32]; uint64_t lr; } GfxhostArgs;
#define NVN(name) static void p_##name(GfxhostArgs *c)
#define A(i) (c->x[(i)])
#define AP(i) ((void *)(uintptr_t)c->x[(i)])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define G(T, base, off) (*(T *)((uint8_t *)(uintptr_t)(base) + (off)))
""" + desc + "\n" + blk + r"""
static uint64_t init(void *obj, const void *builder) { GfxhostArgs a = {{(uintptr_t)obj, (uintptr_t)builder}}; p_nvnSamplerInitialize(&a); return a.x[0]; }
static void fin(void *obj) { GfxhostArgs a = {{(uintptr_t)obj}}; p_nvnSamplerFinalize(&a); }
static int cmp(void *x, void *y) { GfxhostArgs a = {{(uintptr_t)x, (uintptr_t)y}}; p_nvnSamplerCompare(&a); return (int)a.x[0]; }
int main(void) {
    uint8_t b1[96] = {0}, b2[96] = {0};
    NvnSamplerBState *d1 = (NvnSamplerBState *)(b1 + 8), *d2 = (NvnSamplerBState *)(b2 + 8);
    d1->min_filter = 5; d1->mag_filter = 1; d1->wrap[0] = d1->wrap[1] = d1->wrap[2] = 1; d1->lod_max = 1000.0f; d1->max_aniso = 4.0f;
    *d2 = *d1; d2->wrap[2] = 0;
    uint8_t *s = malloc(96), *t = malloc(96), *u = malloc(96), copy[96];
    assert(init(s, b1) == 1 && init(t, b1) == 1 && init(u, b2) == 1);
    assert(cmp(s, t) && !cmp(s, u));
    memcpy(copy, s, 96);           // the game copies the object by value ...
    fin(s); free(s);               // ... and finalizes and frees the one it came from
    assert(cmp(copy, t) && !cmp(copy, u));   // the copy still compares by its state
    fin(t);
    assert(G(uint64_t, t, 0) == 0 && ((NvnSamplerBState *)(t + 8))->min_filter == 5);  // finalize clears word 0 only
    fin(u); free(t); free(u);
    puts("PASS sampler copies: compare by inline state after the original is finalized");
    return 0;
}
"""

cc = shlex.split(os.environ.get("CC", "cc"))
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / "t.c"; exe = Path(d) / "t"
    src.write_text(harness)
    asan = subprocess.run(cc + ["-fsanitize=address", "-x", "c", "-", "-o", str(Path(d) / "probe")], input="int main(void){return 0;}",
                          text=True, capture_output=True).returncode == 0 and os.name != "nt"
    flags = ["-O1", "-g", "-Wall", "-Werror", "-std=c11"] + (["-fsanitize=address"] if asan else [])
    r = subprocess.run(cc + flags + [str(src), "-o", str(exe)], text=True, capture_output=True)
    if r.returncode:
        print(r.stderr); raise SystemExit(1)
    r = subprocess.run([str(exe)], text=True, capture_output=True)
    print(r.stdout + r.stderr, end="")
    if r.returncode: raise SystemExit(1)
    print("(asan on)" if asan else "(asan off)")
