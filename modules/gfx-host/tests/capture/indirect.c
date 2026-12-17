// tests/capture/indirect.c: indirect draws and dispatches and ClearBuffer (exec.c ind_draw / ind_dispatch / ind_clear).
// A synthetic "game" in redatom.c's form (an identity-mapped guest heap, NVN calls by name on a thread of its own,
// hand-encoded Maxwell), no game data. The counts come from compute shaders' RED.ADD stores into zeroed words, as in
// GPU-driven culling: the CPU's copy of those words stays 0, so a draw or dispatch that read them on the CPU without
// waiting would do nothing.
//   indirect --dispatch [-v]  (any heap mode; the default one is gmem copies, the per-pool main line)
//       a CPU-written grid {3,1,1}: a counter compute (RED.ADD 1 per workgroup) runs 3 groups;
//       a writer compute RED.ADDs {2,1,1} into zeroed args -> DispatchComputeIndirect runs 2 groups;
//       ClearBuffer(args, 12, 0), the writer again ({2,1,1}, not {4,2,2}) -> 2 groups;
//       ClearBuffer(word, 4, 0x11223344) on a plain word: the word. Exit 0: counter 7, word 0x11223344.
//   indirect --draw [-v]      (NXGLUE_DEBUG_TEST=whole_heap=1: a fragment shader counts its fragments with RED, which gmem
//       copies refuse) T x T full-target triangles, each fragment RED.ADD 1:
//       DrawArraysIndirect with args a writer compute made ({3,1,0,0}) -> T*T; DrawArraysIndirect {3,0,0,0} -> 0;
//       DrawElementsIndirect (u32 indices 0,1,2; {3,2,0,0,0}) -> 2 T*T; MultiDrawArraysIndirectCount (count buffer
//       2, most 4, two {3,1,0,0} records) -> 2 T*T. Exit 0: 5 T*T fragments.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"
#include "mx.h"

#define HEAP_BASE_ADDR 0x2000000000ull
#define HEAP_LEN (64ull << 20)
#define T 16  // the target's size

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, draws, result = 1;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "indirect: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "indirect: no entry point %s\n", name); exit(1); }
    uint64_t x[31] = {0};
    static __thread uint8_t v[8 * 16];
    memset(v, 0, sizeof v);
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) x[i] = va_arg(ap, uint64_t);
    va_end(ap);
    GfxhostArgs a = {.size = sizeof a, .x = x, .v = v, .inst = inst};
    f(&a);
    return x[0];
}
#define N(name, ...) nvn(#name, NARGS(__VA_ARGS__), __VA_ARGS__)
#define NARGS(...) NARGS_(__VA_ARGS__, 8, 7, 6, 5, 4, 3, 2, 1)
#define NARGS_(a, b, c, d, e, f, g, h, n, ...) n
#define U(v) ((uint64_t)(v))

static uint64_t pmem, poff;
static uint64_t palloc(uint64_t n, uint64_t align) {
    poff = (poff + align - 1) & ~(align - 1);
    poff += n;
    return poff - n;
}
static uint64_t pbuf(uint64_t n) { uint64_t a = pmem + palloc(n, 256); memset(P(a), 0, n); return a; }  // (pool memory, zeroed)
static uint64_t obj(void) { return galloc(0x200, 64); }

// RED.E.ADD.U32 [Ra + imm20], Rb (redatom.c mx_red)
static uint64_t mx_red_add(int a, int b, uint32_t imm) {
    return 0xebf8000000000000ull | 1ull << 48 | (uint64_t)imm << 28 | MX_PT | (uint64_t)a << 8 | (uint64_t)b;
}

