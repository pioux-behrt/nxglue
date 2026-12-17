#include "cpu_local.h"
#include "cpu.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    (void)(subs32(c, (uint32_t)c->x[0], 0x2ull));
L_7000000014:;
    __asm__ volatile("ldr x9, [%0, #8]\n\tldr q1, [%0, #528]\n\t.inst 0xbd400121\n\tstr q1, [%0, #528]\n\tstr x9, [%0, #8]" :: "r"(c) : "v1", "x9", "cc", "memory");
L_7000000018:;
    __asm__ volatile("ldr x9, [%0, #16]\n\tldr q2, [%0, #544]\n\t.inst 0xbd400122\n\tstr q2, [%0, #544]\n\tstr x9, [%0, #16]" :: "r"(c) : "v2", "x9", "cc", "memory");
L_700000001c:;
    if (COND_HI(c)) { goto L_700000005c; }
L_7000000020:;
    c->x[8] = (uint32_t)(0u | (uint32_t)c->x[0]);
L_7000000024:;
    c->x[11] = (uint64_t)(0x7000001000ull);
L_7000000028:;
    c->x[11] = (uint64_t)(c->x[11] + 0x0ull);
L_700000002c:;
    c->x[9] = (uint64_t)(0x7000000044ull);
L_7000000030:;
    { uint64_t ea = c->x[11] + c->x[8]; uint64_t v = LD8(ea); c->x[10] = (uint64_t)(v); }
L_7000000034:;
    c->x[9] = (uint64_t)(c->x[9] + (c->x[10] << 2));
L_7000000038:;
    __asm__ volatile("ldr x9, [%0, #24]\n\tldr q8, [%0, #640]\n\t.inst 0x1e270128\n\tstr q8, [%0, #640]\n\tstr x9, [%0, #24]" :: "r"(c) : "v8", "x9", "cc", "memory");
L_700000003c:;
    __asm__ volatile("ldr q9, [%0, #656]\n\tldr q16, [%0, #768]\n\t.inst 0x4eb01e09\n\tstr q9, [%0, #656]\n\tstr q16, [%0, #768]" :: "r"(c) : "v9", "v16", "cc", "memory");
L_7000000040:;
    switch (c->x[9]) { case 0x7000000044ull: goto L_7000000044; case 0x700000004cull: goto L_700000004c; case 0x7000000054ull: goto L_7000000054; default: break; }
    c->pc = c->x[9]; goto L_dispatch;
L_7000000044:;
    __asm__ volatile("ldr q0, [%0, #512]\n\tldr q1, [%0, #528]\n\tldr q2, [%0, #544]\n\t.inst 0x1e222820\n\tstr q0, [%0, #512]\n\tstr q1, [%0, #528]\n\tstr q2, [%0, #544]" :: "r"(c) : "v0", "v1", "v2", "cc", "memory");
L_7000000048:;
    return;
L_700000004c:;
    __asm__ volatile("ldr q0, [%0, #512]\n\tldr q1, [%0, #528]\n\tldr q2, [%0, #544]\n\t.inst 0x1e223820\n\tstr q0, [%0, #512]\n\tstr q1, [%0, #528]\n\tstr q2, [%0, #544]" :: "r"(c) : "v0", "v1", "v2", "cc", "memory");
L_7000000050:;
    return;
L_7000000054:;
    __asm__ volatile("ldr q0, [%0, #512]\n\tldr q1, [%0, #528]\n\tldr q2, [%0, #544]\n\t.inst 0x1e220820\n\tstr q0, [%0, #512]\n\tstr q1, [%0, #528]\n\tstr q2, [%0, #544]" :: "r"(c) : "v0", "v1", "v2", "cc", "memory");
L_7000000058:;
    return;
L_700000005c:;
    __asm__ volatile("ldr q0, [%0, #512]\n\tldr q8, [%0, #640]\n\t.inst 0x1e204100\n\tstr q0, [%0, #512]\n\tstr q8, [%0, #640]" :: "r"(c) : "v0", "v8", "cc", "memory");
L_7000000060:;
    return;
L_dispatch:
    switch (c->pc) { case 0x7000000010ull: goto L_7000000010; case 0x7000000014ull: goto L_7000000014; case 0x7000000018ull: goto L_7000000018; case 0x700000001cull: goto L_700000001c; case 0x7000000020ull: goto L_7000000020; case 0x7000000024ull: goto L_7000000024; case 0x7000000028ull: goto L_7000000028; case 0x700000002cull: goto L_700000002c; case 0x7000000030ull: goto L_7000000030; case 0x7000000034ull: goto L_7000000034; case 0x7000000038ull: goto L_7000000038; case 0x700000003cull: goto L_700000003c; case 0x7000000040ull: goto L_7000000040; case 0x7000000044ull: goto L_7000000044; case 0x7000000048ull: goto L_7000000048; case 0x700000004cull: goto L_700000004c; case 0x7000000050ull: goto L_7000000050; case 0x7000000054ull: goto L_7000000054; case 0x7000000058ull: goto L_7000000058; case 0x700000005cull: goto L_700000005c; case 0x7000000060ull: goto L_7000000060; default: break; }
    __attribute__((musttail)) return rt_dispatch(c);
}
