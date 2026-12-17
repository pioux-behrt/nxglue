#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    { uint64_t ea = c->x[0] + 0x0ull; uint64_t v = LD64(ea); c->x[2] = (uint64_t)(v); }
    { uint64_t ea = c->x[0] + 0x8ull; uint64_t v = LD32(ea); c->x[3] = (uint64_t)(v); }
    { uint64_t ea = c->x[0] + 1; uint64_t v = LD8(ea); c->x[0] = ea; c->x[4] = (uint64_t)(v); }
    { uint64_t ea = c->x[0]; uint64_t v = (uint64_t)(int64_t)(int16_t)LD16(ea); c->x[0] = c->x[0] + 2; c->x[5] = (uint64_t)(v); }
    { uint64_t ea = c->x[0] + (c->x[1] << 2); uint64_t v = (uint64_t)(int64_t)(int32_t)LD32(ea); c->x[6] = (uint64_t)(v); }
    { uint64_t ea = c->x[0] + (uint64_t)(int64_t)(int32_t)c->x[1]; uint64_t v = (uint64_t)(int64_t)(int8_t)LD8(ea); c->x[7] = (uint32_t)(v); }
    { uint64_t ea = c->x[0] - 3; uint64_t v = LD64(ea); c->x[8] = (uint64_t)(v); }
    { uint64_t ea = c->x[1] + 0x10ull; ST64(ea, c->x[2]); }
    { uint64_t ea = c->x[1]; ST16(ea, (uint32_t)c->x[3]); c->x[1] = c->x[1] - 2; }
    { uint64_t ea = c->x[1] + c->x[6]; ST8(ea, (uint32_t)c->x[4]); }
    { uint64_t ea = c->sp - 32; ST64(ea, c->x[2]); ST64(ea + 8, c->x[3]); c->sp = ea; }
    { uint64_t ea = c->sp + 8; uint64_t a = LD32(ea), b = LD32(ea + 4); c->x[9] = (uint64_t)(a); c->x[10] = (uint64_t)(b); }
    { uint64_t ea = c->x[0] + 0; uint64_t a = (int64_t)(int32_t)LD32(ea), b = (int64_t)(int32_t)LD32(ea + 4); c->x[11] = (uint64_t)(a); c->x[12] = (uint64_t)(b); }
    { uint64_t ea = c->sp; uint64_t a = LD64(ea), b = LD64(ea + 8); c->sp = ea + 32; c->x[2] = (uint64_t)(a); c->x[3] = (uint64_t)(b); }
    /* prfm */
    return;
}
