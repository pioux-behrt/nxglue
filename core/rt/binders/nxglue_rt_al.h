// nxglue_rt_al.h: helpers for games on the EPD "al" engine lineage (core/rt binder; ports-as-data S5, owner 12-13 plan
// research/ports-as-data-20261213.md). Header only, compiled in the port's link like nxglue_rt_hooks.h (include it after
// that header). The engine drives each object's states with nerves: an `al::Nerve` object whose vtable slot 0 is the
// state's execute (a two-instruction thunk `ldr x0, [x1]; b <Host>::exe<State>` beside the state's exe function).
// A port's warp steps and arrival probes use these instead of their own copies:
//   - nxrt_al_is_nerve / nxrt_al_set_nerve / nxrt_al_is_active_demo: the game's own al::isNerve, al::setNerve and
//     isActiveDemo (al:: or the rs:: wrapper, whichever the main defines), found by the engine's symbol names once
//   - nxrt_al_scene_playing: the arrival probe of these games: the scene's play nerve, and no active demo
//   - nxrt_al_nerve_ref / nxrt_al_nerve_after_call: a nerve object read from a game function's code (the adrp + add
//     pair that loads x1, the nerve argument)
//   - nxrt_al_nerve_execute_of / nxrt_al_nerve_site: a state's nerve execute thunk (from its exe function) and a hook
//     row on it (the thunk is reached only through the nerve's vtable: a dispatch-table hook sees every call)
// Guest memory is read through nxrt_guest_peek (never faults). A64 only: on an A32 guest every helper answers 0 / false.
// Guest calls keep the caller-visible registers (nxrt_guest_call). In the game code library unit (GAMELIB_ABI) the
// header is empty, as nxglue_rt_hooks.h is there but for the kept bodies. SPDX-License-Identifier: MIT
#pragma once
#include "nxglue_rt_hooks.h"
#ifndef GAMELIB_ABI   // (the game code library unit: nothing here; the port link only)

#define NXRT_AL_EXEC_SPAN 0x40000u   // the thunk search: within 256 KiB either side of the exe function

