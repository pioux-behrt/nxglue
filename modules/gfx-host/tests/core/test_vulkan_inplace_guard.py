"""(gfx-host, in-place guard stage 1, 2026-11-17) The decision that keeps the GPU from reading a pool page in place while
the game rewrites it (research libmali-inplace-design-20261117 §3, §7). No GPU is needed.

Extracts ipg_decide from src/nvn/vulkan/exec.c by its markers and drives it with a fake soft page write tracker
(a query reports the pages written since the last query and protects every page it covers; a write to a protected
page is recorded, as the port's SIGSEGV handler does) and a fake overlapped GPU: each frame the range is bound for
submission f, the game is told f is done before the GPU ran it (the overlap), may write the page, then the GPU reads.
An "early read" is a submission that read a page in place after the game wrote it for the next frame.
  G1 a static page (never written) stays in place, looked at once per submission;
  G2 a page written every frame: guard off = an early read every frame; on = one (the first look), then copied;
  G3 quiet -> hot -> quiet -> hot: one early read per quiet->hot change, in place again while it is quiet;
  G4 back-off: a page written all the time ends at exp 6 and is looked at rarely; exp decays after 8 quiet hot-lengths;
  G5 a range over a static and a written page is copied as a whole; table full or no tracking answer = copy;
  G6 two binds of a quiet page in one submission take one look.
The wiring (region_direct, ovs_flags, the dma-heap rule) is checked in the source.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = ''.join(p.read_text() for p in sorted((root / 'src/nvn/vulkan').glob('exec*.c')))  # (exec.c and its split files)
decide = source[source.index('// ---- in-place guard decision ('):source.index('// ---- end in-place guard decision')]
guard = source[source.index('// ---- in-place guard (stage 1'):source.index('// ---- end in-place guard\n')]

rdirect = source[source.index('bool region_direct('):source.index('void region_imports_reset(')]
assert rdirect.index('ipg_copy(addr, size)) return false;') > rdirect.index('gfxhost__region_at'), 'guard after the import is found'
assert rdirect.index('ipg_copy(addr, size)) return false;') < rdirect.index('gfxhost__cache_op'), 'guard before the clean and the in-place return'
assert rdirect.index('OVS_NO_INPLACE') < rdirect.index('ipg_copy'), 'mask 15 still declines first'
ovsf = source[source.index('unsigned ovs_flags(void) {'):source.index('void ovs_stats(void);')]
assert 'f = (int)ipg_init((unsigned)f, e && *e);' in ovsf, 'the guard facts decide the mask once'
init = guard[guard.index('unsigned ipg_init('):guard.index('bool ipg_dmap_ok(')]
assert init.index('if (want == 0) {') < init.index('pt_init('), 'NXGLUE_DEBUG_FEATURE=inplace_guard=0: as before, no tracking started'
assert 'return f | OVS_NO_INPLACE;' in init[init.index('if (!pt_init('):], 'no tracking: nothing read in place (mask 15)'
assert 'want < 0 && !env_mask' in init, 'an explicit NXGLUE_DEBUG_FEATURE=overlap_safety or guard value is kept'
assert 'if (want < 0 && !overlap_on()) return f;' in init, 'default: only under the GPU overlap'
gd = source[source.index('\nbool guest_direct(int kind, uint64_t addr, uint64_t size, VkBuffer *buf, VkDeviceSize *off) {'):]
assert 'ipg_dmap_ok() && vk_dmap_direct(addr, size, false' in gd[:gd.index('region_direct(addr')], 'dma-heap pools: not in place under the guard'
assert source.count('ipg_dmap_ok() &&') == 2, 'dma-heap rule on both the vertex and the uniform path'

harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
''' + decide + r'''
enum { NP = 8 };
#define PG(i) (0x7000000000ull + (uint64_t)(i) * 4096)
static IpgPage tab[NP];
static bool prot[NP], wrote[NP];      // (fake soft tracker) protected / written since the last query
static uint32_t gen, page_gen[NP];    // (vc_page_gen)
static int take_fail, takes;
static int fake_take(void *ctx, uint64_t lo, uint64_t len, uint32_t *g) {
    (void)ctx; takes++;
    if (take_fail) return -1;
    *g = ++gen;
    for (uint64_t a = lo; a < lo + len; a += 4096) {
        int i = (int)((a - PG(0)) / 4096);
        if (wrote[i]) page_gen[i] = *g;
        wrote[i] = false, prot[i] = true;
    }
    return 0;
}
static bool fake_written(void *ctx, uint64_t pg, uint32_t since) { (void)ctx; return page_gen[(pg - PG(0)) / 4096] > since; }
static void cpu_write(int i) { if (prot[i]) prot[i] = false, wrote[i] = true; }  // (SIGSEGV: opened, marked)
static IpgCount cnt;
static void reset(void) {
    memset(tab, 0, sizeof tab), memset(prot, 0, sizeof prot), memset(wrote, 0, sizeof wrote), memset(page_gen, 0, sizeof page_gen);
    memset(&cnt, 0, sizeof cnt); gen = 0, take_fail = 0, takes = 0;
    for (int i = 0; i < NP; i++) tab[i].pg = PG(i);
}
// bind pages [a, a + k) for submission seq at frame f: 0 in place, 1 copy; guard off: always in place
static int bind(int on, int a, int k, uint32_t f, uint32_t seq) {
    if (!on) return 0;
    IpgPage *v[NP];
    for (int i = 0; i < k; i++) v[i] = &tab[a + i];
    return ipg_decide(v, k, PG(a), (uint64_t)k * 4096, f, seq, 120, &cnt, fake_take, fake_written, NULL);
}
// one overlapped frame on page p: bind, told early, the game maybe writes, the GPU reads. Returns 1 for an early read.
static int frame(int on, int p, uint32_t f, bool writes, int *copied) {
    int cp = bind(on, p, 1, f, f);
    if (copied) *copied += cp;
    if (!writes) return 0;
    cpu_write(p);  // (after SyncWait(f) returned, before the GPU ran f)
    return !cp;    // (in place: the GPU reads the next frame's bytes)
}

int main(void) {
    // ---- G1
    for (int on = 0; on <= 1; on++) {
        reset();
        int early = 0, cp = 0;
        for (uint32_t f = 1; f <= 1000; f++) early += frame(on, 0, f, false, &cp);
        assert(early == 0 && cp == 0);
        if (on) assert(takes == 1000 && tab[0].state == 1);
    }
    puts("PASS: G1 - a static page stays in place (one look per submission, nothing copied)");

    // ---- G2
    int off_early = 0, on_early = 0, on_cp = 0;
    for (int on = 0; on <= 1; on++) {
        reset();
        int early = 0, cp = 0;
        for (uint32_t f = 1; f <= 10000; f++) early += frame(on, 0, f, true, &cp);
        if (on) on_early = early, on_cp = cp; else off_early = early;
    }
    assert(off_early == 10000);
    assert(on_early == 1 && on_cp == 9999);
    assert(tab[0].exp == 6);
    printf("PASS: G2 - a page written every frame: guard off %d early reads in 10000 frames, on %d (the first look), %d binds copied, %d looks\n",
           off_early, on_early, on_cp, takes);

    // ---- G3: written frames 1-50, quiet to 3000, written 3001-3050, quiet to 6000
    for (int on = 0; on <= 1; on++) {
        reset();
        int early = 0, inplace_quiet = 0;
        for (uint32_t f = 1; f <= 6000; f++) {
            bool w = (f <= 50) || (f > 3000 && f <= 3050);
            int cp = 0;
            early += frame(on, 0, f, w, &cp);
            if (!w && !cp && f > 500 && f <= 3000) inplace_quiet++;
        }
        if (on) {
            assert(early == 2);
            assert(inplace_quiet > 2000);
            assert(cnt.q2h == 2 && cnt.hot_now == 0 && tab[0].state == 1);
        } else assert(early == 100);
    }
    puts("PASS: G3 - quiet/hot/quiet/hot: one early read per quiet->hot change (before: 100), in place again while quiet");

    // ---- G4: exp decays after 8 quiet hot-lengths
    reset();
    for (uint32_t f = 1; f <= 20000; f++) frame(1, 0, f, true, NULL);
    assert(tab[0].exp == 6);
    uint32_t f0 = 20000 + (120u << 6) + 8 + 1;  // (let the last hot period and its probation end)
    for (uint32_t f = 20001; f <= f0 + 1; f++) frame(1, 0, f, false, NULL);
    assert(tab[0].state == 1 && tab[0].exp == 6);
    uint32_t f1 = f0 + 8 * (120u << 6) + 2;
    for (uint32_t f = f0 + 2; f <= f1; f++) frame(1, 0, f, false, NULL);
    assert(tab[0].exp == 5);
    puts("PASS: G4 - back-off to exp 6 under constant writes, exp - 1 after 8 quiet hot-lengths");

    // ---- G5: static page 1 + written page 2 in one range; table full; no tracking answer
    reset();
    int cp = 0;
    for (uint32_t f = 1; f <= 100; f++) { cp += bind(1, 1, 2, f, f); cpu_write(2); }
    assert(cp == 99 && tab[1].state == 1 && tab[2].state == 2);
    reset();
    IpgPage *nul[1] = {NULL};
    assert(ipg_decide(nul, 1, PG(0), 4096, 1, 1, 120, &cnt, fake_take, fake_written, NULL) == 1);
    take_fail = 1;
    assert(bind(1, 0, 1, 1, 1) == 1 && tab[0].state == 0);
    puts("PASS: G5 - a range over a static and a written page is copied whole; a page not in the table or no tracking answer: copied");

    // ---- G6
    reset();
    bind(1, 0, 1, 1, 1);  // (first look)
    takes = 0;
    assert(bind(1, 0, 1, 2, 2) == 0 && bind(1, 0, 1, 2, 2) == 0 && bind(1, 0, 1, 2, 2) == 0);
    assert(takes == 1);
    cpu_write(0);
    assert(bind(1, 0, 1, 3, 3) == 1);  // (next submission: written -> hot)
    puts("PASS: G6 - binds of a quiet page in one submission: one look; the next submission sees the write");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'ipg.c'
    c.write_text(harness)
    exe = Path(tmp) / 'ipg'
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run(cc + ['-O1', '-g', '-Wall', '-Wno-unused-function', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=10)
