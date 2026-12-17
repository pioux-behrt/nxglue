// guestlifter/rt/a32/sjlj32_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/a32/sjlj32.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_SJLJ32_IMPL_)
#define GUESTLIFTER_RT_SJLJ32_IMPL_
// guest-lifter src/a32 (arch = a32): origin in MANIFEST.sha256 (MIT). SPDX-License-Identifier: MIT
//
// The guest's setjmp / longjmp. A lifted longjmp would restore sp and jump to the setjmp call's return address, but
// that address is inside a host function that is still running further up the host stack, so the jump has to unwind
// host frames too. gen32.py turns each call to setjmp into RT32_SETJMP (cpu32.h): a host setjmp in the lifted caller's
// own frame, plus a snapshot of the guest registers setjmp keeps. The guest's longjmp (an import bound here) restores
// that snapshot and host-longjmps to it. The guest's jmp_buf is not written: the state lives here, keyed by the
// thread's register file and the buffer's guest address.
#include <pthread.h>
#include <setjmp.h>
#include <string.h>

#include "hle32.h"

typedef struct {
    const Cpu32 *cpu;   // the thread (its register file)
    uint32_t buf;       // the guest jmp_buf
    uint32_t r[11];     // r4-r14
    uint64_t d[8];      // d8-d15
    uint32_t fpscr;
    jmp_buf host;
} Sjlj32;

#define NSJLJ 512
static Sjlj32 sj[NSJLJ];
static unsigned sj_next;
static pthread_mutex_t sj_mu = PTHREAD_MUTEX_INITIALIZER;

static Sjlj32 *sj_find(const Cpu32 *c, uint32_t buf) {
    for (int i = 0; i < NSJLJ; i++)
        if (sj[i].cpu == c && sj[i].buf == buf) return &sj[i];
    return NULL;
}

// RT32_SETJMP: the record of this call (r0 = the jmp_buf); the caller host-setjmps into the returned buffer
jmp_buf *rt32_setjmp_begin(Cpu32 *c) {
    pthread_mutex_lock(&sj_mu);
    Sjlj32 *e = sj_find(c, c->r[0]);
    if (!e) {  // (round robin: a buffer 512 setjmps old whose longjmp still comes would be a guest bug anyway)
        e = &sj[sj_next++ % NSJLJ];
        e->cpu = c, e->buf = c->r[0];
    }
    pthread_mutex_unlock(&sj_mu);
    memcpy(e->r, &c->r[4], sizeof e->r);
    memcpy(e->d, &c->v.d[8], sizeof e->d);
    e->fpscr = c->fpscr;
    return &e->host;
}

HLE32_FUNC("longjmp", hle32_longjmp) {
    pthread_mutex_lock(&sj_mu);
    Sjlj32 *e = sj_find(c, c->r[0]);
    pthread_mutex_unlock(&sj_mu);
    if (!e) FATAL("longjmp to jmp_buf %x with no setjmp on this thread (lr %x)\n", c->r[0], c->r[14]);
    uint32_t v = c->r[1] ? c->r[1] : 1;
    memcpy(&c->r[4], e->r, sizeof e->r);
    memcpy(&c->v.d[8], e->d, sizeof e->d);
    c->fpscr = e->fpscr;
    c->r[0] = v;
    c->pc = c->r[14];
    longjmp(e->host, 1);
}

// Not handled yet: a throw has to land in a landing pad inside a host function further up (as longjmp above), which
// the lifted EHABI unwinder can't do. Stop with the chain, so a reachable throw is seen at once.
HLE32_FUNC("__cxa_throw", hle32_cxa_throw) {
    rt32_print_guest_chain(c);
    FATAL("C++ throw (object %x, type %x) reached: guest exceptions are not supported yet\n", c->r[0], c->r[1]);
}

// (src/a32/hle32_symbols.txt: the sdk's own longjmp, for its internal callers)
void hle_longjmp(Cpu32 *c);
void hle_longjmp(Cpu32 *c) { hle32_longjmp(c); }
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
