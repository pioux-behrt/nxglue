// tests/capture/movie.c: decoded video as DMA-BUF NV12 (textures.c renderer_upload_dmabuf, CONTRACTS §1.35) against the
// NV12 upload of the same bytes (renderer_upload_nv12). A synthetic "game" in bindless.c's form (an identity-mapped
// guest heap, NVN calls by name on a thread of its own), no game data. The DMA-BUF is a memfd made into one by
// /dev/udmabuf (LINEAR, modifier 0; both planes in one buffer, as VA-API exports them).
//   movie [-v]           exit 0: as expected; 77: skipped (the reason on stderr: no /dev/udmabuf, the device lacks the
//                        import), anything else: failed
//   movie --declined     (with NXGLUE_DEBUG_FEATURE=video_import=0 or NXGLUE_DEBUG_FACT=vk_hide=VK_EXT_image_drm_format_modifier) every call
//                        returns -1 and no release runs
// Checks: 1 for a texture with no backend; the imported frame's texels equal the NV12 upload's; release exactly once,
// after the submission that read it; a pending frame replaced before use is released once; a texture destroyed with
// a frame pending releases it; a decode fence (a sync_file from the dma-buf, kernel 6.0+) is waited; render node path.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../../src/nvn/nxglue_debug.h"

#include "gfxhost.h"

#define HEAP_BASE_ADDR 0x2000000000ull
#define HEAP_LEN (64ull << 20)
#define W 64
#define H 32
#define STRIDE 128
#define UV_OFF (STRIDE * H)
#define BUF_SIZE 8192  // (UV_OFF + STRIDE * H / 2 = 6144, in whole pages)

// textures.c (the core's, in libgfxhost.a)
int renderer_upload_dmabuf(void *t, uint32_t w, uint32_t h, const int fd[2], const uint32_t offset[2], const uint32_t pitch[2],
                           const uint64_t modifier[2], uint64_t key, int sync_fd, void (*release)(void *arg), void *arg);
int renderer_render_node(char *out, size_t n);
_Bool renderer_upload_nv12(void *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off);
void *nvn_tex_of(uint64_t obj);  // (objects.c: the core's texture behind an NVN texture object)
#define TX(o) nvn_tex_of(o)

extern volatile int null_port_quit;  // tools/replay/null_port.c: ends null_port_run()
int null_port_run(void);

static GfxhostInstance *inst;
static uint64_t heap_top = HEAP_BASE_ADDR + 0x10000;
static int verbose, declined_mode, result = 1;

static uint64_t galloc(uint64_t n, uint64_t align) {
    heap_top = (heap_top + align - 1) & ~(align - 1);
    uint64_t a = heap_top;
    heap_top += n;
    if (heap_top > HEAP_BASE_ADDR + HEAP_LEN) { fprintf(stderr, "movie: out of heap\n"); exit(1); }
    return a;
}
#define P(a) ((void *)(uintptr_t)(a))

