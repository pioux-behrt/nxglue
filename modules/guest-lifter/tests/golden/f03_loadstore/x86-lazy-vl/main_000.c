#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7], x8 = c->x[8], x9 = c->x[9], x10 = c->x[10], x11 = c->x[11], x12 = c->x[12], sp_ = c->sp;
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000010:;
    { uint64_t ea = x0 + 0x0ull; uint64_t v = LD64(ea); x2 = (uint64_t)(v); }
    { uint64_t ea = x0 + 0x8ull; uint64_t v = LD32(ea); x3 = (uint64_t)(v); }
    { uint64_t ea = x0 + 1; uint64_t v = LD8(ea); x0 = ea; x4 = (uint64_t)(v); }
    { uint64_t ea = x0; uint64_t v = (uint64_t)(int64_t)(int16_t)LD16(ea); x0 = x0 + 2; x5 = (uint64_t)(v); }
    { uint64_t ea = x0 + (x1 << 2); uint64_t v = (uint64_t)(int64_t)(int32_t)LD32(ea); x6 = (uint64_t)(v); }
    { uint64_t ea = x0 + (uint64_t)(int64_t)(int32_t)x1; uint64_t v = (uint64_t)(int64_t)(int8_t)LD8(ea); x7 = (uint32_t)(v); }
    { uint64_t ea = x0 - 3; uint64_t v = LD64(ea); x8 = (uint64_t)(v); }
    { uint64_t ea = x1 + 0x10ull; ST64(ea, x2); }
    { uint64_t ea = x1; ST16(ea, (uint32_t)x3); x1 = x1 - 2; }
    { uint64_t ea = x1 + x6; ST8(ea, (uint32_t)x4); }
    { uint64_t ea = sp_ - 32; ST64(ea, x2); ST64(ea + 8, x3); sp_ = ea; }
    { uint64_t ea = sp_ + 8; uint64_t a = LD32(ea), b = LD32(ea + 4); x9 = (uint64_t)(a); x10 = (uint64_t)(b); }
    { uint64_t ea = x0 + 0; uint64_t a = (int64_t)(int32_t)LD32(ea), b = (int64_t)(int32_t)LD32(ea + 4); x11 = (uint64_t)(a); x12 = (uint64_t)(b); }
    { uint64_t ea = sp_; uint64_t a = LD64(ea), b = LD64(ea + 8); sp_ = ea + 32; x2 = (uint64_t)(a); x3 = (uint64_t)(b); }
    /* prfm */
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[5] = x5; c->x[6] = x6; c->x[7] = x7; c->sp = sp_; return;
}
