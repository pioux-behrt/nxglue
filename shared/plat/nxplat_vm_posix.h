// shared/plat/nxplat_vm_posix.h: nxplat_vm.h on Linux, Android, macOS. SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MAP_POPULATE
#define MAP_POPULATE 0
#endif
#ifndef MAP_STACK
#define MAP_STACK 0
#endif
NXPLAT_FN size_t nxplat_page_size(void) {
    static size_t ps;
    if (!ps) { long v = sysconf(_SC_PAGESIZE); ps = v > 0 ? (size_t)v : 4096; }
    return ps;
}
NXPLAT_FN size_t nxplat_vm_granularity(void) { return nxplat_page_size(); }
NXPLAT_FN int nxplat__prot(int prot) {
    return (prot & 1 ? PROT_READ : 0) | (prot & 2 ? PROT_WRITE : 0) | (prot & 4 ? PROT_EXEC : 0);
}
NXPLAT_FN int nxplat__mflags(unsigned flags) {
    return (flags & NXPLAT_VM_FIXED ? MAP_FIXED : 0) | (flags & NXPLAT_VM_NOREPLACE ? MAP_FIXED_NOREPLACE : 0) |
           (flags & NXPLAT_VM_NORESERVE ? MAP_NORESERVE : 0) | (flags & NXPLAT_VM_POPULATE ? MAP_POPULATE : 0) | (flags & NXPLAT_VM_STACK ? MAP_STACK : 0);
}
NXPLAT_FN void *nxplat_vm_reserve(void *at, size_t size, int prot, unsigned flags) {
    void *p = mmap(at, size, nxplat__prot(prot), MAP_PRIVATE | MAP_ANONYMOUS | nxplat__mflags(flags), -1, 0);
    if (p == MAP_FAILED) return NULL;
    if ((flags & NXPLAT_VM_NOREPLACE) && p != at) { munmap(p, size); errno = EEXIST; return NULL; }  // (kernels before 4.17: a hint)
    return p;
}
NXPLAT_FN int nxplat_vm_release(void *p, size_t size) { return munmap(p, size); }
NXPLAT_FN void *nxplat_aligned_alloc(size_t align, size_t n) { return aligned_alloc(align, (n + align - 1) & ~(align - 1)); }
NXPLAT_FN void nxplat_aligned_free(void *p) { free(p); }
NXPLAT_FN int nxplat_vm_commit(void *p, size_t size, int prot) { return mprotect(p, size, nxplat__prot(prot)); }
NXPLAT_FN int nxplat_vm_decommit(void *p, size_t size) { return madvise(p, size, MADV_DONTNEED); }
NXPLAT_FN int nxplat_vm_protect(void *p, size_t size, int prot) { return mprotect(p, size, nxplat__prot(prot)); }
NXPLAT_FN int nxplat_vm_advise(void *p, size_t size, int adv) {
    int a;
    switch (adv) {
    case NXPLAT_ADV_DONTNEED: a = MADV_DONTNEED; break;
    case NXPLAT_ADV_WILLNEED: a = MADV_WILLNEED; break;
#if defined(MADV_HUGEPAGE)
    case NXPLAT_ADV_HUGEPAGE: a = MADV_HUGEPAGE; break;
    case NXPLAT_ADV_NOHUGEPAGE: a = MADV_NOHUGEPAGE; break;
#endif
#if defined(MADV_FREE)
    case NXPLAT_ADV_FREE: a = MADV_FREE; break;
#endif
    default: return NXPLAT_ENOTSUP;
    }
    return madvise(p, size, a);
}
NXPLAT_FN void *nxplat_vm_remap(void *old, size_t old_size, size_t new_size, void *at) {
#if NXPLAT_LINUX || NXPLAT_ANDROID
    void *p = at ? mremap(old, old_size, new_size, MREMAP_MAYMOVE | MREMAP_FIXED, at) : mremap(old, old_size, new_size, MREMAP_MAYMOVE);
    return p == MAP_FAILED ? NULL : p;
#else
    (void)old, (void)old_size, (void)new_size, (void)at;
    errno = ENOTSUP;
    return NULL;
#endif
}
NXPLAT_FN NxplatShm nxplat_shm_create(const char *name, uint64_t size) {
#if NXPLAT_LINUX || NXPLAT_ANDROID
    int fd = memfd_create(name ? name : "nxplat", MFD_CLOEXEC);
#else
    (void)name;
    char tmpl[] = "/tmp/nxplat-shm-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd >= 0) unlink(tmpl);
#endif
    if (fd < 0) return NXPLAT_SHM_NONE;
    if (size && ftruncate(fd, (off_t)size) != 0) { close(fd); return NXPLAT_SHM_NONE; }
    return fd;
}
NXPLAT_FN int nxplat_shm_resize(NxplatShm s, uint64_t size) { return ftruncate(s, (off_t)size); }
NXPLAT_FN void *nxplat_shm_map(NxplatShm s, void *at, size_t size, uint64_t offset, int prot, unsigned flags) {
    void *p = mmap(at, size, nxplat__prot(prot), (flags & NXPLAT_VM_PRIVATE ? MAP_PRIVATE : MAP_SHARED) | nxplat__mflags(flags), s,
                   (off_t)offset);
    if (p == MAP_FAILED) return NULL;
    if ((flags & NXPLAT_VM_NOREPLACE) && p != at) { munmap(p, size); errno = EEXIST; return NULL; }
    return p;
}
NXPLAT_FN int nxplat_shm_unmap(void *p, size_t size) { return munmap(p, size); }
NXPLAT_FN void nxplat_shm_close(NxplatShm s) { if (s >= 0) close(s); }
