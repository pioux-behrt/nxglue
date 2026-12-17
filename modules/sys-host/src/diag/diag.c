// src/diag/diag.c: the host table, the profile values, and the nn::diag / sead reports (include/syshost_diag.h,
// CONTRACTS 4.19). Until 11-22 every port kept this as runtime/hle/diag.c (a port copy added the caller chain).
// The SDK checks its arguments and state and stops the game with a message (condition, function, source file and
// line, a printf-style text) that went nowhere: print it, then the binder stops the game. SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "diag_internal.h"
#include "internal.h"   // (src/front: syshost__profile_prefix, syshost__profile_get)
#include "../front/nxglue_debug.h"

SyshostDiagHost syshost__diag_h;

void syshost_diag_init(const SyshostDiagHost *host) {
    SyshostDiagHost t;
    memset(&t, 0, sizeof t);
    if (host && host->size >= sizeof(uint32_t)) memcpy(&t, host, host->size < sizeof t ? host->size : sizeof t);
    t.size = sizeof t;
    syshost__diag_h = t;
    syshost__heaps_reload();
}
void syshost_diag__test_reload(void) {
    syshost__profile_test_reload();
    syshost__heaps_reload();
}

void syshost__diag_log(const char *fmt, ...) {
    char line[1536];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (syshost__diag_h.log) syshost__diag_h.log(syshost__diag_h.ctx, line);
    else fputs(line, stderr);
}

static const char *from_defaults(const char *list, const char *x, char *val, size_t cap) {
    size_t n = strlen(x);
    for (const char *p = list; p && *p;) {
        const char *end = strchr(p, ';');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > n && !strncmp(p, x, n) && p[n] == '=') {
            snprintf(val, cap, "%.*s", (int)(len - n - 1), p + n + 1);
            return val;
        }
        p = end ? end + 1 : NULL;
    }
    return NULL;
}

// Order (owner 11-18 #52 env > player > profile > default; owner 11-20 the port's own name wins): the port's lookup
// (<PREFIX>_<X>: its environment and ini), the environment SYSHOST_<X>, <profile [port] prefix>_<X>, the profile's
// [hos] <X>, the port's typed defaults (SyshostDiagHost.stdalloc_cap_mb), the port's compiled defaults string.
const char *syshost__diag_setting(const char *x) {
    const char *v;
    if (syshost__diag_h.setting && (v = syshost__diag_h.setting(syshost__diag_h.ctx, x)) && *v) return v;
    if (nxglue_debug_is_key(x)) return nxglue_debug_key(x);   // (developer lists: never a port or profile value)
    char name[128];
    snprintf(name, sizeof name, "SYSHOST_%s", x);
    if ((v = getenv(name)) && *v) return v;
    const char *pfx = syshost__profile_prefix();
    if (pfx) {
        snprintf(name, sizeof name, "%s_%s", pfx, x);
        if ((v = getenv(name)) && *v) return v;
    }
    if ((v = syshost__profile_get(x)) && *v) return v;
    static _Thread_local char val[96];
    if (!strcmp(x, "STDALLOC_CAP_MB") && syshost__diag_h.stdalloc_cap_mb) {
        snprintf(val, sizeof val, "%u", (unsigned)syshost__diag_h.stdalloc_cap_mb);
        return val;
    }
    return from_defaults(syshost__diag_h.defaults, x, val, sizeof val);
}

// ---- the reports
static const char *gstr(uint64_t a) {
    const char *s = (const char *)syshost__diag_g2h(a, 1);
    return s ? s : "(null)";
}
static uint64_t ld64(uint64_t a) {
    const uint64_t *p = (const uint64_t *)syshost__diag_g2h(a, 8);
    return p ? *p : 0;
}

