// gfx-host: gfxhost_guest_reserve / gfxhost_guest_release, the library's own reservation of a region's address space
// (gfxhost_next.h, CONTRACTS §1.3 r10). Callable without an instance.
//  - POSIX (Linux, Android, Apple): mmap(PROT_NONE, MAP_NORESERVE). A wanted address is asked for with
//    MAP_FIXED_NOREPLACE where it exists, else as a hint that is checked, so an existing mapping is never replaced.
//    "Anywhere" over-reserves by 2 MB and trims to a 2 MB-aligned range.
// - Windows: not implemented in this release (GFXHOST_E_UNSUPPORTED). The plan: VirtualAlloc2 with
//    MEM_RESERVE | MEM_RESERVE_PLACEHOLDER for a section-backed region, MEM_RESERVE | MEM_WRITE_WATCH for an
//    anonymous one, recorded in os_reserved.
// os_reserved[0] is a tag (GFXHOST__RESERVE_TAG | the OS), os_reserved[1] the reserved length, so create and release
// can tell a reservation this file made from a port's.
// SPDX-License-Identifier: MIT
#include <errno.h>
#include <stdio.h>

#include "api.h"

#if !defined(_WIN32)
#  include <sys/mman.h>
#endif

#define TWO_MB (2ull << 20)

uint64_t gfxhost__reserve_tag(void) {
#if defined(_WIN32)
    return GFXHOST__RESERVE_TAG | 1u;
#elif defined(__APPLE__)
    return GFXHOST__RESERVE_TAG | 2u;
#else
    return GFXHOST__RESERVE_TAG | 3u;   // Linux, Android and other POSIX
#endif
}

static GfxhostResult check_in(const char *call, const GfxhostGuestRegion *r) {
    if (!r) return gfxhost__fail(GFXHOST_E_INVALID, call, "r is NULL");
    if (r->size < sizeof *r) return gfxhost__fail(GFXHOST_E_INVALID, call, "r->size %u too small", r->size);
    return GFXHOST_OK;
}

GfxhostResult gfxhost_guest_reserve(GfxhostGuestRegion *r, uint32_t flags) {
    static const char *call = "gfxhost_guest_reserve";
    (void)flags;   // none yet: unknown bits are ignored (CONTRACTS §0)
    GfxhostResult c = check_in(call, r);
    if (c != GFXHOST_OK) return c;
    uint64_t len = r->reserved_len;
    if (len == 0 || len % TWO_MB) return gfxhost__fail(GFXHOST_E_INVALID, call, "reserved_len %llu is not a nonzero multiple of 2 MB", (unsigned long long)len);
    uintptr_t want = (uintptr_t)r->host_base;
    if (want % TWO_MB) return gfxhost__fail(GFXHOST_E_INVALID, call, "host_base %p is not 2 MB-aligned", r->host_base);
    if ((uint64_t)SIZE_MAX - TWO_MB < len) return gfxhost__fail(GFXHOST_E_INVALID, call, "reserved_len %llu too large", (unsigned long long)len);
#if defined(_WIN32)
    return gfxhost__fail(GFXHOST_E_UNSUPPORTED, call, "not implemented on Windows in this release");
#else
    void *base;
    if (want) {
        int fl = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
#  ifdef MAP_FIXED_NOREPLACE
        fl |= MAP_FIXED_NOREPLACE;
#  endif
        void *p = mmap((void *)want, (size_t)len, PROT_NONE, fl, -1, 0);
        if (p == MAP_FAILED)
            return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "%p + 0x%llx: %s", (void *)want, (unsigned long long)len, strerror(errno));
        if ((uintptr_t)p != want) {   // a kernel without MAP_FIXED_NOREPLACE took it as a hint: the range is in use
            munmap(p, (size_t)len);
            return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "%p + 0x%llx: the range is in use", (void *)want, (unsigned long long)len);
        }
        base = p;
    } else {
        size_t over = (size_t)(len + TWO_MB);
        uint8_t *p = mmap(NULL, over, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED)
            return gfxhost__fail(GFXHOST_E_NO_MEMORY, call, "0x%llx bytes anywhere: %s", (unsigned long long)len, strerror(errno));
        uintptr_t a = ((uintptr_t)p + (uintptr_t)(TWO_MB - 1)) & ~(uintptr_t)(TWO_MB - 1);
        size_t head = (size_t)(a - (uintptr_t)p), tail = over - head - (size_t)len;
        if (head) munmap(p, head);
        if (tail) munmap((uint8_t *)a + len, tail);
        base = (void *)a;
    }
    r->host_base = base;
    r->reserve_kind = GFXHOST_RESERVE_LIBRARY;
    r->os_reserved[0] = gfxhost__reserve_tag();
    r->os_reserved[1] = len;
    gfxhost__clear_error();
    return GFXHOST_OK;
#endif
}

GfxhostResult gfxhost_guest_release(GfxhostGuestRegion *r) {
    static const char *call = "gfxhost_guest_release";
    GfxhostResult c = check_in(call, r);
    if (c != GFXHOST_OK) return c;
    if (r->reserve_kind != GFXHOST_RESERVE_LIBRARY || r->os_reserved[0] != gfxhost__reserve_tag() || !r->host_base ||
        r->os_reserved[1] == 0)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "not a reservation gfxhost_guest_reserve made");
#if !defined(_WIN32)
    if (munmap(r->host_base, (size_t)r->os_reserved[1]) != 0)
        return gfxhost__fail(GFXHOST_E_INVALID, call, "munmap %p: %s", r->host_base, strerror(errno));
#endif
    r->host_base = NULL;
    r->reserve_kind = GFXHOST_RESERVE_PORT;
    r->os_reserved[0] = r->os_reserved[1] = 0;
    gfxhost__clear_error();
    return GFXHOST_OK;
}
