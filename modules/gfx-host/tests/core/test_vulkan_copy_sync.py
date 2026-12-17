"""(gfx-host, from the LASRecomp upstream review 2026-11-12) copy_texture's vertical mirror (flag 8, #643) and the shader
global memory copies' CPU-change runs (#724). No GPU is needed.

Extracts the blocks between their markers from src/nvn/vulkan/exec.c and compiles them with stubs.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = ''.join(p.read_text() for p in sorted((root / 'src/nvn/vulkan').glob('exec*.c')))  # (exec.c and its split files)
mirror = source[source.index('// ---- copy_mirror ('):source.index('// ---- end copy_mirror')]
runs = source[source.index('// ---- gmir_cpu_runs ('):source.index('// ---- end gmir_cpu_runs')]

harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
''' + mirror + runs + r'''
enum { N = 64 };
static uint32_t slot[N];
static const uint32_t *g_guest;
static int nemit;
static void emit(void *ctx, uint64_t w, uint64_t count) {  // (the buffer copy into the slot)
    (void)ctx;
    memcpy(slot + w, g_guest + w, count * 4);
    nemit++;
}
int main(void) {
    // ---- #643: flag 8 mirrors colour copies only
    assert(copy_mirror_y(8, false, 1, 1) && copy_mirror_y(9, false, 1, 1) && copy_mirror_y(8 | 1, false, 0, 0));
    assert(!copy_mirror_y(0, false, 1, 1) && !copy_mirror_y(1, false, 1, 1) && !copy_mirror_y(7, false, 1, 1));
    assert(!copy_mirror_y(8, true, 1, 1));   // depth / stencil: ignored
    assert(!copy_mirror_y(8, false, 4, 1) && !copy_mirror_y(8, false, 4, 4));  // multisampled: no blit
    int32_t y0, y1;
    copy_blit_rows(false, 10, 100, &y0, &y1);
    assert(y0 == 10 && y1 == 110);
    copy_blit_rows(true, 10, 100, &y0, &y1);   // rows 10..110 read from the bottom: the destination's top row = source row 109
    assert(y0 == 110 && y1 == 10);
    puts("PASS: copy flag 8 - colour copies blit with the source rows flipped; depth, multisampled and unflagged copies as before (#643)");

    // ---- #724: a slot holds the GPU's stores (word 5) that base / guest don't have; the CPU changed words 2 and 9
    uint32_t guest[N], base[N];
    for (int exact = 0; exact <= 1; exact++) {
        for (int i = 0; i < N; i++) guest[i] = base[i] = slot[i] = 100 + i;
        slot[5] = 777;               // the GPU's store, read back later
        guest[2] = 1, guest[9] = 2;  // the CPU's writes since
        g_guest = guest, nemit = 0;
        assert(gmir_cpu_runs(guest, base, N, exact, emit, NULL));
        assert(slot[2] == 1 && slot[9] == 2 && !memcmp(base, guest, sizeof base));
        if (exact) assert(slot[5] == 777 && nemit == 2);   // only the changed words
        else assert(slot[5] == 105 && nemit == 1);          // the joined gap put guest's stale word over the GPU's store
    }
    // nothing changed: no run
    for (int i = 0; i < N; i++) guest[i] = base[i] = 5;
    assert(!gmir_cpu_runs(guest, base, N, true, emit, NULL) && !gmir_cpu_runs(guest, base, N, false, emit, NULL));
    // far apart changes are separate runs either way; adjacent ones one run
    for (int i = 0; i < N; i++) guest[i] = base[i] = 9;
    guest[1] = guest[2] = guest[3] = 0, guest[40] = 0;
    nemit = 0;
    gmir_cpu_runs(guest, base, N, true, emit, NULL);
    assert(nemit == 2);
    puts("PASS: gmir_cpu_runs - with a readback pending only the changed words go into the slot (a joined gap overwrote the GPU's stores, #724); otherwise small gaps still join");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'copy_sync.c'
    c.write_text(harness)
    exe = Path(tmp) / 'copy_sync'
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run(cc + ['-O1', '-g', '-Wall', '-Wno-unused-function', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=10)
