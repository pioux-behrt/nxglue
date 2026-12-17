// nxglue_rt_textcrawl.h: the letter-animation text-crawl driver (core/rt binder; shape text-crawl, port rebuild
// 12-07). An engine-lineage driver: the games of one engine lineage share the UI
// middleware whose per-text-box letter-animation control crawls dialogue text with Update(this, float dt), one letter
// per accumulated 1.0 of speed * dt. Header only, compiled in the port's link (the A64 instantiation header includes it;
// layer rt-binders). Ports never call it: they set NxgluePort.text_driver = NXGLUE_TEXT_LETTER_ANIM (and text_layout if
// their compile differs) and a `text_speed` row in their values table; the entry installs it at kernel ready.
// Public: NxrtTextLayout (+ NXRT_TEXT_LAYOUT_DEFAULT) and the mode enum (the row's values). The rest is private.
//
// The site is found at run time from the player's own main (no address in the library): the class-name string (the
// only retail name here, a scan key, owner 11-12) -> its name getter (`adrp; add; ret`, checked with
// nxrt_guest_adrp_ref) -> every vtable holding that getter in slot 0 -> the Update slot. A base Update must load the
// layout's state byte and total halfword in its first 256 instructions (body check); an Update that calls a base
// directly within its first 16 instructions is a wrapper and is hooked too (a direct `bl` bypasses the dispatch
// override); other direct calls into a base are counted and logged. Installed through nxrt_hook_sites (one hook body,
// ctx = base / wrapper). Modes, from the values row (nxrt_cheat_get per call):
//   normal  : the original call untouched
//   fast    : dt x NXRT_TEXT_FAST_RATE on the way in (stateless: the game's own speed fields are never written)
//   instant : while a page still crawls, state = 2 (the game's own flush, what its skip button sets) before the call;
//             the window still waits for the button to go on
// Design and evidence: research/textcrawl-hook-20261114.md (our own code, after the idea of LASRecomp's text_speed,
// MIT). SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// ---- public
enum { NXRT_TEXT_NORMAL = 0, NXRT_TEXT_FAST = 1, NXRT_TEXT_INSTANT = 2 };   // the `text_speed` row (enum normal fast instant)
// Field offsets inside the letter-animation control, and the Update slot counted from the class-name getter (slot 0).
typedef struct NxrtTextLayout {
    uint32_t shown;    // u16: letters shown so far
    uint32_t total;    // u16: letters in the page
    uint32_t active;   // u8: the crawl runs
    uint32_t state;    // u8: 0 normal, 1 flush honouring waits, 2 flush all (the game's own skip)
    uint32_t slot;     // the Update slot in the vtable
} NxrtTextLayout;
#define NXRT_TEXT_LAYOUT_DEFAULT {.shown = 88, .total = 92, .active = 94, .state = 96, .slot = 4}

#if !defined(GUESTLIFTER_A32) && !defined(GAMELIB_ABI)   // (A64 app side only)
#include "nxglue_cheats.h"
#include "nxglue_rt_hooks.h"
#include <pthread.h>

// ---- private (the entry calls nxrt_textcrawl__install through NxgluePortLink.text_install)
#define NXRT_TEXT_FAST_RATE 3.0f   // fast = 3x the game's letters per frame (the same factor as the other engine lineage's text_speed patch rows)
#define NXRT_TEXT__MAX_SITES 8u
static struct {
    NxrtTextLayout l;
    int32_t handle;        // the values row
    int log;               // 1: one line per page crawl (letters, Update calls = frames); 2: + each controller once
    uint32_t nsites, done;
    uint64_t base_off;
    pthread_mutex_t m;
    struct { uint64_t self; uint32_t calls, total; int32_t mode; } track[16];
    uint64_t seen[64]; uint32_t nseen;
} nxrt_text__g = {.handle = -1, .m = PTHREAD_MUTEX_INITIALIZER};

static inline uint8_t nxrt_text__u8(uint64_t a) { return *(volatile uint8_t *)nxrt_g2h(a); }
static inline uint16_t nxrt_text__u16(uint64_t a) { uint16_t v; memcpy(&v, nxrt_g2h(a), 2); return v; }

