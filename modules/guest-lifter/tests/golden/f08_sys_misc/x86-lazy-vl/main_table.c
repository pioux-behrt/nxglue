#include "cpu.h"
void f_7000000010(Cpu *c);
void f_7000000034(Cpu *c);
void f_7000000064(Cpu *c);
const uint64_t main_fn_addrs[] = {
0x7000000010ull,
0x7000000034ull,
0x7000000064ull};
const GuestFn main_fn_ptrs[] = {
f_7000000010,
f_7000000034,
f_7000000064};
const uint64_t main_fn_count = 3;
