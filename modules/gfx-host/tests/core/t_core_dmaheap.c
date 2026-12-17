// tests/core/t_core_dmaheap.c: the CPU side of the dma-heap pool backing (src/nvn/dmah.c, GFXHOST_POOL_DMAHEAP):
// a range moved onto a /dev/dma_heap/system buffer keeps its bytes and is that buffer's memory (a second mapping of
// the fd sees the writes); given back, it keeps its bytes and is private again; the caller's reset is the one used;
// bad sizes and addresses change nothing. The heap cases skip where /dev/dma_heap/system is missing (containers,
// x86 desktops without the heap); run the aarch64 build on a board for them. No GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "dmah.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define SZ (2u << 20)

static uint8_t *range(void) {  // (a private anonymous range standing in for the guest window's pages)
    void *p = mmap(NULL, SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(p != MAP_FAILED);
    for (uint32_t i = 0; i < SZ; i++) ((uint8_t *)p)[i] = (uint8_t)(i * 7 + (i >> 12));
    return p;
}
static bool pattern_ok(const uint8_t *p) {
    for (uint32_t i = 0; i < SZ; i++) if (p[i] != (uint8_t)(i * 7 + (i >> 12))) return false;
    return true;
}
static void need_heap(void) {
    if (!gfxhost__dmah_available()) TH_SKIP("no /dev/dma_heap/system here (run the aarch64 build on a board)");
}

static void t_bad_args_change_nothing(void) {
    uint8_t *p = range();
    CHECK(gfxhost__dmah_alloc(0) < 0 && gfxhost__dmah_alloc(4095) < 0);
    CHECK(!gfxhost__dmah_place(-1, (uint64_t)(uintptr_t)p, SZ));
    CHECK(!gfxhost__dmah_place(3, (uint64_t)(uintptr_t)p + 16, SZ));  // (not page-aligned: refused before any mapping)
    CHECK(!gfxhost__dmah_unplace((uint64_t)(uintptr_t)p, 100, NULL));
    CHECK(pattern_ok(p));
    munmap(p, SZ);
}

static void t_place_keeps_bytes_and_shares_the_buffer(void) {
    need_heap();
    uint8_t *p = range();
    int fd = gfxhost__dmah_alloc(SZ);
    CHECK(fd >= 0);
    CHECK(gfxhost__dmah_place(fd, (uint64_t)(uintptr_t)p, SZ));
    CHECK(pattern_ok(p));  // (same address, same bytes)
    uint8_t *q = mmap(NULL, SZ, PROT_READ, MAP_SHARED, fd, 0);
    CHECK(q != MAP_FAILED);
    CHECK(pattern_ok(q));  // (the bytes are in the buffer)
    p[12345] = 0xA5, p[SZ - 1] = 0x5A;
    gfxhost__dmah_clean((uint64_t)(uintptr_t)p + 12288, 8192);
    CHECK(q[12345] == 0xA5 && q[SZ - 1] == 0x5A);  // (the guest range is the buffer's memory)
    CHECK(gfxhost__dmah_sync_whole(fd));
    munmap(q, SZ);
    close(fd);  // (the mapping keeps the buffer)
    CHECK(p[12345] == 0xA5);
    munmap(p, SZ);
}

static uint64_t reset_lo, reset_n;
static bool my_reset(uint64_t lo, uint64_t n) {
    reset_lo = lo, reset_n = n;
    return mmap((void *)(uintptr_t)lo, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == (void *)(uintptr_t)lo;
}

static void t_unplace_keeps_bytes_private_again(void) {
    need_heap();
    uint8_t *p = range();
    int fd = gfxhost__dmah_alloc(SZ);
    CHECK(fd >= 0 && gfxhost__dmah_place(fd, (uint64_t)(uintptr_t)p, SZ));
    p[777] = 0x11;
    uint8_t *q = mmap(NULL, SZ, PROT_READ, MAP_SHARED, fd, 0);
    CHECK(q != MAP_FAILED);
    CHECK(gfxhost__dmah_unplace((uint64_t)(uintptr_t)p, SZ, my_reset));
    CHECK(reset_lo == (uint64_t)(uintptr_t)p && reset_n == SZ);  // (the caller's reset, over the whole range)
    CHECK(p[777] == 0x11);
    p[777] = 0x22;
    CHECK(q[777] == 0x11);  // (private again: the buffer no longer sees the range's writes)
    p[777] = (uint8_t)(777 * 7);
    CHECK(pattern_ok(p));
    munmap(q, SZ);
    close(fd);
    munmap(p, SZ);
}

static void t_unplace_default_reset(void) {
    need_heap();
    uint8_t *p = range();
    int fd = gfxhost__dmah_alloc(SZ);
    CHECK(fd >= 0 && gfxhost__dmah_place(fd, (uint64_t)(uintptr_t)p, SZ));
    close(fd);
    CHECK(gfxhost__dmah_unplace((uint64_t)(uintptr_t)p, SZ, NULL));
    CHECK(pattern_ok(p));
    munmap(p, SZ);
}

static const th_case cases[] = {
    TH_CASE(t_bad_args_change_nothing, ""),
    TH_CASE(t_place_keeps_bytes_and_shares_the_buffer, "upload spec Stage 7"),
    TH_CASE(t_unplace_keeps_bytes_private_again, ""),
    TH_CASE(t_unplace_default_reset, ""),
};
TH_MAIN(cases)
