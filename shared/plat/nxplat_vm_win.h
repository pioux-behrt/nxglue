// shared/plat/nxplat_vm_win.h: nxplat_vm.h on Windows (was sys-host plat/windows.c). SPDX-License-Identifier: MIT
// A reserve with NORESERVE stays reserved (no commit charge); sys-host's vectored handler commits on first touch.
#pragma once
#include <windows.h>
#include <errno.h>
#include <malloc.h>
NXPLAT_FN size_t nxplat_page_size(void) {
    static size_t ps;
    if (!ps) { SYSTEM_INFO si; GetSystemInfo(&si); ps = si.dwPageSize ? si.dwPageSize : 4096; }
    return ps;
}
NXPLAT_FN size_t nxplat_vm_granularity(void) {
    static size_t g;
    if (!g) { SYSTEM_INFO si; GetSystemInfo(&si); g = si.dwAllocationGranularity ? si.dwAllocationGranularity : 65536; }
    return g;
}
NXPLAT_FN DWORD nxplat__prot(int prot) {
    switch (prot) {
    case NXPLAT_PROT_NONE: return PAGE_NOACCESS;
    case NXPLAT_PROT_R: return PAGE_READONLY;
    case NXPLAT_PROT_RX: return PAGE_EXECUTE_READ;
    case NXPLAT_PROT_RWX: return PAGE_EXECUTE_READWRITE;
    default: return PAGE_READWRITE;
    }
}
NXPLAT_FN void *nxplat_vm_reserve(void *at, size_t size, int prot, unsigned flags) {
    DWORD type = (flags & NXPLAT_VM_NORESERVE) ? MEM_RESERVE : MEM_RESERVE | MEM_COMMIT;
    if (flags & NXPLAT_VM_WRITE_WATCH) type |= MEM_WRITE_WATCH;
    void *p = VirtualAlloc(at, size, type, (flags & NXPLAT_VM_NORESERVE) ? PAGE_READWRITE : nxplat__prot(prot));
    if (p && at && (flags & (NXPLAT_VM_FIXED | NXPLAT_VM_NOREPLACE)) && p != at) { VirtualFree(p, 0, MEM_RELEASE); p = NULL; }
    if (!p) errno = ENOMEM;
    return p;
}
NXPLAT_FN int nxplat_vm_release(void *p, size_t size) { (void)size; return VirtualFree(p, 0, MEM_RELEASE) ? 0 : -1; }
NXPLAT_FN void *nxplat_aligned_alloc(size_t align, size_t n) { return _aligned_malloc(n, align); }  // (UCRT has no aligned_alloc)
NXPLAT_FN void nxplat_aligned_free(void *p) { _aligned_free(p); }
NXPLAT_FN int nxplat_vm_commit(void *p, size_t size, int prot) { return VirtualAlloc(p, size, MEM_COMMIT, nxplat__prot(prot)) ? 0 : -1; }
NXPLAT_FN int nxplat_vm_decommit(void *p, size_t size) { return VirtualFree(p, size, MEM_DECOMMIT) ? 0 : -1; }
NXPLAT_FN int nxplat_vm_protect(void *p, size_t size, int prot) {
    DWORD old;
    return VirtualProtect(p, size, nxplat__prot(prot), &old) ? 0 : -1;
}
NXPLAT_FN int nxplat_vm_advise(void *p, size_t size, int adv) {
    if (adv == NXPLAT_ADV_DONTNEED || adv == NXPLAT_ADV_FREE) return VirtualAlloc(p, size, MEM_RESET, PAGE_NOACCESS) ? 0 : -1;
    return NXPLAT_ENOTSUP;
}
NXPLAT_FN void *nxplat_vm_remap(void *old, size_t old_size, size_t new_size, void *at) {
    (void)old, (void)old_size, (void)new_size, (void)at;
    errno = ENOSYS;
    return NULL;
}
NXPLAT_FN NxplatShm nxplat_shm_create(const char *name, uint64_t size) {
    (void)name;  // (anonymous: a name would make it visible to other processes)
    return CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, (DWORD)(size >> 32), (DWORD)size, NULL);
}
NXPLAT_FN int nxplat_shm_resize(NxplatShm s, uint64_t size) { (void)s, (void)size; return NXPLAT_ENOTSUP; }
NXPLAT_FN void *nxplat_shm_map(NxplatShm s, void *at, size_t size, uint64_t offset, int prot, unsigned flags) {
    DWORD acc = (flags & NXPLAT_VM_PRIVATE) ? FILE_MAP_COPY : (prot & 2) ? FILE_MAP_WRITE : FILE_MAP_READ;
    if (prot & 4) acc |= FILE_MAP_EXECUTE;
    void *p = MapViewOfFileEx(s, acc, (DWORD)(offset >> 32), (DWORD)offset, size, at);
    if (p && at && p != at) { UnmapViewOfFile(p); p = NULL; }
    return p;
}
NXPLAT_FN int nxplat_shm_unmap(void *p, size_t size) { (void)size; return UnmapViewOfFile(p) ? 0 : -1; }
NXPLAT_FN void nxplat_shm_close(NxplatShm s) { if (s) CloseHandle(s); }
