"""(gfx-host, overlap safety 2026-11-13) The four hazards of the GPU overlap (NXGLUE_DEBUG_FEATURE=gpu_overlap=1) on the gmem copies
path, each shown with the v0.2.1 behaviour (NXGLUE_DEBUG_FEATURE=overlap_safety=0) and fixed with the safety on. No GPU is needed.

Extracts from src/nvn/vulkan/exec.c by their markers: the overlap safety flags (ovs_flags_for), the gmem copies'
merge (gmir_merge_words), the SyncWait decision (overlap_defer) and the CPU-change runs (gmir_cpu_runs), and drives them
with a fake GPU timeline: submissions complete when the harness says so, and the game's CPU writes are interleaved at
fixed points (between a readback and its merge, inside the merge, after an early SyncWait). The same design as our
LASRecomp line's merge test (research las724-overlap-20261113, 434073d).
  H1 the merge let the GPU's word win over a CPU write made after the readback (and a store racing the merge);
  H2 an early SyncWait returned without writing back what the GPU stored in submissions already complete;
  H3 storage snapshots moved gmem-copied storage away from its slot (the dispatch's stores never reach guest memory);
  H4 pool regions were read in place by a submission the game had been told was done.
Default flags with the overlap off are 0: the v0.2.1 code paths, so nothing changes there.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = ''.join(p.read_text() for p in sorted((root / 'src/nvn/vulkan').glob('exec*.c')))  # (exec.c and its split files)
ovs = source[source.index('// ---- overlap safety ('):source.index('// ---- end overlap safety')]
hdr = (root / 'src/nvn/vulkan/exec_int.h').read_text()  # (the OVS_ flags moved there in the exec.c split)
ovs = hdr[hdr.index('enum { OVS_MERGE'):hdr.index('\n', hdr.index('enum { OVS_MERGE')) + 1] + ovs
merge = source[source.index('// ---- gmir_merge_words ('):source.index('// ---- end gmir_merge_words')]
runs = source[source.index('// ---- gmir_cpu_runs ('):source.index('// ---- end gmir_cpu_runs')]
defer = source[source.index('static uint64_t overlap_defer('):source.index('\nuint64_t renderer_fence_seq(')]

# The wiring the model below stands for, checked in the source (H2 H3 H4 are one-line gates on the flags)
wait = source[source.index('void renderer_wait_seq(uint64_t seq) {'):source.index('// A descriptor set for the pending submission')]
assert 'if (ovs_flags() & OVS_DEFER_WB) gmir_writeback();' in wait[:wait.index('seq = w;')], 'H2: writeback at the early return'
snapon = source[source.index('static bool snap_on(void) {'):source.index('uint64_t snap_ring_end(void) {')]
assert '(ovs_flags() & OVS_NO_SNAP) && gmir_on()' in snapon, 'H3: snapshots off over the gmem copies'
rdirect = source[source.index('bool region_direct('):source.index('void region_imports_reset(')]
assert rdirect.index('OVS_NO_INPLACE') < rdirect.index('gfxhost__region_at'), 'H4: declined before any import'
mlocked = source[source.index('static void gmir_merge_locked(void) {'):source.index('void gmir_writeback(void) {')]
assert 'gmir_merge_words(flags,' in mlocked and 'flags = ovs_flags()' in mlocked, 'H1: the merge goes through gmir_merge_words'

harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// (H1 race) a CPU store that lands inside the merge, between its compare and its store
static uint32_t *race_guest; static uint64_t race_w = ~0ull; static uint32_t race_v;
#define GMIR_RACE_HOOK(w) do { if (race_guest && (w) == race_w) race_guest[w] = race_v; } while (0)
''' + ovs + merge + runs + defer + r'''
enum { N = 16 };
static uint32_t slot[N];            // the GPU's copy (gmir slot)
static const uint32_t *g_guest;
static uint8_t *g_mark;             // (OVS_MARKS) the in-flight readback's marks, set as gmir_cpu_run does
static void emit(void *ctx, uint64_t w, uint64_t count) {  // gmir_cpu_run: the CPU's words into the slot (GPU order)
    (void)ctx;
    memcpy(slot + w, g_guest + w, count * 4);
    if (g_mark) for (uint64_t x = w; x < w + count; x++) g_mark[x >> 3] |= (uint8_t)(1u << (x & 7));
}

// ---- H1: one slot, one storing dispatch in submission s; the game resets word 3 for the next frame (told s is done
// early) before the readback lands; word 4 the CPU also rewrites, and its write already went into the slot
static void h1(unsigned flags, uint32_t *guest_out, uint64_t st[3]) {
    uint32_t guest[N], base[N], was[N], gpu[N];
    for (int i = 0; i < N; i++) guest[i] = base[i] = slot[i] = 10 + i;
    memcpy(was, base, sizeof was);                        // gmir_after_dispatch: the readback starts from base
    for (int i = 0; i < N; i++) gpu[i] = slot[i];
    gpu[3] = 5, gpu[4] = 6, gpu[7] = 77;                   // the dispatch's stores (a counter, a list head, a result)
    memcpy(slot, gpu, sizeof slot);
    guest[4] = 40;                                         // CPU write, copied into the slot by the next submission
    g_guest = guest, g_mark = NULL;
    gmir_cpu_runs(guest, base, N, true, emit, NULL);       // (exact: a readback is pending)
    guest[3] = 0;                                          // CPU reset after the early fence, not in the slot yet
    st[0] = st[1] = st[2] = 0;
    gmir_merge_words(flags, N, gpu, was, NULL, guest, base, NULL, 0, st);
    // what the slot becomes after the next CPU-change pass (the CPU's words over the GPU's where the CPU wins)
    gmir_cpu_runs(guest, base, N, true, emit, NULL);
    memcpy(guest_out, guest, sizeof guest);
    assert(!memcmp(slot, guest, sizeof slot) || !(flags & OVS_MERGE));  // fixed: slot and guest agree again
}

int main(void) {
    // ---- defaults: overlap off = no change at all; on = all four; the env forces either way
    assert(ovs_flags_for(NULL, false, 0) == 0 && ovs_flags_for("", false, 0) == 0);
    assert(ovs_flags_for(NULL, true, 0) == OVS_ALL);
    assert(ovs_flags_for(NULL, true, 7) == 7 && ovs_flags_for(NULL, false, 7) == 0 && ovs_flags_for("1", true, 7) == OVS_ALL);
    assert(ovs_flags_for("0", true, 0) == 0 && ovs_flags_for("1", false, 0) == OVS_ALL);
    assert(ovs_flags_for("724", false, 0) == (OVS_ALL | OVS_MARKS));
    assert(ovs_flags_for("7", true, 0) == (OVS_MERGE | OVS_DEFER_WB | OVS_NO_SNAP) && ovs_flags_for("8", false, 0) == OVS_NO_INPLACE);
    puts("PASS: overlap safety flags - none with the overlap off (v0.2.1 paths), all four with it on, NXGLUE_DEBUG_FEATURE=overlap_safety=0/1/724 forces");

    uint32_t g[N];
    uint64_t st[3];
    // ---- H1 before: the GPU's counter 5 comes back over the CPU's reset 0, and the list head 6 over the CPU's 40,
    // while the slot has 40: guest and slot disagree from then on
    h1(0, g, st);
    assert(g[3] == 5 && g[4] == 6 && g[7] == 77 && slot[4] == 40);
    // after: the CPU's words stay (pending: word 3; in the slot: word 4), the GPU-only word still lands
    h1(OVS_MERGE, g, st);
    assert(g[3] == 0 && g[4] == 40 && g[7] == 77 && st[0] == 1 && st[1] == 1 && st[2] == 1);
    assert(slot[3] == 0 && slot[4] == 40 && slot[7] == 77);
    puts("H1 before: CPU reset undone (guest 5, slot 40 vs guest 6); after: CPU wins, GPU-only word lands, slot == guest");

    // ---- H1 race: a CPU store landing between the merge's compare and its store (the compare-and-swap keeps it)
    {
        uint32_t guest[N], base[N], was[N], gpu[N];
        for (int i = 0; i < N; i++) guest[i] = base[i] = was[i] = gpu[i] = 1;
        gpu[9] = 99;
        race_guest = guest, race_w = 9, race_v = 123;
        st[0] = st[1] = st[2] = 0;
        gmir_merge_words(OVS_MERGE, N, gpu, was, NULL, guest, base, NULL, 0, st);
        assert(guest[9] == 123 && base[9] == 99 && st[1] == 1 && st[0] == 0);  // kept; the next pass copies it in
        race_guest = NULL;
    }
    puts("PASS: H1 - three-way merge where the CPU wins (pending and in-slot writes), the store a compare-and-swap (a racing CPU store is kept)");

    // ---- H1 ABA (OVS_MARKS): after the readback the CPU writes 7 then 0 back into word 2 over two submissions; both
    // went into the slot after the dispatch. base == was again, so the default merge takes it for no change.
    for (int marks = 0; marks <= 1; marks++) {
        uint32_t guest[N], base[N], was[N], gpu[N];
        uint8_t mark[N / 8 + 1] = {0};
        for (int i = 0; i < N; i++) guest[i] = base[i] = was[i] = slot[i] = 0;
        memcpy(gpu, slot, sizeof gpu);
        gpu[2] = 5;                                        // the dispatch stored 5
        g_guest = guest, g_mark = marks ? mark : NULL;
        guest[2] = 7; gmir_cpu_runs(guest, base, N, true, emit, NULL);
        guest[2] = 0; gmir_cpu_runs(guest, base, N, true, emit, NULL);  // slot[2] = 0: the CPU's last word, in GPU order
        st[0] = st[1] = st[2] = 0;
        gmir_merge_words(OVS_MERGE, N, gpu, was, marks ? mark : NULL, guest, base, NULL, 0, st);
        if (marks) assert(guest[2] == 0 && slot[2] == 0 && st[2] == 1);   // CPU wins
        else assert(guest[2] == 5 && slot[2] == 0);                         // known limit without marks: guest != slot
        g_mark = NULL;
    }
    puts("PASS: H1 ABA - a word changed and changed back after the readback: =724 marks keep the CPU's 0 (default: GPU's 5, as LASRecomp's default)");

    // ---- H2: the game's frame loop under the overlap. Each frame f is submission f; its dispatch counts the frame
    // into word 0 (GPU result f). The GPU completes up to `done`; SyncWait(f) goes through overlap_defer; the merge
    // (gmir_writeback) runs after a real wait, and with OVS_DEFER_WB also at the early return. After SyncWait the game
    // reads word 0: it must hold the result of every submission complete by then.
    for (int fix = 0; fix <= 1; fix++) {
        uint64_t d = 0, merged = 0;  // deferred_seq; the last submission merged into guest memory
        int stale = 0;
        for (uint64_t f = 1; f <= 20; f++) {
            uint64_t done = f;                     // a fast GPU: the frame is complete by the time the game waits
            uint64_t w = overlap_defer(f, done, &d);
            if (w || fix) merged = done;           // vk_wait_seq + gmir_writeback / the early return's writeback
            if (merged < done) stale++;            // the game reads guest memory without the finished results
        }
        if (fix) assert(stale == 0); else assert(stale == 20);
    }
    // the slow GPU case: the early return defers f; what is complete (f-1) must be in guest memory
    for (int fix = 0; fix <= 1; fix++) {
        uint64_t d = 0, merged = 0;
        int stale = 0;
        for (uint64_t f = 1; f <= 20; f++) {
            uint64_t done = f - 1;
            uint64_t w = overlap_defer(f, done, &d);
            if (w) merged = w;                     // waited for w, merged up to it
            else if (fix) merged = done;
            if (merged < done) stale++;
        }
        if (fix) assert(stale == 0); else assert(stale == 19);  // (every frame after the first)
    }
    // ---- wait groups (research fence-overlap-20261117): a frame is A(f) = submission 2f-1, queued first, and the main
    // list M(f) = 2f; before M(f) the game waits on M(f-1) and A(f) back to back. The GPU finishes a frame's work
    // just after the next frame's waits (slow GPU): done = M(f-2) at the waits of frame f.
    {
        uint64_t d = 0, gp = 0, gc = 0;
        int serial = 0, serial_g = 0, late = 0;
        for (uint64_t f = 3; f <= 20; f++) {
            uint64_t done = 2 * (f - 2), m1 = 2 * (f - 1), a = 2 * f - 1;
            overlap_defer(m1, done, &d);
            if (overlap_defer(a, done, &d) == m1) serial++;        // by fence: waits for the frame just queued
            uint64_t w1 = overlap_defer_group(m1, done, true, &gp, &gc), w2 = overlap_defer_group(a, done, false, &gp, &gc);
            if (w1 >= m1 || w2 >= m1) serial_g++;
            if (f > 3 && (w1 > a - 2 || w2 > a - 2)) late++;       // never past the previous group's newest fence, A(f-1)
        }
        assert(serial == 18 && serial_g == 0 && late == 0);
        // one fence a frame: every wait its own group - the same answers as overlap_defer, slow and fast GPU, and
        // the same fence waited twice
        for (int lag = 0; lag <= 2; lag++) {
            uint64_t d1 = 0, p = 0, c = 0, waited = 0;  // (waited: a real wait completes that submission)
            for (uint64_t f = 1; f <= 40; f++) {
                uint64_t done = f > (uint64_t)lag ? f - lag : 0, w;
                if (done < waited) done = waited;
                assert((w = overlap_defer(f, done, &d1)) == overlap_defer_group(f, done, true, &p, &c));
                if (w > waited) waited = w;
                if (f % 7 == 0) {
                    if (done < waited) done = waited;
                    assert((w = overlap_defer(f, done, &d1)) == overlap_defer_group(f, done, true, &p, &c));
                    if (w > waited) waited = w;
                }
            }
        }
    }
    puts("PASS: wait groups - two fences a frame: by fence 18 of 18 frames wait for the frame just queued, by group none; one fence a frame: identical to overlap_defer");
    puts("PASS: H2 - an early SyncWait (complete or deferred fence) writes back what is complete; before: 20 of 20 frames read stale words (fast GPU), 19 of 20 (slow GPU)");

    // ---- H3: storage snapshots move a storage range to a copy in the snapshot ring; with the gmem copies the slot is
    // keyed by the address the table sees, so the dispatch's stores merge into the ring copy, not the game's buffer
    for (int fix = 0; fix <= 1; fix++) {
        unsigned fl = fix ? OVS_ALL : 0;
        bool snap = !(fl & OVS_NO_SNAP);          // (snap_on with the overlap on and the gmem copies)
        uint32_t game_buf[4] = {0}, ring_copy[4] = {0};
        uint32_t *table_addr = snap ? ring_copy : game_buf;  // (snap_storage: the dispatch's address)
        table_addr[1] = 55;                       // the slot's readback merged where the table pointed
        if (fix) assert(game_buf[1] == 55); else assert(game_buf[1] == 0 && ring_copy[1] == 55);
    }
    puts("PASS: H3 - snapshots off over the gmem copies: the dispatch's stores reach the game's buffer (before: the snapshot copy)");

    // ---- H4: a pool region the GPU reads in place. Frame f's draws read vertex word 0 = f; the GPU runs them after
    // the game, told by an early SyncWait that f is done, already wrote f+1 there. Copies / mirrors are taken at
    // translation (before SyncWait(f) returns: rq_wait_item), so they hold f.
    for (int fix = 0; fix <= 1; fix++) {
        unsigned fl = fix ? OVS_ALL : 0;
        uint64_t d = 0;
        int wrong = 0;
        uint32_t pool = 0;
        for (uint64_t f = 1; f <= 10; f++) {
            pool = (uint32_t)f;                   // the game writes frame f's vertices, records, submits
            uint32_t copy = pool;                 // (copy / mirror refresh at translation)
            uint64_t done = f - 1;                // f still on the GPU
            overlap_defer(f, done, &d);           // returns at once: the game goes on to frame f+1
            pool = (uint32_t)(f + 1);             // ... and writes its vertices over the pool
            uint32_t seen = (fl & OVS_NO_INPLACE) ? copy : pool;  // what f's draws read when the GPU gets to them
            wrong += seen != f;
        }
        if (fix) assert(wrong == 0); else assert(wrong == 10);
    }
    puts("PASS: H4 - pool regions not read in place under the overlap: each frame's draws read its own data (before: 10 of 10 read the next frame's)");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'ovs.c'
    c.write_text(harness)
    exe = Path(tmp) / 'ovs'
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run(cc + ['-O1', '-g', '-Wall', '-Wno-unused-function', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=10)
