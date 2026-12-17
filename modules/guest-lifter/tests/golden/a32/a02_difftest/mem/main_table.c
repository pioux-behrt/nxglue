#include "cpu32.h"
void f_400000(Cpu32 *c);
void f_400048(Cpu32 *c);
void f_400078(Cpu32 *c);
void f_4000a4(Cpu32 *c);
void f_4000f0(Cpu32 *c);
void f_400110(Cpu32 *c);
void f_40011c(Cpu32 *c);
void f_400170(Cpu32 *c);
void f_4001d0(Cpu32 *c);
void f_400220(Cpu32 *c);
void f_400284(Cpu32 *c);
void f_4002d0(Cpu32 *c);
void f_40033c(Cpu32 *c);
void f_400340(Cpu32 *c);
void f_400364(Cpu32 *c);
void f_40038c(Cpu32 *c);
void f_4003b8(Cpu32 *c);
const uint32_t main_fn_addrs[] = {
0x400000u,
0x400048u,
0x400078u,
0x4000a4u,
0x4000f0u,
0x400110u,
0x40011cu,
0x400170u,
0x4001d0u,
0x400220u,
0x400284u,
0x4002d0u,
0x40033cu,
0x400340u,
0x400364u,
0x40038cu,
0x4003b8u};
const GuestFn32 main_fn_ptrs[] = {
f_400000,
f_400048,
f_400078,
f_4000a4,
f_4000f0,
f_400110,
f_40011c,
f_400170,
f_4001d0,
f_400220,
f_400284,
f_4002d0,
f_40033c,
f_400340,
f_400364,
f_40038c,
f_4003b8};
const uint32_t main_fn_count = 17;
