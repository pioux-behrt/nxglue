// dma-heap pool backing, the CPU side (Linux; elsewhere every call fails and nothing changes). Stage 7 of the upload
// change-detection spec: a memory pool's guest range is
// moved onto a /dev/dma_heap/system buffer, mapped at the same guest address, so the GPU can import the buffer's fd
// and read the pool in place where host-pointer import of cached memory is refused or not coherent (Arm).
// No Vulkan here: exec.c does the import, this file the heap, the mapping and the cache maintenance (tests/core).
//
// The mapping is ordinary cached memory to the CPU and NOT coherent with the GPU on any board measured (Rock 5B libmali,
// Dragon Q6A Turnip): lines the CPU wrote must be cleaned before the GPU reads them
// (gfxhost__dmah_clean). The system heap maps every page up front (remap_pfn_range: no fault handler), so the range
// must never be munmapped, madvised or zapped piecewise; it is given back whole (gfxhost__dmah_unplace).
#pragma once
#include <stdbool.h>
#include <stdint.h>

// /dev/dma_heap/system can be opened here (the fact; cached after the first call)
bool gfxhost__dmah_available(void);
// A new dma-buf of size bytes (a multiple of 4096) from the system heap: its fd, or -1
int gfxhost__dmah_alloc(uint64_t size);
// Move [lo, lo + size) (page-aligned, mapped read/write) onto the buffer fd: its bytes are copied in, then the buffer is
// mapped MAP_SHARED | MAP_FIXED at lo, read/write. The copy's dirty lines are cleaned. false: nothing changed (the
// range keeps its old mapping). The caller keeps fd (an import may need its own dup).
bool gfxhost__dmah_place(int fd, uint64_t lo, uint64_t size);
// Give the range back: its bytes copied out, reset(lo, size) puts fresh private memory there (NULL: an anonymous
// MAP_FIXED mapping), the bytes copied back. false: the reset failed (the range then holds whatever reset left).
bool gfxhost__dmah_unplace(uint64_t lo, uint64_t size, bool (*reset)(uint64_t lo, uint64_t size));
// Clean (write back) the CPU cache lines of [a, a + n) to memory, so a non-coherent GPU reads what the CPU wrote.
// aarch64: dc cvac per line + dsb; elsewhere nothing (x86 is coherent).
void gfxhost__dmah_clean(uint64_t a, uint64_t n);
// The whole-buffer fallback (DMA_BUF_IOCTL_SYNC, write): start + end around nothing, i.e. the kernel's own cache
// maintenance of the whole buffer. false: the ioctl failed.
bool gfxhost__dmah_sync_whole(int fd);