// a 1x1x1 compute program: RED.ADD of add[i] at addr + 4 i (add[i] != 0)
static uint64_t cs_red(uint64_t dev, uint64_t addr, const uint32_t *add, int n) {
    uint64_t ins[32];
    int k = 0;
    ins[k++] = mx_mov32i(8, (uint32_t)addr), ins[k++] = mx_mov32i(9, (uint32_t)(addr >> 32));
    for (int i = 0; i < n; i++)
        if (add[i]) ins[k++] = mx_mov32i(10 + i, add[i]), ins[k++] = mx_red_add(8, 10 + i, (uint32_t)(4 * i));
    ins[k++] = mx_exit();
    uint64_t cs = pmem + palloc(0x400, 0x100), cctl = galloc(0x800, 16);
    uint32_t cs_n = mx_compute_blob(P(cs), ins, k);
    *(uint32_t *)P(cctl + 0x700) = cs_n, *(uint32_t *)P(cctl + 0x6FC) = 0;
    uint32_t *local = P(cctl + 0x748);
    local[0] = local[1] = local[2] = 1;
    uint64_t csd = galloc(16, 16);
    ((uint64_t *)P(csd))[0] = cs, ((uint64_t *)P(csd))[1] = cctl;
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(1), csd);
    return prog;
}
static void run_cs(uint64_t cb, uint64_t prog, uint64_t sb, uint64_t sb_size) {
    N(nvnCommandBufferBindProgram, cb, prog, U(0x20));
    N(nvnCommandBufferBindStorageBuffer, cb, U(5), U(0), sb, sb_size);  // (gmem copies: the stored range is a bound one)
}

static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(0));
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}