static void nxrt_text__before(uint64_t self) {
    const NxrtTextLayout *L = &nxrt_text__g.l;
    uint16_t shown = nxrt_text__u16(self + L->shown), total = nxrt_text__u16(self + L->total);
    pthread_mutex_lock(&nxrt_text__g.m);
    if (nxrt_text__g.log > 1) {
        bool known = false;
        for (uint32_t i = 0; i < nxrt_text__g.nseen; i++) known |= nxrt_text__g.seen[i] == self;
        if (!known && nxrt_text__g.nseen < 64) {
            nxrt_text__g.seen[nxrt_text__g.nseen++] = self;
            LOG("[text] controller %llx: active %u, shown %u / %u, state %u\n", (unsigned long long)self,
                nxrt_text__u8(self + L->active), shown, total, nxrt_text__u8(self + L->state));
        }
    }
    if (nxrt_text__u8(self + L->active) && shown < total) {
        int free_i = -1, i;
        for (i = 0; i < 16; i++) {
            if (nxrt_text__g.track[i].self == self) break;
            if (!nxrt_text__g.track[i].self && free_i < 0) free_i = i;
        }
        if (i == 16 && free_i >= 0) {
            i = free_i;
            int32_t mode = nxrt_cheat_get(nxrt_text__g.handle);
            nxrt_text__g.track[i].self = self, nxrt_text__g.track[i].calls = 0, nxrt_text__g.track[i].total = total;
            nxrt_text__g.track[i].mode = mode;
            LOG("[text] page start %llx: %u letters, shown %u, mode %d\n", (unsigned long long)self, total,
                shown, (int)mode);
        }
        if (i < 16) nxrt_text__g.track[i].calls++;
    }
    pthread_mutex_unlock(&nxrt_text__g.m);
}
static void nxrt_text__after(uint64_t self) {
    const NxrtTextLayout *L = &nxrt_text__g.l;
    pthread_mutex_lock(&nxrt_text__g.m);
    for (int i = 0; i < 16; i++) {
        if (nxrt_text__g.track[i].self != self) continue;
        uint16_t shown = nxrt_text__u16(self + L->shown), total = nxrt_text__u16(self + L->total);
        uint8_t active = nxrt_text__u8(self + L->active);
        if (shown >= total || !active) {
            LOG("[text] page done %llx: %u letters in %u update calls (mode %d, active %u)\n", (unsigned long long)self,
                total, nxrt_text__g.track[i].calls, (int)nxrt_text__g.track[i].mode, active);
            nxrt_text__g.track[i].self = 0;
        }
        break;
    }
    pthread_mutex_unlock(&nxrt_text__g.m);
}
// the one hook body: ctx NULL = a base Update, non-NULL = a wrapper (its direct call into the base bypasses the base's
// override, so the wrapper applies the mode; only bases log)
static void nxrt_text__hook(NxrtHookCpu *c, NxrtHookGuestFn orig, void *ctx) {
    const NxrtTextLayout *L = &nxrt_text__g.l;
    uint64_t self = c->x[0];
    bool wrapper = ctx != NULL;
    int32_t m = nxrt_cheat_get(nxrt_text__g.handle);
    if (__builtin_expect(nxrt_text__g.log, 0) && self && !wrapper) nxrt_text__before(self);
    if (m == NXRT_TEXT_FAST) {
        float dt;
        memcpy(&dt, &c->v[0], sizeof dt);
        dt *= NXRT_TEXT_FAST_RATE;
        memcpy(&c->v[0], &dt, sizeof dt);
    } else if (m == NXRT_TEXT_INSTANT && self && nxrt_text__u8(self + L->active) &&
               nxrt_text__u16(self + L->shown) < nxrt_text__u16(self + L->total)) {
        if (nxrt_text__u8(self + L->state) != 2) *(volatile uint8_t *)nxrt_g2h(self + L->state) = 2;
    }
    orig(c);
    if (__builtin_expect(nxrt_text__g.log, 0) && self && !wrapper) nxrt_text__after(self);
}

