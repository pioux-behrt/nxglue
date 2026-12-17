#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    (void)(subs32(c, (uint32_t)c->x[0], 0x2ull));
L_7000000014:;
    if (COND_HI(c)) { goto L_70000000c8; }
L_7000000018:;
    c->x[10] = (uint64_t)(0x70000000b0ull);
L_700000001c:;
    c->x[9] = (uint64_t)(0x7000001000ull);
L_7000000020:;
    c->x[9] = (uint64_t)(c->x[9] + 0x0ull);
L_7000000024:;
    { uint64_t ea = c->x[9] + (uint64_t)(uint32_t)c->x[0]; uint64_t v = LD8(ea); c->x[11] = (uint64_t)(v); }
L_7000000028:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000002c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000030:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_7000000034:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000038:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000003c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000040:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_7000000044:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000048:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000004c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000050:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_7000000054:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000058:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000005c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000060:;
    /* hint */
L_7000000064:;
    c->x[10] = (uint64_t)(c->x[10] + (c->x[11] << 2));
L_7000000068:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000006c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000070:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_7000000074:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000078:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000007c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000080:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_7000000084:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000088:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000008c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000090:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_7000000094:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_7000000098:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_700000009c:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_70000000a0:;
    fp_op_d(c, FOP_ADD, 4, 4, 5);
L_70000000a4:;
    fp_op_d(c, FOP_MUL, 5, 5, 6);
L_70000000a8:;
    /* hint */
L_70000000ac:;
    switch (c->x[10]) { case 0x70000000b0ull: goto L_70000000b0; case 0x70000000b8ull: goto L_70000000b8; case 0x70000000c0ull: goto L_70000000c0; default: break; }
    c->pc = c->x[10]; goto L_dispatch;
L_70000000b0:;
    c->x[0] = (uint32_t)(0x14ull);
L_70000000b4:;
    return;
L_70000000b8:;
    c->x[0] = (uint32_t)(0x15ull);
L_70000000bc:;
    return;
L_70000000c0:;
    c->x[0] = (uint32_t)(0x16ull);
L_70000000c4:;
    return;
L_70000000c8:;
    c->x[0] = (uint32_t)(0x0ull);
L_70000000cc:;
    return;
L_dispatch:
    switch (c->pc) { case 0x7000000010ull: goto L_7000000010; case 0x7000000014ull: goto L_7000000014; case 0x7000000018ull: goto L_7000000018; case 0x700000001cull: goto L_700000001c; case 0x7000000020ull: goto L_7000000020; case 0x7000000024ull: goto L_7000000024; case 0x7000000028ull: goto L_7000000028; case 0x700000002cull: goto L_700000002c; case 0x7000000030ull: goto L_7000000030; case 0x7000000034ull: goto L_7000000034; case 0x7000000038ull: goto L_7000000038; case 0x700000003cull: goto L_700000003c; case 0x7000000040ull: goto L_7000000040; case 0x7000000044ull: goto L_7000000044; case 0x7000000048ull: goto L_7000000048; case 0x700000004cull: goto L_700000004c; case 0x7000000050ull: goto L_7000000050; case 0x7000000054ull: goto L_7000000054; case 0x7000000058ull: goto L_7000000058; case 0x700000005cull: goto L_700000005c; case 0x7000000060ull: goto L_7000000060; case 0x7000000064ull: goto L_7000000064; case 0x7000000068ull: goto L_7000000068; case 0x700000006cull: goto L_700000006c; case 0x7000000070ull: goto L_7000000070; case 0x7000000074ull: goto L_7000000074; case 0x7000000078ull: goto L_7000000078; case 0x700000007cull: goto L_700000007c; case 0x7000000080ull: goto L_7000000080; case 0x7000000084ull: goto L_7000000084; case 0x7000000088ull: goto L_7000000088; case 0x700000008cull: goto L_700000008c; case 0x7000000090ull: goto L_7000000090; case 0x7000000094ull: goto L_7000000094; case 0x7000000098ull: goto L_7000000098; case 0x700000009cull: goto L_700000009c; case 0x70000000a0ull: goto L_70000000a0; case 0x70000000a4ull: goto L_70000000a4; case 0x70000000a8ull: goto L_70000000a8; case 0x70000000acull: goto L_70000000ac; case 0x70000000b0ull: goto L_70000000b0; case 0x70000000b4ull: goto L_70000000b4; case 0x70000000b8ull: goto L_70000000b8; case 0x70000000bcull: goto L_70000000bc; case 0x70000000c0ull: goto L_70000000c0; case 0x70000000c4ull: goto L_70000000c4; case 0x70000000c8ull: goto L_70000000c8; case 0x70000000ccull: goto L_70000000cc; default: break; }
    __attribute__((musttail)) return rt_dispatch(c);
}
