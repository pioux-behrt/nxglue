// guestlifter/rt/sjlj_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13, r20).
// Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and includes guestlifter_rt.h (A64
// builds; the A32 layer has its own, rt/a32/sjlj32_impl.h); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_SJLJ_IMPL_)
#define GUESTLIFTER_RT_SJLJ_IMPL_
// The guest's setjmp / longjmp in lifted A64 code (CONTRACTS r20). The guest's own setjmp and longjmp stay lifted: setjmp
// stores x19-x30, sp and d8-d15 in the guest jmp_buf, longjmp loads them back and branches to the saved x30, the return
// address of the setjmp call. In lifted code that address is inside a host function that is still running further up
// the host stack, not a function entry. glgen therefore follows every lifted call to a function named setjmp with a
// site record (rt_sj_begin) and a host setjmp in the caller's own frame; the caller keeps a snapshot of the register
// locals the guest's setjmp keeps (x19-x29, sp, v8-v15) in volatile locals of that frame. When the lifted longjmp's
// branch reaches the dispatcher with no function at the target, rt_sj_catch looks for a live record of this thread
// with that return address and guest sp, and host-longjmps into the caller, which takes its locals back from the
// snapshot (what the guest's longjmp restores) and goes on after the call with x0 = the longjmp value (c->x[0]).
//
// A record is the thread's (TLS), keyed by {register file, return address, guest sp}, and is live while its host frame
// is: a new setjmp call frees the register file's records whose frame is below its own (frames that have returned), a
// jump frees those below its target, and a catch only takes a record whose frame is above its own. Host frames between
// the longjmp and the setjmp caller are skipped, as the guest's own frames are: only lifted code may sit between them (a
// host function that calls guest code and is longjmp'd over does not run its tail).
#include <stdint.h>

#define GL_SJ_N 32
typedef struct {
    const Cpu *c;        // the thread's register file (NULL: a free slot)
    uint64_t ret, gsp;   // the setjmp call's return address and the guest sp at the call
    uintptr_t hframe;    // the setjmp caller's host frame address
    gl_sj_buf host;
} GlSjRec;
static __thread GlSjRec gl_sj[GL_SJ_N];
static __thread unsigned gl_sj_rr;

gl_sj_buf *rt_sj_begin(Cpu *c, uint64_t ret, uint64_t gsp, const void *hframe) {
    uintptr_t hf = (uintptr_t)hframe;
    GlSjRec *e = NULL;
    // free the records of frames that have returned (below this one), this site's older one in this frame, and any record of
    // this guest frame (same return address and guest sp, made at another host depth: that call has returned)
    for (int i = 0; i < GL_SJ_N; i++) {
        GlSjRec *r = &gl_sj[i];
        if (r->c == c && (r->hframe < hf || (r->ret == ret && (r->hframe == hf || r->gsp == gsp)))) r->c = NULL;
        if (!r->c && !e) e = r;
    }
    if (!e) e = &gl_sj[gl_sj_rr++ % GL_SJ_N];  // (32 live setjmp frames on one thread: one goes; its longjmp stops as before)
    e->c = c, e->ret = ret, e->gsp = gsp, e->hframe = hf;
    return &e->host;
}

// The live record a branch to c->pc (no function there) returns to, or NULL: the innermost match above this frame.
static GlSjRec *rt_sj_find(const Cpu *c, const void *here) {
    GlSjRec *best = NULL;
    for (int i = 0; i < GL_SJ_N; i++) {
        GlSjRec *e = &gl_sj[i];
        if (e->c == c && e->ret == c->pc && e->gsp == c->sp && e->hframe > (uintptr_t)here && (!best || e->hframe < best->hframe))
            best = e;
    }
    return best;
}

static void rt_sj_jump(GlSjRec *e) __attribute__((noreturn, unused));
static void rt_sj_jump(GlSjRec *e) {
    for (int i = 0; i < GL_SJ_N; i++)  // (the records of the frames the jump leaves)
        if (gl_sj[i].c == e->c && gl_sj[i].hframe < e->hframe) gl_sj[i].c = NULL;
    GL_SJ_JUMP(e->host);
}

// The dispatcher's miss path (no function at c->pc): a guest longjmp to a live setjmp site does not come back here.
void rt_sj_catch(Cpu *c) {
    GlSjRec *e = rt_sj_find(c, __builtin_frame_address(0));
    if (e) rt_sj_jump(e);
}
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
