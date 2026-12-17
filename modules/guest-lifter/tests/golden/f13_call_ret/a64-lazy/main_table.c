#include "cpu.h"
void f_7000000010(Cpu *c);
void f_7000000018(Cpu *c);
void f_7000000030(Cpu *c);
const uint64_t main_fn_addrs[] = {
0x7000000010ull,
0x7000000018ull,
0x7000000030ull};
const GuestFn main_fn_ptrs[] = {
f_7000000010,
f_7000000018,
f_7000000030};
const uint64_t main_fn_count = 3;