static int check(const char *what, uint32_t got, uint32_t want) {
    if (verbose || got != want) fprintf(stderr, "%s: %s %#x, want %#x\n", got == want ? "indirect" : "FAIL", what, got, want);
    return got != want;
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "indirect: device\n"); exit(1); }
    uint64_t qb = obj(), q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    pmem = galloc(pool_size, 0x1000);
    uint64_t pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);

    uint64_t cb = obj(), handles = galloc(8, 8);
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x40000, 0x1000), U(0x40000));
    int bad = 0;
    if (!draws) {
        uint64_t counter = pbuf(256), args = pbuf(256), cpu_args = pbuf(256), word = pbuf(256);
        uint32_t *ca = P(cpu_args);
        ca[0] = 3, ca[1] = 1, ca[2] = 1;
        *(uint32_t *)P(word) = 0xdeadbeefu;
        static const uint32_t one[1] = {1}, grid[3] = {2, 1, 1};
        uint64_t count_cs = cs_red(dev, counter, one, 1), write_cs = cs_red(dev, args, grid, 3);
        N(nvnCommandBufferBeginRecording, cb);
        run_cs(cb, count_cs, counter, U(256));
        N(nvnCommandBufferDispatchComputeIndirect, cb, cpu_args);  // 3
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        run_cs(cb, write_cs, args, U(256));
        N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));  // args = {2, 1, 1}
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        run_cs(cb, count_cs, counter, U(256));
        N(nvnCommandBufferDispatchComputeIndirect, cb, args);  // 2
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        N(nvnCommandBufferClearBuffer, cb, args, U(12), U(0));
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        run_cs(cb, write_cs, args, U(256));
        N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));  // args = {2, 1, 1} again
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        run_cs(cb, count_cs, counter, U(256));
        N(nvnCommandBufferDispatchComputeIndirect, cb, args);  // 2
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        N(nvnCommandBufferClearBuffer, cb, word, U(4), U(0x11223344));
        *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
        N(nvnQueueSubmitCommands, q, U(1), handles);
        N(nvnQueueFinish, q);
        bad |= check("counter (3 + 2 + 2 workgroups)", *(const uint32_t *)P(counter), 7);
        bad |= check("args after the second writer", *(const uint32_t *)P(args), 2);
        bad |= check("cleared word", *(const uint32_t *)P(word), 0x11223344u);
        if (!bad) fprintf(stderr, "ok: indirect: dispatches (CPU and GPU grids), ClearBuffer\n");
    } else {
        uint64_t words = pbuf(256), args = pbuf(256), zero_inst = pbuf(256), eargs = pbuf(256), idx = pbuf(256),
                 recs = pbuf(256), cnt = pbuf(256);
        uint32_t *z = P(zero_inst), *e = P(eargs), *ix = P(idx), *rc = P(recs);
        z[0] = 3;
        e[0] = 3, e[1] = 2;
        ix[0] = 0, ix[1] = 1, ix[2] = 2;
        rc[0] = 3, rc[1] = 1, rc[4] = 3, rc[5] = 1;
        *(uint32_t *)P(cnt) = 2;
        static const uint32_t vi[2] = {3, 1};
        uint64_t write_cs = cs_red(dev, args, vi, 2);
        // the fragment program: RED.ADD 1 into words[0] (R8:R9 its address)
        uint64_t fs_i[] = {mx_mov32i(8, (uint32_t)words), mx_mov32i(9, (uint32_t)(words >> 32)), mx_mov32i(10, 1),
                           mx_red_add(8, 10, 0), mx_exit()};
        uint64_t vs = pmem + palloc(0x400, 0x100), fs = pmem + palloc(0x400, 0x100);
        uint32_t vs_n = mx_vs_fullscreen(P(vs)), fs_n = mx_stage_blob(P(fs), MX_FRAGMENT, fs_i, (int)(sizeof fs_i / sizeof fs_i[0]), 0xF);
        uint64_t vctl = galloc(0x800, 16), fctl = galloc(0x800, 16);
        *(uint32_t *)P(vctl + 0x700) = vs_n, *(uint32_t *)P(vctl + 0x6FC) = 0;
        *(uint32_t *)P(fctl + 0x700) = fs_n, *(uint32_t *)P(fctl + 0x6FC) = 0;
        uint64_t sd = galloc(32, 16);
        ((uint64_t *)P(sd))[0] = vs, ((uint64_t *)P(sd))[1] = vctl, ((uint64_t *)P(sd))[2] = fs, ((uint64_t *)P(sd))[3] = fctl;
        uint64_t prog = obj();
        N(nvnProgramInitialize, prog, dev);
        N(nvnProgramSetShaders, prog, U(2), sd);
        uint64_t rt = texture(dev, pool, T, T);
        uint64_t attrs = galloc(8, 8), streams = galloc(8, 8), rtp = galloc(8, 8);
        N(nvnVertexAttribStateSetDefaults, attrs);
        N(nvnVertexStreamStateSetDefaults, streams);
        N(nvnCommandBufferBeginRecording, cb);
        run_cs(cb, write_cs, args, U(256));
        N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));  // args = {3, 1, 0, 0}
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        N(nvnCommandBufferBindProgram, cb, prog, U(3));
        N(nvnCommandBufferBindVertexAttribState, cb, U(0), attrs);
        N(nvnCommandBufferBindVertexStreamState, cb, U(0), streams);
        *(uint64_t *)P(rtp) = rt;
        N(nvnCommandBufferSetRenderTargets, cb, U(1), rtp, U(0), U(0), U(0));
        N(nvnCommandBufferSetViewport, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferSetScissor, cb, U(0), U(0), U(T), U(T));
        N(nvnCommandBufferDrawArraysIndirect, cb, U(4), args);                            // T*T
        N(nvnCommandBufferDrawArraysIndirect, cb, U(4), zero_inst);                       // 0
        N(nvnCommandBufferDrawElementsIndirect, cb, U(4), U(2), idx, eargs);              // 2 T*T
        N(nvnCommandBufferMultiDrawArraysIndirectCount, cb, U(4), recs, cnt, U(4), U(16)); // 2 T*T
        N(nvnCommandBufferBarrier, cb, U(0x1F));
        *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
        N(nvnQueueSubmitCommands, q, U(1), handles);
        N(nvnQueueFinish, q);
        bad |= check("fragments (1 + 0 + 2 + 2 full targets)", *(const uint32_t *)P(words), 5 * T * T);
        if (!bad) fprintf(stderr, "ok: indirect: draws (arrays, culled, elements, count)\n");
    }
    result = bad;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "--draw")) draws = 1;
        else if (!strcmp(argv[i], "--dispatch")) draws = 0;
    }
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("indirect: heap"); return 1; }
    GfxhostHost h = {.size = sizeof h, .setting = setting, .log = logm, .heap_size = heap_size, .terminate = terminate};
    GfxhostGuestRegion r = {.size = sizeof r, .id = 1, .kind = GFXHOST_MEM_HEAP, .guest_base = HEAP_BASE_ADDR,
                            .reserved_len = HEAP_LEN, .committed_len = HEAP_LEN, .host_base = p};
    inst = gfxhost_create(&h, &(GfxhostHostInit){.size = sizeof(GfxhostHostInit), .region_count = 1, .regions = &r});
    pthread_t t;
    pthread_create(&t, NULL, game, NULL);
    null_port_run();
    pthread_join(t, NULL);
    return result;
}