static uint64_t nvn(const char *name, int n, ...) {
    GfxhostProc f = gfxhost_proc(inst, name);
    if (!f) { fprintf(stderr, "movie: no entry point %s\n", name); exit(1); }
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

static uint64_t texture(uint64_t dev, uint64_t pool, int w, int h) {
    uint64_t tb = obj(), t = obj();
    N(nvnTextureBuilderSetDevice, tb, dev);
    N(nvnTextureBuilderSetDefaults, tb);
    N(nvnTextureBuilderSetSize2D, tb, U(w), U(h));
    N(nvnTextureBuilderSetFormat, tb, U(0x25));  // RGBA8 (formats.c)
    N(nvnTextureBuilderSetStorage, tb, pool, palloc(N(nvnTextureBuilderGetStorageSize, tb), 0x1000));
    N(nvnTextureInitialize, t, tb);
    return t;
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); fails++; } else if (verbose) { fprintf(stderr, "ok: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

static atomic_int released[8];
static void rel(void *arg) { atomic_fetch_add(&released[(intptr_t)arg], 1); }

// /dev/udmabuf (linux/udmabuf.h, defined here: older headers lack it)
struct mv_udmabuf_create { uint32_t memfd, flags; uint64_t offset, size; };
#define MV_UDMABUF_CREATE _IOW('u', 0x42, struct mv_udmabuf_create)
struct mv_export_sync_file { uint32_t flags; int32_t fd; };  // (linux/dma-buf.h DMA_BUF_IOCTL_EXPORT_SYNC_FILE, 6.0+)
#define MV_DMA_BUF_IOCTL_EXPORT_SYNC_FILE _IOWR('b', 2, struct mv_export_sync_file)

static uint64_t dev, q, pool, pmem, va, region;

// one command buffer: each texture copied out to its buffer (pool offsets), submitted and finished
static void copy_out(int n, const uint64_t *tex, const uint64_t *out) {
    uint64_t cb = obj(), handles = galloc(8, 8);
    N(nvnCommandBufferInitialize, cb, dev);
    N(nvnCommandBufferAddCommandMemory, cb, pool, palloc(0x10000, 0x1000), U(0x10000));
    N(nvnCommandBufferBeginRecording, cb);
    for (int i = 0; i < n; i++) N(nvnCommandBufferCopyTextureToBuffer, cb, tex[i], U(0), region, va + out[i], U(0));
    *(uint64_t *)P(handles) = N(nvnCommandBufferEndRecording, cb);
    N(nvnQueueSubmitCommands, q, U(1), handles);
    N(nvnQueueFinish, q);
}
// a few submissions (each finished): the Dead list runs what completed
static void settle(uint64_t tex, uint64_t scratch) {
    for (int i = 0; i < 3; i++) copy_out(1, &tex, &scratch);
}

static void *game(void *u) {
    (void)u;
    uint64_t devb = obj();
    dev = obj();
    N(nvnDeviceBuilderSetDefaults, devb);
    N(nvnDeviceBuilderSetFlags, devb, U(0));
    if (!N(nvnDeviceInitialize, dev, devb)) { fprintf(stderr, "movie: device\n"); exit(1); }
    uint64_t qb = obj();
    q = obj();
    N(nvnQueueBuilderSetDevice, qb, dev);
    N(nvnQueueBuilderSetDefaults, qb);
    N(nvnQueueInitialize, q, qb);
    const uint64_t pool_size = 8ull << 20;
    pmem = galloc(pool_size, 0x1000);
    uint64_t pb = obj();
    pool = obj();
    N(nvnMemoryPoolBuilderSetDevice, pb, dev);
    N(nvnMemoryPoolBuilderSetDefaults, pb);
    N(nvnMemoryPoolBuilderSetStorage, pb, pmem, pool_size);
    N(nvnMemoryPoolInitialize, pool, pb);
    va = N(nvnMemoryPoolGetBufferAddress, pool);
    region = galloc(24, 8);
    int32_t *rg = P(region);
    rg[0] = rg[1] = rg[2] = 0, rg[3] = W, rg[4] = H, rg[5] = 1;

    // the NV12 frame: a gradient in Y, two others in U / V
    static uint8_t nv12[BUF_SIZE];
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) nv12[y * STRIDE + x] = (uint8_t)(16 + ((x * 7 + y * 5) % 220));
    for (int y = 0; y < H / 2; y++)
        for (int x = 0; x < W / 2; x++) nv12[UV_OFF + y * STRIDE + 2 * x] = (uint8_t)(40 + x * 5), nv12[UV_OFF + y * STRIDE + 2 * x + 1] = (uint8_t)(200 - y * 9);

    int fd[2] = {-1, -1};
    const uint32_t off[2] = {0, UV_OFF}, pitch[2] = {STRIDE, STRIDE};
    const uint64_t mod[2] = {0, 0};  // DRM_FORMAT_MOD_LINEAR
    int ud = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    const char *skip = NULL;
    if (ud < 0) skip = "no /dev/udmabuf (or no access to it)";
    else {
        int mfd = memfd_create("movie-nv12", MFD_ALLOW_SEALING | MFD_CLOEXEC);
        if (mfd < 0 || ftruncate(mfd, BUF_SIZE) || fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK)) skip = "memfd";
        else {
            void *m = mmap(NULL, BUF_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
            if (m == MAP_FAILED) skip = "memfd mmap";
            else { memcpy(m, nv12, BUF_SIZE); munmap(m, BUF_SIZE); }
            struct mv_udmabuf_create c = {.memfd = (uint32_t)mfd, .flags = 0x01 /* UDMABUF_FLAGS_CLOEXEC */, .offset = 0, .size = BUF_SIZE};
            if (!skip && (fd[0] = ioctl(ud, MV_UDMABUF_CREATE, &c)) < 0) skip = "UDMABUF_CREATE failed";
            fd[1] = fd[0];
        }
        if (mfd >= 0) close(mfd);
        close(ud);
    }

    // a texture no list has used yet has no backend: 1 (not now), or -1 when the device can't import (declined)
    uint64_t ta = texture(dev, pool, W, H), tb = texture(dev, pool, W, H), tc = texture(dev, pool, W, H);
    uint64_t out[3] = {palloc(W * H * 4, 256), palloc(W * H * 4, 256), palloc(W * H * 4, 256)}, scratch = palloc(W * H * 4, 256);
    int r = renderer_upload_dmabuf(TX(tb), W, H, fd, off, pitch, mod, 1, -1, rel, (void *)0);
    if (declined_mode) CHECK(r == -1 || r == 1, "declined: a texture with no backend gives -1 or 1 (got %d)", r);  // (1: no device yet)
    else CHECK(r == 1 || r == -1, "a texture with no backend gives 1 (or -1: no import on this device) (got %d)", r);
    CHECK(atomic_load(&released[0]) == 0, "no release after %d", r);

    uint64_t all[3] = {ta, tb, tc};
    copy_out(3, all, out);  // (the textures get their images)

    char node[64] = "";
    int rn = renderer_render_node(node, sizeof node);
    CHECK(rn == -1 || (rn == 0 && !strncmp(node, "/dev/dri/renderD", 16)), "renderer_render_node %d '%s'", rn, node);
    if (verbose) fprintf(stderr, "movie: render node %d %s\n", rn, rn == 0 ? node : "(unknown)");

    if (declined_mode) {
        int fdd[2] = {0, 0};  // (any fds: declined before they are looked at)
        r = renderer_upload_dmabuf(TX(tb), W, H, fd[0] >= 0 ? fd : fdd, off, pitch, mod, 1, -1, rel, (void *)0);
        CHECK(r == -1, "declined: a bound texture gives -1 (got %d)", r);
        settle(ta, scratch);
        CHECK(atomic_load(&released[0]) == 0, "declined: release never runs (%d)", atomic_load(&released[0]));
        goto done;
    }
    if (skip) { fprintf(stderr, "SKIP: %s\n", skip); result = 77; goto end; }

    // 1. the same frame both ways (with a decode fence: a sync_file of the dma-buf, already signalled, where the kernel exports one)
    struct mv_export_sync_file es = {.flags = 1 /* DMA_BUF_SYNC_READ */, .fd = -1};
    int sync_fd = ioctl(fd[0], MV_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &es) == 0 ? es.fd : -1;
    if (verbose) fprintf(stderr, "movie: decode fence %s\n", sync_fd >= 0 ? "a sync_file" : "none (kernel before 6.0)");
    CHECK(renderer_upload_nv12(TX(ta), nv12, W, H, STRIDE, UV_OFF), "renderer_upload_nv12 took the frame");
    r = renderer_upload_dmabuf(TX(tb), W, H, fd, off, pitch, mod, 1, sync_fd, rel, (void *)1);
    if (sync_fd >= 0) close(sync_fd);  // (the caller's: valid only during the call)
    if (r == -1) { fprintf(stderr, "SKIP: the device declines the frame (no import, or LINEAR R8 / R8G8 DMA-BUF images: see the [vk] video import and [movie] lines)\n"); result = 77; goto end; }
    CHECK(r == 0, "renderer_upload_dmabuf took the frame (got %d)", r);
    CHECK(atomic_load(&released[1]) == 0, "not released before the texture is used (%d)", atomic_load(&released[1]));
    uint64_t two[2] = {ta, tb};
    copy_out(2, two, out);
    settle(ta, scratch);
    CHECK(atomic_load(&released[1]) == 1, "released exactly once after its submission (%d)", atomic_load(&released[1]));
    const uint32_t *pa = P(pmem + out[0]), *pb2 = P(pmem + out[1]);
    int diff = 0, first = -1;
    for (int i = 0; i < W * H; i++) if (pa[i] != pb2[i]) { diff++; if (first < 0) first = i; }
    CHECK(diff == 0, "imported texels equal the NV12 upload's (%d of %d differ%s)", diff, W * H, diff ? ", see below" : "");
    if (diff) fprintf(stderr, "movie: first difference at %d: nv12 %08x dmabuf %08x\n", first, pa[first], pb2[first]);
    CHECK(pa[0] != 0 || pa[W * H - 1] != 0, "the NV12 pass drew something (%08x %08x)", pa[0], pa[W * H - 1]);
    if (verbose) fprintf(stderr, "movie: texel 0 %08x, texel %d %08x\n", pa[0], W * H - 1, pa[W * H - 1]);

    // 2. a pending frame replaced before use: released at once; the newer one after its submission (the cached import)
    r = renderer_upload_dmabuf(TX(tb), W, H, fd, off, pitch, mod, 1, -1, rel, (void *)2);
    CHECK(r == 0, "frame 2 taken (%d)", r);
    r = renderer_upload_dmabuf(TX(tb), W, H, fd, off, pitch, mod, 1, -1, rel, (void *)3);
    CHECK(r == 0, "frame 3 taken (%d)", r);
    if (nxglue_getenv("NXGLUE_DEBUG_FEATURE:render_thread") && !strcmp(nxglue_getenv("NXGLUE_DEBUG_FEATURE:render_thread"), "0"))  // (else on the render thread, later)
        CHECK(atomic_load(&released[2]) == 1, "the replaced frame 2 released at once (%d)", atomic_load(&released[2]));
    copy_out(1, &tb, &out[2]);
    settle(ta, scratch);
    CHECK(atomic_load(&released[2]) == 1 && atomic_load(&released[3]) == 1, "frames 2 / 3 released once each (%d %d)",
          atomic_load(&released[2]), atomic_load(&released[3]));
    CHECK(!memcmp(P(pmem + out[2]), P(pmem + out[0]), W * H * 4), "frame 3 (cached import) equals the NV12 upload");

    // 3. a texture destroyed with a frame pending: released
    r = renderer_upload_dmabuf(TX(tc), W, H, fd, off, pitch, mod, 2, -1, rel, (void *)4);
    CHECK(r == 0, "frame 4 taken (%d)", r);
    N(nvnTextureFinalize, tc);
    settle(ta, scratch);
    CHECK(atomic_load(&released[4]) == 1, "a destroyed texture's pending frame released once (%d)", atomic_load(&released[4]));

done:
    for (int i = 0; i < 8; i++) CHECK(atomic_load(&released[i]) <= 1, "release %d ran at most once (%d)", i, atomic_load(&released[i]));
    if (!fails) fprintf(stderr, "ok: movie %s\n", declined_mode ? "declined (-1, no release)" : "DMA-BUF frames match the NV12 upload");
    result = fails ? 1 : 0;
end:
    if (fd[0] >= 0) close(fd[0]);
    __atomic_store_n(&null_port_quit, 1, __ATOMIC_RELEASE);
    return NULL;
}

static const char *setting(void *hc, const char *k) { (void)hc; return nxglue_getenv(k); }
static uint64_t heap_size(void *hc) { (void)hc; return HEAP_LEN; }
static void terminate(void *hc) { (void)hc; fflush(stderr); _Exit(result); }  // (as bindless.c: keeps the verdict)
static void logm(void *hc, int level, const char *m) {
    (void)hc;
    if (level <= 2 || verbose) fputs(m, stderr);
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        if (!strcmp(argv[i], "--declined")) declined_mode = 1;
    }
    void *p = mmap(P(HEAP_BASE_ADDR), HEAP_LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != P(HEAP_BASE_ADDR)) { perror("movie: heap"); return 1; }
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
