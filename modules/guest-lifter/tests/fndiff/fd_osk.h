// tests/fndiff/fd_osk.h: the os family's guest thread, sync-object generators and model kernel (fndiff.h includes it).
// SPDX-License-Identifier: MIT
//
// nn::os rows (sys-host src/sdk/os.c) and the SDK's own code both run over the kernel's sync SVCs. Here every arm runs
// them over ONE model kernel, drawn from its own per-case PRNG (fd_k.rng), so equal SVC sequences get equal results:
//   - the lifted and native arms: harness.c rt_svc -> fdk_svc (registers as the Horizon SVC ABI passes them);
//   - the row arm: fd_row.c's SyshostSync callbacks -> the fdk_* calls below.
// The model only does what the kernel's answer implies for the caller's memory (public SVC semantics): ArbitrateLock
// granted = the lock word holds the caller's tag; WaitProcessWideKeyAtomic woken = the lock is the caller's again;
// WaitForAddress / SignalToAddress compare and modify as their types say. A wait that the model decides never ends
// returns FDK_BLOCK: the arm stops the case with outcome "blk" (a real thread would sleep there), so a blocking
// path is compared up to the block and never spins. A wait gets at most FDK_WAITS answers per case, then blocks.
// Kinds (spec args=, after fndiff.h's): thr (no register: plants the calling guest thread: TLS + 0x1F8 -> a
// ThreadType whose +0x1B0 handle is fd_k.self; a second thread holds fd_k.other), ics icv mtx cvt srm lev bar
// (a pointer to one object of that type, mostly in valid states, sometimes not), toh (a TimeoutHelper: u64 deadline
// tick), tspan (TimeSpan ns), ecm (EventClearMode), opkt:N (codec: an N-byte Opus packet with its 8-byte header).
#pragma once
#define FD_TLS (FD_BUF + 0x400ull)   // TPIDRRO_EL0 in every arm (harness.c setup: tpidrro = DT_BUF + 0x400)
#define FDK_W 0x40000000u
#define FDK_BLOCK (-1)
#define FDK_WAITS 6
#define FDK_TIMEOUT 0xEA01u
#define FDK_INVALID_STATE 0xFA01u
static struct { int on, waits; uint64_t rng, ticks, thr, othr; uint32_t self, other; } fd_k;

