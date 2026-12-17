#include "cpu32.h"
void f_400000(Cpu32 *c);
void f_fx_main__400008(Cpu32 *c);
void f_400054(Cpu32 *c);
void f_4000ac(Cpu32 *c);
void f_4000e4(Cpu32 *c);
void f_400128(Cpu32 *c);
void f_400168(Cpu32 *c);
void f_400188(Cpu32 *c);
void f_fx_named__4001a8(Cpu32 *c);
void f_fx_hle__4001b0(Cpu32 *c);
void f_4001bc(Cpu32 *c);
void f_fx_thumb__4001c4(Cpu32 *c);
void f_setjmp__4001cc(Cpu32 *c);
const uint32_t main_fn_addrs[] = {
0x400000u,
0x400008u,
0x400054u,
0x4000acu,
0x4000e4u,
0x400128u,
0x400168u,
0x400188u,
0x4001a8u,
0x4001b0u,
0x4001bcu,
0x4001c4u,
0x4001ccu};
const GuestFn32 main_fn_ptrs[] = {
f_400000,
f_fx_main__400008,
f_400054,
f_4000ac,
f_4000e4,
f_400128,
f_400168,
f_400188,
f_fx_named__4001a8,
f_fx_hle__4001b0,
f_4001bc,
f_fx_thumb__4001c4,
f_setjmp__4001cc};
const uint32_t main_fn_count = 13;