// printf of a guest format string whose arguments start at integer register `reg` (then the stack, per AAPCS64)
static void format_guest(const SyshostDiagCall *c, const char *fmt, int reg, char *out, size_t n) {
    int stack = 0;
    size_t o = 0;
#define NEXT() (reg < 8 ? c->x[reg++] : ld64(c->sp + 8u * (uint64_t)stack++))
    for (const char *p = fmt; *p && o + 1 < n; p++) {
        if (*p != '%') { out[o++] = *p; continue; }
        char spec[16] = "%";
        int k = 1;
        while (p[1] && strchr("-+ #0123456789.lhzjt", p[1]) && k < 12) spec[k++] = *++p;
        char conv = *++p;
        if (!conv) break;
        int w;
        if (conv == '%') { out[o++] = '%'; continue; }
        if (conv == 's') { spec[k++] = 's'; w = snprintf(out + o, n - o, spec, gstr(NEXT())); }
        else if (strchr("dioxXuc", conv)) {  // (as 64-bit: the l / h modifiers say how much of it was meant)
            k = 1;
            while (spec[k] && !strchr("lhzjt", spec[k])) k++;
            spec[k++] = 'l', spec[k++] = 'l', spec[k++] = conv, spec[k] = 0;
            w = snprintf(out + o, n - o, spec, (long long)NEXT());
        } else if (conv == 'p') w = snprintf(out + o, n - o, "0x%llx", (unsigned long long)NEXT());
        else w = snprintf(out + o, n - o, "%%%c", conv);  // (floats: not decoded)
        if (w < 0) break;
        o += (size_t)w < n - o ? (size_t)w : n - o - 1;
    }
#undef NEXT
    out[o] = 0;
}

// the caller: lr, then the frame-pointer chain (an abort with empty strings says nothing else; from a port copy)
static void caller_chain(const SyshostDiagCall *c) {
    char line[512];
    size_t o = (size_t)snprintf(line, sizeof line, "[diag]   lr %llx", (unsigned long long)c->x[30]);
    uint64_t fp = c->x[29];
    for (int i = 0; i < 12 && fp && !(fp & 7) && o + 24 < sizeof line; i++) {
        const uint64_t *f = (const uint64_t *)syshost__diag_g2h(fp, 16);
        if (!f) break;
        o += (size_t)snprintf(line + o, sizeof line - o, " <- %llx", (unsigned long long)f[1]);
        if (f[0] <= fp) break;
        fp = f[0];
    }
    syshost__diag_log("%s\n", line);
}

static int report(const SyshostDiagCall *c, const char *what, uint64_t cond, uint64_t fn, uint64_t file, int line,
                  uint64_t result, uint64_t fmt, int first_arg, char *why, size_t why_size) {
    char text[1024] = "";
    if (fmt) format_guest(c, gstr(fmt), first_arg, text, sizeof text);
    syshost__diag_log("\n[diag] %s: %s\n", what, cond ? gstr(cond) : "");
    if (fn) syshost__diag_log("[diag]   in %s\n", gstr(fn));
    if (file) syshost__diag_log("[diag]   at %s:%d\n", gstr(file), line);
    const uint32_t *rp = result ? (const uint32_t *)syshost__diag_g2h(result, 4) : NULL;
    if (rp) syshost__diag_log("[diag]   result %#x (module %u, description %u)\n", *rp, *rp & 0x1ff, (*rp >> 9) & 0x1fff);
    caller_chain(c);
    if (text[0]) syshost__diag_log("[diag]   %s\n", text);
    if (why && why_size) snprintf(why, why_size, "SDK %s (see [diag] lines)", what);
    return 1;
}

