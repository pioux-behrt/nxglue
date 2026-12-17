"""(gfx-host, 2026-11-17) NXGLUE_DEBUG_TEST=overlap_verify samples dma-heap pool ranges read in place (vertex / index and
uniform buffers), which the in-place guard cannot protect (nothing write-protects a dma-buf mapping). No GPU is needed.

Extracts the overlap verify block from src/nvn/vulkan/exec.c by its markers (without the in-place pages model, which
is stubbed) and drives ovv_note / ovv_submit / ovv_stats with a fake timeline (pending, completed and told seqs):
  V1 a dma-heap vertex range the guest writes after the bind: "changed between bind and submission", dma-heap line 1;
  V2 a dma-heap uniform range rewritten after its fence wait returned, GPU not done: told change in flight, counted
     as dma-heap uniform;
  V3 the same write before any fence wait: the untold class;
  V4 a pool-region range (dm 0) changing is counted in the general line only, never in the dma-heap line;
  V5 POKE=1 (negative control): no guest write, still "changed between bind and submission"; the byte is back before
     the submission is queued and nothing is reported in flight;
  V6 VERIFY off: ovv_note samples nothing and the dma-heap line is not printed.
The wiring (both dma-heap read-in-place returns call ovv_note under `if (ovv_n)`) is checked in the source.
"""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = ''.join(p.read_text() for p in sorted((root / 'src/nvn/vulkan').glob('exec*.c')))  # (exec.c and its split files)
# (the Vk struct builders the extracted blocks use: VKI(T, ...), vk_init.h)
VKI_DEFS = ''.join(l + '\n' for l in (root / 'src/nvn/vulkan/vk_init.h').read_text().splitlines() if l.startswith('#define VKI'))
blk = source[source.index('// ---- overlap verify (diagnostics)'):source.index('// ---- end overlap verify')]
part_a = blk[:blk.index('// ---- in-place pages')]
part_b = blk[blk.index('static bool ovv_gpc_on(void) {'):]

# wiring: the dma-heap vertex / index return and the dma-heap UBO return are sampled, behind one compare when off
gd = source[source.index('\nbool guest_direct(int kind, uint64_t addr'):source.index('// ---- region mirrors')]
m = re.search(r'ipg_dmap_ok\(\) && vk_dmap_direct\(addr, size, false, buf, off\)\) \{\n\s*if \(ovv_n\) ovv_note\(kind, addr, size, \*buf, \*off, 2, 1\);[^\n]*\n\s*return true;', gd)
assert m, 'guest_direct: the dma-heap return samples the range under if (ovv_n)'
ubo = source[source.index('// (NXGLUE_DEBUG_TUNE=pool_dmaheap_ubo: a uniform buffer in a pool on a dma-buf'):]
ubo = ubo[:ubo.index('return ubo_span(guest_copy_pad(')]
assert re.search(r'dmap_ubo_seq = vk_pending_seq\(\);\n\s*if \(ovv_n\) ovv_note\(2, r\.addr, size, s\.buf, s\.off, 2, 1\);[^\n]*\n\s*return ubo_span\(s, size\);', ubo), \
    'the dma-heap UBO return samples the range under if (ovv_n)'
assert source.count('ovv_note(') == 7, 'declaration, definition, region, dma-heap x2, heap x2'
assert 'int ovv_n = -1;' in source

harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
// (VMA stand-ins: the GPU check is never on here)
typedef struct VmaAllocator_T *VmaAllocator;
typedef struct VmaAllocation_T *VmaAllocation;
typedef struct { int usage, flags; } VmaAllocationCreateInfo;
typedef struct { void *pMappedData; } VmaAllocationInfo;
enum { VMA_MEMORY_USAGE_AUTO_PREFER_HOST = 1, VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT = 2, VMA_ALLOCATION_CREATE_MAPPED_BIT = 4 };
static char logbuf[1 << 16]; static size_t logn;
static void LOG(const char *f, ...) {
    va_list a; va_start(a, f);
    int n = vsnprintf(logbuf + logn, sizeof logbuf - logn, f, a);
    va_end(a);
    if (n > 0 && logn + (size_t)n < sizeof logbuf) logn += (size_t)n;
}
static const char *env_verify = "1", *env_poke = NULL;
static const char *gfxhost__getenv(const char *k) {
    if (!strcmp(k, "NXGLUE_DEBUG_TEST:overlap_verify")) return env_verify;
    if (!strcmp(k, "NXGLUE_DEBUG_TEST:overlap_verify_poke")) return env_poke;
    return NULL;
}
static uint64_t gfxhost__now_ns(void) { return 0; }
static uint64_t pending = 1, completed = 0;
static uint64_t vk_pending_seq(void) { return pending; }
static uint64_t vk_completed_seq(void) { return completed; }
static _Atomic uint64_t told_seq;
static bool dmap_on = true;
static bool vk_dmap_on(void) { return dmap_on; }
typedef struct GfxhostRegion { uint64_t lo, hi; uint32_t flags; uint8_t backing; bool live; uint32_t uses; uint64_t id; } GfxhostRegion;
static bool gfxhost__region_at(uint64_t a, GfxhostRegion *g) { (void)a, (void)g; return false; }
static const char *gfxhost__region_backing_name(int b) { (void)b; return ""; }
static int ovp_vlog = 24, ovp_mode;
static uint64_t ovp_told_pol[3], ovp_gnew_pol[3];
typedef struct OvvRange OvvRange_;
static void ovp_init(void) {}
static void ovp_stats(void) {}
struct { VmaAllocator vma; } g_vk;
static VkResult vmaCreateBuffer(VmaAllocator a, const VkBufferCreateInfo *b, const VmaAllocationCreateInfo *c, VkBuffer *d, VmaAllocation *e, VmaAllocationInfo *f) {
    (void)a, (void)b, (void)c, (void)d, (void)e, (void)f; return VK_ERROR_OUT_OF_HOST_MEMORY; }