static uint64_t fdk_rnd(void) {   // splitmix64 on its own stream: the kernel's choices never shift the case's inputs
    uint64_t z = (fd_k.rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
static void fdk_st32(uint64_t a, uint32_t v) { memcpy((void *)(uintptr_t)a, &v, 4); }
static uint32_t fdk_ld32(uint64_t a) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
static int fdk_ok(uint64_t a) { return a >= FD_BUF && a + 4 <= FD_HEAP_END; }   // (a wild address: the kernel's InvalidAddress)
#define FDK_BAD_ADDR 0xCC01u
static uint64_t fdk_ticks(void) { return fd_k.ticks += 1000; }   // = harness rt_ticks: 1000 per read
// a wait's end: 0 woken, FDK_TIMEOUT, or FDK_BLOCK (never ends). timeout_ns < 0 = no timeout, 0 = poll.
static int fdk_wait_end(int64_t timeout_ns) {
    if (timeout_ns == 0) return (int)FDK_TIMEOUT;
    if (++fd_k.waits > FDK_WAITS) return timeout_ns < 0 ? FDK_BLOCK : (int)FDK_TIMEOUT;
    uint64_t d = fdk_rnd() % 4;
    if (d < 2) return 0;
    if (timeout_ns > 0) return (int)FDK_TIMEOUT;
    return d == 2 ? 0 : FDK_BLOCK;
}
static int fdk_arb_lock(uint64_t addr, uint32_t owner, uint32_t tag) {
    (void)owner;
    if (!fdk_ok(addr)) return (int)FDK_BAD_ADDR;
    if (++fd_k.waits > FDK_WAITS || fdk_rnd() % 4 == 3) return FDK_BLOCK;
    fdk_st32(addr, tag | (fdk_rnd() % 2 ? FDK_W : 0));   // granted: the lock is the caller's (more waiters or not)
    return 0;
}
static int fdk_arb_unlock(uint64_t addr) {
    if (!fdk_ok(addr)) return (int)FDK_BAD_ADDR;
    uint64_t d = fdk_rnd() % 3;   // handed to the other thread (with or without more waiters), or freed
    fdk_st32(addr, d == 0 ? 0 : fd_k.other | (d == 2 ? FDK_W : 0));
    return 0;
}
static int fdk_wait_key(uint64_t ics, uint64_t key, uint32_t tag, int64_t timeout_ns) {
    if (!fdk_ok(ics) || !fdk_ok(key)) return (int)FDK_BAD_ADDR;
    int r = fdk_wait_end(timeout_ns);
    if (r == FDK_BLOCK) return r;
    fdk_st32(key, (uint32_t)(fdk_rnd() % 2));          // other waiters left on the key or not
    fdk_st32(ics, tag | (fdk_rnd() % 2 ? FDK_W : 0));  // the lock is re-taken for the caller either way
    return r;
}
static int fdk_signal_key(uint64_t key, int32_t count) {
    (void)count;
    if (fdk_ok(key)) fdk_st32(key, (uint32_t)(fdk_rnd() % 2));
    return 0;
}
static int fdk_wait_addr(uint64_t addr, uint32_t type, int32_t value, int64_t timeout_ns) {
    if (!fdk_ok(addr)) return (int)FDK_BAD_ADDR;
    int32_t cur = (int32_t)fdk_ld32(addr);
    int cond = type == 2 ? cur == value : type <= 1 ? cur < value : -1;
    if (cond < 0) return 0xF001;   // (an unknown type: InvalidEnumValue)
    if (!cond) return (int)FDK_INVALID_STATE;
    if (type == 1) fdk_st32(addr, (uint32_t)(cur - 1));
    return fdk_wait_end(timeout_ns);
}
static int fdk_signal_addr(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    (void)count;
    if (!fdk_ok(addr)) return (int)FDK_BAD_ADDR;
    if (type == 0) return 0;
    if (type > 2) return 0xF001;
    if ((int32_t)fdk_ld32(addr) != value) return (int)FDK_INVALID_STATE;
    fdk_st32(addr, (uint32_t)(value + 1));   // (no thread waits on the address in the model)
    return 0;
}
static int fdk_wait_sync(int32_t n, int64_t timeout_ns, int32_t *index) {
    int r = fdk_wait_end(timeout_ns);
    *index = r == 0 && n > 0 ? (int32_t)(fdk_rnd() % (uint64_t)n) : -1;
    return r;
}
// The harness side: SVC <imm> with the argument registers x[0..7]; results in x0 (x1). Returns FDK_BLOCK, -2 for a
// Break (the SDK's abort), else 0. Unmodelled SVCs answer 0.
static int fdk_svc(uint32_t imm, uint64_t *x) {
    int r = 0;
    int32_t idx = 0;
    switch (imm) {
    case 0x0B: return 0;   // SleepThread
    case 0x18: r = fdk_wait_sync((int32_t)x[2], (int64_t)x[3], &idx); x[1] = (uint64_t)(int64_t)idx; break;
    case 0x1A: r = fdk_arb_lock(x[1], (uint32_t)x[0], (uint32_t)x[2]); break;
    case 0x1B: r = fdk_arb_unlock(x[0]); break;
    case 0x1C: r = fdk_wait_key(x[0], x[1], (uint32_t)x[2], (int64_t)x[3]); break;
    case 0x1D: r = fdk_signal_key(x[0], (int32_t)x[1]); break;
    case 0x1E: x[0] = fdk_ticks(); return 0;   // GetSystemTick
    case 0x26: return -2;                       // Break
    case 0x34: r = fdk_wait_addr(x[0], (uint32_t)x[1], (int32_t)x[2], (int64_t)x[3]); break;
    case 0x35: r = fdk_signal_addr(x[0], (uint32_t)x[1], (int32_t)x[2], (int32_t)x[3]); break;
    default: r = 0; break;
    }
    if (r == FDK_BLOCK) return FDK_BLOCK;
    x[0] = (uint32_t)r;
    return 0;
}

// ---- generators
static uint64_t fdk_thread(uint32_t handle) {   // a ThreadType of 0x1C0 bytes with its kernel handle at +0x1B0
    uint64_t t = fd_alloc(0x1C0) & ~7ull;
    fdk_st32(t + 0x1B0, handle);
    return t;
}
static uint32_t fdk_lockword(void) {   // an ICS word: free, ours, the other thread's, with or without waiters, junk
    uint64_t q = fd_rnd() % 16;
    return q < 5 ? 0 : q < 8 ? fd_k.self : q < 10 ? fd_k.self | FDK_W : q < 12 ? fd_k.other : q < 14 ? fd_k.other | FDK_W : (uint32_t)fd_rnd();
}
static uint64_t fdk_obj(uint64_t n) { return fd_alloc(n) & ~7ull; }   // sync objects are aligned (the SDK's atomics)
static int fd_osk_gen(const char *k, int n1, uint64_t *val, int *noreg) {
    uint64_t p;
    if (!strcmp(k, "thr")) {
        fd_k.on = 1, *noreg = 1;
        fd_k.self = 0x8000u | (uint32_t)(fd_rnd() % 0x7000) << 1, fd_k.other = fd_k.self + 2;
        fd_k.thr = fdk_thread(fd_k.self), fd_k.othr = fdk_thread(fd_k.other);
        memcpy((void *)(uintptr_t)(FD_TLS + 0x1F8), &fd_k.thr, 8);
        return 1;
    }
    if (!strcmp(k, "ics")) { p = fdk_obj(8); fdk_st32(p, fdk_lockword()); *val = p; return 1; }
    if (!strcmp(k, "icv")) { p = fdk_obj(8); fdk_st32(p, fd_rnd() % 4 ? (uint32_t)(fd_rnd() % 2) : (uint32_t)fd_rnd()); *val = p; return 1; }
    if (!strcmp(k, "mtx")) {   // MutexType: u8 state +0, u8 recursive +1, i32 level +4, i32 nest +8, owner +0x10, ICS +0x18
        p = fdk_obj(0x20);
        uint8_t *m = (uint8_t *)(uintptr_t)p;
        uint64_t own = fd_rnd() % 3, q = fd_rnd() % 10;
        m[0] = q < 8 ? 1 : (uint8_t)(fd_rnd() % 3);
        m[1] = (uint8_t)(fd_rnd() % 2);
        int32_t lvl = fd_rnd() % 4 ? 0 : (int32_t)(fd_rnd() % 64), nest = own == 1 ? 1 + (int32_t)(fd_rnd() % 3) : 0;
        if (fd_rnd() % 8 == 0) nest = (int32_t)fd_rnd();
        memcpy(m + 4, &lvl, 4), memcpy(m + 8, &nest, 4);
        uint64_t o = own == 0 ? 0 : own == 1 ? fd_k.thr : fd_k.othr;
        memcpy(m + 0x10, &o, 8);
        uint32_t w = own == 0 ? 0 : own == 1 ? fd_k.self : fd_k.other;
        if (own && fd_rnd() % 2) w |= FDK_W;
        if (fd_rnd() % 8 == 0) w = fdk_lockword();
        fdk_st32(p + 0x18, w);
        *val = p;
        return 1;
    }
    if (!strcmp(k, "cvt")) {   // ConditionVariableType: u8 state +0, ICV +4
        p = fdk_obj(8);
        ((uint8_t *)(uintptr_t)p)[0] = fd_rnd() % 8 ? 1 : (uint8_t)(fd_rnd() % 3);
        fdk_st32(p + 4, (uint32_t)(fd_rnd() % 2));
        *val = p;
        return 1;
    }
    if (!strcmp(k, "srm")) {   // SdkRecursiveMutexType: ICS +0, u32 count +4
        p = fdk_obj(8);
        uint32_t w = fdk_lockword(), c = (w & ~FDK_W) == fd_k.self ? 1 + (uint32_t)(fd_rnd() % 3) : 0;
        if (fd_rnd() % 8 == 0) c = (uint32_t)fd_rnd();
        fdk_st32(p, w), fdk_st32(p + 4, c);
        *val = p;
        return 1;
    }
    if (!strcmp(k, "lev")) {   // LightEventType: u32 state +0, u8 auto-clear +4, u8 state +5, u32 +8
        p = fdk_obj(0x10);
        uint8_t *e = (uint8_t *)(uintptr_t)p;
        fdk_st32(p, fd_rnd() % 8 ? (uint32_t)(fd_rnd() % 3) : (uint32_t)fd_rnd());
        e[4] = (uint8_t)(fd_rnd() % 2), e[5] = fd_rnd() % 8 ? 1 : (uint8_t)(fd_rnd() % 3);
        fdk_st32(p + 8, fd_rnd() % 2 ? 0 : (uint32_t)fd_rnd());
        *val = p;
        return 1;
    }
    if (!strcmp(k, "bar")) {   // BarrierType: u16 total +0, u16 arrived +2, u64 generation +4, ICS +0xC, ICV +0x10
        p = fdk_obj(0x18);
        uint8_t *b = (uint8_t *)(uintptr_t)p;
        uint16_t tot = (uint16_t)(fd_rnd() % 8 ? 1 + fd_rnd() % 4 : fd_rnd()), arr = (uint16_t)(tot ? fd_rnd() % tot : 0);
        uint64_t gen = fd_rnd() % 2 ? fd_rnd() % 4 : fd_rnd();
        memcpy(b, &tot, 2), memcpy(b + 2, &arr, 2), memcpy(b + 4, &gen, 8);
        fdk_st32(p + 0xC, fd_rnd() % 4 ? 0 : fdk_lockword()), fdk_st32(p + 0x10, (uint32_t)(fd_rnd() % 2));
        *val = p;
        return 1;
    }
    if (!strcmp(k, "toh")) {   // TimeoutHelper: u64 deadline tick (0 = no time left); the model's ticks start at 0
        p = fdk_obj(8);
        static const uint64_t e[] = {0, 1, 1000, 2500, 5000, 100000, 0x7fffffffffffffffull};
        uint64_t d = fd_rnd() % 4 ? fd_pick(e, sizeof e / 8) : fd_rnd();
        memcpy((void *)(uintptr_t)p, &d, 8);
        *val = p;
        return 1;
    }
    if (!strcmp(k, "tspan")) {
        static const uint64_t e[] = {0, ~0ull, 1, 52, 53, 1000, 52083, 1000000, 1000000000, 0x7fffffffffffffffull, 0x8000000000000000ull};
        *val = fd_rnd() % 4 ? fd_pick(e, sizeof e / 8) : fd_rnd() % 4 ? fd_rnd() % 100000000 : fd_rnd();
        return 1;
    }
    if (!strcmp(k, "ecm")) { *val = fd_rnd() % 8 ? fd_rnd() % 2 : fd_rnd() & 0xffffffffull; return 1; }
    if (!strcmp(k, "opkt")) {   // codec: N bytes: u32 big-endian payload size, u32 final range, payload
        if (n1 < 8) return 0;
        p = fd_alloc((uint64_t)n1);
        static const uint64_t e[] = {0, 1, 2, 8, 100, 1499, 1500, 1501, 0xffff, 0x80000000ull, 0xffffffffull};
        uint32_t s = (uint32_t)(fd_rnd() % 2 ? fd_pick(e, sizeof e / 8) : fd_rnd() % 3 ? fd_rnd() % 1600 : fd_rnd());
        uint8_t *b = (uint8_t *)(uintptr_t)p;
        b[0] = (uint8_t)(s >> 24), b[1] = (uint8_t)(s >> 16), b[2] = (uint8_t)(s >> 8), b[3] = (uint8_t)s;
        *val = p;
        return 1;
    }
    return 0;
}