// ---- the resolver (A64 decoding of the loaded main module; the segments are mapped: direct reads)
static inline uint32_t nxrt_text__insn(uint64_t a) { uint32_t w; memcpy(&w, nxrt_g2h(a), 4); return w; }
static inline bool nxrt_text__branch(uint32_t w, uint64_t pc, uint64_t *to) {   // B / BL imm26
    if ((w & 0x7C000000u) != 0x14000000u) return false;
    int64_t off = (int64_t)((uint64_t)(w & 0x3FFFFFFu) << 38) >> 36;   // (sign-extended imm26 x 4)
    *to = pc + (uint64_t)off;
    return true;
}
// the name getter: `adrp xd, page(s); add xd, xd, lo12(s); ret` at a (the decode: nxrt_guest_adrp_ref)
static inline bool nxrt_text__getter(uint64_t a, uint64_t s) {
    uint32_t w0 = nxrt_text__insn(a);
    if ((w0 & 0x9F000000u) != 0x90000000u || nxrt_text__insn(a + 8) != 0xD65F03C0u) return false;
    return nxrt_guest_adrp_ref(a, w0 & 31u, 0, 2) == s;
}
// a base Update: a byte load at state and a halfword load at total in its first 256 instructions
static inline bool nxrt_text__body_ok(const NxrtTextLayout *L, uint64_t f, uint64_t text_end) {
    bool st = false, tot = false;
    for (uint64_t a = f; a < f + 1024 && a + 4 <= text_end; a += 4) {
        uint32_t w = nxrt_text__insn(a);
        if ((w & 0xFFC00000u) == 0x39400000u && ((w >> 10) & 0xFFFu) == L->state) st = true;        // LDRB imm
        if ((w & 0xFFE00C00u) == 0x38400C00u && ((w >> 12) & 0x1FFu) == L->state) st = true;        // LDRB pre
        if ((w & 0xFFE00C00u) == 0x38400000u && ((w >> 12) & 0x1FFu) == L->state) st = true;        // LDURB
        if ((w & 0xFFC00000u) == 0x79400000u && ((w >> 10) & 0xFFFu) * 2 == L->total) tot = true;   // LDRH imm
        if ((w & 0xFFE00C00u) == 0x78400C00u && ((w >> 12) & 0x1FFu) == L->total) tot = true;      // LDRH pre
        if ((w & 0xFFE00C00u) == 0x78400000u && ((w >> 12) & 0x1FFu) == L->total) tot = true;      // LDURH
    }
    return st && tot;
}