// A sead::Heap and its parents (sead's heap layout; offsets as the ExpHeap::tryAlloc of the first port that met it
// uses them): the name (SafeString +0x20: its text at +0x28), start +0x38, size +0x40, parent +0x48.
static void dump_heap_chain(const char *why, uint64_t h) {
    const SyshostDiagHost *H = &syshost__diag_h;
    for (int i = 0; i < 8 && h && !(h & 7) && syshost__diag_g2h(h, 0xe0); i++) {
        uint64_t vt = ld64(h);
        if (!H->main_hi || vt < H->main_lo || vt >= H->main_hi) break;  // (a vtable in main: else not a heap)
        const uint16_t *fl = (const uint16_t *)syshost__diag_g2h(h + 0xd8, 2);
        syshost__diag_log("[diag]   %s heap %llx \"%s\" start %llx size %#llx flags %#x\n", i ? "  parent" : why,
                          (unsigned long long)h, gstr(ld64(h + 0x28)), (unsigned long long)ld64(h + 0x38),
                          (unsigned long long)ld64(h + 0x40), fl ? *fl : 0);  // (bit 0: the heap locks its CriticalSection at +0x98)
        h = ld64(h + 0x48);
    }
}
// The ExpHeap's own view of itself (its functions, called on this thread): full, or its block lists broken?
static void dump_exp_heap(const SyshostDiagCall *c, uint64_t h) {
    const SyshostDiagHost *H = &syshost__diag_h;
    if (!H->guest_sym || !H->guest_call) return;
    static const char *const fns[] = {"_ZNK4sead7ExpHeap11getFreeSizeEv", "_ZNK4sead7ExpHeap21getMaxAllocatableSizeEi",
                                      "_ZNK4sead7ExpHeap16tryCheckFreeListEv", "_ZNK4sead7ExpHeap15tryCheckUseListEv"};
    uint64_t r[4] = {0};
    for (int i = 0; i < 4; i++) {
        uint64_t f = H->guest_sym(H->ctx, fns[i]);
        if (!f) return;
        uint64_t a[2] = {h, 8};
        r[i] = H->guest_call(H->ctx, c->cpu, f, a, 2);
    }
    syshost__diag_log("[diag]   ExpHeap free %#llx, largest block %#llx, free list %s, use list %s\n", (unsigned long long)r[0],
                      (unsigned long long)r[1], r[2] & 1 ? "ok" : "BROKEN", r[3] & 1 ? "ok" : "BROKEN");
}

int syshost_diag_entry(uint32_t entry, const SyshostDiagCall *c, char *why, size_t n) {
    if (why && n) why[0] = 0;
    if (!c || !c->x) return 0;
    const uint64_t *x = c->x;
    switch (entry) {
    // OnAssertionFailure(AssertionType, condition, function, file, line[, format, ...])
    case SYSHOST_DIAG_ASSERT_FMT: return report(c, "assertion failed", x[1], x[2], x[3], (int)x[4], 0, x[5], 6, why, n);
    case SYSHOST_DIAG_ASSERT: return report(c, "assertion failed", x[1], x[2], x[3], (int)x[4], 0, 0, 0, why, n);
    // AbortImpl(condition, function, file, line[, const Result *][, const UserExceptionInfo *][, format, ...])
    case SYSHOST_DIAG_ABORT: return report(c, "abort", x[0], x[1], x[2], (int)x[3], 0, 0, 0, why, n);
    case SYSHOST_DIAG_ABORT_FMT: return report(c, "abort", x[0], x[1], x[2], (int)x[3], 0, x[4], 5, why, n);
    case SYSHOST_DIAG_ABORT_RES_FMT: return report(c, "abort", x[0], x[1], x[2], (int)x[3], x[4], x[5], 6, why, n);
    case SYSHOST_DIAG_ABORT_RES_UEI_FMT: return report(c, "abort", x[0], x[1], x[2], (int)x[3], x[4], x[6], 7, why, n);
    case SYSHOST_DIAG_VABORT:   // (va_list: not decoded)
        return report(c, "abort", x[0], x[1], x[2], (int)x[3], x[4], x[6], 8, why, n);
    // HaltWithDetail(file, line, format, ...)
    case SYSHOST_DIAG_SEAD_HALT_DETAIL: return report(c, "sead halt", 0, 0, x[0], (int)x[1], 0, x[2], 3, why, n);
    case SYSHOST_DIAG_SEAD_HALT: {   // (ExpHeap::tryAlloc's failure callback halts: it keeps the heap in x21, the size in x20)
        uint64_t heap = x[21], size = x[20];
        syshost__diag_log("\n[diag] sead halt (x20 %#llx)\n", (unsigned long long)size);
        dump_heap_chain("x21", heap);
        if (syshost__diag_g2h(heap, 8)) dump_exp_heap(c, heap);
        return report(c, "sead halt", 0, 0, 0, 0, 0, 0, 0, why, n);
    }
    case SYSHOST_DIAG_SEAD_PRINT: {   // PrintStringImpl(text, length)
        int len = (int)x[1];
        const char *s = gstr(x[0]);
        if (len < 0) len = (int)strlen(s);
        syshost__diag_log("[sead] %.*s%s", len, s, len && s[len - 1] == '\n' ? "" : "\n");
        return 0;
    }
    default: return 0;
    }
}
