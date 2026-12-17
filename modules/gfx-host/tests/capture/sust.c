// tests/capture/sust.c: SUST.B, formatted stores to storage images from a compute shader (translate.c emit_sust,
// exec.c image_info, textures.c vk_storage_view). A synthetic "game" in bindless.c's form (an identity-mapped guest
// heap, NVN calls by name on a thread of its own, hand-encoded Maxwell), no game data. Two 2T x T RGBA8 images, their
// CPU contents grey (0xff404040), registered as images: A made with NVN_TEXTURE_FLAGS_IMAGE (0x4), B without it (and
// copied out once before the dispatch, so its image exists without storage usage: the safety net makes it again).
// One T x T group; thread (x, y) stores (x / 255, y / 255, 1, 0) at (x, y) of A, of B and of a handle with no texture
// (id 450: the dummy storage image), then (1, 1, 1, 1) at (x + 2T, y) of A and B: past the edge, skipped. Its handles
// are words of uniform buffer 0 (c[3][0x10], [0x14], [0x18]). Two more images go through bound image slots
// (nvnCommandBufferBindImage, c[2] from 0x120): C in slot 1, stored by SUST.B with its handle from c[2][0x128], and
// D in slot 0, stored by bound SUST (TidB 72 = c[2][0x120]); both with flag 0x4. Expected, after the copies out, in
// A, B, C and D:
//   left half   texel (x, y) = 0x00ff0000 | y << 8 | x    (ABGR: the stores)
//   right half  0xff404040                              (the CPU contents, uploaded before the stores; no texel
//                                                        0xffffffff: the out-of-range stores went nowhere)
//   sust [-v]   exit 0: the four images as above; tests/capture/sust.sh checks the log lines (the image flags, the
//               safety net, the dummy, the bound slots)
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
#define T 16  // the group's size; the images are 2T x T

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, result = 1;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "sust: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "sust: no entry point %s\n", name); exit(1); }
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

static uint64_t poff;
static uint64_t palloc(uint64_t n, uint64_t align) {
    poff = (poff + align - 1) & ~(align - 1);
    poff += n;
    return poff - n;
}
static uint64_t obj(void) { return galloc(0x200, 64); }

// MOV Rd, c[s][off] (0x4c98.., mask 0xfff8): d 0-7, offset / 4 at 20-33, slot 34-38, lane mask 39-42
static uint64_t mx_movc(int d, int s, uint32_t off) {
    return 0x4c98000000000000ull | 0xFull << 39 | (uint64_t)s << 34 | (uint64_t)(off / 4) << 20 | MX_PT | (uint64_t)d;
}
// S2R Rd, SR (0xf0c8.., Ryujinx InstS2R): d 0-7, SR 20-27 (0x21 TID.X, 0x22 TID.Y)
static uint64_t mx_s2r(int d, int sr) { return 0xf0c8000000000000ull | (uint64_t)sr << 20 | MX_PT | MX_RZ << 8 | (uint64_t)d; }
// SUST.2D.RGBA [Ra], Rd, bound slot (0xeb28.., Ryujinx InstSust): as SUST.B with TidB 36-48 (c[2] word index)
static uint64_t mx_sust_2d(int d, int a, int tid) {
    return 0xeb28000000000000ull | (uint64_t)tid << 36 | 3ull << 33 | 0xFull << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}
// IADD Rd, Ra, Rb (0x5c10..)
static uint64_t mx_iadd(int d, int a, int b) { return 0x5c10000000000000ull | MX_PT | (uint64_t)b << 20 | (uint64_t)a << 8 | (uint64_t)d; }
// SUST.B.2D.RGBA [Ra], Rd, Rc (0xeb20.., Ryujinx InstSustB): data Rd 0-7, coordinates Ra 8-15, mask 20-23 (RGBA),
// dim 33-35 (3: 2D), handle Rc 39-46, clamp 49-50 (0 IGN)
static uint64_t mx_sustb_2d(int d, int a, int c) {
    return 0xeb20000000000000ull | (uint64_t)c << 39 | 3ull << 33 | 0xFull << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d;
}

