// shared/plat/nxplat_vm.h: address space, protection, shared memory objects (nxplat.h). SPDX-License-Identifier: MIT
// Sizes and addresses are bytes; the page size is a run-time value (4 KB, 16 KB on some arm64 kernels, ...).
#pragma once
#include "nxplat.h"
#if defined(__linux__) && !defined(_GNU_SOURCE)
#error "nxplat_vm.h: define _GNU_SOURCE before the file's first include"
#endif
enum {  // protections
    NXPLAT_PROT_NONE = 0, NXPLAT_PROT_R = 1, NXPLAT_PROT_RW = 3, NXPLAT_PROT_RX = 5, NXPLAT_PROT_RWX = 7,
};
enum {  // nxplat_vm_reserve / nxplat_shm_map flags
    NXPLAT_VM_FIXED = 1,       // exactly at `at`, replacing what is there
    NXPLAT_VM_NOREPLACE = 2,   // exactly at `at`, failing when anything is mapped there
    NXPLAT_VM_NORESERVE = 4,   // no commit charge for untouched pages (POSIX MAP_NORESERVE; Windows: reserve only)
    NXPLAT_VM_POPULATE = 8,    // back the pages now (MAP_POPULATE; Windows: commit)
    NXPLAT_VM_PRIVATE = 16,    // nxplat_shm_map: a private copy-on-write view
    NXPLAT_VM_WRITE_WATCH = 32,
    NXPLAT_VM_STACK = 64,      // a thread / fiber stack (MAP_STACK where the OS has it)  // Windows: MEM_WRITE_WATCH (GetWriteWatch); POSIX ignores it (sys-host tracks writes its own way)
};
enum { NXPLAT_ADV_DONTNEED = 1, NXPLAT_ADV_HUGEPAGE, NXPLAT_ADV_NOHUGEPAGE, NXPLAT_ADV_WILLNEED, NXPLAT_ADV_FREE };
NXPLAT_FN size_t nxplat_page_size(void);       // the OS page size
NXPLAT_FN size_t nxplat_vm_granularity(void);  // where a mapping may start (Windows 64 KB; else the page size)
// a range with protection prot (NXPLAT_PROT_RW + NORESERVE: usable at once, pages backed on first touch); NULL on failure
NXPLAT_FN void *nxplat_vm_reserve(void *at, size_t size, int prot, unsigned flags);
NXPLAT_FN int nxplat_vm_release(void *p, size_t size);
NXPLAT_FN int nxplat_vm_commit(void *p, size_t size, int prot);  // POSIX: mprotect; Windows: MEM_COMMIT
NXPLAT_FN int nxplat_vm_decommit(void *p, size_t size);          // contents dropped, range kept (zero on next touch)
NXPLAT_FN int nxplat_vm_protect(void *p, size_t size, int prot);
NXPLAT_FN int nxplat_vm_advise(void *p, size_t size, int adv);   // NXPLAT_ENOTSUP where the OS has no such advice
// heap blocks aligned to align (a power of two); a block goes back only through nxplat_aligned_free (Windows UCRT)
NXPLAT_FN void *nxplat_aligned_alloc(size_t align, size_t n);
NXPLAT_FN void nxplat_aligned_free(void *p);
// grow / move a mapping (Linux mremap, MREMAP_MAYMOVE, or MREMAP_FIXED at `at` when given); NULL + ENOTSUP elsewhere
NXPLAT_FN void *nxplat_vm_remap(void *old, size_t old_size, size_t new_size, void *at);
// a shared memory object (memfd / file mapping); NXPLAT_SHM_NONE on failure
#if NXPLAT_WIN
typedef void *NxplatShm;
#define NXPLAT_SHM_NONE NULL
#else
typedef int NxplatShm;
#define NXPLAT_SHM_NONE (-1)
#endif
NXPLAT_FN NxplatShm nxplat_shm_create(const char *name, uint64_t size);
NXPLAT_FN int nxplat_shm_resize(NxplatShm s, uint64_t size);
NXPLAT_FN void *nxplat_shm_map(NxplatShm s, void *at, size_t size, uint64_t offset, int prot, unsigned flags);
NXPLAT_FN int nxplat_shm_unmap(void *p, size_t size);
NXPLAT_FN void nxplat_shm_close(NxplatShm s);
#if NXPLAT_WIN
#include "nxplat_vm_win.h"
#else
#include "nxplat_vm_posix.h"
#endif