typedef struct NxrtAlFns { uint64_t is_nerve, set_nerve, is_demo; bool done; } NxrtAlFns;
static inline const NxrtAlFns *nxrt_al__fns(void) {
    static NxrtAlFns f;
    if (!f.done) {
        f.done = true;
        f.is_nerve = nxrt_symbol("_ZN2al7isNerveEPKNS_9IUseNerveEPKNS_5NerveE");
        f.set_nerve = nxrt_symbol("_ZN2al8setNerveEPNS_9IUseNerveEPKNS_5NerveE");
        f.is_demo = nxrt_symbol("_ZN2al12isActiveDemoEPKNS_5SceneE");
        if (!f.is_demo) f.is_demo = nxrt_symbol("_ZN2rs12isActiveDemoEPKN2al5SceneE");
        if (!f.is_nerve || !f.set_nerve || !f.is_demo)
            LOG("[al] engine functions missing in the main: isNerve %s, setNerve %s, isActiveDemo %s\n", f.is_nerve ? "ok" : "-",
                f.set_nerve ? "ok" : "-", f.is_demo ? "ok" : "-");
    }
    return &f;
}
// all three engine functions are in the main (resolved once, by name)
static inline bool nxrt_al_ready(void) {
    const NxrtAlFns *f = nxrt_al__fns();
    return f->is_nerve && f->set_nerve && f->is_demo;
}
// al::isNerve(user, nerve): user = an al::IUseNerve (the object, a scene or a state); false if the function is missing
static inline bool nxrt_al_is_nerve(NxrtHookCpu *c, uint64_t user, uint64_t nerve) {
    const NxrtAlFns *f = nxrt_al__fns();
    if (!f->is_nerve || !user || !nerve) return false;
    uint64_t a[2] = {user, nerve};
    return nxrt_guest_call(c, f->is_nerve, 2, a) & 1;
}
// al::setNerve(user, nerve): the object's next state is that nerve (the game's own state change)
static inline bool nxrt_al_set_nerve(NxrtHookCpu *c, uint64_t user, uint64_t nerve) {
    const NxrtAlFns *f = nxrt_al__fns();
    if (!f->set_nerve || !user || !nerve) return false;
    uint64_t a[2] = {user, nerve};
    nxrt_guest_call(c, f->set_nerve, 2, a);
    return true;
}
// isActiveDemo(scene): a demo (a cutscene the game plays) runs in the scene
static inline bool nxrt_al_is_active_demo(NxrtHookCpu *c, uint64_t scene) {
    const NxrtAlFns *f = nxrt_al__fns();
    if (!f->is_demo || !scene) return false;
    uint64_t a[1] = {scene};
    return nxrt_guest_call(c, f->is_demo, 1, a) & 1;
}
// the arrival probe (syshost_warp_controllable): the scene is in its play nerve and plays no demo
static inline bool nxrt_al_scene_playing(NxrtHookCpu *c, uint64_t scene, uint64_t play_nerve) {
    return nxrt_al_is_nerve(c, scene, play_nerve) && !nxrt_al_is_active_demo(c, scene);
}
// the nth (0..) nerve object a function loads into x1 (its `adrp x1; add x1, x1, #imm` pairs) in its first max_insns
// instructions; 0: none
static inline uint64_t nxrt_al_nerve_ref(uint64_t fn, uint32_t nth, uint32_t max_insns) {
    return nxrt_guest_adrp_ref(fn, 1, nth, max_insns);
}
// the first nerve object a function loads into x1 after its call (bl) to callee, within max_insns instructions of fn
// (e.g. the state a wait state switches to after its "decided" check); 0: none
static inline uint64_t nxrt_al_nerve_after_call(uint64_t fn, uint64_t callee, uint32_t max_insns) {
#ifdef GUESTLIFTER_A32
    (void)fn, (void)callee, (void)max_insns;
    return 0;
#else
    if (!fn || !callee) return 0;
    for (uint32_t i = 0; i < max_insns; i++) {
        uint32_t w;
        if (!nxrt_guest_peek(fn + 4ull * i, &w, 4)) return 0;
        if ((w & 0xFC000000u) != 0x94000000u) continue;   // bl
        int64_t imm = w & 0x3FFFFFF;
        if (imm & 0x2000000) imm -= 0x4000000;
        if (fn + 4ull * i + (uint64_t)(imm * 4) == callee) return nxrt_guest_adrp_ref(fn + 4ull * (i + 1), 1, 0, max_insns - i - 1);
    }
    return 0;
#endif
}
// a state's nerve execute thunk (`ldr x0, [x1]; b exe`) within NXRT_AL_EXEC_SPAN of its exe function; 0: none
static inline uint64_t nxrt_al_nerve_execute_of(uint64_t exe) {
#ifdef GUESTLIFTER_A32
    (void)exe;
    return 0;
#else
    if (!exe || exe < NXRT_AL_EXEC_SPAN) return 0;
    enum { CH = 1024 };
    uint32_t w[CH + 1];
    for (uint64_t a0 = exe - NXRT_AL_EXEC_SPAN; a0 < exe + NXRT_AL_EXEC_SPAN; a0 += 4ull * CH) {
        uint32_t cnt = CH + 1;
        if (!nxrt_guest_peek(a0, w, 4u * cnt)) {   // (an unreadable chunk: word by word, what is readable)
            for (cnt = 0; cnt < CH + 1 && nxrt_guest_peek(a0 + 4ull * cnt, &w[cnt], 4); ) cnt++;
            if (!cnt) continue;
        }
        for (uint32_t i = 0; i + 1 < cnt && i < CH; i++) {
            if (w[i] != 0xF9400020u || (w[i + 1] & 0xFC000000u) != 0x14000000u) continue;   // ldr x0, [x1]; b
            int64_t imm = w[i + 1] & 0x3FFFFFF;
            if (imm & 0x2000000) imm -= 0x4000000;
            uint64_t a = a0 + 4ull * i;
            if (a + 4 + (uint64_t)(imm * 4) == exe) return a;
        }
    }
    return 0;
#endif
}
// a hook row (by main offset, optional, gated by build_tag) on the nerve execute of the state whose exe function is
// the main symbol exe_sym; fn / hook / orig / ctx are the caller's. false (one log line): not found.
static inline bool nxrt_al_nerve_site(NxrtHookSite *r, const char *exe_sym, uint32_t build_tag) {
    const NxrtModule *m = nxrt_module("main");
    uint64_t exe = exe_sym ? nxrt_symbol(exe_sym) : 0, t = exe ? nxrt_al_nerve_execute_of(exe) : 0;
    if (!m || !t) { LOG("[al] %s: nerve execute not found\n", exe_sym ? exe_sym : "(none)"); return false; }
    *r = (NxrtHookSite){.build_tag = build_tag, .flags = NXRT_HOOK_OPTIONAL, .offset = t - m->base, .name = exe_sym};
    return true;
}
#endif   // !GAMELIB_ABI
