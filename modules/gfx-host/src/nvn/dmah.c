// dma-heap pool backing, the CPU side: see dmah.h.
#include "dmah.h"

#if defined(__linux__)
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

// uapi linux/dma-heap.h and linux/dma-buf.h (stable ABI; spelled out so old or missing kernel headers don't matter)
struct gfxhost__dma_heap_alloc { uint64_t len; uint32_t fd; uint32_t fd_flags; uint64_t heap_flags; };
#define GFXHOST__DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, struct gfxhost__dma_heap_alloc)
struct gfxhost__dma_buf_sync { uint64_t flags; };
#define GFXHOST__DMA_BUF_SYNC_READ (1 << 0)
#define GFXHOST__DMA_BUF_SYNC_WRITE (2 << 0)
#define GFXHOST__DMA_BUF_SYNC_START (0 << 2)
#define GFXHOST__DMA_BUF_SYNC_END (1 << 2)
#define GFXHOST__DMA_BUF_IOCTL_SYNC _IOW('b', 0, struct gfxhost__dma_buf_sync)

static int heap_fd = -2;  // -2: not opened yet, -1: none
static pthread_once_t heap_once = PTHREAD_ONCE_INIT;
static void heap_open(void) { heap_fd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC); }

bool gfxhost__dmah_available(void) {
    pthread_once(&heap_once, heap_open);
    return heap_fd >= 0;
}

int gfxhost__dmah_alloc(uint64_t size) {
    if (!size || (size & 4095) || !gfxhost__dmah_available()) return -1;
    struct gfxhost__dma_heap_alloc a = {.len = size, .fd_flags = O_RDWR | O_CLOEXEC};
    if (ioctl(heap_fd, GFXHOST__DMA_HEAP_IOCTL_ALLOC, &a) < 0) return -1;
    return (int)a.fd;
}

void gfxhost__dmah_clean(uint64_t a, uint64_t n) {
#if defined(__aarch64__)
    static uint64_t line;
    if (!n) return;
    if (!line) { uint64_t ctr; __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr)); line = 4ull << ((ctr >> 16) & 0xF); }
    for (uint64_t p = a & ~(line - 1); p < a + n; p += line) __asm__ volatile("dc cvac, %0" ::"r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)a, (void)n;
#endif
}

bool gfxhost__dmah_sync_whole(int fd) {
    struct gfxhost__dma_buf_sync s = {.flags = GFXHOST__DMA_BUF_SYNC_START | GFXHOST__DMA_BUF_SYNC_WRITE};
    if (ioctl(fd, GFXHOST__DMA_BUF_IOCTL_SYNC, &s) < 0) return false;
    s.flags = GFXHOST__DMA_BUF_SYNC_END | GFXHOST__DMA_BUF_SYNC_WRITE;
    return ioctl(fd, GFXHOST__DMA_BUF_IOCTL_SYNC, &s) == 0;
}

bool gfxhost__dmah_place(int fd, uint64_t lo, uint64_t size) {
    if (fd < 0 || !size || (lo & 4095) || (size & 4095)) return false;
    // (copied through a mapping of its own first, so a failure leaves the guest range as it was; the copy and the
    //  fixed map that follows are not atomic: writes another thread makes to the range in between are lost, so the
    //  caller does this while the range is not in use - at pool initialize)
    void *t = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (t == MAP_FAILED) return false;
    memcpy(t, (const void *)(uintptr_t)lo, size);
    void *g = mmap((void *)(uintptr_t)lo, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    munmap(t, size);
    if (g != (void *)(uintptr_t)lo) {
        // (MAP_FIXED failed: the old mapping is still there unless the kernel had already removed it - then it's gone,
        //  which mmap(2) does not do on failure in practice; report it)
        return false;
    }
    gfxhost__dmah_clean(lo, size);
    return true;
}

static bool anon_reset(uint64_t lo, uint64_t size) {
    return mmap((void *)(uintptr_t)lo, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) ==
           (void *)(uintptr_t)lo;
}

bool gfxhost__dmah_unplace(uint64_t lo, uint64_t size, bool (*reset)(uint64_t lo, uint64_t size)) {
    if (!size || (lo & 4095) || (size & 4095)) return false;
    void *t = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) return false;
    memcpy(t, (const void *)(uintptr_t)lo, size);
    bool ok = (reset ? reset : anon_reset)(lo, size);
    if (ok) memcpy((void *)(uintptr_t)lo, t, size);
    munmap(t, size);
    return ok;
}

#else  // (Windows, macOS: compiled out)
bool gfxhost__dmah_available(void) { return false; }
int gfxhost__dmah_alloc(uint64_t size) { (void)size; return -1; }
bool gfxhost__dmah_place(int fd, uint64_t lo, uint64_t size) { (void)fd, (void)lo, (void)size; return false; }
bool gfxhost__dmah_unplace(uint64_t lo, uint64_t size, bool (*reset)(uint64_t, uint64_t)) { (void)lo, (void)size, (void)reset; return false; }
void gfxhost__dmah_clean(uint64_t a, uint64_t n) { (void)a, (void)n; }
bool gfxhost__dmah_sync_whole(int fd) { (void)fd; return false; }
#endif
