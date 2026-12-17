#include "cpu.h"
void f_7000000010(Cpu *c);
void f_700000002c(Cpu *c);
const uint64_t main_fn_addrs[] = {
0x7000000010ull,
0x700000002cull};
const GuestFn main_fn_ptrs[] = {
f_7000000010,
f_700000002c};
const uint64_t main_fn_count = 2;