// Finds and hooks the crawl Update in "main" (driver = NXGLUE_TEXT_LETTER_ANIM, the only one). handle: the values
// row (nxrt_cheat_handle("text_speed"), >= 0). layout NULL: NXRT_TEXT_LAYOUT_DEFAULT. Returns the sites hooked (0: not
// found, the body check failed, or nxrt_hook_sites refused the table: one log line each). Once per process: an
// in-place reboot returns the first result (the overrides stay).
static uint32_t nxrt_textcrawl__install(uint32_t driver, const NxrtTextLayout *layout, int32_t handle, int log) {
    (void)driver;
    if (nxrt_text__g.done) return nxrt_text__g.nsites;
    nxrt_text__g.done = 1;
    static const NxrtTextLayout k_default = NXRT_TEXT_LAYOUT_DEFAULT;
    nxrt_text__g.l = layout ? *layout : k_default;
    nxrt_text__g.handle = handle, nxrt_text__g.log = log;
    const NxrtTextLayout *L = &nxrt_text__g.l;
    const NxrtModule *m = nxrt_module("main");
    if (!m) { LOG("[text] letter-anim: no main module: text speed off\n"); return 0; }
    uint64_t t0 = m->base + m->text_off, t1 = t0 + m->text_size;
    uint64_t r0 = m->base + m->ro_off, r1 = r0 + m->ro_size, d0 = m->base + m->data_off, d1 = d0 + m->data_size;
    static const char key[] = "\0LetterAnimControl";   // (the class-name string, NUL on both sides: sizeof includes the end)
    uint64_t getters[4];
    uint32_t ng = 0;
    for (uint64_t s = r0; s + sizeof key <= r1 && ng < 4; s++) {
        if (memcmp(nxrt_g2h(s), key, sizeof key)) continue;
        for (uint64_t a = t0; a + 12 <= t1 && ng < 4; a += 4)
            if (nxrt_text__getter(a, s + 1)) getters[ng++] = a;
    }
    if (!ng) { LOG("[text] letter-anim: the crawl class was not found in main: text speed off\n"); return 0; }
    // vtables: 8-byte slots in .rodata / .data holding a getter (slot 0 of this class and of every subclass keeping it)
    uint64_t upd[16];
    uint32_t nu = 0, nvt = 0;
    const uint64_t segs[2][2] = {{r0, r1}, {d0, d1}};
    for (int sg = 0; sg < 2; sg++)
        for (uint64_t a = (segs[sg][0] + 7) & ~7ull; a + 8ull * (L->slot + 1) <= segs[sg][1]; a += 8) {
            uint64_t v;
            memcpy(&v, nxrt_g2h(a), 8);
            bool hit = false;
            for (uint32_t g = 0; g < ng; g++) hit |= v == getters[g];
            if (!hit) continue;
            nvt++;
            uint64_t u;
            memcpy(&u, nxrt_g2h(a + 8ull * L->slot), 8);
            if (u < t0 || u >= t1 || (u & 3)) continue;
            bool dup = false;
            for (uint32_t i = 0; i < nu; i++) dup |= upd[i] == u;
            if (!dup && nu < 16) upd[nu++] = u;
        }
    uint64_t bases[NXRT_TEXT__MAX_SITES];
    uint32_t nb = 0;
    for (uint32_t i = 0; i < nu; i++)
        if (nb < NXRT_TEXT__MAX_SITES && nxrt_text__body_ok(L, upd[i], t1)) bases[nb++] = upd[i];
    if (!nb) {
        LOG("[text] letter-anim: %u getter(s), %u vtable(s), %u update(s), none with the layout's fields (+%u/+%u): text "
            "speed off\n", ng, nvt, nu, L->state, L->total);
        return 0;
    }
    NxrtHookSite rows[NXRT_TEXT__MAX_SITES];
    uint32_t nr = 0, nw = 0, other = 0;
    for (uint32_t b = 0; b < nb; b++)
        rows[nr++] = (NxrtHookSite){.offset = bases[b] - m->base, .hook = nxrt_text__hook, .ctx = NULL, .name = "text update"};
    for (uint32_t i = 0; i < nu; i++) {
        bool base = false, wrap = false;
        for (uint32_t b = 0; b < nb; b++) base |= upd[i] == bases[b];
        if (base) continue;
        for (uint64_t a = upd[i]; a < upd[i] + 64 && a + 4 <= t1 && !wrap; a += 4) {
            uint64_t to;
            uint32_t w = nxrt_text__insn(a);
            if (w == 0xD65F03C0u) break;
            if (nxrt_text__branch(w, a, &to)) for (uint32_t b = 0; b < nb; b++) wrap |= to == bases[b];
        }
        if (wrap && nr < NXRT_TEXT__MAX_SITES) {
            rows[nr++] = (NxrtHookSite){.flags = NXRT_HOOK_OPTIONAL, .offset = upd[i] - m->base, .hook = nxrt_text__hook,
                                        .ctx = (void *)1, .name = "text wrapper"};
            nw++;
        } else other++;
    }
    // direct calls into a base from anywhere but a hooked wrapper bypass the hook (counted; the first 3 logged)
    uint32_t unc = 0;
    for (uint64_t a = t0; a + 4 <= t1; a += 4) {
        uint64_t to;
        if (!nxrt_text__branch(nxrt_text__insn(a), a, &to)) continue;
        bool tb = false, inw = false;
        for (uint32_t b = 0; b < nb; b++) tb |= to == bases[b];
        if (!tb) continue;
        for (uint32_t i = nb; i < nr; i++) inw |= a >= m->base + rows[i].offset && a < m->base + rows[i].offset + 64;
        if (!inw && unc++ < 3)
            LOG("[text] letter-anim: a direct call to the crawl update at main+%llx is not hooked\n", (unsigned long long)(a - m->base));
    }
    uint32_t n = nxrt_hook_sites(rows, nr, "text-speed");
    nxrt_text__g.nsites = n, nxrt_text__g.base_off = bases[0] - m->base;
    if (n)
        LOG("[text] letter-anim: %u site(s) (%u base at main+%llx, %u wrapper(s); %u other update(s) left, %u unhooked "
            "direct call(s)); %u vtable(s)\n", n, nb, (unsigned long long)nxrt_text__g.base_off, nw, other, unc, nvt);
    return n;
}
#endif   // A64 app side