static VkResult vmaInvalidateAllocation(VmaAllocator a, VmaAllocation b, VkDeviceSize c, VkDeviceSize d) { (void)a, (void)b, (void)c, (void)d; return VK_SUCCESS; }
static VkCommandBuffer vk_upload_cmd(void) { return VK_NULL_HANDLE; }
static void rec_CmdCopyBuffer(VkCommandBuffer a, VkBuffer b, VkBuffer c, uint32_t d, const VkBufferCopy *e) { (void)a, (void)b, (void)c, (void)d, (void)e; }
static void rec_CmdPipelineBarrier2(VkCommandBuffer a, const VkDependencyInfo *b) { (void)a, (void)b; }
static void vk_full_barrier(VkCommandBuffer a) { (void)a; }
enum { B_D6, B_N };
static unsigned long long stat_bar[B_N];
#define BAR_FULLM(cb, id, ...) do { stat_bar[id]++; vk_full_barrier(cb); } while (0)
static int ovv_n = -1;
''' + part_a + r'''
static void ovp_hit(const OvvRange *r, bool g) { (void)r, (void)g; }
''' + part_b + r'''
static uint8_t pool[3][256];  // (0, 1: dma-heap pools; 2: a pool region import)
#define A(p) ((uint64_t)(uintptr_t)pool[p])
static void submit(void) { ovv_submit(); pending++; }
static void reset(void) {
    ovv_stats(); logn = 0; logbuf[0] = 0;
    ovv_nfly = ovv_ncur = 0; pending = 1; completed = 0; atomic_store(&told_seq, 0);
    memset(ovv_last, 0, sizeof ovv_last); memset(pool, 0x11, sizeof pool);
}
static int has(const char *s) { return strstr(logbuf, s) != NULL; }
int main(void) {
    reset();
    // V1: bind (seq 1), the guest writes the dma-heap range, then the submission
    ovv_note(0, A(0), 64, VK_NULL_HANDLE, 0, 2, 1);
    pool[0][5] = 0x77;
    submit();
    assert(ovv_bind_sub == 1 && ovv_d_bind_sub == 1 && ovv_d_ranges[0] == 1 && ovv_d_ranges[1] == 0);
    assert(has("changed between bind and submission: vertex data") && has("(dma-heap pool)"));
    ovv_stats();
    assert(has("overlap verify dma-heap: 1 ranges (1 vertex / index, 0 uniform)") && has("changed between bind and submission 1 (0 poked)"));
    puts("PASS: V1 - a dma-heap range written after the bind is reported (changed between bind and submission, dma-heap line)");

    reset();
    // V2: uniform range in submission 1; SyncWait returns for 1 while the GPU still runs it; the game rewrites it
    ovv_note(2, A(1), 128, VK_NULL_HANDLE, 0, 2, 1);
    submit();
    atomic_store(&told_seq, 1);
    pool[1][100] ^= 0xff;
    submit();  // (the next submission: 1 still in flight)
    assert(ovv_told == 1 && ovv_d_told == 1 && ovv_d_untold == 0 && ovv_d_ranges[1] == 1);
    assert(has("CHANGED IN FLIGHT after its fence wait returned: uniform data"));
    ovv_stats();
    assert(has("changed in flight: 1 after the fence wait returned, 0 with no fence wait yet; changed between bind and submission 0"));
    puts("PASS: V2 - a dma-heap uniform buffer rewritten after its fence wait returned, GPU not done: told, dma-heap line");

    reset();
    // V3: the same write with no fence wait yet
    ovv_note(1, A(0), 32, VK_NULL_HANDLE, 0, 2, 1);
    submit();
    pool[0][0] ^= 1;
    submit();
    assert(ovv_d_told == 0 && ovv_d_untold == 1 && ovv_untold == 1);
    puts("PASS: V3 - written before any fence wait: the untold class");

    reset();
    // V4: a pool region range (not dma-heap) changing after its wait: general line only
    ovv_note(0, A(2), 64, VK_NULL_HANDLE, 0, 2, 0);
    submit();
    atomic_store(&told_seq, 1);
    pool[2][3] ^= 1;
    submit();
    assert(ovv_told == 1 && ovv_d_told == 0 && ovv_d_ranges[0] == 0 && ovv_d_ranges[1] == 0 && !has("(dma-heap pool)"));
    puts("PASS: V4 - a pool region range is counted in the general line, not the dma-heap one");

    reset();
    // V5: POKE=1, no guest write: changed between bind and submission, byte restored before the queue, nothing in flight
    env_poke = "1"; ovv_poke = -1;
    ovv_note(0, A(0), 64, VK_NULL_HANDLE, 0, 2, 1);
    assert(pool[0][0] != 0x11);
    submit();
    assert(pool[0][0] == 0x11, "the poked byte is restored at the submission");
    assert(ovv_d_bind_sub == 1 && ovv_d_poked == 1);
    atomic_store(&told_seq, 1);
    submit();
    assert(ovv_told == 0 && ovv_untold == 0);
    ovv_note(0, A(2), 64, VK_NULL_HANDLE, 0, 2, 0);  // (pool region range: never poked)
    assert(pool[2][0] == 0x11);
    submit();
    assert(ovv_d_poked == 1);
    ovv_stats();
    assert(has("(1 poked)"));
    env_poke = NULL;
    puts("PASS: V5 - POKE negative control: reported as a write after bind, undone before the queue, no false in-flight count");

    reset();
    // V6: VERIFY off: nothing sampled, no dma-heap line
    ovv_n = -1; env_verify = NULL;
    ovv_note(0, A(0), 64, VK_NULL_HANDLE, 0, 2, 1);
    assert(ovv_n == 0 && ovv_ncur == 0);
    pool[0][1] ^= 1;
    ovv_stats();
    assert(logn == 0);
    puts("PASS: V6 - VERIFY off: nothing sampled, nothing logged");
    return 0;
}
'''
harness = harness.replace('assert(pool[0][0] == 0x11, "the poked byte is restored at the submission");', 'assert(pool[0][0] == 0x11);  // (the poked byte is restored at the submission)')

with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'ovvd.c'
    c.write_text(VKI_DEFS + harness)
    exe = Path(tmp) / 'ovvd'
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run(cc + ['-O1', '-g', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=10)
