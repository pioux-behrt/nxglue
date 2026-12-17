#include "cpu.h"
void f_7000000010(Cpu *c);
void f_7000000020(Cpu *c);
void f_7000000028(Cpu *c);
const uint64_t main_fn_addrs[] = {
0x7000000010ull,
0x7000000020ull,
0x7000000028ull};
const GuestFn main_fn_ptrs[] = {
f_7000000010,
f_7000000020,
f_7000000028};
const uint64_t main_fn_count = 3;
