#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    (void)(subs32(c, (uint32_t)c->x[0], 0x3ull));
L_7000000014:;
    if (COND_HI(c)) { goto L_700000004c; }
L_7000000018:;
    c->x[8] = (uint64_t)(0x7000001000ull);
L_700000001c:;
    c->x[8] = (uint64_t)(c->x[8] + 0x0ull);
L_7000000020:;
    { uint64_t ea = c->x[8] + ((uint64_t)(uint32_t)c->x[0] << 2); uint64_t v = (uint64_t)(int64_t)(int32_t)LD32(ea); c->x[9] = (uint64_t)(v); }
L_7000000024:;
    c->x[9] = (uint64_t)(c->x[8] + c->x[9]);
L_7000000028:;
    switch (c->x[9]) { case 0x700000002cull: goto L_700000002c; case 0x7000000034ull: goto L_7000000034; case 0x700000003cull: goto L_700000003c; case 0x7000000044ull: goto L_7000000044; default: break; }
    c->pc = c->x[9]; goto L_dispatch;
L_700000002c:;
    c->x[0] = (uint32_t)(0xaull);
L_7000000030:;
    return;
L_7000000034:;
    c->x[0] = (uint32_t)(0xbull);
L_7000000038:;
    return;
L_700000003c:;
    c->x[0] = (uint32_t)(0xcull);
L_7000000040:;
    return;
L_7000000044:;
    c->x[0] = (uint32_t)(0xdull);
L_7000000048:;
    return;
L_700000004c:;
    c->x[0] = (uint32_t)(0x0ull);
L_7000000050:;
    return;
L_dispatch:
    switch (c->pc) { case 0x7000000010ull: goto L_7000000010; case 0x7000000014ull: goto L_7000000014; case 0x7000000018ull: goto L_7000000018; case 0x700000001cull: goto L_700000001c; case 0x7000000020ull: goto L_7000000020; case 0x7000000024ull: goto L_7000000024; case 0x7000000028ull: goto L_7000000028; case 0x700000002cull: goto L_700000002c; case 0x7000000030ull: goto L_7000000030; case 0x7000000034ull: goto L_7000000034; case 0x7000000038ull: goto L_7000000038; case 0x700000003cull: goto L_700000003c; case 0x7000000040ull: goto L_7000000040; case 0x7000000044ull: goto L_7000000044; case 0x7000000048ull: goto L_7000000048; case 0x700000004cull: goto L_700000004c; case 0x7000000050ull: goto L_7000000050; default: break; }
    __attribute__((musttail)) return rt_dispatch(c);
}
void f_7000000054(Cpu *c) {
    FN_ENTER(0x7000000054ull);
L_7000000054:;
    (void)(subs32(c, (uint32_t)c->x[0], 0x2ull));
L_7000000058:;
    if (COND_HI(c)) { goto L_700000008c; }
L_700000005c:;
    c->x[9] = (uint64_t)(0x7000001000ull);
L_7000000060:;
    c->x[9] = (uint64_t)(c->x[9] + 0x10ull);
L_7000000064:;
    c->x[10] = (uint64_t)(0x7000000074ull);
L_7000000068:;
    { uint64_t ea = c->x[9] + (uint64_t)(uint32_t)c->x[0]; uint64_t v = LD8(ea); c->x[11] = (uint64_t)(v); }
L_700000006c:;
    c->x[10] = (uint64_t)(c->x[10] + (c->x[11] << 2));
L_7000000070:;
    switch (c->x[10]) { case 0x7000000074ull: goto L_7000000074; case 0x700000007cull: goto L_700000007c; case 0x7000000084ull: goto L_7000000084; default: break; }
    c->pc = c->x[10]; goto L_dispatch;
L_7000000074:;
    c->x[0] = (uint32_t)(0x14ull);
L_7000000078:;
    return;
L_700000007c:;
    c->x[0] = (uint32_t)(0x15ull);
L_7000000080:;
    return;
L_7000000084:;
    c->x[0] = (uint32_t)(0x16ull);
L_7000000088:;
    return;
L_700000008c:;
    c->x[0] = (uint32_t)(0x0ull);
L_7000000090:;
    return;
L_dispatch:
    switch (c->pc) { case 0x7000000054ull: goto L_7000000054; case 0x7000000058ull: goto L_7000000058; case 0x700000005cull: goto L_700000005c; case 0x7000000060ull: goto L_7000000060; case 0x7000000064ull: goto L_7000000064; case 0x7000000068ull: goto L_7000000068; case 0x700000006cull: goto L_700000006c; case 0x7000000070ull: goto L_7000000070; case 0x7000000074ull: goto L_7000000074; case 0x7000000078ull: goto L_7000000078; case 0x700000007cull: goto L_700000007c; case 0x7000000080ull: goto L_7000000080; case 0x7000000084ull: goto L_7000000084; case 0x7000000088ull: goto L_7000000088; case 0x700000008cull: goto L_700000008c; case 0x7000000090ull: goto L_7000000090; default: break; }
    __attribute__((musttail)) return rt_dispatch(c);
}
