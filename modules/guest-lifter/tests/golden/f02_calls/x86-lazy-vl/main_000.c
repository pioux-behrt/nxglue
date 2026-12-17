#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c);
void f_7000000010(Cpu *c) {
    uint64_t x0 = c->x[0];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000010:;
    x0 = (uint64_t)(x0 + 0x1ull);
    c->x[0] = x0; return;
}
void f_7000000018(Cpu *c) {
    FN_ENTER_L(0x7000000018ull);
    uint64_t x29 = c->x[29], x30 = c->x[30], sp_ = c->sp;
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000018:;
    { uint64_t ea = sp_ - 16; ST64(ea, x29); ST64(ea + 8, x30); sp_ = ea; }
    x29 = (uint64_t)(sp_ + 0x0ull);
    c->x[29] = x29; c->sp = sp_; c->x[30] = 0x7000000024ull; f_7000000010(c); x30 = c->x[30];
     c->x[30] = 0x7000000028ull; f_7000000010(c); x30 = c->x[30];
    { uint64_t ea = sp_; uint64_t a = LD64(ea), b = LD64(ea + 8); sp_ = ea + 16; x29 = (uint64_t)(a); x30 = (uint64_t)(b); }
    c->x[29] = x29; c->x[30] = x30; c->sp = sp_; __attribute__((musttail)) return f_7000000010(c);
}
void f_7000000030(Cpu *c) {
    FN_ENTER_L(0x7000000030ull);
    uint64_t x1 = c->x[1], x2 = c->x[2], x29 = c->x[29], x30 = c->x[30], sp_ = c->sp;
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000030:;
    { uint64_t ea = sp_ - 16; ST64(ea, x29); ST64(ea + 8, x30); sp_ = ea; }
    c->sp = sp_; c->pc = x1; c->x[30] = 0x7000000038ull; GL_IC_CALL(c); x1 = c->x[1]; x2 = c->x[2]; x30 = c->x[30];
    { uint64_t ea = sp_; uint64_t a = LD64(ea), b = LD64(ea + 8); sp_ = ea + 16; x29 = (uint64_t)(a); x30 = (uint64_t)(b); }
    c->x[29] = x29; c->x[30] = x30; c->sp = sp_; c->pc = x2; GL_IC_TAIL(c)
}
