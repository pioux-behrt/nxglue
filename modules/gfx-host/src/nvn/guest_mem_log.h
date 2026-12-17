// Opt-in log of GPU-visible guest memory outside the heap region (guest_mem_log.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { GML_POOL, GML_VERTEX, GML_INDEX, GML_UNIFORM, GML_STORAGE, GML_UBO_POINTER, GML_KINDS };
extern int gfxhost__gml_state;
bool gfxhost__gml_decide(void);
static inline bool gfxhost__gml(void) {
    int s = __atomic_load_n(&gfxhost__gml_state, __ATOMIC_ACQUIRE);
    return __builtin_expect(s, 0) == 1 || (s < 0 && gfxhost__gml_decide());
}
void gfxhost__gml_pool(uint64_t base, uint64_t size, uint32_t flags);
void gfxhost__gml_range(int kind, uint64_t addr, uint64_t size);
void gfxhost__gml_ranges(int kind, const void *ranges, uint64_t count);
void gfxhost__gml_scan(const void *data, uint64_t bytes);