static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h, uint32_t flags) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetFlags, tb, U(flags));
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj(), dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "sust: device\n"); exit(1); }
    uint64_t qb = obj(), q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    uint64_t pmem = galloc(pool_size, 0x1000), pb = obj(), pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);
    uint64_t va = N(nvnMemoryPoolGetBufferAddress, pool);

    // the compute shader: R0, R1 = thread x, y; R4..R7 = (x / 255, y / 255, 1, 0); R12, R13 = (x + 2T, y);
    // R16..R19 = (1, 1, 1, 1); the handles R8 / R9 / R10 from c[3][0x10] / [0x14] / [0x18]
    const uint32_t one = 0x3f800000u, inv255 = 0x3b808081u;  // 1.0f, 1.0f / 255
    uint64_t cs_i[] = {mx_s2r(0, 0x21), mx_s2r(1, 0x22), mx_i2f_u32(2, 0), mx_i2f_u32(3, 1), mx_fmul32i(4, 2, inv255),
                       mx_fmul32i(5, 3, inv255), mx_mov32i(6, one), mx_mov32i(7, 0), mx_movc(8, 3, 0x10), mx_movc(9, 3, 0x14),
                       mx_movc(10, 3, 0x18), mx_sustb_2d(4, 0, 8), mx_sustb_2d(4, 0, 9), mx_sustb_2d(4, 0, 10),
                       mx_mov32i(11, 2 * T), mx_iadd(12, 0, 11), mx_iadd(13, 1, (int)MX_RZ), mx_mov32i(16, one), mx_mov32i(17, one),
                       mx_mov32i(18, one), mx_mov32i(19, one), mx_sustb_2d(16, 12, 8), mx_sustb_2d(16, 12, 9),
                       mx_movc(20, 2, 0x128), mx_sustb_2d(4, 0, 20), mx_sust_2d(4, 0, 72), mx_sustb_2d(16, 12, 20), mx_sust_2d(16, 12, 72), mx_exit()};
    uint64_t cs = pmem + palloc(0x800, 0x100), cctl = galloc(0x800, 16);
    uint32_t cs_n = mx_compute_blob(P(cs), cs_i, (int)(sizeof cs_i / sizeof cs_i[0]));
    *(uint32_t *)P(cctl + 0x700) = cs_n, *(uint32_t *)P(cctl + 0x6FC) = 0;
    uint32_t *local = P(cctl + 0x748);
    local[0] = local[1] = T, local[2] = 1;
    uint64_t csd = galloc(16, 16);
    ((uint64_t *)P(csd))[0] = cs, ((uint64_t *)P(csd))[1] = cctl;
    uint64_t prog = obj();
    N(nvnProgramInitialize, prog, dev);
    N(nvnProgramSetShaders, prog, U(1), csd);

    // the images: A with NVN_TEXTURE_FLAGS_IMAGE, B without; grey CPU contents; image ids 300 and 301
    uint64_t img[4], texels = galloc(2 * T * T * 4, 16), region = galloc(24, 8);
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = 2 * T, rg[4] = T, rg[5] = 1;
    for (int i = 0; i < 2 * T * T; i++) ((uint32_t *)P(texels))[i] = 0xff404040u;
    for (int k = 0; k < 4; k++) {
        img[k] = texture(dev, pool, 2 * T, T, k == 1 ? 0 : 4);
        N(nvnTextureWriteTexels, img[k], U(0), region, texels);
    }
    uint64_t tpool = obj();
    N(nvnTexturePoolInitialize, tpool, pool, palloc(512 * 32, 32), U(512));
    N(nvnTexturePoolRegisterImage, tpool, U(300), img[0], U(0));
    N(nvnTexturePoolRegisterImage, tpool, U(301), img[1], U(0));
    N(nvnTexturePoolRegisterImage, tpool, U(302), img[2], U(0));
    N(nvnTexturePoolRegisterImage, tpool, U(303), img[3], U(0));
    uint32_t h[3] = {(uint32_t)N(nvnDeviceGetImageHandle, dev, U(300)), (uint32_t)N(nvnDeviceGetImageHandle, dev, U(301)),
                     (uint32_t)N(nvnDeviceGetImageHandle, dev, U(450))};
    uint64_t ubo_off = palloc(256, 256), ubo = va + ubo_off;
    memcpy(P(pmem + ubo_off + 0x10), h, sizeof h);
    uint64_t out[4], early = palloc(2 * T * T * 4, 256), handles = galloc(8, 8);
    for (int k = 0; k < 4; k++) out[k] = palloc(2 * T * T * 4, 256);

    uint64_t cb = obj();
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x40000, 0x1000), U(0x40000));
    N(nvnCommandBufferBeginRecording, cb);
    N(nvnCommandBufferCopyTextureToBuffer, cb, img[1], U(0), region, va + early, U(0));  // (B's image, before)
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    N(nvnCommandBufferSetTexturePool, cb, tpool);
    N(nvnCommandBufferBindProgram, cb, prog, U(0x20));                  // compute stage
    N(nvnCommandBufferBindUniformBuffer, cb, U(5), U(0), ubo, U(256));  // compute, uniform buffer 0 = c[3]
    N(nvnCommandBufferBindImage, cb, U(5), U(1), N(nvnDeviceGetImageHandle, dev, U(302)));  // C: slot 1 (c[2][0x128])
    N(nvnCommandBufferBindImage, cb, U(5), U(0), N(nvnDeviceGetImageHandle, dev, U(303)));  // D: slot 0 (c[2][0x120])
    N(nvnCommandBufferDispatchCompute, cb, U(1), U(1), U(1));
    N(nvnCommandBufferBarrier, cb, U(0x1F));
    for (int k = 0; k < 4; k++) N(nvnCommandBufferCopyTextureToBuffer, cb, img[k], U(0), region, va + out[k], U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);

    int bad = 0;
    static const char *const what[4] = {"IMAGE flag", "no IMAGE flag: the safety net", "bound slot 1, SUST.B c[2][0x128]",
                                        "bound slot 0, SUST TidB 72"};
    for (int k = 0; k < 4; k++) {
        const uint32_t *px = P(pmem + out[k]);
        int nbad = 0;
        for (int y = 0; y < T; y++)
            for (int x = 0; x < 2 * T; x++) {
                uint32_t got = px[y * 2 * T + x], want = x < T ? 0x00ff0000u | (uint32_t)y << 8 | (uint32_t)x : 0xff404040u;
                if (got != want && nbad++ < 4)
                    fprintf(stderr, "FAIL: image %c texel (%d, %d) %08x, want %08x (%s)\n", "ABCD"[k], x, y, got, want,
                            x < T ? "the store" : got == 0xffffffffu ? "an out-of-range store landed" : "the CPU contents");
            }
        if (verbose) fprintf(stderr, "sust: image %c (%s): %d of %d texels wrong; texel (3, 5) %08x, (%d, 0) %08x\n", "ABCD"[k],
                             what[k], nbad, 2 * T * T, px[5 * 2 * T + 3], T, px[T]);
        if (nbad) bad = 1;
    }
    if (((const uint32_t *)P(pmem + early))[0] != 0xff404040u) {
        fprintf(stderr, "FAIL: image B before the dispatch %08x, want ff404040\n", ((const uint32_t *)P(pmem + early))[0]);
        bad = 1;
    }
    if (!bad) fprintf(stderr, "ok: sust: four images stored (bindless and bound slots), CPU contents kept, out-of-range stores skipped\n");
    result = bad;
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
// (the verdict as the exit status on any C library: the default terminate keeps exit()'s status on glibc only)
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-v")) verbose = 1;
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("sust: heap"); return 1; }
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
